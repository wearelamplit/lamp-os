#include "components/firmware/fs_ota.hpp"

#if defined(ARDUINO) || defined(ESP_PLATFORM)

#include <Arduino.h>
#include <SPIFFS.h>
#include <esp_partition.h>
#include <esp_spiffs.h>
#include <esp_vfs.h>
#include <nvs.h>
#include <sdkconfig.h>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "components/firmware/firmware_distributor.hpp"
#include "components/firmware/firmware_receiver.hpp"
#include "components/firmware/fs_signature.hpp"
#include "components/firmware/fs_verify.hpp"
#include "components/network/protocol/lamp_protocol.hpp"
#include "components/webapp/webapp.hpp"
#include "version.hpp"

namespace fs_ota {
namespace {

namespace lp = lamp_protocol;

// Upper bound on a single SPIFFS asset (the partition is 192 KB). Guards the
// boot-time enumeration against a bogus file size aborting a vector resize.
constexpr size_t kMaxAssetBytes = 262144;

// The FS receiver + distributor reuse the firmware OTA engine via hooks; they
// target the spiffs partition and emit MSG_FS_*.
lamp::FirmwareReceiver    s_fsReceiver;
lamp::FirmwareDistributor s_fsDistributor;

// Firmware-path instances, for the cross-OTA busy guard. Set in begin().
lamp::FirmwareReceiver*    s_fwRecv = nullptr;
lamp::FirmwareDistributor* s_fwDist = nullptr;

const esp_partition_t* s_spiffsPart = nullptr;
// The verified image this lamp advertises and offers. Its fw.lsig version is
// the distribution self-gate: only OFFER the FS image when it equals the
// running firmware version (a firmware-OTA'd lamp whose SPIFFS is still the
// stale older image must NOT push it back, or it corrupts the seed before the
// receiver's verify can reject it).
lamp::firmware::LocalFsImage s_local;

// fs_unverified in NVS: set from just before the first erase of an FS receive
// until the written image verifies or the partition is wiped. Its own
// namespace, so a config reset never clears it.
class NvsFsUnverifiedFlag final : public lamp::firmware::FsUnverifiedFlag {
 public:
  bool isSet() override {
    if (!loaded_) {
      value_ = readStored();
      loaded_ = true;
    }
    return value_;
  }
  bool set() override { return store(1); }
  bool clear() override { return store(0); }

 private:
  static constexpr const char* kNamespace = "fs_ota";
  static constexpr const char* kKey = "unverified";

  static bool readStored() {
    nvs_handle_t h;
    esp_err_t err = nvs_open(kNamespace, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return false;
    if (err != ESP_OK) return true;
    uint8_t v = 0;
    err = nvs_get_u8(h, kKey, &v);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return false;
    return err != ESP_OK || v != 0;
  }
  bool store(uint8_t v) {
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_u8(h, kKey, v) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (ok) {
      value_ = v != 0;
      loaded_ = true;
    }
    return ok;
  }

  bool value_ = true;
  bool loaded_ = false;
};
NvsFsUnverifiedFlag s_unverified;

// A digest pass reads one file at a time; each further slot costs a cache page
// and an fd in the pass's mount.
constexpr size_t kPassMaxFiles = 1;

// Mounts the web UI files for one digest pass and unmounts them after, so no
// mount heap outlives the pass. Mounts through IDF directly, since an Arduino
// FS mount creates a mutex that is never freed. A mount the web server holds
// is reused and left in place. Loop task only, where the web server also
// mounts, so the server never mounts while a pass holds its own mount.
class DigestPassMount {
 public:
  DigestPassMount() {
    if (esp_spiffs_mounted(nullptr)) {
      mounted_ = true;
      return;
    }
    const esp_vfs_spiffs_conf_t conf = {
        .base_path = webapp::kUiFsBasePath,
        .partition_label = nullptr,
        .max_files = kPassMaxFiles,
        .format_if_mount_failed = false,
    };
    owned_ = mounted_ = esp_vfs_spiffs_register(&conf) == ESP_OK;
  }
  ~DigestPassMount() {
    if (owned_) esp_vfs_spiffs_unregister(nullptr);
  }
  DigestPassMount(const DigestPassMount&) = delete;
  DigestPassMount& operator=(const DigestPassMount&) = delete;
  bool mounted() const { return mounted_; }

