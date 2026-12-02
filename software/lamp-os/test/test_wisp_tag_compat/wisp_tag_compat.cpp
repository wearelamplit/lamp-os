// A lamp that knows nothing of the command-key tag reads a tagged wisp frame
// to the same fields as the untagged one. Each frame is built the way the wisp
// builds it (shared builders, STATE through appendWispStateDriftFade), then
// parsed with and without a crafted tag on the end.
//
// The tag starts 01 11 00: read as a STATE TLV trailer that is one PARTIAL
// mark, so a STATE that lost its TLV count byte would look up Partial where
// the untagged frame looks up None, and this test would fail. PALETTE runs at
// count <= 8 and STATE at count <= 4, where an 8-byte tag is long enough to
// pass for a W plane if the frame left its own out.
//
// The parsers are this tree's. v1.3.1 and v1.3.9 ship the same CLAIM, PALETTE,
// HELLO, BRIGHTNESS and CONTROL_OP parsers; v1.3.1's STATE parser has no
// trailer field and is frozen below.

#include <unity.h>

#include <cstdint>
#include <cstring>
#include <initializer_list>

#include <lampos/protocol/control_op.hpp>
#include <lampos/protocol/override.hpp>
#include <lampos/protocol/wisp.hpp>

namespace lp = lamp_protocol;

void setUp(void) {}
void tearDown(void) {}

namespace {

const uint8_t kSrc[6] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5};
const uint8_t kDst[6] = {0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5};
const uint8_t kCraftedTag[lp::AUTH_TAG_SIZE] = {0x01, 0x11, 0x00, 0x10,
                                                0x0B, 0x00, 0x7F, 0xFF};
// Read as a HELLO TLV trailer, a count of 255 that runs off the frame.
const uint8_t kOverrunTag[lp::AUTH_TAG_SIZE] = {0xFF, 0x01, 0x05, 0x00,
                                                0x00, 0x00, 0x00, 0x00};

struct Pair {
  uint8_t plain[lp::ESPNOW_V2_FRAME_MAX];
  uint8_t tagged[lp::ESPNOW_V2_FRAME_MAX];
  size_t plainLen = 0;
  size_t taggedLen = 0;
};

// `plain` holds a built frame of plainLen bytes: copy it and add the tag.
void tag(Pair& p, const uint8_t* t = kCraftedTag) {
  TEST_ASSERT_TRUE(p.plainLen > 0);
  TEST_ASSERT_TRUE(p.plainLen + lp::AUTH_TAG_SIZE <= sizeof(p.tagged));
  std::memcpy(p.tagged, p.plain, p.plainLen);
  std::memcpy(p.tagged + p.plainLen, t, lp::AUTH_TAG_SIZE);
  p.taggedLen = p.plainLen + lp::AUTH_TAG_SIZE;
}

