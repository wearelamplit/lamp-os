// Native tests for fs_verify.cpp: the FS receive never leaves an unverified
// web UI partition mounted, served or offered.
//
// Links the production fs_verify.cpp, fs_verify_nvs.cpp and fs_signature.cpp,
// with NVS as a scripted fake. ed25519 is the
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

// Scripted NVS: one u8 under fs_ota/unverified, and a forced error per call.
#include <nvs.h>
namespace {
struct FakeNvs {
  bool hasNamespace = false;
  bool hasKey = false;
  uint8_t stored = 0;
  esp_err_t openErr = ESP_OK;
  esp_err_t getErr = ESP_OK;
  esp_err_t setErr = ESP_OK;
  esp_err_t commitErr = ESP_OK;
  int gets = 0;
  uint8_t pending = 0;
};
FakeNvs g_nvs;
}  // namespace
esp_err_t nvs_open(const char* ns, nvs_open_mode_t mode, nvs_handle_t* out) {
  if (std::strcmp(ns, "fs_ota") != 0) return ESP_ERR_NVS_NOT_FOUND;
  if (g_nvs.openErr != ESP_OK) return g_nvs.openErr;
  if (!g_nvs.hasNamespace) {
    if (mode == NVS_READONLY) return ESP_ERR_NVS_NOT_FOUND;
    g_nvs.hasNamespace = true;
  }
  *out = 1;
  return ESP_OK;
}
void nvs_close(nvs_handle_t) {}
esp_err_t nvs_get_u8(nvs_handle_t, const char* key, uint8_t* out) {
  ++g_nvs.gets;
  if (g_nvs.getErr != ESP_OK) return g_nvs.getErr;
  if (std::strcmp(key, "unverified") != 0 || !g_nvs.hasKey) {
    return ESP_ERR_NVS_NOT_FOUND;
  }
  *out = g_nvs.stored;
  return ESP_OK;
}
esp_err_t nvs_set_u8(nvs_handle_t, const char* key, uint8_t value) {
  if (g_nvs.setErr != ESP_OK) return g_nvs.setErr;
  if (std::strcmp(key, "unverified") != 0) return ESP_ERR_NVS_NOT_FOUND;
  g_nvs.pending = value;
  return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t) {
  if (g_nvs.commitErr != ESP_OK) return g_nvs.commitErr;
  g_nvs.hasKey = true;
  g_nvs.stored = g_nvs.pending;
  return ESP_OK;
}

#include "../../src/components/firmware/fs_signature.cpp"
#include "../../src/components/firmware/fs_verify.cpp"
#include "../../src/components/firmware/fs_verify_nvs.cpp"

