// The wisp's build of lampos-command-auth (real mbedTLS here, the lamp suite
// runs its SHA-256 stub). The key define sits before the include, where the
// build hook puts it for the firmware's own source, so initFromBuild() reads
// it the way main.cpp does.
//
// RFC 4231 case 1's key: twenty 0x0b, zero-padded to the 32-byte key.
#define LAMP_COMMAND_KEY_HEX \
  "0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b000000000000000000000000"

#include <unity.h>

#include <cstdint>
#include <cstring>

#include <lampos/command_auth.hpp>

namespace ca = lamp_protocol::command_auth;

void setUp(void) { ca::clearKeyForTest(); }
void tearDown(void) { ca::clearKeyForTest(); }

// RFC 4231 test case 1, HMAC-SHA256 cut to the tag: the lamp suite pins the
// same literal (test_command_auth), so a wisp tag verifies on a lamp.
void test_build_key_yields_rfc4231_case1_tag(void) {
  TEST_ASSERT_TRUE(ca::initFromBuild());
  TEST_ASSERT_TRUE(ca::enabled());
  uint8_t buf[8 + ca::TAG_SIZE] = {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
  TEST_ASSERT_EQUAL_UINT32(sizeof(buf), ca::appendTag(buf, 8, sizeof(buf)));
  const uint8_t expected[ca::TAG_SIZE] = {0xb0, 0x34, 0x4c, 0x61,
                                          0xd8, 0xdb, 0x38, 0x53};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, buf + 8, ca::TAG_SIZE);
  TEST_ASSERT_TRUE(ca::verify(buf, 8, buf + 8));
}

void test_appendtag_short_buffer_returns_zero(void) {
  TEST_ASSERT_TRUE(ca::initFromBuild());
  uint8_t buf[8 + ca::TAG_SIZE] = {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
  TEST_ASSERT_EQUAL_UINT32(0, ca::appendTag(buf, 8, sizeof(buf) - 1));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_build_key_yields_rfc4231_case1_tag);
  RUN_TEST(test_appendtag_short_buffer_returns_zero);
  return UNITY_END();
}
