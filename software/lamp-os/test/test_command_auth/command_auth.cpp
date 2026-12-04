// Native-host tests for command_auth (the HMAC-SHA256 trailer on MSG_EVENT /
// MSG_COMMAND and the wisp's frames). Uses the loadKeyForTest / clearKeyForTest seams to exercise
// both the keyed and keyless paths from one binary.
//
// Pins:
//   1. build-body + appendTag + parse round-trip: payload survives, tag stripped.
//   2. keyed verify() passes on a good tag, fails on a tampered body or tag.
//   3. keyless => appendTag writes zeros, verify() returns true (permissive).
//   4. EVENT / COMMAND MAX_PAYLOAD + tag fits in the 250-byte frame budget.
//   5. appendTag returns 0 on no body, a short buffer or a keyed HMAC failure.
//   6. loadKeyHex / initFromBuild load the key or leave the module keyless.
//   7. checkTaggedFrame verifies a frame's trailing tag and strips it, and
//      leaves a short, forged or unverifiable frame whole.

#include <unity.h>

#include <cstdint>
#include <cstring>
#include <initializer_list>

#include <lampos/command_auth.hpp>
#include <mbedtls/sha256.h>

#include "components/network/protocol/command.hpp"
#include "components/network/protocol/event.hpp"

namespace lp = lamp_protocol;
namespace ca = lamp_protocol::command_auth;

static const uint8_t kSrc[6]    = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15};
static const uint8_t kTarget[6] = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25};

static const uint8_t kKey[32] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
    0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f};

void setUp(void) { ca::clearKeyForTest(); }
void tearDown(void) {
  ca::clearKeyForTest();
  mbedtls_sha256_stub_detail::failStarts = false;
}

// --- Round-trip ---

