// MeshMix buckets each received frame by type for the [meshmix] airtime
// line. Type numbers are the wire values in docs/dev/networking.md, so a
// retired type (0x21, 0x22, 0x24) counts with every other unknown type.

#include <unity.h>

#include <cstdint>
#include <cstdio>
#include <initializer_list>

#include "components/network/mesh/meshmix.hpp"

using lamp::MeshMix;

void setUp(void) {}
void tearDown(void) {}

static MeshMix::Bucket specBucket(uint8_t type) {
  switch (type) {
    case 0x01: return MeshMix::kHello;
    case 0x20: return MeshMix::kWispHello;
    case 0x27: return MeshMix::kPaint;
    case 0x03: return MeshMix::kControl;
    case 0x30: return MeshMix::kEvent;
    case 0x25: return MeshMix::kClaim;
    case 0x26: return MeshMix::kStatus;
    default:   return MeshMix::kOther;
  }
}

void test_retired_types_count_as_other() {
  for (uint8_t type : {0x21, 0x22, 0x24}) {
    TEST_ASSERT_EQUAL_UINT8(MeshMix::kOther, MeshMix::bucketFor(type));
    TEST_ASSERT_EQUAL_UINT8(MeshMix::bucketFor(0x2F), MeshMix::bucketFor(type));
  }
}

void test_every_type_lands_in_its_spec_bucket() {
  for (int t = 0; t <= 0xFF; ++t) {
    char msg[16];
    std::snprintf(msg, sizeof msg, "type 0x%02X", t);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(specBucket(static_cast<uint8_t>(t)),
                                    MeshMix::bucketFor(static_cast<uint8_t>(t)), msg);
  }
}

void test_count_rx_lands_a_retired_type_in_other_only() {
  MeshMix mix;
  mix.countRx(0x21);
  mix.countRx(0x22);
  mix.countRx(0x24);
  TEST_ASSERT_EQUAL_UINT32(3, mix.rx[MeshMix::kOther]);
  TEST_ASSERT_EQUAL_UINT32(3, mix.totalRx());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_retired_types_count_as_other);
  RUN_TEST(test_every_type_lands_in_its_spec_bucket);
  RUN_TEST(test_count_rx_lands_a_retired_type_in_other_only);
  return UNITY_END();
}
