// Runs the lamp's own LSIG verifier, image-length discovery and the
// distributor's boot self-check over an image file, for
// test_image_descriptor.py. Built on the host against the lamp's
// native-test include path (the mbedtls SHA-256 stub). The ed25519 call is
// recorded and printed instead of checked: the Python test verifies each
// recorded (signature, message) pair against the test key.
//
// Usage: legacy_verify_harness <image> <partition-size>
// The image is padded with 0xFF to the partition size for discovery, the way
// an erased OTA slot holds it.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace lamp { namespace firmware {
namespace {
std::vector<std::vector<uint8_t>> g_sigs, g_msgs;
}
int test_crypto_sign_ed25519_verify_detached(const unsigned char* sig,
                                             const unsigned char* m,
                                             unsigned long long mlen,
                                             const unsigned char*) {
  g_sigs.emplace_back(sig, sig + 64);
  g_msgs.emplace_back(m, m + mlen);
  return 0;
}
}}  // namespace lamp::firmware

#include "components/firmware/discover_image_length.cpp"
#include "components/firmware/firmware_signature.cpp"

namespace lf = lamp::firmware;

static void hex(const char* key, const uint8_t* p, size_t n) {
  std::printf("%s=", key);
  for (size_t i = 0; i < n; ++i) std::printf("%02x", p[i]);
  std::printf("\n");
}

static lf::FirmwareByteReader readerOver(const std::vector<uint8_t>& v) {
  return [&v](size_t off, size_t want, uint8_t* out) -> int {
    if (off + want > v.size()) return -1;
    for (size_t i = 0; i < want; ++i) out[i] = v[off + i];
    return static_cast<int>(want);
  };
}

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  std::FILE* f = std::fopen(argv[1], "rb");
  if (!f) return 2;
  std::vector<uint8_t> image;
  for (int c; (c = std::fgetc(f)) != EOF;) image.push_back(static_cast<uint8_t>(c));
  std::fclose(f);

  const char* channel = nullptr;
  uint32_t version = 0;
  uint8_t digest[32] = {0};
  const bool ok = lf::verifySignedFirmware(readerOver(image), image.size(),
                                           &channel, &version, digest);
  std::printf("verify=%d\n", ok ? 1 : 0);
  if (ok) {
    std::printf("channel=%s\nversion=%u\n", channel, version);
    hex("digest", digest, 32);
  }

  std::vector<uint8_t> partition(image);
  partition.resize(std::strtoul(argv[2], nullptr, 0), 0xFF);
  uint32_t discovered = 0;
  const bool found = lf::discoverSignedImageLength(readerOver(partition),
                                                   partition.size(), &discovered);
  std::printf("discovered=%ld\n", found ? static_cast<long>(discovered) : -1L);

  // FirmwareDistributor::begin's self-check: hash the partition up to the
  // discovered footer (computeShaPrefixOnce), then verify the footer's
  // signature over that digest.
  if (found) {
    const uint32_t footerStart = discovered - lf::kLsigFooterLen;
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, partition.data(), footerStart);
    uint8_t running[32];
    mbedtls_sha256_finish(&ctx, running);
    mbedtls_sha256_free(&ctx);
    const bool self = lf::verifyFirmwareDigestSignature(
        running, partition.data() + footerStart + lf::kLsigSignatureOffset);
    std::printf("selfcheck=%d\n", self ? 1 : 0);
  }

  for (size_t i = 0; i < lf::g_sigs.size(); ++i) {
    hex("call_sig", lf::g_sigs[i].data(), 64);
    hex("call_msg", lf::g_msgs[i].data(), lf::g_msgs[i].size());
  }
  return 0;
}