void test_event_roundtrip_tag_stripped() {
  ca::loadKeyForTest(kKey);
  uint8_t buf[lp::EVENT_FIXED_SIZE + lp::EVENT_MAX_PAYLOAD + lp::EVENT_TAG_SIZE];
  const char json[] = R"({"type":"glitchy"})";
  const size_t jsonLen = sizeof(json) - 1;

  const size_t body = lp::buildEvent(buf, sizeof(buf), 0xABCD, kSrc,
                                     reinterpret_cast<const uint8_t*>(json), jsonLen);
  TEST_ASSERT_EQUAL_UINT32(lp::EVENT_FIXED_SIZE + jsonLen, body);
  const size_t framed = ca::appendTag(buf, body, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT32(body + lp::EVENT_TAG_SIZE, framed);

  lp::ParsedEvent out;
  TEST_ASSERT_TRUE(lp::parseEvent(buf, framed, out));
  TEST_ASSERT_EQUAL_UINT32(jsonLen, out.payloadLen);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(reinterpret_cast<const uint8_t*>(json),
                                out.payload, jsonLen);
  TEST_ASSERT_TRUE(ca::verify(buf, framed - lp::EVENT_TAG_SIZE, out.tag));
}

void test_command_roundtrip_tag_stripped() {
  ca::loadKeyForTest(kKey);
  uint8_t buf[lp::COMMAND_FIXED_SIZE + lp::COMMAND_MAX_PAYLOAD + lp::COMMAND_TAG_SIZE];
  const char json[] = R"({"type":"waltz"})";
  const size_t jsonLen = sizeof(json) - 1;

  const size_t body = lp::buildCommand(buf, sizeof(buf), 7, kSrc, kTarget,
                                       reinterpret_cast<const uint8_t*>(json), jsonLen);
  TEST_ASSERT_EQUAL_UINT32(lp::COMMAND_FIXED_SIZE + jsonLen, body);
  const size_t framed = ca::appendTag(buf, body, sizeof(buf));

  lp::ParsedCommand out;
  TEST_ASSERT_TRUE(lp::parseCommand(buf, framed, out));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(kTarget, out.targetMac, 6);
  TEST_ASSERT_EQUAL_UINT32(jsonLen, out.payloadLen);
  TEST_ASSERT_TRUE(ca::verify(buf, framed - lp::COMMAND_TAG_SIZE, out.tag));
}

// --- Keyed verify tamper detection ---

void test_keyed_verify_rejects_tampered_body() {
  ca::loadKeyForTest(kKey);
  uint8_t buf[lp::EVENT_FIXED_SIZE + lp::EVENT_MAX_PAYLOAD + lp::EVENT_TAG_SIZE];
  const uint8_t pay[4] = {'{', '}', 0, 0};
  const size_t body = lp::buildEvent(buf, sizeof(buf), 1, kSrc, pay, 2);
  const size_t framed = ca::appendTag(buf, body, sizeof(buf));

  lp::ParsedEvent out;
  TEST_ASSERT_TRUE(lp::parseEvent(buf, framed, out));
  buf[lp::EVENT_FIXED_SIZE] ^= 0x01;  // flip a payload bit; out.tag unchanged
  TEST_ASSERT_FALSE(ca::verify(buf, framed - lp::EVENT_TAG_SIZE, out.tag));
}

void test_keyed_verify_rejects_tampered_tag() {
  ca::loadKeyForTest(kKey);
  uint8_t buf[lp::EVENT_FIXED_SIZE + lp::EVENT_MAX_PAYLOAD + lp::EVENT_TAG_SIZE];
  const uint8_t pay[4] = {'{', '}', 0, 0};
  const size_t body = lp::buildEvent(buf, sizeof(buf), 1, kSrc, pay, 2);
  const size_t framed = ca::appendTag(buf, body, sizeof(buf));

  buf[framed - 1] ^= 0x80;  // corrupt last tag byte
  uint8_t bad[lp::EVENT_TAG_SIZE];
  std::memcpy(bad, &buf[framed - lp::EVENT_TAG_SIZE], lp::EVENT_TAG_SIZE);
  TEST_ASSERT_FALSE(ca::verify(buf, body, bad));
}

// --- Keyless permissiveness ---

void test_keyless_appendtag_writes_zeros() {
  ca::clearKeyForTest();
  TEST_ASSERT_FALSE(ca::enabled());
  uint8_t buf[lp::EVENT_FIXED_SIZE + lp::EVENT_MAX_PAYLOAD + lp::EVENT_TAG_SIZE];
  const uint8_t pay[4] = {'{', '}', 0, 0};
  const size_t body = lp::buildEvent(buf, sizeof(buf), 1, kSrc, pay, 2);
  const size_t framed = ca::appendTag(buf, body, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT32(body + lp::EVENT_TAG_SIZE, framed);
  for (size_t i = 0; i < lp::EVENT_TAG_SIZE; ++i)
    TEST_ASSERT_EQUAL_UINT8(0, buf[body + i]);
}

void test_keyless_verify_permissive() {
  ca::clearKeyForTest();
  const uint8_t body[3] = {1, 2, 3};
  const uint8_t tag[lp::EVENT_TAG_SIZE] = {9, 9, 9, 9, 9, 9, 9, 9};  // garbage
  TEST_ASSERT_TRUE(ca::verify(body, sizeof(body), tag));
}

// --- MAX_PAYLOAD boundary ---

void test_event_max_payload_fits() {
  ca::loadKeyForTest(kKey);
  uint8_t buf[lp::EVENT_FIXED_SIZE + lp::EVENT_MAX_PAYLOAD + lp::EVENT_TAG_SIZE];
  TEST_ASSERT_TRUE(sizeof(buf) <= 250);
  uint8_t pay[lp::EVENT_MAX_PAYLOAD];
  for (size_t i = 0; i < sizeof(pay); ++i) pay[i] = static_cast<uint8_t>(i);
  const size_t body = lp::buildEvent(buf, sizeof(buf), 1, kSrc, pay, sizeof(pay));
  const size_t framed = ca::appendTag(buf, body, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT32(sizeof(buf), framed);
  lp::ParsedEvent out;
  TEST_ASSERT_TRUE(lp::parseEvent(buf, framed, out));
  TEST_ASSERT_TRUE(ca::verify(buf, framed - lp::EVENT_TAG_SIZE, out.tag));
}

void test_command_max_payload_fits() {
  ca::loadKeyForTest(kKey);
  uint8_t buf[lp::COMMAND_FIXED_SIZE + lp::COMMAND_MAX_PAYLOAD + lp::COMMAND_TAG_SIZE];
  TEST_ASSERT_TRUE(sizeof(buf) <= lp::ESPNOW_V2_FRAME_MAX);
  uint8_t pay[lp::COMMAND_MAX_PAYLOAD];
  for (size_t i = 0; i < sizeof(pay); ++i) pay[i] = static_cast<uint8_t>(i);
  const size_t body = lp::buildCommand(buf, sizeof(buf), 1, kSrc, kTarget, pay, sizeof(pay));
  const size_t framed = ca::appendTag(buf, body, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT32(sizeof(buf), framed);
  lp::ParsedCommand out;
  TEST_ASSERT_TRUE(lp::parseCommand(buf, framed, out));
  TEST_ASSERT_TRUE(ca::verify(buf, framed - lp::COMMAND_TAG_SIZE, out.tag));
}

// RFC 4231 test case 1. A key shorter than the 64-byte block is zero-padded,
// so the 20-byte key followed by 12 zeros yields the published HMAC-SHA256.
void test_tag_matches_rfc4231_case1() {
  uint8_t key[32] = {};
  std::memset(key, 0x0b, 20);
  ca::loadKeyForTest(key);
  uint8_t buf[8 + ca::TAG_SIZE] = {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
  TEST_ASSERT_EQUAL(8 + ca::TAG_SIZE, ca::appendTag(buf, 8, sizeof(buf)));
  const uint8_t expected[ca::TAG_SIZE] = {0xb0, 0x34, 0x4c, 0x61,
                                          0xd8, 0xdb, 0x38, 0x53};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, buf + 8, ca::TAG_SIZE);
}

// --- appendTag refuses rather than send an untagged or zero-tagged frame ---

void test_appendtag_short_buffer_returns_zero() {
  const uint8_t body[5] = {1, 2, 3, 4, 5};
  uint8_t buf[sizeof(body) + ca::TAG_SIZE];
  for (const bool keyed : {true, false}) {
    if (keyed) ca::loadKeyForTest(kKey); else ca::clearKeyForTest();
    std::memcpy(buf, body, sizeof(body));
    TEST_ASSERT_EQUAL_UINT32(0, ca::appendTag(buf, sizeof(body), sizeof(buf) - 1));
    TEST_ASSERT_EQUAL_UINT32(sizeof(buf), ca::appendTag(buf, sizeof(body), sizeof(buf)));
  }
}

// A failed builder's 0 chains straight through, so a caller tags and checks once.
void test_appendtag_empty_body_returns_zero() {
  uint8_t buf[32] = {};
  ca::loadKeyForTest(kKey);
  TEST_ASSERT_EQUAL_UINT32(0, ca::appendTag(buf, 0, sizeof(buf)));
  ca::clearKeyForTest();
  TEST_ASSERT_EQUAL_UINT32(0, ca::appendTag(buf, 0, sizeof(buf)));
  TEST_ASSERT_EQUAL_UINT32(0, ca::appendTag(nullptr, 4, sizeof(buf)));
}

void test_keyed_hmac_failure_returns_zero() {
  uint8_t buf[4 + ca::TAG_SIZE] = {1, 2, 3, 4};
  ca::loadKeyForTest(kKey);
  mbedtls_sha256_stub_detail::failStarts = true;
  TEST_ASSERT_EQUAL_UINT32(0, ca::appendTag(buf, 4, sizeof(buf)));
  // Keyless needs no HMAC: it still writes its zero tag.
  ca::clearKeyForTest();
  TEST_ASSERT_EQUAL_UINT32(sizeof(buf), ca::appendTag(buf, 4, sizeof(buf)));
  mbedtls_sha256_stub_detail::failStarts = false;
}

// --- checkTaggedFrame ---

// RFC 4231 case 1's message with its published tag as a frame's last bytes.
void test_check_tagged_frame_verifies_rfc4231_case1() {
  uint8_t key[32] = {};
  std::memset(key, 0x0b, 20);
  ca::loadKeyForTest(key);
  uint8_t frame[16] = {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e',
                       0xb0, 0x34, 0x4c, 0x61, 0xd8, 0xdb, 0x38, 0x53};
  ca::TaggedFrame t = ca::checkTaggedFrame(frame, sizeof(frame));
  TEST_ASSERT_TRUE(t.verified);
  TEST_ASSERT_EQUAL_UINT32(8, t.bodyLen);
  for (size_t i = 0; i < sizeof(frame); ++i) {
    frame[i] ^= 0x80;
    t = ca::checkTaggedFrame(frame, sizeof(frame));
    TEST_ASSERT_FALSE(t.verified);
    TEST_ASSERT_EQUAL_UINT32(sizeof(frame), t.bodyLen);
    frame[i] ^= 0x80;
  }
  ca::clearKeyForTest();
  t = ca::checkTaggedFrame(frame, sizeof(frame));
  TEST_ASSERT_TRUE(t.verified);
  TEST_ASSERT_EQUAL_UINT32(sizeof(frame), t.bodyLen);
}

// The shortest frame that can verify is a header and its tag. Anything
// shorter is unverified whole, with no length taken off it.
void test_check_tagged_frame_length_floor() {
  ca::loadKeyForTest(kKey);
  uint8_t frame[lp::HEADER_SIZE + ca::TAG_SIZE] = {'L', 'M', 5, 0x28, 1, 0};
  TEST_ASSERT_EQUAL_UINT32(sizeof(frame),
                           ca::appendTag(frame, lp::HEADER_SIZE, sizeof(frame)));
  ca::TaggedFrame t = ca::checkTaggedFrame(frame, sizeof(frame));
  TEST_ASSERT_TRUE(t.verified);
  TEST_ASSERT_EQUAL_UINT32(lp::HEADER_SIZE, t.bodyLen);
  for (size_t len = 0; len < sizeof(frame); ++len) {
    t = ca::checkTaggedFrame(frame, len);
    TEST_ASSERT_FALSE(t.verified);
    TEST_ASSERT_EQUAL_UINT32(len, t.bodyLen);
  }
  t = ca::checkTaggedFrame(nullptr, sizeof(frame));
  TEST_ASSERT_FALSE(t.verified);
  // A real tag over a body shorter than a header still does not verify.
  for (size_t body = 1; body < lp::HEADER_SIZE; ++body) {
    uint8_t shortFrame[lp::HEADER_SIZE + ca::TAG_SIZE] = {'L', 'M', 5, 0x28, 1, 0};
    const size_t len = ca::appendTag(shortFrame, body, sizeof(shortFrame));
    TEST_ASSERT_EQUAL_UINT32(body + ca::TAG_SIZE, len);
    t = ca::checkTaggedFrame(shortFrame, len);
    TEST_ASSERT_FALSE(t.verified);
    TEST_ASSERT_EQUAL_UINT32(len, t.bodyLen);
  }
}

void test_check_tagged_frame_hmac_failure_is_unverified() {
  ca::loadKeyForTest(kKey);
  uint8_t frame[20] = {'L', 'M', 5, 0x28, 1, 0, 1, 2, 3, 4, 5, 6};
  TEST_ASSERT_EQUAL_UINT32(sizeof(frame), ca::appendTag(frame, 12, sizeof(frame)));
  mbedtls_sha256_stub_detail::failStarts = true;
  const ca::TaggedFrame t = ca::checkTaggedFrame(frame, sizeof(frame));
  mbedtls_sha256_stub_detail::failStarts = false;
  TEST_ASSERT_FALSE(t.verified);
  TEST_ASSERT_EQUAL_UINT32(sizeof(frame), t.bodyLen);
}

// --- Key loading ---

// RFC 4231 case 1's key (twenty 0x0b) zero-padded to 32 bytes, as hex.
static const char kRfcKeyHex[] =
    "0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b"
    "000000000000000000000000";

void test_load_key_hex_yields_rfc4231_case1_tag() {
  TEST_ASSERT_TRUE(ca::loadKeyHex(kRfcKeyHex));
  TEST_ASSERT_TRUE(ca::enabled());
  uint8_t buf[8 + ca::TAG_SIZE] = {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
  TEST_ASSERT_EQUAL(8 + ca::TAG_SIZE, ca::appendTag(buf, 8, sizeof(buf)));
  const uint8_t expected[ca::TAG_SIZE] = {0xb0, 0x34, 0x4c, 0x61,
                                          0xd8, 0xdb, 0x38, 0x53};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, buf + 8, ca::TAG_SIZE);
}

void test_load_key_hex_rejects_malformed() {
  char hex[sizeof(kRfcKeyHex)];
  std::memcpy(hex, kRfcKeyHex, sizeof(hex));
  hex[17] = 'g';
  ca::loadKeyForTest(kKey);
  TEST_ASSERT_FALSE(ca::loadKeyHex(hex));
  TEST_ASSERT_FALSE(ca::enabled());
  hex[17] = 'b';
  hex[sizeof(hex) - 2] = '\0';  // 63 chars
  TEST_ASSERT_FALSE(ca::loadKeyHex(hex));
  char longHex[sizeof(kRfcKeyHex) + 2];
  std::memcpy(longHex, kRfcKeyHex, sizeof(kRfcKeyHex) - 1);
  std::memcpy(longHex + sizeof(kRfcKeyHex) - 1, "00", 3);  // 66 chars
  TEST_ASSERT_FALSE(ca::loadKeyHex(longHex));
  TEST_ASSERT_FALSE(ca::loadKeyHex(nullptr));
  TEST_ASSERT_FALSE(ca::enabled());
}

// The native build defines no LAMP_COMMAND_KEY_HEX: a dev build runs keyless.
void test_init_from_build_without_key_is_keyless() {
  ca::loadKeyForTest(kKey);
  TEST_ASSERT_FALSE(ca::initFromBuild());
  TEST_ASSERT_FALSE(ca::enabled());
}

// The frames sendCommand and sendEvent send: tagged when the HMAC runs, and
// no frame at all when it fails.
void test_tagged_command_and_event_drop_on_hmac_failure() {
  static uint8_t buf[lp::COMMAND_FIXED_SIZE + lp::COMMAND_MAX_PAYLOAD +
                     lp::COMMAND_TAG_SIZE];
  const uint8_t pay[] = {'{', '}'};
  ca::loadKeyForTest(kKey);
  const size_t cmd = lp::buildTaggedCommand(buf, sizeof(buf), 3, kSrc, kTarget,
                                            pay, sizeof(pay));
  TEST_ASSERT_EQUAL_UINT32(lp::COMMAND_FIXED_SIZE + sizeof(pay) + ca::TAG_SIZE, cmd);
  TEST_ASSERT_TRUE(ca::verify(buf, cmd - ca::TAG_SIZE, buf + cmd - ca::TAG_SIZE));
  const size_t evt = lp::buildTaggedEvent(buf, sizeof(buf), 4, kSrc, pay, sizeof(pay));
  TEST_ASSERT_EQUAL_UINT32(lp::EVENT_FIXED_SIZE + sizeof(pay) + ca::TAG_SIZE, evt);
  TEST_ASSERT_TRUE(ca::verify(buf, evt - ca::TAG_SIZE, buf + evt - ca::TAG_SIZE));
  mbedtls_sha256_stub_detail::failStarts = true;
  TEST_ASSERT_EQUAL_UINT32(0, lp::buildTaggedCommand(buf, sizeof(buf), 3, kSrc,
                                                     kTarget, pay, sizeof(pay)));
  TEST_ASSERT_EQUAL_UINT32(0, lp::buildTaggedEvent(buf, sizeof(buf), 4, kSrc, pay,
                                                   sizeof(pay)));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_event_roundtrip_tag_stripped);
  RUN_TEST(test_command_roundtrip_tag_stripped);
  RUN_TEST(test_keyed_verify_rejects_tampered_body);
  RUN_TEST(test_keyed_verify_rejects_tampered_tag);
  RUN_TEST(test_keyless_appendtag_writes_zeros);
  RUN_TEST(test_keyless_verify_permissive);
  RUN_TEST(test_event_max_payload_fits);
  RUN_TEST(test_command_max_payload_fits);
  RUN_TEST(test_tag_matches_rfc4231_case1);
  RUN_TEST(test_appendtag_short_buffer_returns_zero);
  RUN_TEST(test_appendtag_empty_body_returns_zero);
  RUN_TEST(test_keyed_hmac_failure_returns_zero);
  RUN_TEST(test_check_tagged_frame_verifies_rfc4231_case1);
  RUN_TEST(test_check_tagged_frame_length_floor);
  RUN_TEST(test_check_tagged_frame_hmac_failure_is_unverified);
  RUN_TEST(test_load_key_hex_yields_rfc4231_case1_tag);
  RUN_TEST(test_load_key_hex_rejects_malformed);
  RUN_TEST(test_init_from_build_without_key_is_keyless);
  RUN_TEST(test_tagged_command_and_event_drop_on_hmac_failure);
  return UNITY_END();
}
