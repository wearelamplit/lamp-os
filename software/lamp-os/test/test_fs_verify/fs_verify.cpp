// Native tests for fs_verify.cpp: the FS receive never leaves an unverified
// web UI partition mounted, served or offered.
//
// Links the production fs_verify.cpp and fs_signature.cpp. ed25519 is the
// test shim fs_signature.cpp calls on the host: it accepts exactly
// kGoodSignature over kGoldenDigest, the manifest digest test_fs_signature
// pins against sign_fs.py's framing for files {"a":"AA", "b.gz":"BBB"}.

#include <unity.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {
const uint8_t kGoldenDigest[32] = {
    0x07, 0x81, 0xb2, 0x3a, 0x6e, 0xb5, 0xf4, 0x67, 0xbf, 0x73, 0xc6,
    0xac, 0x84, 0xce, 0x57, 0x96, 0xc4, 0xf5, 0xc7, 0x2c, 0xcf, 0x1f,
    0x58, 0x41, 0xec, 0xbe, 0x62, 0x78, 0x07, 0xce, 0xf4, 0x45};
uint8_t kGoodSignature[64];
}  // namespace

namespace lamp { namespace firmware {
int test_crypto_sign_ed25519_verify_detached(const unsigned char* sig,
                                             const unsigned char* m,
                                             unsigned long long mlen,
                                             const unsigned char* /*pk*/) {
  const bool ok = mlen == 32 && std::memcmp(m, kGoldenDigest, 32) == 0 &&
                  std::memcmp(sig, kGoodSignature, 64) == 0;
  return ok ? 0 : -1;
}
}}  // namespace lamp::firmware

#include "../../src/components/firmware/fs_signature.cpp"
#include "../../src/components/firmware/fs_verify.cpp"

using lamp::firmware::FsManifestFile;
using lamp::firmware::FsUnverifiedFlag;
using lamp::firmware::FsWrittenImage;
using lamp::firmware::LocalFsImage;
using lamp_protocol::FwResultStatus;

namespace {

constexpr uint32_t kVersion = 0x00010309;
constexpr uint32_t kPartSize = 0x30000;

class FakeFlag : public FsUnverifiedFlag {
 public:
  bool value = false;
  bool setWorks = true;
  bool clearWorks = true;
  int sets = 0;
  int clears = 0;
  bool isSet() override { return value; }
  bool set() override {
    ++sets;
    if (!setWorks) return false;
    value = true;
    return true;
  }
  bool clear() override {
    ++clears;
    if (!clearWorks) return false;
    value = false;
    return true;
  }
};

struct Effects {
  int publishes = 0;
  int wipes = 0;
  bool wipeWorks = true;
  bool flagSetAtPublish = false;
  FakeFlag* flag = nullptr;
  std::function<void()> publish() {
    return [this] {
      ++publishes;
      flagSetAtPublish = flag->value;
    };
  }
  std::function<bool()> wipe() {
    return [this] {
      ++wipes;
      return wipeWorks;
    };
  }
};

FsManifestFile makeFile(const std::string& name, const std::string& body) {
  FsManifestFile f;
  f.name = name;
  f.contentLen = body.size();
  std::vector<uint8_t> buf(body.begin(), body.end());
  f.read = [buf](size_t offset, size_t want, uint8_t* out) -> int {
    if (offset + want > buf.size()) return -1;
    std::memcpy(out, buf.data() + offset, want);
    return static_cast<int>(want);
  };
  return f;
}

std::vector<uint8_t> makeLsig(uint32_t version, const uint8_t sig[64]) {
  std::vector<uint8_t> blob(lamp::firmware::kFsSigLen, 0);
  std::memcpy(blob.data(), "LFSG", 4);
  for (int i = 0; i < 4; ++i) {
    blob[lamp::firmware::kFsSigVersionOffset + i] =
        static_cast<uint8_t>(version >> (8 * i));
  }
  std::memcpy(blob.data() + lamp::firmware::kFsSigSignatureOffset, sig, 64);
  return blob;
}

// The image a genuine sender wrote: matches the offer digest and fw.lsig.
FsWrittenImage genuineImage() {
  FsWrittenImage img;
  img.mounted = true;
  img.listed = true;
  img.files.push_back(makeFile("a", "AA"));
  img.files.push_back(makeFile("b.gz", "BBB"));
  img.lsig = makeLsig(kVersion, kGoodSignature);
  return img;
}

FakeFlag g_flag;
Effects g_fx;
int g_mounts = 0;
bool countMount() {
  ++g_mounts;
  return true;
}

FwResultStatus verify(FsWrittenImage& img, const uint8_t* offerDigest = kGoldenDigest,
                      uint32_t expected = kVersion) {
  return lamp::firmware::fsVerifyFiles(img, offerDigest, expected, g_flag,
                                       g_fx.publish(), g_fx.wipe());
}

// A failed verify leaves no UI: never published, wiped once, and the flag
// clears only because the wipe completed.
void assertWipedNotPublished() {
  TEST_ASSERT_EQUAL_INT(0, g_fx.publishes);
  TEST_ASSERT_EQUAL_INT(1, g_fx.wipes);
  TEST_ASSERT_FALSE(g_flag.value);
}

}  // namespace

