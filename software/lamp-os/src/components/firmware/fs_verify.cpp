#include "components/firmware/fs_verify.hpp"

#include <cstring>

namespace lamp { namespace firmware {

namespace lp = lamp_protocol;

void LocalFsImage::invalidate() {
  digestReady_ = false;
  sigReady_ = false;
  snapshotReady_ = false;
  version_ = 0;
}

void LocalFsImage::load(const uint8_t* digest, const uint8_t* signature,
                        uint32_t version) {
  invalidate();
  if (digest) {
    std::memcpy(digest_, digest, sizeof(digest_));
    digestReady_ = true;
  }
  if (signature) {
    std::memcpy(signature_, signature, sizeof(signature_));
    sigReady_ = true;
    version_ = version;
  }
}

const uint8_t* LocalFsImage::digestPrefix() const {
  return digestReady_ ? digest_ : nullptr;
}

bool LocalFsImage::snapshotForOffer(uint32_t partitionSize, uint32_t* outLen,
                                    uint8_t outPrefix[8], uint8_t outDigest[32],
                                    uint8_t outSignature[64]) {
  if (!digestReady_ || !sigReady_) return false;
  *outLen = partitionSize;  // mkspiffs pads the image to the partition size
  std::memcpy(outPrefix, digest_, lp::FW_SHA256_PREFIX_LEN);
  std::memcpy(outDigest, digest_, lp::FW_SHA256_FULL_LEN);
  std::memcpy(outSignature, signature_, lp::FW_SIG_LEN);
  std::memcpy(snapshot_, digest_, sizeof(snapshot_));
  snapshotReady_ = true;
  return true;
}

bool LocalFsImage::offerable(uint32_t runningVersion) const {
  return digestReady_ && sigReady_ && version_ == runningVersion &&
         snapshotReady_ && std::memcmp(snapshot_, digest_, sizeof(digest_)) == 0;
}

bool beginFsWrite(FsUnverifiedFlag& flag, LocalFsImage& local, void (*unmount)()) {
  if (!flag.set()) return false;
  local.invalidate();
  unmount();
  return true;
}

bool mountIfVerified(FsUnverifiedFlag& flag, bool (*mount)()) {
  if (flag.isSet()) return false;
  return mount();
}

bool wipeUnverified(FsUnverifiedFlag& flag, const std::function<bool()>& wipe) {
  if (!wipe()) return false;
  return flag.clear();
}

void fsBootCheck(FsUnverifiedFlag& flag, const std::function<bool()>& wipe) {
  if (flag.isSet()) wipeUnverified(flag, wipe);
}

namespace {

lp::FwResultStatus writtenVerdict(FsWrittenImage& image,
                                  const uint8_t offerDigest[32],
                                  uint32_t expectedVersion) {
  if (!image.mounted) return lp::FwResultStatus::FsMountFail;
  if (!image.listed || image.lsig.size() != kFsSigLen) {
    return lp::FwResultStatus::FsDigestMismatch;
  }
  // The offer's digest verified at offer time; binding the written image to it
  // first stops a sender from passing one signed image's offer and writing a
  // different signed image.
  uint8_t manifestDigest[32];
  if (!computeFsManifestDigest(image.files, manifestDigest)) {
    return lp::FwResultStatus::FsDigestMismatch;
  }
  if (!offerDigest ||
      std::memcmp(manifestDigest, offerDigest, lp::FW_SHA256_FULL_LEN) != 0) {
    return lp::FwResultStatus::OfferShaMismatch;
  }
  uint32_t footerVersion = 0;
  if (!verifyFsManifest(image.files, image.lsig.data(), image.lsig.size(),
                        &footerVersion)) {
    return lp::FwResultStatus::SignatureFail;
  }
  if (footerVersion != expectedVersion) {
    return lp::FwResultStatus::VersionMismatch;
  }
  return lp::FwResultStatus::Success;
}

}  // namespace

lp::FwResultStatus fsVerifyFiles(FsWrittenImage& image,
                                 const uint8_t offerDigest[32],
                                 uint32_t expectedVersion, FsUnverifiedFlag& flag,
                                 const std::function<void()>& publish,
                                 const std::function<bool()>& wipe) {
  const lp::FwResultStatus verdict =
      writtenVerdict(image, offerDigest, expectedVersion);
  if (verdict != lp::FwResultStatus::Success) {
    wipeUnverified(flag, wipe);
    return verdict;
  }
  if (flag.clear()) publish();
  return verdict;
}

}}  // namespace lamp::firmware
