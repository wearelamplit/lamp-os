#pragma once

// The wisp's frames as it sends them: the shared builder, then the command-key
// tag over every byte before it. Each returns the tagged length, or 0 when the
// body does not build or the tag cannot be written; the caller drops the frame.
// Each kTagged*Max sizes a send buffer for the largest such frame.

#include <cstddef>
#include <cstdint>

#include <lampos/command_auth.hpp>

#include "wire/lamp_protocol.hpp"

namespace wisp {

constexpr size_t kTaggedHelloMax =
    lamp_protocol::WISP_HELLO_MAX_SIZE + lamp_protocol::AUTH_TAG_SIZE;
constexpr size_t kTaggedClaimMax =
    lamp_protocol::WISP_CLAIM_MAX_SIZE + lamp_protocol::AUTH_TAG_SIZE;
constexpr size_t kTaggedPaletteMax =
    lamp_protocol::WISP_PALETTE_MAX_SIZE + lamp_protocol::AUTH_TAG_SIZE;
constexpr size_t kTaggedControlOpMax =
    lamp_protocol::CONTROL_MAX_SIZE + lamp_protocol::AUTH_TAG_SIZE;
constexpr size_t kTaggedBrightnessMax =
    lamp_protocol::OVERRIDE_BRIGHTNESS_FIXED_SIZE + lamp_protocol::AUTH_TAG_SIZE;

inline size_t buildTaggedHello(uint8_t* buf, size_t cap, uint16_t seq,
                               const uint8_t srcMac[6], uint32_t version,
                               uint8_t flags, const char* paletteIdPrefix,
                               size_t paletteIdPrefixLen) {
  return lamp_protocol::command_auth::appendTag(
      buf,
      lamp_protocol::buildWispHello(buf, cap, seq, srcMac, version, flags,
                                    paletteIdPrefix, paletteIdPrefixLen,
                                    nullptr, 0, 0),
      cap);
}

inline size_t buildTaggedClaim(uint8_t* buf, size_t cap, uint16_t seq,
                               const uint8_t srcMac[6], const uint8_t* entries,
                               size_t count) {
  return lamp_protocol::command_auth::appendTag(
      buf, lamp_protocol::buildWispClaim(buf, cap, seq, srcMac, entries, count),
      cap);
}

// A palette always carries its W plane, so the tag never reads as one.
inline size_t buildTaggedPalette(uint8_t* buf, size_t cap, uint16_t seq,
                                 const uint8_t srcMac[6], const uint8_t* rgb,
                                 const uint8_t* w, size_t count) {
  if (count > 0 && !w) return 0;
  return lamp_protocol::command_auth::appendTag(
      buf,
      lamp_protocol::buildWispPalette(buf, cap, seq, srcMac, rgb, w, count),
      cap);
}

inline size_t buildTaggedControlOp(uint8_t* buf, size_t cap, uint16_t seq,
                                   const uint8_t targetMac[6],
                                   const uint8_t srcMac[6],
                                   const uint8_t* payload, size_t payloadLen) {
  return lamp_protocol::command_auth::appendTag(
      buf,
      lamp_protocol::buildControlOp(buf, cap, seq, targetMac, srcMac, payload,
                                    payloadLen),
      cap);
}

inline size_t buildTaggedBrightness(uint8_t* buf, size_t cap, uint16_t seq,
                                    const uint8_t srcMac[6],
                                    const uint8_t targetMac[6],
                                    uint16_t fadeMs, uint8_t brightness) {
  return lamp_protocol::command_auth::appendTag(
      buf,
      lamp_protocol::buildOverrideBrightness(
          buf, cap, seq, srcMac, targetMac,
          lamp_protocol::OverrideSurface::BaseAndShade,
          lamp_protocol::OverrideSource::Wisp, fadeMs, brightness),
      cap);
}

}  // namespace wisp
