#include <unity.h>
#include <cstring>
#include <lampos/command_auth.hpp>

#include "wire/lamp_protocol.hpp"

using namespace lamp_protocol;
namespace ca = lamp_protocol::command_auth;

static const uint8_t kMac[6] = {0xDE,0xAD,0xBE,0xEF,0x00,0x01};
static const uint8_t kKey[32] = {7, 1, 8, 2, 8, 1, 8, 2, 8, 4, 5, 9, 0, 4, 5, 2,
                                 3, 5, 3, 6, 0, 2, 8, 7, 4, 7, 1, 3, 5, 2, 6, 6};

void setUp() { ca::clearKeyForTest(); }
void tearDown() { ca::clearKeyForTest(); }

// The HELLO the wisp sends: the built frame, then the tag (presence_beacon).
static size_t buildTaggedHello(uint8_t* buf, size_t cap) {
  return ca::appendTag(buf,
                       buildWispHello(buf, cap, 7, kMac, 0x00010000u, 0x02,
                                      "abcd", 4, nullptr, 0, 0),
                       cap);
}

// FIXED_SIZE is insufficient for the v0x05 tlv_count trailer.
void test_fixed_size_buffer_is_insufficient() {
  uint8_t tooSmall[WISP_HELLO_FIXED_SIZE];
  size_t n = buildWispHello(tooSmall, sizeof(tooSmall), 1, kMac,
                            0x00010000u, 0x00, "abcd", 4, nullptr, 0, 0);
  TEST_ASSERT_EQUAL_UINT(0, n);
}

// A correctly-sized buffer yields a 46-byte frame with tlv_count = 0 that
// round-trips through the parser.
void test_max_size_buffer_builds_and_parses() {
  uint8_t buf[WISP_HELLO_MAX_SIZE];
  size_t n = buildWispHello(buf, sizeof(buf), 7, kMac,
                            0x00010000u, 0x02, "abcd", 4, nullptr, 0, 0);
  TEST_ASSERT_EQUAL_UINT(WISP_HELLO_FIXED_SIZE + 1, n);   // 46
  TEST_ASSERT_EQUAL_UINT8(0, buf[WISP_HELLO_FIXED_SIZE]); // tlv_count

  ParsedWispHello out;
  TEST_ASSERT_TRUE(parseWispHello(buf, n, out));
  TEST_ASSERT_EQUAL_UINT8(0x02, out.flags);
}

// A keyed wisp's HELLO: TLV count byte 0, then a tag over every byte before
// it; the parser reads the same fields as the untagged frame.
void test_keyed_hello_carries_count_byte_and_verifying_tag() {
  ca::loadKeyForTest(kKey);
  uint8_t buf[WISP_HELLO_MAX_SIZE + AUTH_TAG_SIZE];
  const size_t n = buildTaggedHello(buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT(WISP_HELLO_FIXED_SIZE + 1 + AUTH_TAG_SIZE, n);  // 54
  TEST_ASSERT_EQUAL_UINT8(0, buf[WISP_HELLO_FIXED_SIZE]);
  TEST_ASSERT_TRUE(ca::verify(buf, n - AUTH_TAG_SIZE, buf + n - AUTH_TAG_SIZE));
  uint8_t zeros[AUTH_TAG_SIZE] = {};
  TEST_ASSERT_FALSE(std::memcmp(zeros, buf + n - AUTH_TAG_SIZE, AUTH_TAG_SIZE) == 0);

  ParsedWispHello out;
  TEST_ASSERT_TRUE(parseWispHello(buf, n, out));
  TEST_ASSERT_EQUAL_UINT16(7, out.seq);
  TEST_ASSERT_EQUAL_UINT8(0x02, out.flags);
  TEST_ASSERT_EQUAL_MEMORY(kMac, out.sourceMac, 6);
}

void test_keyless_hello_carries_zero_tag() {
  uint8_t buf[WISP_HELLO_MAX_SIZE + AUTH_TAG_SIZE];
  std::memset(buf, 0xA5, sizeof(buf));
  const size_t n = buildTaggedHello(buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT(WISP_HELLO_FIXED_SIZE + 1 + AUTH_TAG_SIZE, n);
  for (size_t i = n - AUTH_TAG_SIZE; i < n; ++i) TEST_ASSERT_EQUAL_UINT8(0, buf[i]);
}

// A buffer that holds the HELLO but not its tag sends nothing.
void test_hello_without_tag_room_drops() {
  ca::loadKeyForTest(kKey);
  uint8_t buf[WISP_HELLO_FIXED_SIZE + 1 + AUTH_TAG_SIZE - 1];
  TEST_ASSERT_EQUAL_UINT(0, buildTaggedHello(buf, sizeof(buf)));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_fixed_size_buffer_is_insufficient);
  RUN_TEST(test_max_size_buffer_builds_and_parses);
  RUN_TEST(test_keyed_hello_carries_count_byte_and_verifying_tag);
  RUN_TEST(test_keyless_hello_carries_zero_tag);
  RUN_TEST(test_hello_without_tag_room_drops);
  return UNITY_END();
}
