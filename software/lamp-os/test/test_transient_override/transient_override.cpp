// BrightnessOverride (fade, source ownership, claim gate, watchdog
// auto-restore, change-driven callback) and the expression weight blend.
// The modules are re-implemented inline so the native rig needs no firmware
// link; each test pins the observable contract. The watchdog window comes
// from the production class. millis() is a global the tests advance.

#include <unity.h>

#include "components/transient_override/brightness_override.hpp"

#include <cstdint>
#include <cstring>
#include <functional>

namespace test {

// --- Time scaffolding ------------------------------------------------------
//
// The production modules call ::millis() from Arduino. The native rig
// has no Arduino — we substitute a global g_nowMs and let each test
// advance it explicitly. The mock modules below read g_nowMs in lieu
// of millis().
static uint32_t g_nowMs = 0;
static uint32_t mockMillis() { return g_nowMs; }

// --- Mirrors of the production wire-format enums --------------------------
namespace lamp_protocol {

enum class OverrideSurface : uint8_t {
  Base  = 0x01,
  Shade = 0x02,
};

enum class OverrideSource : uint8_t {
  None     = 0x00,
  Wisp     = 0x01,
  Other    = 0x10,  // synthetic "non-Wisp" source used by cross-source tests
  Any      = 0xFF,
};

constexpr uint8_t kBrightnessOverrideMin = 5;

}  // namespace lamp_protocol

// --- Mirror of util/color.hpp's Color shape -------------------------------
struct Color {
  uint8_t r = 0, g = 0, b = 0, w = 0;
  Color() = default;
  Color(uint8_t inR, uint8_t inG, uint8_t inB, uint8_t inW)
      : r(inR), g(inG), b(inB), w(inW) {}
  bool operator==(const Color& o) const {
    return r == o.r && g == o.g && b == o.b && w == o.w;
  }
};

// --- Mirror of FadeState enum --------------------------------------------
enum class FadeState : uint8_t {
  Idle = 0,
  FadingIn = 1,
  Holding = 2,
  Restoring = 3,
};

// --- BrightnessOverride: native mirror -----------------------------------

// ease() copy — uses a tiny synthetic LUT-like math equivalent. For test
// purposes we don't care about the exact curve, only that effective()
// interpolates monotonically between from and to and the change-driven
// callback fires on integer transitions. Use linear interpolation here so
// the test math is auditable; the production code uses quadEaseInOut but
// the contract (callback only on integer-rounded changes) is the same.
static uint8_t linearLerp(uint8_t from, uint8_t to, uint32_t duration, uint32_t elapsed) {
  if (elapsed >= duration) return to;
  if (from == to) return to;
  int32_t diff = static_cast<int32_t>(to) - static_cast<int32_t>(from);
  int32_t step = (diff * static_cast<int32_t>(elapsed)) / static_cast<int32_t>(duration);
  return static_cast<uint8_t>(static_cast<int32_t>(from) + step);
}

class BrightnessOverride {
 public:
  FadeState state_ = FadeState::Idle;
  uint8_t fromBrightness_ = 0;
  uint8_t toBrightness_ = 0;
  bool fromSeeded_ = false;
  uint8_t lastReportedBrightness_ = 0;
  uint32_t fadeStartMs_ = 0;
  uint16_t fadeDurationMs_ = 0;
  uint32_t lastApplyMs_ = 0;
  uint16_t currentFadeDurationMs_ = 0;
  uint32_t restoreStartMs_ = 0;
  uint16_t restoreDurationMs_ = 0;
  lamp_protocol::OverrideSource activeSource_ = lamp_protocol::OverrideSource::None;
  uint8_t activeMac_[6] = {0};
  std::function<void()> onChange_;

  static constexpr uint32_t kPaintWatchdogMs = ::lamp::BrightnessOverride::kPaintWatchdogMs;
  static constexpr uint8_t kSpaceDimFloor = 20;

  static uint8_t applyDimFactor(uint8_t baseline, uint8_t factor) {
    const uint16_t scaled =
        static_cast<uint16_t>((static_cast<uint16_t>(baseline) * factor) / 100);
    const uint8_t floored =
        scaled < kSpaceDimFloor ? kSpaceDimFloor : static_cast<uint8_t>(scaled);
    return floored > baseline ? baseline : floored;
  }

