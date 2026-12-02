// Pins the wisp's tagged frames: each builder tags its frame so the tag
// verifies over every byte before it, a keyless build writes zeros, and each
// send buffer holds the largest frame of its type with its tag, within one v2
// frame (PALETTE within the classic 250). A buffer one byte short drops it.

#include <unity.h>

#include <cstring>
#include <initializer_list>

#include <lampos/command_auth.hpp>

#include "status/tagged_frames.hpp"
#include "wire/lamp_protocol.hpp"

namespace ca = lamp_protocol::command_auth;
namespace lp = lamp_protocol;

static const uint8_t kSrc[6] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60};
static const uint8_t kDst[6] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
static const uint8_t kKey[32] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6,
                                 7, 8, 9, 0, 2, 4, 6, 8, 1, 3, 5, 7, 9, 1, 1, 2};

void setUp() { ca::clearKeyForTest(); }
void tearDown() { ca::clearKeyForTest(); }

namespace {

enum class Kind { Hello, Claim, Palette, ControlOp, Brightness };

uint8_t gEntries[lp::kMaxWispClaimEntries * lp::WISP_CLAIM_ENTRY_SIZE];
uint8_t gRgb[lp::kMaxWispPaletteColors * 3];
uint8_t gW[lp::kMaxWispPaletteColors];
uint8_t gPayload[lp::CONTROL_MAX_PAYLOAD];

// The largest frame of each kind the wisp builds.
size_t build(Kind k, uint8_t* buf, size_t cap) {
  switch (k) {
    case Kind::Hello:
      return wisp::buildTaggedHello(buf, cap, 3, kSrc, 0x00010400u, 0x07,
                                    "pal-1234", 8);
    case Kind::Claim:
      return wisp::buildTaggedClaim(buf, cap, 4, kSrc, gEntries,
                                    lp::kMaxWispClaimEntries);
    case Kind::Palette:
      return wisp::buildTaggedPalette(buf, cap, 5, kSrc, gRgb, gW,
                                      lp::kMaxWispPaletteColors);
    case Kind::ControlOp:
      return wisp::buildTaggedControlOp(buf, cap, 6, kDst, kSrc, gPayload,
                                        sizeof(gPayload));
    case Kind::Brightness:
      return wisp::buildTaggedBrightness(buf, cap, 7, kSrc, kDst, 1000, 40);
  }
  return 0;
}

size_t capOf(Kind k) {
  switch (k) {
    case Kind::Hello: return wisp::kTaggedHelloMax;
    case Kind::Claim: return wisp::kTaggedClaimMax;
    case Kind::Palette: return wisp::kTaggedPaletteMax;
    case Kind::ControlOp: return wisp::kTaggedControlOpMax;
    case Kind::Brightness: return wisp::kTaggedBrightnessMax;
  }
  return 0;
}

// Bytes before the tag when the frame is built untagged at the same size.
size_t bodyOf(Kind k) {
  static uint8_t buf[lp::ESPNOW_V2_FRAME_MAX];
  switch (k) {
    case Kind::Hello:
      return lp::buildWispHello(buf, sizeof(buf), 3, kSrc, 0x00010400u, 0x07,
                                "pal-1234", 8, nullptr, 0, 0);
    case Kind::Claim:
      return lp::buildWispClaim(buf, sizeof(buf), 4, kSrc, gEntries,
                                lp::kMaxWispClaimEntries);
    case Kind::Palette:
      return lp::buildWispPalette(buf, sizeof(buf), 5, kSrc, gRgb, gW,
                                  lp::kMaxWispPaletteColors);
    case Kind::ControlOp:
      return lp::buildControlOp(buf, sizeof(buf), 6, kDst, kSrc, gPayload,
                                sizeof(gPayload));
    case Kind::Brightness:
      return lp::buildOverrideBrightness(
          buf, sizeof(buf), 7, kSrc, kDst, lp::OverrideSurface::BaseAndShade,
          lp::OverrideSource::Wisp, 1000, 40);
  }
  return 0;
}

const Kind kKinds[] = {Kind::Hello, Kind::Claim, Kind::Palette, Kind::ControlOp,
                       Kind::Brightness};

void fillInputs() {
  for (size_t i = 0; i < sizeof(gEntries); ++i) gEntries[i] = uint8_t(i * 7 + 1);
  for (size_t i = 0; i < sizeof(gRgb); ++i) gRgb[i] = uint8_t(i * 5 + 2);
  for (size_t i = 0; i < sizeof(gW); ++i) gW[i] = uint8_t(i * 3 + 9);
  for (size_t i = 0; i < sizeof(gPayload); ++i) gPayload[i] = uint8_t('a' + i % 26);
}

}  // namespace