void fill(uint8_t* p, size_t n, uint8_t mul, uint8_t add) {
  for (size_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>(i * mul + add);
}

// The STATE parser shipped in v1.3.1, frozen with its constants.
bool parseWispState131(const uint8_t* data, size_t len, lp::ParsedWispState& out) {
  constexpr size_t kPrefix = 19;
  constexpr size_t kEntry = 12;
  constexpr size_t kW = 2;
  constexpr size_t kMaxEntries = 103;
  if (lp::inspect(data, len) != lp::MSG_WISP_STATE) return false;
  if (len < kPrefix) return false;
  const uint8_t count = data[18];
  if (count > kMaxEntries) return false;
  const size_t expected = kPrefix + static_cast<size_t>(count) * kEntry;
  if (len < expected) return false;
  out.seq = static_cast<uint16_t>(data[4]) | (static_cast<uint16_t>(data[5]) << 8);
  std::memcpy(out.sourceMac, &data[6], 6);
  out.brightness = data[12];
  out.driftRateMs = static_cast<uint32_t>(data[13]) |
                    (static_cast<uint32_t>(data[14]) << 8) |
                    (static_cast<uint32_t>(data[15]) << 16) |
                    (static_cast<uint32_t>(data[16]) << 24);
  out.presenceFlags = data[17];
  out.count = count;
  out.entries = count ? &data[kPrefix] : nullptr;
  out.w = (count && len >= expected + count * kW) ? &data[expected] : nullptr;
  return true;
}

void assertSameState(const lp::ParsedWispState& a, const lp::ParsedWispState& b) {
  TEST_ASSERT_EQUAL_UINT16(a.seq, b.seq);
  TEST_ASSERT_EQUAL_MEMORY(a.sourceMac, b.sourceMac, 6);
  TEST_ASSERT_EQUAL_UINT8(a.brightness, b.brightness);
  TEST_ASSERT_EQUAL_UINT32(a.driftRateMs, b.driftRateMs);
  TEST_ASSERT_EQUAL_UINT8(a.presenceFlags, b.presenceFlags);
  TEST_ASSERT_EQUAL_UINT8(a.count, b.count);
  if (a.count) {
    TEST_ASSERT_EQUAL_MEMORY(a.entries, b.entries, a.count * lp::WISP_STATE_ENTRY_SIZE);
  }
  TEST_ASSERT_EQUAL(a.w == nullptr, b.w == nullptr);
  if (a.w) TEST_ASSERT_EQUAL_MEMORY(a.w, b.w, a.count * lp::WISP_STATE_W_SIZE);
}

// A STATE of `count` entries as the wisp builds it: W plane, then the TLV
// trailer with `records` drift fade records (entries 0..records-1).
void buildState(Pair& p, uint8_t count, size_t records, bool partial) {
  static uint8_t entries[lp::WISP_STATE_MAX_ENTRIES * lp::WISP_STATE_ENTRY_SIZE];
  static uint8_t w[lp::WISP_STATE_MAX_ENTRIES * lp::WISP_STATE_W_SIZE];
  static uint8_t recs[lp::WISP_STATE_DRIFT_FADE_MAX_RECORDS *
                      lp::WISP_STATE_DRIFT_FADE_RECORD_SIZE];
  fill(entries, sizeof(entries), 13, 5);
  fill(w, sizeof(w), 7, 1);
  for (size_t r = 0; r < records; ++r) {
    uint8_t* q = recs + r * lp::WISP_STATE_DRIFT_FADE_RECORD_SIZE;
    q[0] = static_cast<uint8_t>(r);
    fill(q + 1, 8, 31, static_cast<uint8_t>(r * 3 + 2));
    q[9] = static_cast<uint8_t>(r * 41 + 9);
    q[10] = static_cast<uint8_t>(r + 1);
  }
  const size_t n = lp::buildWispState(p.plain, sizeof(p.plain), 0x2468, kSrc, 61,
                                      45000, 0x05, entries, w, count);
  TEST_ASSERT_TRUE(n > 0);
  p.plainLen = lp::appendWispStateDriftFade(p.plain, sizeof(p.plain), n, recs,
                                            records, partial);
  tag(p);
}

void assertStateCompat(uint8_t count, size_t records, bool partial) {
  static Pair p;
  buildState(p, count, records, partial);
  lp::ParsedWispState plain{};
  lp::ParsedWispState tagged{};
  TEST_ASSERT_TRUE(lp::parseWispState(p.plain, p.plainLen, plain));
  TEST_ASSERT_TRUE(lp::parseWispState(p.tagged, p.taggedLen, tagged));
  assertSameState(plain, tagged);
  for (uint8_t e = 0; e < count; ++e) {
    lp::WispDriftFade a{};
    lp::WispDriftFade b{};
    const auto ka = lp::lookupWispDriftFade(plain.trailer, plain.trailerLen, e, a);
    const auto kb = lp::lookupWispDriftFade(tagged.trailer, tagged.trailerLen, e, b);
    TEST_ASSERT_EQUAL(ka, kb);
    if (ka == lp::WispDriftFadeLookup::Record) {
      TEST_ASSERT_EQUAL_MEMORY(a.base, b.base, 4);
      TEST_ASSERT_EQUAL_MEMORY(a.shade, b.shade, 4);
      TEST_ASSERT_EQUAL_UINT32(a.leftMs, b.leftMs);
    }
  }
  lp::ParsedWispState old{};
  TEST_ASSERT_TRUE(parseWispState131(p.tagged, p.taggedLen, old));
  assertSameState(plain, old);
}

}  // namespace

