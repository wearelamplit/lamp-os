#pragma once

#include <cstddef>
#include <cstdint>

#include <lampos/protocol/header.hpp>

// Shared-key authentication for frames that make a lamp act: MSG_EVENT,
// MSG_COMMAND and the wisp-to-lamp family. An 8-byte HMAC-SHA256 tag rides as
// a fixed trailer after every other byte. The key is baked in at build time
// from LAMP_COMMAND_KEY_HEX (a GitHub secret / local signed-build key) and is
// absent from dev builds, so firmware built from source without the key can
// join the mesh but cannot forge a tag.
//
// It is not real secrecy: secure boot is off and the signed binary is public,
// so a determined reverser can extract the key. It stops firmware built from
// source without the key. See docs/dev/networking.md.

namespace lamp_protocol { namespace command_auth {

constexpr size_t TAG_SIZE = AUTH_TAG_SIZE;

// Load the key from 64 hex chars. A null or malformed string leaves the
// module keyless and returns false.
bool loadKeyHex(const char* hex);

// Load this build's LAMP_COMMAND_KEY_HEX, or stay keyless when the build has
// none. Inline here so the define is read in the firmware's own source, where
// the build hook's CPPDEFINES land, whatever reaches library builds. Call it
// once at boot, before the receive callback registers or any send runs: the
// key is read without a lock afterwards. Returns enabled().
static inline bool initFromBuild() {
#ifdef LAMP_COMMAND_KEY_HEX
  return loadKeyHex(LAMP_COMMAND_KEY_HEX);
#else
  return loadKeyHex(nullptr);
#endif
}

// True when a key is loaded. Keyless builds run permissive (see verify).
bool enabled();

// Append TAG_SIZE bytes at buf[bodyLen]: HMAC-SHA256(key, buf[0..bodyLen))[:8]
// when keyed, else zeros (frame stays a uniform size so keyless peers parse
// it). Returns bodyLen + TAG_SIZE, or 0 when there is no body, bufCap can't
// hold the tag, or a keyed HMAC fails: the caller drops the frame, so a keyed
// build never sends a zero or missing tag.
size_t appendTag(uint8_t* buf, size_t bodyLen, size_t bufCap);

// Verify tag[0..TAG_SIZE) against HMAC-SHA256(key, body[0..bodyLen))[:8].
// Keyless builds return true (can't verify -> accept, for bench/dev). Keyed
// builds return true only on a constant-time match.
bool verify(const uint8_t* body, size_t bodyLen, const uint8_t* tag);

// The verdict on a frame whose last TAG_SIZE bytes are its tag. A keyless
// build verifies every frame and keeps its whole length as the body. A keyed
// build verifies a frame only when the tag matches every byte before it, and
// then the body excludes the tag; an unverified frame keeps its whole length.
struct TaggedFrame {
  bool verified;
  size_t bodyLen;
};
TaggedFrame checkTaggedFrame(const uint8_t* frame, size_t len);

// Test seam: a native test can't exercise keyed and keyless paths from one
// compile-time LAMP_COMMAND_KEY_HEX, so load/clear the key at runtime.
void loadKeyForTest(const uint8_t key[32]);
void clearKeyForTest();

}}  // namespace lamp_protocol::command_auth