void test_every_frame_carries_a_verifying_tag() {
  fillInputs();
  ca::loadKeyForTest(kKey);
  static uint8_t buf[lp::ESPNOW_V2_FRAME_MAX];
  for (Kind k : kKinds) {
    std::memset(buf, 0, sizeof(buf));
    const size_t body = bodyOf(k);
    const size_t n = build(k, buf, capOf(k));
    TEST_ASSERT_TRUE(body > 0);
    TEST_ASSERT_EQUAL_UINT(body + lp::AUTH_TAG_SIZE, n);
    TEST_ASSERT_TRUE(ca::verify(buf, body, buf + body));
    const uint8_t zeros[lp::AUTH_TAG_SIZE] = {};
    TEST_ASSERT_FALSE(std::memcmp(zeros, buf + body, lp::AUTH_TAG_SIZE) == 0);
  }
}

void test_keyless_frames_carry_zero_tags() {
  fillInputs();
  static uint8_t buf[lp::ESPNOW_V2_FRAME_MAX];
  for (Kind k : kKinds) {
    std::memset(buf, 0xA5, sizeof(buf));
    const size_t n = build(k, buf, capOf(k));
    TEST_ASSERT_EQUAL_UINT(bodyOf(k) + lp::AUTH_TAG_SIZE, n);
    for (size_t i = n - lp::AUTH_TAG_SIZE; i < n; ++i) {
      TEST_ASSERT_EQUAL_UINT8(0, buf[i]);
    }
  }
}

// Each send buffer holds its largest frame and tag, and fits the radio.
void test_send_buffers_hold_the_largest_tagged_frame() {
  fillInputs();
  ca::loadKeyForTest(kKey);
  static uint8_t buf[lp::ESPNOW_V2_FRAME_MAX];
  for (Kind k : kKinds) {
    TEST_ASSERT_TRUE(capOf(k) <= lp::ESPNOW_V2_FRAME_MAX);
    TEST_ASSERT_TRUE(build(k, buf, capOf(k)) > 0);
  }
  TEST_ASSERT_TRUE(wisp::kTaggedPaletteMax <= 250);
  // A relaying lamp's slot holds the largest frame the wisp sends it.
  TEST_ASSERT_EQUAL_UINT(lp::WISP_RELAY_FRAME_MAX, wisp::kTaggedPaletteMax);
  TEST_ASSERT_EQUAL_UINT(wisp::kTaggedPaletteMax,
                         bodyOf(Kind::Palette) + lp::AUTH_TAG_SIZE);
  TEST_ASSERT_EQUAL_UINT(wisp::kTaggedClaimMax,
                         bodyOf(Kind::Claim) + lp::AUTH_TAG_SIZE);
  TEST_ASSERT_EQUAL_UINT(wisp::kTaggedControlOpMax,
                         bodyOf(Kind::ControlOp) + lp::AUTH_TAG_SIZE);
  TEST_ASSERT_EQUAL_UINT(wisp::kTaggedBrightnessMax,
                         bodyOf(Kind::Brightness) + lp::AUTH_TAG_SIZE);
}

// No room for the tag, no frame, keyed or not.
void test_one_byte_short_drops_the_frame() {
  fillInputs();
  static uint8_t buf[lp::ESPNOW_V2_FRAME_MAX];
  for (const bool keyed : {false, true}) {
    if (keyed) ca::loadKeyForTest(kKey);
    for (Kind k : kKinds) {
      const size_t tight = bodyOf(k) + lp::AUTH_TAG_SIZE;
      TEST_ASSERT_EQUAL_UINT(0, build(k, buf, tight - 1));
      TEST_ASSERT_EQUAL_UINT(tight, build(k, buf, tight));
    }
  }
}

// A palette without its W plane is refused, so the tag never reads as W.
void test_palette_without_w_plane_drops() {
  fillInputs();
  static uint8_t buf[wisp::kTaggedPaletteMax];
  for (size_t count = 1; count <= 8; ++count) {
    TEST_ASSERT_EQUAL_UINT(0, wisp::buildTaggedPalette(buf, sizeof(buf), 5, kSrc,
                                                       gRgb, nullptr, count));
  }
  TEST_ASSERT_EQUAL_UINT(lp::WISP_PALETTE_FIXED_PREFIX + lp::AUTH_TAG_SIZE,
                         wisp::buildTaggedPalette(buf, sizeof(buf), 5, kSrc,
                                                  nullptr, nullptr, 0));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_frame_carries_a_verifying_tag);
  RUN_TEST(test_keyless_frames_carry_zero_tags);
  RUN_TEST(test_send_buffers_hold_the_largest_tagged_frame);
  RUN_TEST(test_one_byte_short_drops_the_frame);
  RUN_TEST(test_palette_without_w_plane_drops);
  return UNITY_END();
}