// The overrun tag fails the parse of a HELLO that lost its tlv_count.
void test_hello_tagged_parses_same() {
  for (const uint8_t* t : {kCraftedTag, kOverrunTag}) {
    Pair p;
    p.plainLen = lp::buildWispHello(p.plain, sizeof(p.plain), 0x0102, kSrc,
                                    0x00010302u, 0x07, "pal-1234", 8, "wisp-beta",
                                    9, 0x00010400u);
    tag(p, t);
    lp::ParsedWispHello a{};
    lp::ParsedWispHello b{};
    TEST_ASSERT_TRUE(lp::parseWispHello(p.plain, p.plainLen, a));
    TEST_ASSERT_TRUE(lp::parseWispHello(p.tagged, p.taggedLen, b));
    TEST_ASSERT_EQUAL_MEMORY(&a, &b, sizeof(a));
  }
}

void test_claim_tagged_parses_same() {
  uint8_t entries[5 * lp::WISP_CLAIM_ENTRY_SIZE];
  fill(entries, sizeof(entries), 17, 3);
  Pair p;
  p.plainLen = lp::buildWispClaim(p.plain, sizeof(p.plain), 0x3355, kSrc, entries, 5);
  tag(p);
  lp::ParsedWispClaim a{};
  lp::ParsedWispClaim b{};
  TEST_ASSERT_TRUE(lp::parseWispClaim(p.plain, p.plainLen, a));
  TEST_ASSERT_TRUE(lp::parseWispClaim(p.tagged, p.taggedLen, b));
  TEST_ASSERT_EQUAL_UINT16(a.seq, b.seq);
  TEST_ASSERT_EQUAL_MEMORY(a.sourceMac, b.sourceMac, 6);
  TEST_ASSERT_EQUAL_UINT8(5, b.count);
  TEST_ASSERT_EQUAL_MEMORY(a.entries, b.entries, sizeof(entries));
}

// Every count from 0 to 8, where the tag could pass for a W plane.
void test_palette_tagged_parses_same() {
  for (uint8_t count = 0; count <= 8; ++count) {
    uint8_t rgb[8 * 3];
    uint8_t w[8];
    fill(rgb, sizeof(rgb), 19, count);
    fill(w, sizeof(w), 23, count);
    Pair p;
    p.plainLen = lp::buildWispPalette(p.plain, sizeof(p.plain), 0x4466, kSrc,
                                      count ? rgb : nullptr, count ? w : nullptr,
                                      count);
    tag(p);
    lp::ParsedWispPalette a{};
    lp::ParsedWispPalette b{};
    TEST_ASSERT_TRUE(lp::parseWispPalette(p.plain, p.plainLen, a));
    TEST_ASSERT_TRUE(lp::parseWispPalette(p.tagged, p.taggedLen, b));
    TEST_ASSERT_EQUAL_UINT8(count, b.count);
    if (count == 8) {
      // The largest relayed wisp frame is a full tagged PALETTE.
      static Pair full;
      full.plainLen = lp::buildWispPalette(full.plain, sizeof(full.plain), 1, kSrc,
                                           p.plain, p.plain,
                                           lp::kMaxWispPaletteColors);
      tag(full);
      TEST_ASSERT_EQUAL_UINT32(lp::WISP_RELAY_FRAME_MAX, full.taggedLen);
    }
    TEST_ASSERT_EQUAL(a.w == nullptr, b.w == nullptr);
    if (count) {
      TEST_ASSERT_EQUAL_MEMORY(a.rgb, b.rgb, count * 3u);
      TEST_ASSERT_EQUAL_MEMORY(a.w, b.w, count);
    }
  }
}

