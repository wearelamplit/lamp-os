#pragma once

// Keeps the web UI partition from ever being served or offered while it holds
// bytes that have not verified. A persisted flag marks the partition
// unverified from just before the first erase of an FS receive until a written
// image verifies or the partition is wiped, and every mount, advertisement and
// offer checks it. Each unit below performs the effect it guards, so a caller
// cannot reach the effect without the check.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "components/firmware/fs_signature.hpp"
#include "components/network/protocol/fw_ota.hpp"

namespace lamp { namespace firmware {

// The persisted "web UI partition is unverified" flag. set() and clear()
// return true only once the new value is durable; isSet() reads true when the
// stored value cannot be read.
class FsUnverifiedFlag {
 public:
  virtual ~FsUnverifiedFlag() = default;
  virtual bool isSet() = 0;
  virtual bool set() = 0;
  virtual bool clear() = 0;
};

// The verified FS image this lamp advertises in HELLO and offers to peers.
class LocalFsImage {
 public:
  // Nothing to advertise or offer. The distributor's cached snapshot stays
  // recorded, since the distributor still holds it.
  void invalidate();
  // A digest pass's result. A null `digest` or `signature` leaves that part
  // unready.
  void load(const uint8_t* digest, const uint8_t* signature, uint32_t version);
  // The digest's 8-byte prefix for HELLO, or nullptr.
  const uint8_t* digestPrefix() const;
  bool hasDigest() const { return digestReady_; }
  // Fills the OFFER fields the FS distributor caches, and records them as the
  // cached snapshot. False when the image is not fully loaded.
  bool snapshotForOffer(uint32_t partitionSize, uint32_t* outLen,
                        uint8_t outPrefix[8], uint8_t outDigest[32],
                        uint8_t outSignature[64]);
  // True when an offer would carry this image: loaded, stamped with the
  // running firmware version, and the distributor's cached snapshot is this
  // same image.
  bool offerable(uint32_t runningVersion) const;

 private:
  uint8_t digest_[32] = {0};
  uint8_t signature_[64] = {0};
  uint8_t snapshot_[32] = {0};
  uint32_t version_ = 0;
  bool digestReady_ = false;
  bool sigReady_ = false;
  bool snapshotReady_ = false;
};

// The erase effect of an FS receive, run just before the first erase: marks
// the partition unverified, stops advertising it, then unmounts it. Returns
// false, having touched nothing, when the flag cannot be set; the erase must
// not start.
bool beginFsWrite(FsUnverifiedFlag& flag, LocalFsImage& local, void (*unmount)());

// Mounts the web UI files only while the partition is not unverified.
bool mountIfVerified(FsUnverifiedFlag& flag, bool (*mount)());

// Erases the partition and, once the erase completed, clears the flag: an
// erased partition holds no filesystem to serve.
bool wipeUnverified(FsUnverifiedFlag& flag, const std::function<bool()>& wipe);

// Boot: a flag still set means a receive ended without verifying (abort,
// reboot or power loss), so its bytes are wiped before anything mounts them.
void fsBootCheck(FsUnverifiedFlag& flag, const std::function<bool()>& wipe);

// What a digest pass read from the written partition.
struct FsWrittenImage {
  bool mounted = false;
  bool listed = false;  // the file walk finished and found fw.lsig
  std::vector<FsManifestFile> files;
  std::vector<uint8_t> lsig;
};

// Verifies a received FS image and applies the outcome. Success requires the
// recomputed manifest digest to equal the offer's verified digest, fw.lsig to
// verify over it, and its version to equal `expectedVersion`. On Success it
// clears the flag and only then calls `publish` (a failed clear leaves the UI
// unmounted). On any failure it never calls `publish` and wipes the partition
// once through wipeUnverified.
lamp_protocol::FwResultStatus fsVerifyFiles(
    FsWrittenImage& image, const uint8_t offerDigest[32],
    uint32_t expectedVersion, FsUnverifiedFlag& flag,
    const std::function<void()>& publish, const std::function<bool()>& wipe);

}}  // namespace lamp::firmware
