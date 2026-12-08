// A keyed lamp acts only on a wisp frame whose WispGate command-key tag
// verifies over every byte before it, relays every copy under the same
// per-type policy whatever the verdict, and dedups a verified and an
// unverified copy of one (sourceMac, type, seq) apart. A keyless lamp keeps
// one dedup entry per tuple and acts on every frame. Frames come from the
// shared builders, tagged the way the wisp tags them.

#include <unity.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

// Declared here, not from <sanitizer/allocator_interface.h>: GCC's sanitizer
// headers (CI's Linux runner) lack that file, while its ASan runtime still
// exports the function. The probe in test_admit_allocates_nothing fails if
// the hook never fires.
extern "C" int __sanitizer_install_malloc_and_free_hooks(
    void (*malloc_hook)(const volatile void*, size_t),
    void (*free_hook)(const volatile void*));

#include <lampos/command_auth.hpp>
#include <lampos/protocol/control_op.hpp>
#include <lampos/protocol/override.hpp>
#include <lampos/protocol/wisp.hpp>

#include "../../src/components/network/mesh/wisp_gate.cpp"

namespace lp = lamp_protocol;
namespace ca = lamp_protocol::command_auth;
using lamp::WispAction;
using lamp::WispGate;
using lamp::WispRelay;
using lamp::WispVerdict;

namespace {

const uint8_t kKey[32] = {0x3c, 0x11, 0x9a, 0x42, 0x07, 0xe5, 0x6b, 0xd0,
                          0x21, 0x8f, 0x54, 0xc3, 0x19, 0x7e, 0xa6, 0x02,
                          0xbb, 0x4d, 0x90, 0x35, 0xf1, 0x68, 0x0c, 0xde,
                          0x73, 0x2a, 0xe9, 0x56, 0x81, 0x1f, 0xc4, 0x9b};
const uint8_t kOtherKey[32] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                               0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
                               0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
                               0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20};
const uint8_t kWisp[6] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5};
const uint8_t kOtherWisp[6] = {0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5};
const uint8_t kRelayer[6] = {0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5};
const uint8_t kLamp[6] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5};
const uint8_t kBcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

const uint8_t kGated[] = {lp::MSG_WISP_HELLO,   lp::MSG_WISP_CLAIM,
                          lp::MSG_WISP_PALETTE, lp::MSG_WISP_STATE,
                          lp::MSG_OVERRIDE_BRIGHTNESS, lp::MSG_CONTROL_OP};

enum class Tag { None, Valid, Zero, OtherKey };

struct Frame {
  uint8_t buf[lp::ESPNOW_V2_FRAME_MAX];
  size_t body = 0;
  size_t len = 0;
};

// The untagged body of a `type` frame from `src` at `seq`.
size_t buildBody(uint8_t type, uint16_t seq, const uint8_t src[6], uint8_t* buf,
                 size_t cap) {
  static const uint8_t claim[2 * 7] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xC8,
                                       0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xC0};
  static const uint8_t rgb[3 * 3] = {10, 20, 30, 40, 50, 60, 70, 80, 90};
  static const uint8_t w[3] = {5, 6, 7};
  static const uint8_t entries[2 * lp::WISP_STATE_ENTRY_SIZE] = {
      0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 1, 2, 3, 4, 5, 6,
      0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 7, 8, 9, 10, 11, 12};
  static const uint8_t stateW[2 * lp::WISP_STATE_W_SIZE] = {1, 2, 3, 4};
  static const char op[] = "{\"op\":\"wispStatus\",\"v\":1}";
  switch (type) {
    case lp::MSG_WISP_HELLO:
      return lp::buildWispHello(buf, cap, seq, src, 0x00010203, 0x01, "abcd", 4,
                                nullptr, 0, 0);
    case lp::MSG_WISP_CLAIM:
      return lp::buildWispClaim(buf, cap, seq, src, claim, 2);
    case lp::MSG_WISP_PALETTE:
      return lp::buildWispPalette(buf, cap, seq, src, rgb, w, 3);
    case lp::MSG_WISP_STATE: {
      const size_t n = lp::buildWispState(buf, cap, seq, src, 61, 45000, 0x05,
                                          entries, stateW, 2);
      return lp::appendWispStateDriftFade(buf, cap, n, nullptr, 0, false);
    }
    case lp::MSG_OVERRIDE_BRIGHTNESS:
      return lp::buildOverrideBrightness(
          buf, cap, seq, src, kLamp, lp::OverrideSurface::BaseAndShade,
          lp::OverrideSource::Wisp, 500, 40);
    case lp::MSG_CONTROL_OP:
      return lp::buildControlOp(buf, cap, seq, kBcast, src,
                                reinterpret_cast<const uint8_t*>(op),
                                sizeof(op) - 1);
    default:
      return 0;
  }
}

