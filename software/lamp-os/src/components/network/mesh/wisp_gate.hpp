#pragma once

#include <cstddef>
#include <cstdint>

#include <lampos/protocol/dedup_ring.hpp>

namespace lamp {

// What MeshLink does with a received frame of a wisp-to-lamp type.
enum class WispAction : uint8_t {
  Pass,       // not a gated type, which MeshLink handles itself
  Drop,       // does not parse
  Duplicate,  // this copy was seen within the dedup window
  RelayOnly,  // relay per `relay`, act on nothing
  Apply,      // relay per `relay`, then act on data[0..bodyLen)
};

enum class WispRelay : uint8_t { None, OneHop, Gossip };

struct WispVerdict {
  WispAction action = WispAction::Pass;
  WispRelay relay = WispRelay::None;
  size_t bodyLen = 0;
  uint8_t sourceMac[6] = {};
  uint16_t seq = 0;
  // Print the rate-limited "[auth] wisp <mac> ignored" line for sourceMac.
  bool logIgnored = false;
};

// Decides, for every frame type a wisp uses to make a lamp act (HELLO, CLAIM,
// PALETTE, STATE, OVERRIDE_BRIGHTNESS, CONTROL_OP), whether this lamp relays
// it and whether it acts on it. A keyed lamp acts only on a frame whose
// command-key tag verifies, and relays every frame under its type's relay
// policy, verified or not. Dedup keys on the verdict, so a
// verified copy and an unverified copy of one (sourceMac, type, seq) are two
// entries. A keyless lamp verifies every frame. See docs/dev/networking.md.
//
// admit runs on the ESP-NOW receive task only. recordSentControlOp may run on
// any task.
class WispGate {
 public:
  // `srcMac` is the radio sender, `data`/`len` the whole received frame.
  WispVerdict admit(uint8_t msgType, const uint8_t srcMac[6],
                    const uint8_t* data, size_t len, uint32_t nowMs);

  // Records this lamp's own untagged CONTROL_OP so an echoed copy reads as
  // a duplicate.
  void recordSentControlOp(const uint8_t ownMac[6], uint16_t seq,
                           uint32_t nowMs);

  // The "ignored" line prints at most once per kIgnoredLogAnyMs overall. A
  // MAC still among the kIgnoredLogSlots most recent to print stays quiet for
  // kIgnoredLogPerMacMs; a new MAC displaces the one that printed longest ago.
  static constexpr uint32_t kIgnoredLogPerMacMs = 60000;
  static constexpr uint32_t kIgnoredLogAnyMs = 1000;
  static constexpr size_t kIgnoredLogSlots = 4;

 private:
  // Ring capacity follows each type's traffic.
  lamp_protocol::DedupRing<64> controlOpDedup_;
  lamp_protocol::DedupRing<32> wispHelloDedup_;
  lamp_protocol::DedupRing<16> wispClaimDedup_;
  lamp_protocol::DedupRing<32> wispPaletteDedup_;
  lamp_protocol::DedupRing<16> wispStateDedup_;
  lamp_protocol::DedupRing<16> overrideBrightnessDedup_;

  struct IgnoredLog {
    uint8_t mac[6];
    uint32_t atMs;
    bool used;
  };
  IgnoredLog ignoredLog_[kIgnoredLogSlots] = {};
  uint32_t lastIgnoredLogMs_ = 0;
  bool anyIgnoredLog_ = false;

  bool takeIgnoredLog(const uint8_t mac[6], uint32_t nowMs);
};

}  // namespace lamp