void test_brightness_tagged_parses_same() {
  Pair p;
  p.plainLen = lp::buildOverrideBrightness(
      p.plain, sizeof(p.plain), 0x5577, kSrc, kDst,
      lp::OverrideSurface::BaseAndShade, lp::OverrideSource::Wisp, 1500, 42);
  tag(p);
  lp::ParsedOverrideBrightness a{};
  lp::ParsedOverrideBrightness b{};
  TEST_ASSERT_TRUE(lp::parseOverrideBrightness(p.plain, p.plainLen, a));
  TEST_ASSERT_TRUE(lp::parseOverrideBrightness(p.tagged, p.taggedLen, b));
  TEST_ASSERT_EQUAL_UINT16(a.seq, b.seq);
  TEST_ASSERT_EQUAL_MEMORY(a.sourceMac, b.sourceMac, 6);
  TEST_ASSERT_EQUAL_MEMORY(a.targetMac, b.targetMac, 6);
  TEST_ASSERT_EQUAL(a.surface, b.surface);
  TEST_ASSERT_EQUAL(a.sourceKind, b.sourceKind);
  TEST_ASSERT_EQUAL_UINT16(a.fadeDurationMs, b.fadeDurationMs);
  TEST_ASSERT_EQUAL_UINT8(42, b.brightness);
}

// The payload length is in the frame, so the tag never joins the JSON.
void test_control_op_tagged_parses_same() {
  const char json[] = R"({"op":"wispStatus","wifi":true})";
  Pair p;
  p.plainLen = lp::buildControlOp(p.plain, sizeof(p.plain), 0x6688, kDst, kSrc,
                                  reinterpret_cast<const uint8_t*>(json),
                                  sizeof(json) - 1);
  tag(p);
  lp::ParsedControlOp a{};
  lp::ParsedControlOp b{};
  TEST_ASSERT_TRUE(lp::parseControlOp(p.plain, p.plainLen, a));
  TEST_ASSERT_TRUE(lp::parseControlOp(p.tagged, p.taggedLen, b));
  TEST_ASSERT_EQUAL_UINT16(a.seq, b.seq);
  TEST_ASSERT_EQUAL_MEMORY(a.targetMac, b.targetMac, 6);
  TEST_ASSERT_EQUAL_MEMORY(a.sourceMac, b.sourceMac, 6);
  TEST_ASSERT_EQUAL_UINT16(sizeof(json) - 1, b.payloadLen);
  TEST_ASSERT_EQUAL_MEMORY(json, b.payload, sizeof(json) - 1);
}

void test_state_without_records_tagged_parses_same() {
  for (uint8_t count = 0; count <= 4; ++count) assertStateCompat(count, 0, false);
}

void test_state_with_records_tagged_parses_same() {
  assertStateCompat(4, 2, false);
  assertStateCompat(4, 1, true);
  assertStateCompat(3, 0, true);
  assertStateCompat(40, 30, false);
}

// At the entry cap the count byte and the tag fill the v2 frame exactly.
void test_state_at_cap_tagged_fits_and_parses_same() {
  static Pair p;
  buildState(p, lp::WISP_STATE_MAX_ENTRIES, 0, false);
  TEST_ASSERT_EQUAL_UINT32(lp::ESPNOW_V2_FRAME_MAX, p.taggedLen);
  assertStateCompat(lp::WISP_STATE_MAX_ENTRIES, 0, false);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_hello_tagged_parses_same);
  RUN_TEST(test_claim_tagged_parses_same);
  RUN_TEST(test_palette_tagged_parses_same);
  RUN_TEST(test_brightness_tagged_parses_same);
  RUN_TEST(test_control_op_tagged_parses_same);
  RUN_TEST(test_state_without_records_tagged_parses_same);
  RUN_TEST(test_state_with_records_tagged_parses_same);
  RUN_TEST(test_state_at_cap_tagged_fits_and_parses_same);
  return UNITY_END();
}