// A `type` frame carrying `tag`. A Valid tag is the lamp key's HMAC; the
// module ends holding the lamp key (kKey) whatever it held before.
Frame make(uint8_t type, uint16_t seq, Tag tag, const uint8_t src[6] = kWisp) {
  Frame f;
  f.body = buildBody(type, seq, src, f.buf, sizeof(f.buf));
  TEST_ASSERT_TRUE(f.body > 0);
  const bool keyed = ca::enabled();
  switch (tag) {
    case Tag::None:
      f.len = f.body;
      break;
    case Tag::Valid:
      ca::loadKeyForTest(kKey);
      f.len = ca::appendTag(f.buf, f.body, sizeof(f.buf));
      break;
    case Tag::Zero:
      std::memset(f.buf + f.body, 0, lp::AUTH_TAG_SIZE);
      f.len = f.body + lp::AUTH_TAG_SIZE;
      break;
    case Tag::OtherKey:
      ca::loadKeyForTest(kOtherKey);
      f.len = ca::appendTag(f.buf, f.body, sizeof(f.buf));
      break;
  }
  if (keyed) {
    ca::loadKeyForTest(kKey);
  } else {
    ca::clearKeyForTest();
  }
  TEST_ASSERT_TRUE(f.len > 0);
  return f;
}

WispVerdict admit(WispGate& g, uint8_t type, const Frame& f, uint32_t nowMs,
                  const uint8_t radioSrc[6] = kWisp) {
  return g.admit(type, radioSrc, f.buf, f.len, nowMs);
}

void assertAction(WispAction want, const WispVerdict& v) {
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(want),
                          static_cast<uint8_t>(v.action));
}

void assertRelay(WispRelay want, const WispVerdict& v) {
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(want),
                          static_cast<uint8_t>(v.relay));
}

}  // namespace

void setUp(void) { ca::clearKeyForTest(); }
void tearDown(void) { ca::clearKeyForTest(); }

void test_keyed_lamp_acts_on_no_gated_frame_without_a_valid_tag() {
  ca::loadKeyForTest(kKey);
  for (uint8_t type : kGated) {
    uint16_t seq = 100;
    for (Tag tag : {Tag::None, Tag::Zero, Tag::OtherKey}) {
      WispGate g;
      const Frame f = make(type, seq++, tag);
      const WispVerdict v = admit(g, type, f, 1000);
      assertAction(WispAction::RelayOnly, v);
      TEST_ASSERT_EQUAL_size_t(f.len, v.bodyLen);
    }
  }
}

void test_keyed_lamp_applies_a_verified_frame_without_its_tag() {
  ca::loadKeyForTest(kKey);
  for (uint8_t type : kGated) {
    WispGate g;
    const Frame f = make(type, 0x1234, Tag::Valid);
    const WispVerdict v = admit(g, type, f, 1000);
    assertAction(WispAction::Apply, v);
    TEST_ASSERT_EQUAL_size_t(f.body, v.bodyLen);
    TEST_ASSERT_EQUAL_size_t(f.len - lp::AUTH_TAG_SIZE, v.bodyLen);
    TEST_ASSERT_EQUAL_MEMORY(kWisp, v.sourceMac, 6);
    TEST_ASSERT_EQUAL_UINT16(0x1234, v.seq);
    TEST_ASSERT_FALSE(v.logIgnored);
  }
}