using lamp::firmware::FsEntryKind;
using lamp::firmware::FsManifestFile;
using lamp::firmware::FsPeer;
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
  bool unreadable = false;
  bool setWorks = true;
  bool clearWorks = true;
  int sets = 0;
  int clears = 0;
  State state() override {
    if (unreadable) return State::Unreadable;
    return value ? State::Set : State::Clear;
  }
  bool set() override {
    ++sets;
    if (!setWorks) return false;
    value = true;
    unreadable = false;
    return true;
  }
  bool clear() override {
    ++clears;
    if (!clearWorks) return false;
    value = false;
    unreadable = false;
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
  g_nvs = FakeNvs{};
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

// A clear that does not persist leaves the UI unmounted.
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
namespace {
int g_loads = 0;
bool g_flagSetAtLoad = false;
int g_wipesAtLoad = -1;
std::function<void()> countLoad() {
  g_loads = 0;
  g_flagSetAtLoad = false;
  g_wipesAtLoad = -1;
  return [] {
    ++g_loads;
    g_flagSetAtLoad = g_flag.value;
    g_wipesAtLoad = g_fx.wipes;
  };
}
}  // namespace

void test_boot_with_flag_set_wipes_then_allows_mount() {
  LocalFsImage local;
  lamp::firmware::bootLocalImage(g_flag, local, g_fx.wipe(), countLoad());
  TEST_ASSERT_EQUAL_INT(1, g_fx.wipes);
  TEST_ASSERT_FALSE(g_flag.value);
  // The image is read for advertising only after the wipe completed.
  TEST_ASSERT_EQUAL_INT(1, g_loads);
  TEST_ASSERT_EQUAL_INT(1, g_wipesAtLoad);
  TEST_ASSERT_FALSE(g_flagSetAtLoad);
  TEST_ASSERT_TRUE(lamp::firmware::mountIfVerified(g_flag, &countMount));
  TEST_ASSERT_EQUAL_INT(1, g_mounts);
}

void test_boot_with_flag_clear_never_wipes() {
  g_flag.value = false;
  LocalFsImage local;
  lamp::firmware::bootLocalImage(g_flag, local, g_fx.wipe(), countLoad());
  TEST_ASSERT_EQUAL_INT(0, g_fx.wipes);
  TEST_ASSERT_EQUAL_INT(1, g_loads);
}

void test_boot_wipe_failure_keeps_ui_unmounted() {
  g_fx.wipeWorks = false;
  LocalFsImage local;
  lamp::firmware::bootLocalImage(g_flag, local, g_fx.wipe(), countLoad());
  TEST_ASSERT_TRUE(g_flag.value);
  TEST_ASSERT_EQUAL_INT(0, g_loads);
  TEST_ASSERT_NULL(local.digestPrefix());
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
bool g_unmountWorks = true;
bool countUnmount() {
  ++g_unmounts;
  return g_unmountWorks;
}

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

// What the partition looked like when the erase ran.
struct EraseSeen {
  int erases = 0;
  bool flagSet = false;
  int unmounts = 0;
  bool offerable = true;
  bool works = true;
};
EraseSeen g_erase;
std::function<bool()> countErase(const LocalFsImage& local) {
  g_erase = EraseSeen{};
  g_unmounts = 0;
  g_unmountWorks = true;
  return [&local] {
    ++g_erase.erases;
    g_erase.flagSet = g_flag.value;
    g_erase.unmounts = g_unmounts;
    g_erase.offerable = local.offerable(kVersion);
    return g_erase.works;
  };
}
}  // namespace

// The erase runs only after the partition is marked unverified, no longer
// advertised and unmounted.
void test_begin_write_sets_flag_invalidates_unmounts_then_erases() {
  g_flag.value = false;
  LocalFsImage local = loadedImage(0x10);
  TEST_ASSERT_TRUE(local.offerable(kVersion));
  const auto erase = countErase(local);

  TEST_ASSERT_TRUE(
      lamp::firmware::beginFsWrite(g_flag, local, /*serving=*/false,
                                   &countUnmount, erase));
  TEST_ASSERT_EQUAL_INT(1, g_erase.erases);
  TEST_ASSERT_TRUE(g_erase.flagSet);
  TEST_ASSERT_EQUAL_INT(1, g_erase.unmounts);
  TEST_ASSERT_FALSE(g_erase.offerable);
  TEST_ASSERT_NULL(local.digestPrefix());
}

// A flag that cannot be set leaves the live UI mounted and advertised,
// and nothing is erased.
void test_begin_write_refuses_when_flag_cannot_be_set() {
  g_flag.value = false;
  g_flag.setWorks = false;
  LocalFsImage local = loadedImage(0x10);
  const auto erase = countErase(local);

  TEST_ASSERT_FALSE(
      lamp::firmware::beginFsWrite(g_flag, local, /*serving=*/false,
                                   &countUnmount, erase));
  TEST_ASSERT_EQUAL_INT(0, g_unmounts);
  TEST_ASSERT_EQUAL_INT(0, g_erase.erases);
  TEST_ASSERT_TRUE(local.offerable(kVersion));
  TEST_ASSERT_NOT_NULL(local.digestPrefix());
}

// A mount the web server still holds would serve the partition mid-erase and
// after an abort, so nothing is erased; the flag stays set.
void test_begin_write_refuses_when_unmount_fails() {
  g_flag.value = false;
  LocalFsImage local = loadedImage(0x10);
  const auto erase = countErase(local);
  g_unmountWorks = false;

  TEST_ASSERT_FALSE(
      lamp::firmware::beginFsWrite(g_flag, local, /*serving=*/false,
                                   &countUnmount, erase));
  TEST_ASSERT_EQUAL_INT(1, g_unmounts);
  TEST_ASSERT_EQUAL_INT(0, g_erase.erases);
  TEST_ASSERT_TRUE(g_flag.value);
  TEST_ASSERT_FALSE(local.offerable(kVersion));
}

void test_begin_write_reports_failed_erase_with_flag_set() {
  g_flag.value = false;
  LocalFsImage local = loadedImage(0x10);
  const auto erase = countErase(local);
  g_erase.works = false;

  TEST_ASSERT_FALSE(
      lamp::firmware::beginFsWrite(g_flag, local, /*serving=*/false,
                                   &countUnmount, erase));
  TEST_ASSERT_EQUAL_INT(1, g_erase.erases);
  TEST_ASSERT_TRUE(g_flag.value);
}

namespace {
const uint8_t kOtherPrefix[8] = {0xEE, 0, 0, 0, 0, 0, 0, 0};
bool offerTo(const LocalFsImage& local, const FsPeer& peer) {
  return lamp::firmware::fsOfferWanted(local, kVersion, peer);
}
FsPeer needsFsPeer() {
  FsPeer p;
  p.fwVersion = kVersion;
  p.needsFs = true;
  return p;
}
}  // namespace

// From the first erase on, through a failed verify and its wipe, the
// lamp offers nothing, even to a peer that needs an FS.
void test_offer_nothing_from_first_erase_through_wipe() {
  g_flag.value = false;
  LocalFsImage local = loadedImage(0x10);
  TEST_ASSERT_TRUE(offerTo(local, needsFsPeer()));

  TEST_ASSERT_TRUE(lamp::firmware::beginFsWrite(
      g_flag, local, /*serving=*/false, &countUnmount, countErase(local)));
  TEST_ASSERT_FALSE(offerTo(local, needsFsPeer()));

  FsWrittenImage img = genuineImage();
  img.files[1] = makeFile("b.gz", "BBC");
  TEST_ASSERT_EQUAL(FwResultStatus::OfferShaMismatch, verify(img));
  int loads = 0;
  lamp::firmware::refreshLocalImage(g_flag, local, [&loads] { ++loads; });
  TEST_ASSERT_FALSE(offerTo(local, needsFsPeer()));
  TEST_ASSERT_NULL(local.digestPrefix());
}

void test_offer_goes_only_to_a_peer_that_wants_this_image() {
  LocalFsImage local = loadedImage(0x10);
  FsPeer differs;
  differs.fwVersion = kVersion;
  differs.hasDigest = true;
  differs.digestPrefix = kOtherPrefix;
  TEST_ASSERT_TRUE(offerTo(local, differs));

  FsPeer same = differs;
  same.digestPrefix = local.digestPrefix();
  TEST_ASSERT_FALSE(offerTo(local, same));

  FsPeer otherVersion = needsFsPeer();
  otherVersion.fwVersion = kVersion + 1;
  TEST_ASSERT_FALSE(offerTo(local, otherVersion));

  FsPeer legacy;
  legacy.fwVersion = kVersion;
  TEST_ASSERT_FALSE(offerTo(local, legacy));
}

// An image loaded after the distributor cached its snapshot is not offered.
void test_offer_withheld_for_image_newer_than_cached_snapshot() {
  LocalFsImage local = loadedImage(0x10);
  uint8_t newer[32];
  for (int i = 0; i < 32; ++i) newer[i] = static_cast<uint8_t>(0x40 + i);
  local.load(newer, kGoodSignature, kVersion);
  TEST_ASSERT_FALSE(offerTo(local, needsFsPeer()));
}

// While the partition is unverified the image is never read, so nothing about
// it is advertised.
void test_refresh_skips_unverified_partition() {
  LocalFsImage local = loadedImage(0x10);
  int loads = 0;
  lamp::firmware::refreshLocalImage(g_flag, local, [&loads] { ++loads; });
  TEST_ASSERT_EQUAL_INT(0, loads);
  TEST_ASSERT_NULL(local.digestPrefix());
  TEST_ASSERT_FALSE(local.offerable(kVersion));

  g_flag.value = false;
  lamp::firmware::refreshLocalImage(g_flag, local, [&loads] { ++loads; });
  TEST_ASSERT_EQUAL_INT(1, loads);
}

// An offer with no digest never binds, so the image is wiped.
void test_missing_offer_digest_is_wiped_not_published() {
  FsWrittenImage img = genuineImage();
  TEST_ASSERT_EQUAL(FwResultStatus::OfferShaMismatch, verify(img, nullptr));
  assertWipedNotPublished();
}

// The readers and fw.lsig are freed before publish or wipe runs.
void test_file_readers_released_before_effects() {
  FsWrittenImage ok = genuineImage();
  size_t filesAtPublish = 99;
  lamp::firmware::fsVerifyFiles(
      ok, kGoldenDigest, kVersion, g_flag,
      [&] {
        filesAtPublish = ok.files.capacity() + ok.lsig.capacity();
      },
      g_fx.wipe());
  TEST_ASSERT_EQUAL_UINT(0, filesAtPublish);

  setUp();
  FsWrittenImage bad = genuineImage();
  bad.files[0] = makeFile("a", "AB");
  size_t filesAtWipe = 99;
  lamp::firmware::fsVerifyFiles(bad, kGoldenDigest, kVersion, g_flag,
                                g_fx.publish(), [&] {
                                  filesAtWipe = bad.files.capacity() +
                                                bad.lsig.capacity();
                                  return true;
                                });
  TEST_ASSERT_EQUAL_UINT(0, filesAtWipe);
}

// SPIFFS lists an entry's type from flash but opens by name alone, so any
// entry the manifest would leave out fails the walk.
void test_classify_accepts_only_hashed_assets_and_signature() {
  using lamp::firmware::classifyFsEntry;
  TEST_ASSERT_EQUAL(FsEntryKind::Asset,
                    classifyFsEntry("index.html.gz", true, true, 1234));
  TEST_ASSERT_EQUAL(FsEntryKind::Asset,
                    classifyFsEntry("a", true, true,
                                    lamp::firmware::kFsMaxAssetBytes));
  TEST_ASSERT_EQUAL(FsEntryKind::Signature,
                    classifyFsEntry("fw.lsig", true, true,
                                    lamp::firmware::kFsSigLen));
  // A crafted object type, even one named like a genuine asset.
  TEST_ASSERT_EQUAL(FsEntryKind::Reject,
                    classifyFsEntry("index.html.gz", false, true, 1234));
  TEST_ASSERT_EQUAL(FsEntryKind::Reject,
                    classifyFsEntry("fw.lsig", false, true,
                                    lamp::firmware::kFsSigLen));
  // A nested name is served at its own URL but would hash as its basename.
  TEST_ASSERT_EQUAL(FsEntryKind::Reject,
                    classifyFsEntry("x/fw.lsig", true, true, 72));
  TEST_ASSERT_EQUAL(FsEntryKind::Reject,
                    classifyFsEntry("x/index.html.gz", true, true, 1234));
  TEST_ASSERT_EQUAL(FsEntryKind::Reject,
                    classifyFsEntry("index.html.gz", true, false, 1234));
  TEST_ASSERT_EQUAL(FsEntryKind::Reject,
                    classifyFsEntry("empty.js", true, true, 0));
  TEST_ASSERT_EQUAL(FsEntryKind::Reject,
                    classifyFsEntry("big.js", true, true,
                                    lamp::firmware::kFsMaxAssetBytes + 1));
  TEST_ASSERT_EQUAL(FsEntryKind::Reject, classifyFsEntry("", true, true, 10));
}

// While this lamp's FS distributor has an offer or stream in progress, a
// replayed offer must not erase the partition out from under it.
void test_begin_write_refuses_while_distributor_serving() {
  g_flag.value = false;
  LocalFsImage local = loadedImage(0x10);
  const auto erase = countErase(local);

  TEST_ASSERT_FALSE(lamp::firmware::beginFsWrite(
      g_flag, local, /*serving=*/true, &countUnmount, erase));
  TEST_ASSERT_EQUAL_INT(0, g_erase.erases);
  TEST_ASSERT_EQUAL_INT(0, g_unmounts);
  TEST_ASSERT_EQUAL_INT(0, g_flag.sets);
  TEST_ASSERT_FALSE(g_flag.value);
  TEST_ASSERT_TRUE(local.offerable(kVersion));
}

// NVS that cannot be read at boot: the UI is neither erased nor mounted nor
// advertised, and the lamp does not ask peers for an image.
void test_boot_with_unreadable_flag_keeps_partition_unmounted_unerased() {
  g_flag.value = false;
  g_flag.unreadable = true;
  LocalFsImage local;
  lamp::firmware::bootLocalImage(g_flag, local, g_fx.wipe(), countLoad());
  TEST_ASSERT_EQUAL_INT(0, g_fx.wipes);
  TEST_ASSERT_EQUAL_INT(0, g_loads);
  TEST_ASSERT_NULL(local.digestPrefix());
  TEST_ASSERT_FALSE(lamp::firmware::mountIfVerified(g_flag, &countMount));
  TEST_ASSERT_EQUAL_INT(0, g_mounts);
  TEST_ASSERT_FALSE(lamp::firmware::needsFsImage(g_flag, local));
}

// An Unreadable flag keeps the UI for the next readable boot, so a replayed
// offer erases nothing, even when NVS writes again.
void test_begin_write_refuses_while_flag_unreadable() {
  g_flag.value = false;
  g_flag.unreadable = true;
  LocalFsImage local;
  const auto erase = countErase(local);

  TEST_ASSERT_FALSE(lamp::firmware::beginFsWrite(
      g_flag, local, /*serving=*/false, &countUnmount, erase));
  TEST_ASSERT_EQUAL_INT(0, g_erase.erases);
  TEST_ASSERT_EQUAL_INT(0, g_unmounts);
  TEST_ASSERT_EQUAL_INT(0, g_flag.sets);
  TEST_ASSERT_TRUE(g_flag.unreadable);
}

// A lamp with no image asks for one when its flag reads, set or clear.
void test_needs_fs_image_only_without_an_image_and_with_a_readable_flag() {
  LocalFsImage none;
  TEST_ASSERT_TRUE(lamp::firmware::needsFsImage(g_flag, none));  // set
  g_flag.value = false;
  TEST_ASSERT_TRUE(lamp::firmware::needsFsImage(g_flag, none));
  LocalFsImage have = loadedImage(0x10);
  TEST_ASSERT_FALSE(lamp::firmware::needsFsImage(g_flag, have));
}

// A stored value that cannot be read cleanly reads Unreadable, never Clear.
void test_nvs_flag_fails_closed_on_read_errors() {
  lamp::firmware::NvsFsUnverifiedFlag absent;
  TEST_ASSERT_FALSE(absent.isSet());  // fresh lamp: no namespace

  g_nvs = FakeNvs{};
  g_nvs.hasNamespace = true;
  lamp::firmware::NvsFsUnverifiedFlag noKey;
  TEST_ASSERT_FALSE(noKey.isSet());

  g_nvs = FakeNvs{};
  g_nvs.openErr = ESP_ERR_NO_MEM;
  lamp::firmware::NvsFsUnverifiedFlag openFails;
  TEST_ASSERT_TRUE(openFails.state() == FsUnverifiedFlag::State::Unreadable);
  TEST_ASSERT_TRUE(openFails.isSet());

  g_nvs = FakeNvs{};
  g_nvs.hasNamespace = true;
  g_nvs.hasKey = true;
  g_nvs.getErr = ESP_ERR_NO_MEM;
  lamp::firmware::NvsFsUnverifiedFlag readFails;
  TEST_ASSERT_TRUE(readFails.state() == FsUnverifiedFlag::State::Unreadable);
  TEST_ASSERT_TRUE(readFails.isSet());

  g_nvs = FakeNvs{};
  g_nvs.hasNamespace = true;
  g_nvs.hasKey = true;
  g_nvs.stored = 1;
  lamp::firmware::NvsFsUnverifiedFlag stored;
  TEST_ASSERT_TRUE(stored.state() == FsUnverifiedFlag::State::Set);
}

// set() and clear() report success only once committed, and a failed write
// leaves the flag reading what is stored.
void test_nvs_flag_write_is_durable_or_reports_failure() {
  lamp::firmware::NvsFsUnverifiedFlag flag;
  TEST_ASSERT_TRUE(flag.set());
  TEST_ASSERT_EQUAL_UINT8(1, g_nvs.stored);
  TEST_ASSERT_TRUE(flag.isSet());

  g_nvs.commitErr = ESP_ERR_NO_MEM;
  TEST_ASSERT_FALSE(flag.clear());
  TEST_ASSERT_TRUE(flag.isSet());

  g_nvs.commitErr = ESP_OK;
  g_nvs.setErr = ESP_ERR_NO_MEM;
  TEST_ASSERT_FALSE(flag.clear());
  TEST_ASSERT_TRUE(flag.isSet());

  g_nvs.setErr = ESP_OK;
  TEST_ASSERT_TRUE(flag.clear());
  TEST_ASSERT_EQUAL_UINT8(0, g_nvs.stored);
  TEST_ASSERT_FALSE(flag.isSet());

  g_nvs = FakeNvs{};
  g_nvs.openErr = ESP_ERR_NO_MEM;
  lamp::firmware::NvsFsUnverifiedFlag cannotOpen;
  TEST_ASSERT_FALSE(cannotOpen.set());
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
  RUN_TEST(test_begin_write_sets_flag_invalidates_unmounts_then_erases);
  RUN_TEST(test_begin_write_refuses_when_flag_cannot_be_set);
  RUN_TEST(test_begin_write_refuses_when_unmount_fails);
  RUN_TEST(test_begin_write_reports_failed_erase_with_flag_set);
  RUN_TEST(test_offer_nothing_from_first_erase_through_wipe);
  RUN_TEST(test_offer_goes_only_to_a_peer_that_wants_this_image);
  RUN_TEST(test_offer_withheld_for_image_newer_than_cached_snapshot);
  RUN_TEST(test_refresh_skips_unverified_partition);
  RUN_TEST(test_missing_offer_digest_is_wiped_not_published);
  RUN_TEST(test_file_readers_released_before_effects);
  RUN_TEST(test_classify_accepts_only_hashed_assets_and_signature);
  RUN_TEST(test_begin_write_refuses_while_distributor_serving);
  RUN_TEST(test_boot_with_unreadable_flag_keeps_partition_unmounted_unerased);
  RUN_TEST(test_needs_fs_image_only_without_an_image_and_with_a_readable_flag);
  RUN_TEST(test_begin_write_refuses_while_flag_unreadable);
  RUN_TEST(test_nvs_flag_fails_closed_on_read_errors);
  RUN_TEST(test_nvs_flag_write_is_durable_or_reports_failure);
  RUN_TEST(test_image_newer_than_cached_offer_is_not_offerable);
  RUN_TEST(test_reloaded_cached_image_is_offerable_again);
  RUN_TEST(test_offerable_needs_running_version_and_signature);
  return UNITY_END();
}