void setUp() {
  for (int i = 0; i < 64; ++i) kGoodSignature[i] = static_cast<uint8_t>(0xA0 ^ i);
  g_flag = FakeFlag{};
  g_flag.value = true;  // set by the erase effect before any write
  g_fx = Effects{};
  g_fx.flag = &g_flag;
  g_mounts = 0;
}
void tearDown() {}

void test_verified_image_clears_flag_then_publishes_once() {
  FsWrittenImage img = genuineImage();
  TEST_ASSERT_EQUAL(FwResultStatus::Success, verify(img));
  TEST_ASSERT_EQUAL_INT(1, g_fx.publishes);
  TEST_ASSERT_FALSE(g_fx.flagSetAtPublish);
  TEST_ASSERT_EQUAL_INT(1, g_flag.clears);
  TEST_ASSERT_EQUAL_INT(0, g_fx.wipes);
}

// A forged chunk changes one file's content after a genuine offer.
void test_forged_content_is_wiped_not_published() {
  FsWrittenImage img = genuineImage();
  img.files[1] = makeFile("b.gz", "BBC");
  TEST_ASSERT_EQUAL(FwResultStatus::OfferShaMismatch, verify(img));
  assertWipedNotPublished();
}

void test_offer_digest_mismatch_is_wiped_not_published() {
  FsWrittenImage img = genuineImage();
  uint8_t other[32];
  std::memcpy(other, kGoldenDigest, 32);
  other[31] ^= 0x01;
  TEST_ASSERT_EQUAL(FwResultStatus::OfferShaMismatch, verify(img, other));
  assertWipedNotPublished();
}

void test_bad_signature_is_wiped_not_published() {
  FsWrittenImage img = genuineImage();
  uint8_t forged[64];
  std::memcpy(forged, kGoodSignature, 64);
  forged[0] ^= 0x01;
  img.lsig = makeLsig(kVersion, forged);
  TEST_ASSERT_EQUAL(FwResultStatus::SignatureFail, verify(img));
  assertWipedNotPublished();
}

void test_wrong_version_is_wiped_not_published() {
  FsWrittenImage img = genuineImage();
  img.lsig = makeLsig(kVersion - 1, kGoodSignature);
  TEST_ASSERT_EQUAL(FwResultStatus::VersionMismatch, verify(img));
  assertWipedNotPublished();
}

void test_unmountable_or_unsigned_partition_is_wiped() {
  FsWrittenImage unmounted = genuineImage();
  unmounted.mounted = false;
  TEST_ASSERT_EQUAL(FwResultStatus::FsMountFail, verify(unmounted));
  assertWipedNotPublished();

  setUp();
  FsWrittenImage noLsig = genuineImage();
  noLsig.lsig.clear();
  TEST_ASSERT_EQUAL(FwResultStatus::FsDigestMismatch, verify(noLsig));
  assertWipedNotPublished();

  setUp();
  FsWrittenImage walkFailed = genuineImage();
  walkFailed.listed = false;
  TEST_ASSERT_EQUAL(FwResultStatus::FsDigestMismatch, verify(walkFailed));
  assertWipedNotPublished();
}

// S0-4: a clear that does not persist leaves the UI unmounted.
void test_failed_clear_on_success_never_publishes() {
  g_flag.clearWorks = false;
  FsWrittenImage img = genuineImage();
  TEST_ASSERT_EQUAL(FwResultStatus::Success, verify(img));
  TEST_ASSERT_EQUAL_INT(0, g_fx.publishes);
  TEST_ASSERT_TRUE(g_flag.value);
  TEST_ASSERT_EQUAL_INT(0, g_fx.wipes);
}

