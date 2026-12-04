#include "components/network/mesh/wisp_gate.hpp"

#include <cstring>

#include <lampos/clock.hpp>
#include <lampos/command_auth.hpp>
#include <lampos/protocol/control_op.hpp>
#include <lampos/protocol/override.hpp>
#include <lampos/protocol/wisp.hpp>

#include "components/network/mesh/proximity.hpp"

namespace lamp {

namespace lp = lamp_protocol;

namespace {

WispRelay relayFor(uint8_t msgType, const uint8_t srcMac[6],
                   const uint8_t sourceMac[6]) {
  switch (msgType) {
    case lp::MSG_WISP_HELLO:
    case lp::MSG_WISP_PALETTE:
      return isDirectHello(srcMac, sourceMac) ? WispRelay::OneHop
                                              : WispRelay::None;
    case lp::MSG_CONTROL_OP:
      return WispRelay::Gossip;
    default:
      return WispRelay::None;
  }
}

// An unverified copy dedups under its own key, so it never takes the entry a
// verified copy of the same frame needs.
static_assert((lp::MSG_WISP_HELLO | lp::MSG_WISP_CLAIM | lp::MSG_WISP_PALETTE |
               lp::MSG_WISP_STATE | lp::MSG_OVERRIDE_BRIGHTNESS |
               lp::MSG_CONTROL_OP) < lp::kReservedMsgTypeHighBit,
              "a gated type with the high bit set dedups both verdicts as one");
uint8_t dedupKey(uint8_t msgType, bool verified) {
  return verified ? msgType
                  : static_cast<uint8_t>(msgType | lp::kReservedMsgTypeHighBit);
}

template <size_t N, typename Parsed>
WispVerdict judge(lp::DedupRing<N>& ring,
                  bool (*parse)(const uint8_t*, size_t, Parsed&),
                  uint8_t msgType, const uint8_t srcMac[6],
                  const uint8_t* data, size_t len, uint32_t nowMs) {
  WispVerdict v;
  const lp::command_auth::TaggedFrame tagged =
      lp::command_auth::checkTaggedFrame(data, len);
  v.bodyLen = tagged.bodyLen;
  Parsed p;
  if (!parse(data, v.bodyLen, p)) {
    v.action = WispAction::Drop;
    return v;
  }
  std::memcpy(v.sourceMac, p.sourceMac, 6);
  v.seq = p.seq;
  if (!ring.record(v.sourceMac, dedupKey(msgType, tagged.verified), v.seq,
                   nowMs)) {
    v.action = WispAction::Duplicate;
    return v;
  }
  v.relay = relayFor(msgType, srcMac, v.sourceMac);
  v.action = tagged.verified ? WispAction::Apply : WispAction::RelayOnly;
  return v;
}

}  // namespace

WispVerdict WispGate::admit(uint8_t msgType, const uint8_t srcMac[6],
                            const uint8_t* data, size_t len, uint32_t nowMs) {
  WispVerdict v;
  switch (msgType) {
    case lp::MSG_WISP_HELLO:
      v = judge(wispHelloDedup_, lp::parseWispHello, msgType, srcMac, data,
                len, nowMs);
      break;
    case lp::MSG_WISP_CLAIM:
      v = judge(wispClaimDedup_, lp::parseWispClaim, msgType, srcMac, data,
                len, nowMs);
      break;
    case lp::MSG_WISP_PALETTE:
      v = judge(wispPaletteDedup_, lp::parseWispPalette, msgType, srcMac, data,
                len, nowMs);
      break;
    case lp::MSG_WISP_STATE:
      v = judge(wispStateDedup_, lp::parseWispState, msgType, srcMac, data,
                len, nowMs);
      break;
    case lp::MSG_OVERRIDE_BRIGHTNESS:
      v = judge(overrideBrightnessDedup_, lp::parseOverrideBrightness, msgType,
                srcMac, data, len, nowMs);
      break;
    case lp::MSG_CONTROL_OP:
      v = judge(controlOpDedup_, lp::parseControlOp, msgType, srcMac, data,
                len, nowMs);
      break;
    default:
      v.bodyLen = len;
      return v;
  }
  if (v.action == WispAction::RelayOnly) {
    v.logIgnored = takeIgnoredLog(v.sourceMac, nowMs);
  }
  return v;
}

void WispGate::recordSentControlOp(const uint8_t ownMac[6], uint16_t seq,
                                   uint32_t nowMs) {
  const bool echoVerifies = !lp::command_auth::enabled();
  controlOpDedup_.record(ownMac, dedupKey(lp::MSG_CONTROL_OP, echoVerifies),
                         seq, nowMs);
}

bool WispGate::takeIgnoredLog(const uint8_t mac[6], uint32_t nowMs) {
  if (anyIgnoredLog_ && lampos::msSince(nowMs, lastIgnoredLogMs_) < kIgnoredLogAnyMs) {
    return false;
  }
  IgnoredLog* slot = nullptr;
  for (IgnoredLog& e : ignoredLog_) {
    if (e.used && std::memcmp(e.mac, mac, 6) == 0) {
      if (lampos::msSince(nowMs, e.atMs) < kIgnoredLogPerMacMs) return false;
      slot = &e;
      break;
    }
  }
  if (!slot) {
    slot = &ignoredLog_[0];
    for (IgnoredLog& e : ignoredLog_) {
      if (!e.used) {
        slot = &e;
        break;
      }
      if (lampos::msSince(nowMs, e.atMs) > lampos::msSince(nowMs, slot->atMs)) {
        slot = &e;
      }
    }
  }
  std::memcpy(slot->mac, mac, 6);
  slot->atMs = nowMs;
  slot->used = true;
  lastIgnoredLogMs_ = nowMs;
  anyIgnoredLog_ = true;
  return true;
}

}  // namespace lamp