// Every byte before the tag is covered: changing any one of them, the header
// and seq included, leaves the frame unapplied. So does changing a tag byte.
void test_tag_covers_every_preceding_byte() {
  ca::loadKeyForTest(kKey);
  for (uint8_t type : kGated) {
    const Frame good = make(type, 77, Tag::Valid);
    for (size_t i = 0; i < good.len; ++i) {
      Frame f = good;
      f.buf[i] ^= 0x01;
      WispGate g;
      const WispVerdict v = admit(g, type, f, 1000);
      TEST_ASSERT_TRUE_MESSAGE(v.action != WispAction::Apply,
                               "a changed byte still applied");
    }
  }
}

// The retired 0x21, 0x22 and 0x24 pass ungated with no relay, as an
// unassigned type (0x2F) does.
void test_types_outside_the_gate_pass() {
  ca::loadKeyForTest(kKey);
  const uint8_t types[] = {lp::MSG_HELLO, lp::MSG_COMMAND, lp::MSG_EVENT,
                           lp::MSG_WISP_PAINT, 0x21, 0x22, 0x24, 0x2F};
  uint8_t buf[32] = {'L', 'M', lp::PROTOCOL_VERSION_EMIT};
  for (uint8_t type : types) {
    WispGate g;
    buf[3] = type;
    const WispVerdict v = g.admit(type, kWisp, buf, sizeof(buf), 1000);
    assertAction(WispAction::Pass, v);
    assertRelay(WispRelay::None, v);
    TEST_ASSERT_EQUAL_size_t(sizeof(buf), v.bodyLen);
  }
}

// A forged copy heard first does not take the entry the genuine copy needs.
void test_verified_copy_applies_after_a_forged_copy() {
  ca::loadKeyForTest(kKey);
  for (uint8_t type : kGated) {
    WispGate g;
    const Frame forged = make(type, 9, Tag::OtherKey);
    const Frame genuine = make(type, 9, Tag::Valid);
    assertAction(WispAction::RelayOnly, admit(g, type, forged, 1000));
    assertAction(WispAction::Apply, admit(g, type, genuine, 1010));
  }
}

// Each verdict dedups on its own. A second copy of either is a duplicate, and
// neither copy suppresses the other.
void test_verified_and_unverified_copies_dedup_apart() {
  ca::loadKeyForTest(kKey);
  for (uint8_t type : kGated) {
    WispGate g;
    const Frame genuine = make(type, 21, Tag::Valid);
    const Frame bare = make(type, 21, Tag::None);
    assertAction(WispAction::Apply, admit(g, type, genuine, 1000));
    assertAction(WispAction::RelayOnly, admit(g, type, bare, 1010));
    assertAction(WispAction::Duplicate, admit(g, type, genuine, 1020));
    assertAction(WispAction::Duplicate, admit(g, type, bare, 1030));
  }
}