// A wipe that did not finish leaves the flag set, so nothing mounts and the
// next boot wipes again.
void test_failed_wipe_keeps_flag_set() {
  g_fx.wipeWorks = false;
  FsWrittenImage img = genuineImage();
  img.files[0] = makeFile("a", "AB");
  TEST_ASSERT_EQUAL(FwResultStatus::OfferShaMismatch, verify(img));
  TEST_ASSERT_EQUAL_INT(1, g_fx.wipes);
  TEST_ASSERT_EQUAL_INT(0, g_fx.publishes);
  TEST_ASSERT_TRUE(g_flag.value);
}

// Boot after an abort, reboot or power loss mid-receive: the flag is still
// set, so the partition is wiped before anything mounts it.
void test_boot_with_flag_set_wipes_then_allows_mount() {
  lamp::firmware::fsBootCheck(g_flag, g_fx.wipe());
  TEST_ASSERT_EQUAL_INT(1, g_fx.wipes);
  TEST_ASSERT_FALSE(g_flag.value);
  TEST_ASSERT_TRUE(lamp::firmware::mountIfVerified(g_flag, &countMount));
  TEST_ASSERT_EQUAL_INT(1, g_mounts);
}

void test_boot_with_flag_clear_never_wipes() {
  g_flag.value = false;
  lamp::firmware::fsBootCheck(g_flag, g_fx.wipe());
  TEST_ASSERT_EQUAL_INT(0, g_fx.wipes);
}

void test_boot_wipe_failure_keeps_ui_unmounted() {
  g_fx.wipeWorks = false;
  lamp::firmware::fsBootCheck(g_flag, g_fx.wipe());
  TEST_ASSERT_TRUE(g_flag.value);
  TEST_ASSERT_FALSE(lamp::firmware::mountIfVerified(g_flag, &countMount));
  TEST_ASSERT_EQUAL_INT(0, g_mounts);
}

// Every mount (boot, AP join, remount) goes through mountIfVerified: while the
// flag is set nothing mounts, so an aborted receive is never served.
void test_mount_refused_while_flag_set() {
  TEST_ASSERT_FALSE(lamp::firmware::mountIfVerified(g_flag, &countMount));
  TEST_ASSERT_EQUAL_INT(0, g_mounts);
  g_flag.value = false;
  TEST_ASSERT_TRUE(lamp::firmware::mountIfVerified(g_flag, &countMount));
  TEST_ASSERT_EQUAL_INT(1, g_mounts);
}

namespace {
int g_unmounts = 0;
void countUnmount() { ++g_unmounts; }

LocalFsImage loadedImage(uint8_t digestSeed) {
  uint8_t digest[32];
  for (int i = 0; i < 32; ++i) digest[i] = static_cast<uint8_t>(digestSeed + i);
  LocalFsImage local;
  local.load(digest, kGoodSignature, kVersion);
  uint32_t len;
  uint8_t prefix[8], full[32], sig[64];
  local.snapshotForOffer(kPartSize, &len, prefix, full, sig);
  return local;
}
}  // namespace

// The erase effect marks the partition unverified, stops advertising it and
// only then unmounts it.
void test_begin_write_sets_flag_invalidates_and_unmounts() {
  g_flag.value = false;
  g_unmounts = 0;
  LocalFsImage local = loadedImage(0x10);
  TEST_ASSERT_TRUE(local.offerable(kVersion));

  TEST_ASSERT_TRUE(lamp::firmware::beginFsWrite(g_flag, local, &countUnmount));
  TEST_ASSERT_TRUE(g_flag.value);
  TEST_ASSERT_EQUAL_INT(1, g_unmounts);
  TEST_ASSERT_FALSE(local.offerable(kVersion));
  TEST_ASSERT_NULL(local.digestPrefix());
}

// S0-4: a flag that cannot be set leaves the live UI mounted and advertised,
// and the caller must not erase.
void test_begin_write_refuses_when_flag_cannot_be_set() {
  g_flag.value = false;
  g_flag.setWorks = false;
  g_unmounts = 0;
  LocalFsImage local = loadedImage(0x10);

  TEST_ASSERT_FALSE(lamp::firmware::beginFsWrite(g_flag, local, &countUnmount));
  TEST_ASSERT_EQUAL_INT(0, g_unmounts);
  TEST_ASSERT_TRUE(local.offerable(kVersion));
  TEST_ASSERT_NOT_NULL(local.digestPrefix());
}