  void apply(const uint8_t sourceMac[6],
             lamp_protocol::OverrideSource source,
             lamp_protocol::OverrideSurface surface,
             uint8_t brightness, uint16_t fadeDurationMs) {
    (void)surface;
    if (state_ == FadeState::Idle) {
      fromSeeded_ = false;
    } else {
      fromBrightness_ = toBrightness_;
      fromSeeded_ = true;
    }
    toBrightness_ = brightness;
    state_ = FadeState::FadingIn;
    activeSource_ = source;
    std::memcpy(activeMac_, sourceMac, 6);
    fadeStartMs_ = mockMillis();
    fadeDurationMs_ = fadeDurationMs;
    lastApplyMs_ = fadeStartMs_;
    currentFadeDurationMs_ = fadeDurationMs;
  }

  void restore(const uint8_t sourceMac[6],
               lamp_protocol::OverrideSource source,
               uint16_t fadeDurationMs) {
    (void)sourceMac;
    if (state_ == FadeState::Idle) return;
    if (source != lamp_protocol::OverrideSource::Any &&
        source != activeSource_) return;
    fromBrightness_ = toBrightness_;
    state_ = FadeState::Restoring;
    restoreStartMs_ = mockMillis();
    restoreDurationMs_ = fadeDurationMs;
  }

  uint8_t effective(uint32_t nowMs, uint8_t baseline) const {
    switch (state_) {
      case FadeState::Idle:
        return baseline;
      case FadeState::FadingIn: {
        const uint32_t elapsed = nowMs - fadeStartMs_;
        if (fadeDurationMs_ == 0 || elapsed >= fadeDurationMs_)
          return applyDimFactor(baseline, toBrightness_);
        const uint8_t fromFactor = fromSeeded_ ? fromBrightness_ : 100;
        return applyDimFactor(
            baseline,
            linearLerp(fromFactor, toBrightness_, fadeDurationMs_, elapsed));
      }
      case FadeState::Holding:
        return applyDimFactor(baseline, toBrightness_);
      case FadeState::Restoring: {
        const uint32_t elapsed = nowMs - restoreStartMs_;
        if (restoreDurationMs_ == 0 || elapsed >= restoreDurationMs_) return baseline;
        return applyDimFactor(
            baseline, linearLerp(fromBrightness_, 100, restoreDurationMs_, elapsed));
      }
    }
    return baseline;
  }

  void tick(uint32_t nowMs, uint8_t baseline) {
    switch (state_) {
      case FadeState::Idle:
        return;
      case FadeState::FadingIn: {
        if (!fromSeeded_) {
          fromBrightness_ = 100;
          fromSeeded_ = true;
        }
        const uint32_t elapsed = nowMs - fadeStartMs_;
        if (elapsed >= fadeDurationMs_) state_ = FadeState::Holding;
        break;
      }
      case FadeState::Holding: {
        const uint32_t elapsed = nowMs - lastApplyMs_;
        if (elapsed >= kPaintWatchdogMs) {
          restore(activeMac_, lamp_protocol::OverrideSource::Any,
                  currentFadeDurationMs_);
        }
        break;
      }
      case FadeState::Restoring: {
        const uint32_t elapsed = nowMs - restoreStartMs_;
        if (elapsed >= restoreDurationMs_) {
          state_ = FadeState::Idle;
          activeSource_ = lamp_protocol::OverrideSource::None;
          std::memset(activeMac_, 0, 6);
        }
        break;
      }
    }
    const uint8_t current = effective(nowMs, baseline);
    if (current != lastReportedBrightness_) {
      lastReportedBrightness_ = current;
      if (onChange_) onChange_();
    }
  }

  void setOnChangeCallback(std::function<void()> cb) { onChange_ = std::move(cb); }
  bool isActive() const { return state_ != FadeState::Idle; }
  FadeState state() const { return state_; }
};

}  // namespace test

void setUp(void) { test::g_nowMs = 0; }
void tearDown(void) {}

// Common test fixtures.
static const uint8_t kMacWisp[6]     = {0xAA, 0x01, 0x02, 0x03, 0x04, 0x05};
static const uint8_t kMacPeerSwap[6] = {0xBB, 0x11, 0x22, 0x33, 0x44, 0x55};