 private:
  bool mounted_ = false;
  bool owned_ = false;
};

// Reads `want` bytes at `off` through a file descriptor, which carries no stdio
// FILE or buffer. Returns the count read, or -1.
int readAt(const char* path, size_t off, size_t want, uint8_t* out) {
  const int fd = open(path, O_RDONLY);
  if (fd < 0) return -1;
  int n = -1;
  if (lseek(fd, static_cast<off_t>(off), SEEK_SET) == static_cast<off_t>(off)) {
    n = static_cast<int>(read(fd, out, want));
  }
  close(fd);
  return n;
}

// The web UI files must be mounted. Fills `files` (excluding fw.lsig) with
// STREAMING readers (each re-opens its file per read) and `lsig` with the
// fw.lsig bytes.
// Returns true iff fw.lsig was present. Streaming, not whole-file buffering, is
// deliberate: a ~44 KB contiguous vector resize can fail under heap
// fragmentation (WiFi + BLE + AsyncWebServer all resident) and abort() under
// -fno-exceptions, a boot-time crash loop. Re-opening per 4 KB read is slow
// but holds one file open at a time, and only runs once at boot / once
// post-OTA.
//
// The walk and the readers use POSIX calls and open no stdio FILE. A second
// FILE open at once allocates a newlib glue block that is never freed, which
// at boot pins a hole in the largest free block.
bool enumerateManifest(std::vector<lamp::firmware::FsManifestFile>& files,
                       std::vector<uint8_t>& lsig) {
  const char* const mount = webapp::kUiFsBasePath;
  char path[ESP_VFS_PATH_MAX + 1 + CONFIG_SPIFFS_OBJ_NAME_LEN];
  if (std::snprintf(path, sizeof(path), "%s/", mount) >=
      static_cast<int>(sizeof(path))) {
    return false;
  }
  const std::unique_ptr<DIR, int (*)(DIR*)> dir(opendir(path), &closedir);
  if (!dir) return false;
  bool haveLsig = false;
  while (const dirent* entry = readdir(dir.get())) {
    if (entry->d_type != DT_REG && entry->d_type != DT_DIR) continue;
    const int len =
        std::snprintf(path, sizeof(path), "%s/%s", mount, entry->d_name);
    if (len < 0 || len >= static_cast<int>(sizeof(path))) return false;
    struct stat st;
    if (stat(path, &st) != 0) continue;
    // Canonical name: the basename, so it matches sign_fs.py's flat basenames
    // (the host/device agreement hinge).
    const std::string name = pathToFileName(entry->d_name);
    const size_t sz = static_cast<size_t>(st.st_size);
    // A real UI asset can't be empty or exceed the partition; skip ghosts.
    if (name.empty() || sz == 0 || sz > kMaxAssetBytes) continue;
    if (name == lamp::firmware::kFsSigName) {
      // Only a kFsSigLen file is ever usable; reading any other size into RAM
      // (up to kMaxAssetBytes, from an image not yet verified) buys nothing.
      haveLsig = true;
      lsig.clear();
      if (sz != lamp::firmware::kFsSigLen) continue;
      lsig.resize(sz);
      if (readAt(path, 0, sz, lsig.data()) != static_cast<int>(sz)) {
        return false;
      }
      continue;
    }
    const std::string filePath = std::string(mount) + "/" + name;
    lamp::firmware::FsManifestFile mf;
    mf.name = name;
    mf.contentLen = sz;
    mf.read = [filePath](size_t off, size_t want, uint8_t* out) -> int {
      return readAt(filePath.c_str(), off, want, out);
    };
    files.push_back(std::move(mf));
  }
  return haveLsig;
}

// An unverified partition is never read for a digest, so it is never
// advertised or offered.
void computeLocalDigest() {
  s_local.invalidate();
  if (s_unverified.isSet()) return;
  const DigestPassMount mount;
  if (!mount.mounted()) return;
  std::vector<lamp::firmware::FsManifestFile> files;
  std::vector<uint8_t> lsig;
  if (!enumerateManifest(files, lsig)) return;
  const uint8_t* signature = nullptr;
  uint32_t version = 0;
  if (lsig.size() == lamp::firmware::kFsSigLen) {
    const uint8_t* v = lsig.data() + lamp::firmware::kFsSigVersionOffset;
    version = static_cast<uint32_t>(v[0]) | (static_cast<uint32_t>(v[1]) << 8) |
              (static_cast<uint32_t>(v[2]) << 16) |
              (static_cast<uint32_t>(v[3]) << 24);
    signature = lsig.data() + lamp::firmware::kFsSigSignatureOffset;
  }
  uint8_t digest[32];
  const bool haveDigest = lamp::firmware::computeFsManifestDigest(files, digest);
  s_local.load(haveDigest ? digest : nullptr, signature, version);
}

const void* fsPartition() { return static_cast<const void*>(s_spiffsPart); }

// Erases the whole spiffs partition.
bool wipeSpiffs() {
  size_t failedOff = 0;
  const bool ok = s_spiffsPart &&
                  lamp::eraseOtaRegion(s_spiffsPart, s_spiffsPart->size,
                                       &failedOff) == ESP_OK;
#ifdef LAMP_DEBUG
  Serial.printf("[fs_ota] wipe %s (off=%u)\n", ok ? "ok" : "FAILED",
                (unsigned)failedOff);
#endif
  return ok;
}

void unmountUiFiles() { SPIFFS.end(); }

// The receiver's last step before erasing: a mounted SPIFFS would corrupt on
// raw writes, and the web server must not serve the partition mid-write.
bool fsBeginWrite() {
  return lamp::firmware::beginFsWrite(s_unverified, s_local, &unmountUiFiles);
}

bool fsShouldAccept(uint32_t offerVersion, const uint8_t* offerDigestPrefix) {
  // Don't overwrite the UI partition out from under a client mid-serve. An idle
  // boot-window AP doesn't block; the transfer tears the SoftAP down for coex.
  if (webapp::hasClient()) return false;
  // Version-coupled: only an FS image stamped with the running firmware
  // version, and only if its content differs from the local image.
  if (offerVersion != lamp::FIRMWARE_VERSION) return false;
  const uint8_t* local = s_local.digestPrefix();
  if (!local) return true;  // no local image → take anything at this version
  return std::memcmp(offerDigestPrefix, local, lp::FW_SHA256_PREFIX_LEN) != 0;
}

lp::FwResultStatus fsVerify(const void* /*partition*/, uint32_t expectedVersion,
                            const uint8_t* offerDigest) {
  // The receiver already wrote the spiffs partition raw; verify the LOGICAL
  // contents (raw bytes carry per-lamp metadata) through a digest-pass mount.
  // The web server's SPIFFS object stays unmounted from beginWrite until
  // publish, so it never serves this mount.
  std::optional<DigestPassMount> pass;
  pass.emplace();
  lamp::firmware::FsWrittenImage image;
  image.mounted = pass->mounted();
  if (image.mounted) image.listed = enumerateManifest(image.files, image.lsig);
  const lp::FwResultStatus rc = lamp::firmware::fsVerifyFiles(
      image, offerDigest, expectedVersion, s_unverified,
      [&pass] {
        pass.reset();
        webapp::remountUiFiles();
      },
      [&pass] {
        pass.reset();
        return wipeSpiffs();
      });
#ifdef LAMP_DEBUG
  Serial.printf("[fs_ota] written verdict=%s rc=%u\n",
                rc == lp::FwResultStatus::Success ? "ok" : "fail", (unsigned)rc);
#endif
  return rc;
}

// Post-verify, no reboot: refresh the local digest so HELLO advertises the new
// fingerprint (peers observe convergence).
void fsFinalize() {
  computeLocalDigest();
#ifdef LAMP_DEBUG
  Serial.printf("[fs_ota] applied (no reboot); digestReady=%d\n",
                (int)s_local.hasDigest());
#endif
}

bool fsLengthAndDigest(uint32_t* outLen, uint8_t outPrefix[8],
                       uint8_t outFullDigest[32], uint8_t outSignature[64]) {
  return s_spiffsPart &&
         s_local.snapshotForOffer(s_spiffsPart->size, outLen, outPrefix,
                                  outFullDigest, outSignature);
}

// For the FS receiver: is the firmware OTA path busy?
bool firmwarePathBusy() {
  return (s_fwRecv && s_fwRecv->isInProgress()) ||
         (s_fwDist && s_fwDist->isInProgress());
}

const lamp::FsReceiverHooks kRecvHooks = {
    /*partition=*/   &fsPartition,
    /*beginWrite=*/  &fsBeginWrite,
    /*shouldAccept=*/&fsShouldAccept,
    /*verify=*/      &fsVerify,
    /*finalize=*/    &fsFinalize,
    /*acceptType=*/  lp::MSG_FS_ACCEPT,
    /*reqType=*/     lp::MSG_FS_REQ,
    /*resultType=*/  lp::MSG_FS_RESULT,
};
const lamp::FsDistributorHooks kDistHooks = {
    /*partition=*/      &fsPartition,
    /*lengthAndDigest=*/&fsLengthAndDigest,
    /*offerType=*/      lp::MSG_FS_OFFER,
    /*chunkType=*/      lp::MSG_FS_CHUNK,
    /*doneType=*/       lp::MSG_FS_DONE,
};

}  // namespace

bool fsPathBusy() {
  return s_fsReceiver.isInProgress() || s_fsDistributor.isInProgress();
}

bool fsReceiving() { return s_fsReceiver.isInProgress(); }

lamp::firmware::FsUnverifiedFlag& unverifiedFlag() { return s_unverified; }

void begin(lamp::FirmwareTransport* meshTransport,
           lamp::FirmwareReceiver* fwReceiver,
           lamp::FirmwareDistributor* fwDistributor) {
  s_fwRecv = fwReceiver;
  s_fwDist = fwDistributor;

  s_spiffsPart = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  if (!s_spiffsPart) {
#ifdef LAMP_DEBUG
    Serial.println("[fs_ota] no spiffs partition — disabled");
#endif
    return;
  }

  // A receive that never verified (abort, reboot or power loss mid-write) left
  // the flag set: wipe its bytes before anything mounts them.
  lamp::firmware::fsBootCheck(s_unverified, &wipeSpiffs);

  // Compute the local image digest BEFORE the distributor begins (its hook
  // reads it to advertise the OFFER fingerprint).
  computeLocalDigest();

  s_fsReceiver.setFsHooks(&kRecvHooks);
  s_fsReceiver.setBusyGuard(&firmwarePathBusy);
  s_fsReceiver.begin(meshTransport);

  s_fsDistributor.setFsHooks(&kDistHooks);
  s_fsDistributor.begin(meshTransport);

  // The firmware receiver must also decline while an FS OTA is mid-flow.
  if (fwReceiver) fwReceiver->setBusyGuard(&fsPathBusy);

#ifdef LAMP_DEBUG
  Serial.printf("[fs_ota] online; spiffs=%uB digestReady=%d\n",
                (unsigned)s_spiffsPart->size, (int)s_local.hasDigest());
#endif
}

void tick(uint32_t nowMs) {
  s_fsReceiver.tick(nowMs);
  s_fsDistributor.tick(nowMs);
}

const uint8_t* localDigestPrefix() { return s_local.digestPrefix(); }

bool needsFs() {
  // FS-capable (partition present) but no valid local digest → SPIFFS
  // unmountable / empty. The offer a peer sends is version-coupled to its own
  // running firmware, and this lamp runs that same version, so no extra gate is
  // needed. A digest-having lamp advertises via FS_STATE instead.
  return s_spiffsPart && !s_local.hasDigest();
}

void considerPeer(const uint8_t peerMac[6], uint32_t peerFwVersion,
                  uint8_t peerProtocolVersion, uint32_t nowMs,
                  const char* peerFwChannel, const uint8_t* peerFsDigest,
                  bool peerHasFsDigest, bool peerNeedsFs, bool peerLinkHeld) {
  // A peer with no digest and no need-FS flag is legacy / FS-disabled → skip.
  // A need-FS peer (empty/unmountable FS) has no digest to compare, so it takes
  // the offer unconditionally below.
  if (!peerHasFsDigest && !peerNeedsFs) return;
  // Offer only a verified image whose fw.lsig version is the running firmware's
  // and which is the one the distributor cached at begin. A lamp firmware-OTA'd
  // to vN whose SPIFFS is still the stale vN-1 image must not push it (the
  // OFFER advertises the firmware version, so a peer can't tell the content is
  // stale until verify, by which point it has already overwritten its good
  // image). Keeps FS distribution directional. An image received after begin
  // would stream under the cached digest, and the receiver would wipe it.
  if (!s_local.offerable(lamp::FIRMWARE_VERSION)) return;
  // Version coupling: the peer must be running this firmware version.
  if (peerFwVersion != lamp::FIRMWARE_VERSION) return;
  // A need-FS peer has no digest to compare; it always wants the image. A peer
  // with a digest that already matches ours needs nothing.
  if (peerHasFsDigest && std::memcmp(peerFsDigest, s_local.digestPrefix(),
                                     lp::FW_SHA256_PREFIX_LEN) == 0) {
    return;
  }
  // Don't distribute while any OTA (FS or firmware) is mid-flow. A station on
  // the web UI holds the whole offer scan (OtaOfferBusy::webClient).
  if (firmwarePathBusy() || s_fsReceiver.isInProgress()) return;
  s_fsDistributor.considerPeerForOta(peerMac, peerFwVersion,
                                     peerProtocolVersion, nowMs, peerFwChannel,
                                     /*peerMaxChunk=*/0, peerLinkHeld);
}

void handleControl(const lamp::PendingFirmwareControl& ctrl) {
  // The FS receiver reuses handleControlOnLoop, which discriminates on
  // MSG_FW_OFFER / MSG_FW_DONE. Map the FS msgType to its firmware twin; the
  // outbound responses still carry MSG_FS_* via the receiver's fsHooks_.
  lamp::PendingFirmwareControl mapped = ctrl;
  if (ctrl.msgType == lp::MSG_FS_OFFER) {
    mapped.msgType = lp::MSG_FW_OFFER;
  } else if (ctrl.msgType == lp::MSG_FS_DONE) {
    mapped.msgType = lp::MSG_FW_DONE;
  } else {
    return;
  }
  s_fsReceiver.handleControlOnLoop(mapped);
}

void onChunk(const lp::ParsedFwChunk& c) {
  s_fsReceiver.handleChunkOnRecvTask(c, lamp::FirmwareTransportKind::EspNow, 0);
}
void onAccept(const lp::ParsedFwAccept& a) { s_fsDistributor.onAcceptOnRecvTask(a); }
void onReq(const lp::ParsedFwReq& r)       { s_fsDistributor.onReqOnRecvTask(r); }
void onResult(const lp::ParsedFwResult& r) { s_fsDistributor.onResultOnRecvTask(r); }

}  // namespace fs_ota

#else

namespace fs_ota {
// No OTA path runs on the native build; the firmware start gate still links this.
bool fsPathBusy() { return false; }
}  // namespace fs_ota

#endif  // ARDUINO || ESP_PLATFORM