// HELLO and PALETTE relay one hop when heard from their source, CONTROL_OP
// gossips, the rest never relay, and the verdict changes none of it.
void test_relay_policy_ignores_the_verdict() {
  struct Case {
    uint8_t type;
    WispRelay direct;
    WispRelay relayed;
  };
  const Case cases[] = {
      {lp::MSG_WISP_HELLO, WispRelay::OneHop, WispRelay::None},
      {lp::MSG_WISP_PALETTE, WispRelay::OneHop, WispRelay::None},
      {lp::MSG_CONTROL_OP, WispRelay::Gossip, WispRelay::Gossip},
      {lp::MSG_WISP_CLAIM, WispRelay::None, WispRelay::None},
      {lp::MSG_WISP_STATE, WispRelay::None, WispRelay::None},
      {lp::MSG_OVERRIDE_BRIGHTNESS, WispRelay::None, WispRelay::None},
  };
  for (bool keyed : {true, false}) {
    for (const Case& c : cases) {
      for (Tag tag : {Tag::Valid, Tag::None}) {
        if (keyed) ca::loadKeyForTest(kKey); else ca::clearKeyForTest();
        WispGate g;
        const Frame f = make(c.type, 5, tag);
        assertRelay(c.direct, admit(g, c.type, f, 1000, kWisp));
        WispGate h;
        assertRelay(c.relayed, admit(h, c.type, f, 1000, kRelayer));
      }
    }
  }
}

// A frame too short to hold a header and a tag is unverified and keeps its
// whole length. A keyed lamp never applies one, and a keyless lamp parses it
// whole. Of these, only an empty CLAIM or PALETTE (13 bytes) parses.
void test_short_frames_are_unverified() {
  for (bool keyed : {true, false}) {
    if (keyed) ca::loadKeyForTest(kKey); else ca::clearKeyForTest();
    for (uint8_t type : kGated) {
      for (size_t len = lp::HEADER_SIZE; len < lp::HEADER_SIZE + lp::AUTH_TAG_SIZE;
           ++len) {
        uint8_t buf[lp::HEADER_SIZE + lp::AUTH_TAG_SIZE] = {
            'L', 'M', lp::PROTOCOL_VERSION_EMIT, type, 1, 0};
        WispGate g;
        const WispVerdict v = g.admit(type, kWisp, buf, len, 1000);
        TEST_ASSERT_EQUAL_size_t(len, v.bodyLen);
        const bool parses = len == 13 && (type == lp::MSG_WISP_CLAIM ||
                                          type == lp::MSG_WISP_PALETTE);
        const WispAction want = !parses ? WispAction::Drop
                                : keyed ? WispAction::RelayOnly
                                        : WispAction::Apply;
        assertAction(want, v);
      }
    }
  }
}

// A keyless lamp acts on every frame, parses it whole, and keeps one dedup
// entry per tuple whether the copy is tagged or not.
void test_keyless_lamp_keeps_one_entry_and_applies() {
  for (uint8_t type : kGated) {
    WispGate g;
    const Frame tagged = make(type, 40, Tag::Valid);
    const Frame bare = make(type, 40, Tag::None);
    const WispVerdict v = admit(g, type, tagged, 1000);
    assertAction(WispAction::Apply, v);
    TEST_ASSERT_EQUAL_size_t(tagged.len, v.bodyLen);
    TEST_ASSERT_FALSE(v.logIgnored);
    assertAction(WispAction::Duplicate, admit(g, type, bare, 1010));

    WispGate h;
    const Frame bare2 = make(type, 41, Tag::None);
    const Frame tagged2 = make(type, 41, Tag::Valid);
    assertAction(WispAction::Apply, admit(h, type, bare2, 1000));
    assertAction(WispAction::Duplicate, admit(h, type, tagged2, 1010));
  }
}

// The lamp's own CONTROL_OP carries no tag; an echo of it is a duplicate on a
// keyed and on a keyless lamp.
void test_own_control_op_echo_is_a_duplicate() {
  for (bool keyed : {true, false}) {
    if (keyed) ca::loadKeyForTest(kKey); else ca::clearKeyForTest();
    WispGate g;
    g.recordSentControlOp(kLamp, 300, 1000);
    const Frame echo = make(lp::MSG_CONTROL_OP, 300, Tag::None, kLamp);
    assertAction(WispAction::Duplicate,
                 admit(g, lp::MSG_CONTROL_OP, echo, 1010, kRelayer));
  }
}

