#pragma once

// Keeps the web UI partition from ever being served or offered while it holds
// bytes that have not verified. A persisted flag marks the partition
// unverified from just before the first erase of an FS receive until a written
// image verifies or the partition is wiped, and every web-server mount,
// advertisement and offer checks it. Callers must run the receive's erase only
// through beginFsWrite, the web server's mount only through mountIfVerified,
// the advertised-image load only through refreshLocalImage or bootLocalImage,
// and an offer only when fsOfferWanted allows it.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "components/firmware/fs_signature.hpp"
#include "components/network/protocol/fw_ota.hpp"

namespace lamp { namespace firmware {

// The persisted "web UI partition is unverified" flag. set() and clear()
// return true only once the new value is durable. A value that cannot be read
// is Unreadable, which isSet() treats as set.
class FsUnverifiedFlag {
 public:
  enum class State { Clear, Set, Unreadable };
  virtual ~FsUnverifiedFlag() = default;
  virtual State state() = 0;
  virtual bool set() = 0;
  virtual bool clear() = 0;
  bool isSet() { return state() != State::Clear; }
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

// The NVS-backed flag: namespace "fs_ota", key "unverified", a u8. Its own
// namespace, so a config reset never clears it. Reads the stored value once a
// boot; an absent namespace or key reads Clear, and any other read error reads
// Unreadable.
class NvsFsUnverifiedFlag final : public FsUnverifiedFlag {
 public:
  State state() override;
  bool set() override { return store(1); }
  bool clear() override { return store(0); }

 private:
  bool store(uint8_t v);
  State state_ = State::Unreadable;
  bool loaded_ = false;
};

// The erase of an FS receive: marks the partition unverified, stops
// advertising it, unmounts it and then runs `erase`. Returns false when any
// step fails, and runs no later step. While `serving` (this lamp's FS
// distributor has an offer or stream in progress), while the flag is
// Unreadable, or when the flag cannot be set, it touches nothing and the UI
// stays as it was; an unmount that fails leaves the flag set.
bool beginFsWrite(FsUnverifiedFlag& flag, LocalFsImage& local, bool serving,
                  bool (*unmount)(), const std::function<bool()>& erase);

// Mounts the web UI files only while the partition is not unverified.
bool mountIfVerified(FsUnverifiedFlag& flag, bool (*mount)());

// Erases the partition and, once the erase completed, clears the flag: an
// erased partition holds no filesystem to serve.
bool wipeUnverified(FsUnverifiedFlag& flag, const std::function<bool()>& wipe);

// Re-reads the advertised image through `load`, which fills `local`, unless
// the partition is unverified; then nothing is advertised or offered.
void refreshLocalImage(FsUnverifiedFlag& flag, LocalFsImage& local,
                       const std::function<void()>& load);

// Boot: a flag still set means a receive ended without verifying (abort,
// reboot or power loss), so its bytes are wiped before the image is read for
// advertising or anything mounts it. An Unreadable flag wipes nothing: the
// partition stays unmounted and unadvertised until a boot reads the flag.
void bootLocalImage(FsUnverifiedFlag& flag, LocalFsImage& local,
                    const std::function<bool()>& wipe,
                    const std::function<void()>& load);

// What a peer's HELLO says about its FS.
struct FsPeer {
  uint32_t fwVersion = 0;
  const uint8_t* digestPrefix = nullptr;  // FW_SHA256_PREFIX_LEN bytes
  bool hasDigest = false;
  bool needsFs = false;
};

// Whether this lamp asks peers for an FS image (HELLO_TLV_NEED_FS): it has no
// image to advertise and its flag reads, so a received image can be marked
// and cleared.
bool needsFsImage(FsUnverifiedFlag& flag, const LocalFsImage& local);

// Whether the peer wants this lamp's image: the image is offerable at
// `runningVersion`, the peer runs that version, and the peer needs an FS or
// advertises a different digest.
bool fsOfferWanted(const LocalFsImage& local, uint32_t runningVersion,
                   const FsPeer& peer);

// Largest asset the manifest walk accepts (the partition is 192 KB).
constexpr size_t kFsMaxAssetBytes = 262144;

// What the manifest walk makes of one directory entry. SPIFFS lists an entry's
// type from flash and opens files by name alone, so an entry the manifest
// would leave out could still be served under a hashed name: every entry that
// is not a hashed asset or fw.lsig is Reject, and the walk fails.
enum class FsEntryKind { Asset, Signature, Reject };
FsEntryKind classifyFsEntry(const char* name, bool regularFile, bool statOk,
                            size_t size);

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
// once through wipeUnverified. `image.files` and `image.lsig` are released
// before either effect runs.
lamp_protocol::FwResultStatus fsVerifyFiles(
    FsWrittenImage& image, const uint8_t offerDigest[32],
    uint32_t expectedVersion, FsUnverifiedFlag& flag,
    const std::function<void()>& publish, const std::function<bool()>& wipe);

}}  // namespace lamp::firmware