// S0-3: from the first erase on, through a failed verify and its wipe, the
// lamp has nothing to offer or advertise.
void test_offer_builder_offers_nothing_after_wipe() {
  g_flag.value = false;
  LocalFsImage local = loadedImage(0x10);
  TEST_ASSERT_TRUE(lamp::firmware::beginFsWrite(g_flag, local, &countUnmount));

  FsWrittenImage img = genuineImage();
  img.files[1] = makeFile("b.gz", "BBC");
  TEST_ASSERT_EQUAL(FwResultStatus::OfferShaMismatch, verify(img));

  uint32_t len = 0;
  uint8_t prefix[8], full[32], sig[64];
  TEST_ASSERT_FALSE(local.offerable(kVersion));
  TEST_ASSERT_FALSE(local.snapshotForOffer(kPartSize, &len, prefix, full, sig));
  TEST_ASSERT_NULL(local.digestPrefix());
}

// The FS distributor caches its OFFER fields once. An image loaded after that
// snapshot must not be offered under the cached digest, or the receiver binds
// the stream to the wrong digest and wipes.
void test_image_newer_than_cached_offer_is_not_offerable() {
  LocalFsImage local = loadedImage(0x10);
  uint8_t newer[32];
  for (int i = 0; i < 32; ++i) newer[i] = static_cast<uint8_t>(0x40 + i);
  local.load(newer, kGoodSignature, kVersion);
  TEST_ASSERT_NOT_NULL(local.digestPrefix());
  TEST_ASSERT_FALSE(local.offerable(kVersion));
}

// The same image received again after an abort matches the distributor's
// cached snapshot, so it is offered again.
void test_reloaded_cached_image_is_offerable_again() {
  LocalFsImage local = loadedImage(0x10);
  local.invalidate();
  TEST_ASSERT_FALSE(local.offerable(kVersion));
  uint8_t same[32];
  for (int i = 0; i < 32; ++i) same[i] = static_cast<uint8_t>(0x10 + i);
  local.load(same, kGoodSignature, kVersion);
  TEST_ASSERT_TRUE(local.offerable(kVersion));
}

void test_offerable_needs_running_version_and_signature() {
  LocalFsImage local = loadedImage(0x10);
  TEST_ASSERT_TRUE(local.offerable(kVersion));
  TEST_ASSERT_FALSE(local.offerable(kVersion + 1));

  uint8_t digest[32] = {1};
  LocalFsImage unsigned_;
  unsigned_.load(digest, nullptr, kVersion);
  uint32_t len;
  uint8_t prefix[8], full[32], sig[64];
  TEST_ASSERT_FALSE(unsigned_.snapshotForOffer(kPartSize, &len, prefix, full, sig));
  TEST_ASSERT_FALSE(unsigned_.offerable(kVersion));
  TEST_ASSERT_NOT_NULL(unsigned_.digestPrefix());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_verified_image_clears_flag_then_publishes_once);
  RUN_TEST(test_forged_content_is_wiped_not_published);
  RUN_TEST(test_offer_digest_mismatch_is_wiped_not_published);
  RUN_TEST(test_bad_signature_is_wiped_not_published);
  RUN_TEST(test_wrong_version_is_wiped_not_published);
  RUN_TEST(test_unmountable_or_unsigned_partition_is_wiped);
  RUN_TEST(test_failed_clear_on_success_never_publishes);
  RUN_TEST(test_failed_wipe_keeps_flag_set);
  RUN_TEST(test_boot_with_flag_set_wipes_then_allows_mount);
  RUN_TEST(test_boot_with_flag_clear_never_wipes);
  RUN_TEST(test_boot_wipe_failure_keeps_ui_unmounted);
  RUN_TEST(test_mount_refused_while_flag_set);
  RUN_TEST(test_begin_write_sets_flag_invalidates_and_unmounts);
  RUN_TEST(test_begin_write_refuses_when_flag_cannot_be_set);
  RUN_TEST(test_offer_builder_offers_nothing_after_wipe);
  RUN_TEST(test_image_newer_than_cached_offer_is_not_offerable);
  RUN_TEST(test_reloaded_cached_image_is_offerable_again);
  RUN_TEST(test_offerable_needs_running_version_and_signature);
  return UNITY_END();
}