void test_ignored_line_is_rate_limited() {
  ca::loadKeyForTest(kKey);
  WispGate g;
  const uint8_t t = lp::MSG_WISP_STATE;
  uint16_t seq = 1;
  auto ignored = [&](const uint8_t src[6], uint32_t nowMs) {
    const WispVerdict v = admit(g, t, make(t, seq++, Tag::None, src), nowMs, src);
    assertAction(WispAction::RelayOnly, v);
    return v.logIgnored;
  };
  TEST_ASSERT_TRUE(ignored(kWisp, 1000));
  TEST_ASSERT_FALSE(ignored(kOtherWisp, 1000 + WispGate::kIgnoredLogAnyMs - 1));
  TEST_ASSERT_TRUE(ignored(kOtherWisp, 1000 + WispGate::kIgnoredLogAnyMs));
  TEST_ASSERT_FALSE(ignored(kWisp, 1000 + 3 * WispGate::kIgnoredLogAnyMs));
  TEST_ASSERT_FALSE(ignored(kWisp, 1000 + WispGate::kIgnoredLogPerMacMs - 1));
  TEST_ASSERT_TRUE(ignored(kWisp, 1000 + WispGate::kIgnoredLogPerMacMs));
  // A duplicate prints nothing, even when its first copy printed nothing.
  TEST_ASSERT_TRUE(ignored(kOtherWisp, 200000));
  const Frame f = make(t, 900, Tag::None);
  const WispVerdict first = admit(g, t, f, 200000 + WispGate::kIgnoredLogAnyMs / 2);
  assertAction(WispAction::RelayOnly, first);
  TEST_ASSERT_FALSE(first.logIgnored);
  const WispVerdict dup = admit(g, t, f, 200000 + 3 * WispGate::kIgnoredLogAnyMs);
  assertAction(WispAction::Duplicate, dup);
  TEST_ASSERT_FALSE(dup.logIgnored);
}

// With more wisps than tracked slots, a new MAC displaces the one that printed
// longest ago, so a MAC that just printed stays quiet for its minute.
void test_ignored_line_displaces_the_oldest_mac() {
  ca::loadKeyForTest(kKey);
  WispGate g;
  const uint8_t t = lp::MSG_WISP_STATE;
  uint16_t seq = 1;
  uint8_t macs[5][6];
  for (uint8_t i = 0; i < 5; ++i) {
    std::memcpy(macs[i], kWisp, 6);
    macs[i][5] = static_cast<uint8_t>(0x10 + i);
  }
  auto ignored = [&](const uint8_t src[6], uint32_t nowMs) {
    return admit(g, t, make(t, seq++, Tag::None, src), nowMs, src).logIgnored;
  };
  const uint32_t step = 2 * WispGate::kIgnoredLogAnyMs;
  for (uint8_t i = 0; i < 4; ++i) TEST_ASSERT_TRUE(ignored(macs[i], i * step));
  const uint32_t again = WispGate::kIgnoredLogPerMacMs;
  TEST_ASSERT_TRUE(ignored(macs[0], again));
  TEST_ASSERT_TRUE(ignored(macs[4], again + step));
  TEST_ASSERT_FALSE(ignored(macs[0], again + 2 * step));
}

// A CLAIM whose count runs past its body parses as malformed even when the
// tag bytes would cover the missing entry.
void test_gate_parses_the_body_without_the_tag() {
  for (bool keyed : {true, false}) {
    if (keyed) ca::loadKeyForTest(kKey); else ca::clearKeyForTest();
    WispGate g;
    Frame f;
    static const uint8_t entry[7] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xC8};
    f.body = lp::buildWispClaim(f.buf, sizeof(f.buf), 70, kWisp, entry, 1);
    TEST_ASSERT_TRUE(f.body > 7);
    f.body -= 7;  // count byte says 1, the entry is gone
    f.len = ca::appendTag(f.buf, f.body, sizeof(f.buf));
    TEST_ASSERT_EQUAL_size_t(f.body + lp::AUTH_TAG_SIZE, f.len);
    if (keyed) {
      assertAction(WispAction::Drop, admit(g, lp::MSG_WISP_CLAIM, f, 1000));
    } else {
      // Keyless, the whole frame is the body, so the zero tag reads as the
      // entry, as on every lamp without the gate.
      assertAction(WispAction::Apply, admit(g, lp::MSG_WISP_CLAIM, f, 1000));
    }
  }
}