void test_mix_color_weight_blends_toward_underlying() {
  // Mirror of util/fade.hpp mixColorWeight: weight 1.0 returns the
  // expression color byte-exact, 0.0 returns the underlying configurator
  // color, and intermediate weights land between. This is the compositing
  // the pausing expressions apply so a dropping weight reveals the wisp paint.
  auto mixByteLinear = [](uint8_t start, uint8_t end, uint32_t factor) -> uint8_t {
    if (start == end) return end;
    return static_cast<uint8_t>(
        ((static_cast<uint32_t>(end) - static_cast<uint32_t>(start)) * factor) / 262144u +
        start);
  };
  auto mixColorWeight = [&](test::Color under, test::Color over, float w) -> test::Color {
    if (w >= 1.0f) return over;
    if (w <= 0.0f) return under;
    const uint32_t f = static_cast<uint32_t>(w * 262144.0f);
    return test::Color(mixByteLinear(under.r, over.r, f), mixByteLinear(under.g, over.g, f),
                       mixByteLinear(under.b, over.b, f), mixByteLinear(under.w, over.w, f));
  };

  const test::Color under(0, 0, 0, 0);
  const test::Color over(200, 100, 40, 0);

  TEST_ASSERT_TRUE(mixColorWeight(under, over, 1.0f) == over);   // full expression
  TEST_ASSERT_TRUE(mixColorWeight(under, over, 0.0f) == under);  // full underlying
  // Halfway: each channel roughly half of `over`.
  const test::Color mid = mixColorWeight(under, over, 0.5f);
  TEST_ASSERT_UINT8_WITHIN(2, 100, mid.r);
  TEST_ASSERT_UINT8_WITHIN(2, 50, mid.g);
  TEST_ASSERT_UINT8_WITHIN(2, 20, mid.b);
}

// ============================================================================
// BrightnessOverride tests
// ============================================================================

void test_brightness_override_apply_transitions_to_holding() {
  test::BrightnessOverride b;
  test::g_nowMs = 100;
  b.apply(kMacWisp, test::lamp_protocol::OverrideSource::Wisp,
          test::lamp_protocol::OverrideSurface::Base,
          /*brightness=*/40, /*fadeDurationMs=*/100);
  TEST_ASSERT_EQUAL(test::FadeState::FadingIn, b.state());

  test::g_nowMs = 200;
  b.tick(test::g_nowMs, /*baseline=*/100);
  TEST_ASSERT_EQUAL(test::FadeState::Holding, b.state());
}

void test_brightness_override_restore_returns_to_baseline() {
  test::BrightnessOverride b;
  test::g_nowMs = 0;
  b.apply(kMacWisp, test::lamp_protocol::OverrideSource::Wisp,
          test::lamp_protocol::OverrideSurface::Base, 30, 0);
  test::g_nowMs = 1;
  b.tick(test::g_nowMs, 100);
  TEST_ASSERT_EQUAL(test::FadeState::Holding, b.state());

  // Restore — over a 100ms window.
  test::g_nowMs = 1000;
  b.restore(kMacWisp, test::lamp_protocol::OverrideSource::Wisp, 100);
  TEST_ASSERT_EQUAL(test::FadeState::Restoring, b.state());

  // Past the window: Idle, effective returns baseline.
  test::g_nowMs = 1101;
  b.tick(test::g_nowMs, 100);
  TEST_ASSERT_EQUAL(test::FadeState::Idle, b.state());
  TEST_ASSERT_EQUAL_UINT8(100, b.effective(test::g_nowMs, 100));
}

void test_brightness_override_change_driven_callback_only_on_int_change() {
  // Over a long-duration fade the callback must fire roughly N times,
  // where N is the integer step count between from and to — NOT once per
  // tick. Capture a count and verify it's bounded.
  test::BrightnessOverride b;
  int callbackCount = 0;
  b.setOnChangeCallback([&]() { callbackCount += 1; });

  test::g_nowMs = 0;
  b.apply(kMacWisp, test::lamp_protocol::OverrideSource::Wisp,
          test::lamp_protocol::OverrideSurface::Base,
          /*brightness=*/20, /*fadeDurationMs=*/1000);
  // From 100 → 20 over 1000ms is 80 integer steps. Tick at 1ms granularity
  // (1000 ticks); callbacks should fire ~80 times (one per integer step).
  for (int i = 1; i <= 1000; ++i) {
    test::g_nowMs = i;
    b.tick(test::g_nowMs, 100);
  }
  // Allow some slack for the integer rounding boundary (the apply()
  // doesn't fire a callback for the immediate-snap value at t=0; tick()
  // only ever fires when the rounded value actually changes).
  TEST_ASSERT_TRUE_MESSAGE(callbackCount >= 70 && callbackCount <= 90,
                           "callback fires roughly once per integer brightness step");
}

