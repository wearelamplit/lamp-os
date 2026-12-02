#include "components/firmware/fs_verify.hpp"

#include <cstring>

namespace lamp { namespace firmware {

namespace lp = lamp_protocol;

void LocalFsImage::invalidate() {
  digestReady_ = false;
  sigReady_ = false;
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

bool beginFsWrite(FsUnverifiedFlag& flag, LocalFsImage& local, bool serving,
                  bool (*unmount)(), const std::function<bool()>& erase) {
  // An Unreadable flag keeps the UI for the next boot that reads it.
  if (serving || flag.state() == FsUnverifiedFlag::State::Unreadable) {
    return false;
  }
  if (!flag.set()) return false;
  local.invalidate();
  return unmount() && erase();
}

bool mountIfVerified(FsUnverifiedFlag& flag, bool (*mount)()) {
  if (flag.isSet()) return false;
  return mount();
}

bool wipeUnverified(FsUnverifiedFlag& flag, const std::function<bool()>& wipe) {
  if (!wipe()) return false;
  return flag.clear();
}

void refreshLocalImage(FsUnverifiedFlag& flag, LocalFsImage& local,
                       const std::function<void()>& load) {
  local.invalidate();
  if (!flag.isSet()) load();
}

void bootLocalImage(FsUnverifiedFlag& flag, LocalFsImage& local,
                    const std::function<bool()>& wipe,
                    const std::function<void()>& load) {
  if (flag.state() == FsUnverifiedFlag::State::Set) wipeUnverified(flag, wipe);
  refreshLocalImage(flag, local, load);
}

bool needsFsImage(FsUnverifiedFlag& flag, const LocalFsImage& local) {
  return !local.hasDigest() &&
         flag.state() != FsUnverifiedFlag::State::Unreadable;
}

bool fsOfferWanted(const LocalFsImage& local, uint32_t runningVersion,
                   const FsPeer& peer) {
  // A peer with neither a digest nor need-FS is legacy or FS-disabled.
  if (!peer.hasDigest && !peer.needsFs) return false;
  if (!local.offerable(runningVersion)) return false;
  // The OFFER carries only the firmware version, so a peer on another version
  // could not tell the image is not for it until verify.
  if (peer.fwVersion != runningVersion) return false;
  if (peer.hasDigest && peer.digestPrefix &&
      std::memcmp(peer.digestPrefix, local.digestPrefix(),
                  lp::FW_SHA256_PREFIX_LEN) == 0) {
    return false;
  }
  return true;
}

FsEntryKind classifyFsEntry(const char* name, bool regularFile, bool statOk,
                            size_t size) {
  if (!regularFile || !statOk || !name || name[0] == '\0') {
    return FsEntryKind::Reject;
  }
  // The walk lists the root only, and sign_fs.py packs flat basenames.
  if (std::strchr(name, '/')) return FsEntryKind::Reject;
  if (std::strcmp(name, kFsSigName) == 0) return FsEntryKind::Signature;
  if (size == 0 || size > kFsMaxAssetBytes) return FsEntryKind::Reject;
  return FsEntryKind::Asset;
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
  // Free the readers before the effects allocate: a remount's long-lived
  // buffers then never sit beside these short-lived blocks.
  std::vector<FsManifestFile>().swap(image.files);
  std::vector<uint8_t>().swap(image.lsig);
  if (verdict != lp::FwResultStatus::Success) {
    wipeUnverified(flag, wipe);
    return verdict;
  }
  if (flag.clear()) publish();
  return verdict;
}

}}  // namespace lamp::firmware