// Every allocation the native build makes while counting is on, new and
// malloc alike. ASan routes them all through its allocator, which calls this
// hook; an installed hook stays for the rest of the run.
size_t g_heapAllocs = 0;
bool g_countHeap = false;
extern "C" void countHeapAlloc(const volatile void*, size_t) {
  if (g_countHeap) ++g_heapAllocs;
}
extern "C" void ignoreHeapFree(const volatile void*) {}

// admit runs on the receive task, where nothing may allocate: no verdict,
// tag check, dedup or ignored line takes memory, keyed or keyless.
void test_admit_allocates_nothing() {
  __sanitizer_install_malloc_and_free_hooks(countHeapAlloc, ignoreHeapFree);
  g_countHeap = true;
  {
    void* probe = std::malloc(4);
    std::free(probe);
    TEST_ASSERT_EQUAL_size_t(1, g_heapAllocs);
  }
  const uint8_t garbage[20] = {'L', 'M', 5};
  for (bool keyed : {true, false}) {
    if (keyed) ca::loadKeyForTest(kKey); else ca::clearKeyForTest();
    WispGate g;
    uint16_t seq = 500;
    uint32_t now = 1000;
    uint8_t macs[6][6];
    for (uint8_t i = 0; i < 6; ++i) {
      std::memcpy(macs[i], kWisp, 6);
      macs[i][5] = static_cast<uint8_t>(0x40 + i);
    }
    for (uint8_t type : kGated) {
      for (Tag tag : {Tag::None, Tag::Valid, Tag::Zero}) {
        for (const auto& mac : macs) {
          const Frame f = make(type, seq++, tag, mac);
          now += 300;
          const size_t before = g_heapAllocs;
          admit(g, type, f, now, mac);
          assertAction(WispAction::Duplicate, admit(g, type, f, now + 1, mac));
          admit(g, type, f, now + WispGate::kIgnoredLogPerMacMs, mac);
          assertAction(WispAction::Drop,
                       g.admit(type, kWisp, garbage, sizeof(garbage), now));
          assertAction(WispAction::Pass,
                       g.admit(lp::MSG_HELLO, kLamp, f.buf, f.len, now));
          TEST_ASSERT_EQUAL_size_t(before, g_heapAllocs);
        }
      }
    }
    const size_t before = g_heapAllocs;
    g.recordSentControlOp(kLamp, 9, now);
    TEST_ASSERT_EQUAL_size_t(before, g_heapAllocs);
  }
  g_countHeap = false;
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_keyed_lamp_acts_on_no_gated_frame_without_a_valid_tag);
  RUN_TEST(test_keyed_lamp_applies_a_verified_frame_without_its_tag);
  RUN_TEST(test_tag_covers_every_preceding_byte);
  RUN_TEST(test_types_outside_the_gate_pass);
  RUN_TEST(test_verified_copy_applies_after_a_forged_copy);
  RUN_TEST(test_verified_and_unverified_copies_dedup_apart);
  RUN_TEST(test_relay_policy_ignores_the_verdict);
  RUN_TEST(test_short_frames_are_unverified);
  RUN_TEST(test_keyless_lamp_keeps_one_entry_and_applies);
  RUN_TEST(test_own_control_op_echo_is_a_duplicate);
  RUN_TEST(test_ignored_line_is_rate_limited);
  RUN_TEST(test_ignored_line_displaces_the_oldest_mac);
  RUN_TEST(test_gate_parses_the_body_without_the_tag);
  RUN_TEST(test_admit_allocates_nothing);
  return UNITY_END();
}