void test_brightness_override_gate_requires_claiming_wisp() {
  // The gate is MeshLink's, not BrightnessOverride's: a brightness override
  // is accepted only from the wisp holding this lamp's fresh display slot
  // (isClaimingWisp), at any level. A rogue or stale source is dropped. The
  // claim-gate predicate is re-implemented inline so the test documents the
  // rule without dragging in mesh_link.cpp.
  struct WispCache {
    bool present;
    uint8_t mac[6];
    uint32_t lastHelloMs;
  };
  auto gateAccepts = [](const uint8_t srcMac[6], const WispCache& wisp,
                        uint32_t nowMs) {
    constexpr uint32_t kSlotFreshMs = 12000;
    return wisp.present &&
           std::memcmp(wisp.mac, srcMac, 6) == 0 &&
           wisp.lastHelloMs != 0 &&
           (nowMs - wisp.lastHelloMs) <= kSlotFreshMs;
  };

  WispCache empty{};
  TEST_ASSERT_FALSE(gateAccepts(kMacWisp, empty, 1000));

  WispCache claiming{};
  claiming.present = true;
  std::memcpy(claiming.mac, kMacWisp, 6);
  claiming.lastHelloMs = 1000;
  // Fresh claim from the claiming wisp: accepted regardless of level.
  TEST_ASSERT_TRUE(gateAccepts(kMacWisp, claiming, 2000));
  // Stale claim (past the freshness window): rejected.
  TEST_ASSERT_FALSE(gateAccepts(kMacWisp, claiming, 1000 + 12001));
  // Fresh slot but a different sender: rejected.
  TEST_ASSERT_FALSE(gateAccepts(kMacPeerSwap, claiming, 2000));
}

void test_brightness_override_floored_multiplier() {
  // effective() applies the override brightness as a floored relative
  // multiplier over the caller's live baseline: output =
  // min(baseline, max(baseline * factor / 100, 20)).
  auto holdFactor = [](uint8_t factor, uint8_t baseline) {
    test::BrightnessOverride b;
    test::g_nowMs = 0;
    b.apply(kMacWisp, test::lamp_protocol::OverrideSource::Wisp,
            test::lamp_protocol::OverrideSurface::Base, factor,
            /*fadeDurationMs=*/0);
    test::g_nowMs = 1;
    b.tick(test::g_nowMs, baseline);
    return b.effective(test::g_nowMs, baseline);
  };

  // 100% baseline scales straight to the factor.
  TEST_ASSERT_EQUAL_UINT8(50, holdFactor(50, 100));
  // Full dim (factor 0) clamps to the 20% output floor, never black.
  TEST_ASSERT_EQUAL_UINT8(20, holdFactor(0, 100));
  // 30% baseline at 0.5x wants 15, floored up to 20.
  TEST_ASSERT_EQUAL_UINT8(20, holdFactor(50, 30));
  // A lamp already below the floor is left as-is; the floor never raises it.
  TEST_ASSERT_EQUAL_UINT8(10, holdFactor(100, 10));
}

void test_brightness_override_watchdog_auto_restores() {
  test::BrightnessOverride b;
  test::g_nowMs = 0;
  b.apply(kMacWisp, test::lamp_protocol::OverrideSource::Wisp,
          test::lamp_protocol::OverrideSurface::Base, 50, 0);
  test::g_nowMs = 1;
  b.tick(test::g_nowMs, 100);
  TEST_ASSERT_EQUAL(test::FadeState::Holding, b.state());

  test::g_nowMs = test::BrightnessOverride::kPaintWatchdogMs;
  b.tick(test::g_nowMs, 100);
  TEST_ASSERT_EQUAL(test::FadeState::Restoring, b.state());
}

void test_brightness_override_cross_source_restore_blocked() {
  // Non-Wisp restore against Wisp-owned override: no-op.
  test::BrightnessOverride b;
  b.apply(kMacWisp, test::lamp_protocol::OverrideSource::Wisp,
          test::lamp_protocol::OverrideSurface::Base, 40, 0);
  test::g_nowMs = 1;
  b.tick(test::g_nowMs, 100);

  b.restore(kMacPeerSwap, test::lamp_protocol::OverrideSource::Other, 100);
  TEST_ASSERT_EQUAL(test::FadeState::Holding, b.state());
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();

  RUN_TEST(test_mix_color_weight_blends_toward_underlying);

  RUN_TEST(test_brightness_override_apply_transitions_to_holding);
  RUN_TEST(test_brightness_override_restore_returns_to_baseline);
  RUN_TEST(test_brightness_override_change_driven_callback_only_on_int_change);
  RUN_TEST(test_brightness_override_gate_requires_claiming_wisp);
  RUN_TEST(test_brightness_override_floored_multiplier);
  RUN_TEST(test_brightness_override_watchdog_auto_restores);
  RUN_TEST(test_brightness_override_cross_source_restore_blocked);

  return UNITY_END();
}
