#include "fleet/wisp_roster.hpp"
#include "wire/lamp_protocol.hpp"

#include "fleet/freertos_shim.hpp"

#include <climits>
#include <cstring>

#include <lampos/clock.hpp>
#include <lampos/command_auth.hpp>

#include "paint/drift.hpp"
#include "status/status_ring.hpp"

namespace wisp {

namespace {
inline SemaphoreHandle_t asHandle(void* m) {
  return reinterpret_cast<SemaphoreHandle_t>(m);
}

// Packed wire entry size; mirrors WISP_CLAIM_ENTRY_SIZE in lamp_protocol.
constexpr size_t kEntryBytes = 6 + 1;
}  // namespace

static_assert(WISP_ROSTER_MAX_PEER_ENTRIES ==
                  lamp_protocol::kMaxWispClaimEntries,
              "peer claim storage must match the wire frame cap");

WispRoster::WispRoster() {
  mutex_ = xSemaphoreCreateMutex();
}

WispRoster::~WispRoster() {
  if (mutex_) {
    vSemaphoreDelete(asHandle(mutex_));
    mutex_ = nullptr;
  }
}

void WispRoster::setSelfMac(const uint8_t mac[6]) {
  if (xSemaphoreTake(asHandle(mutex_), portMAX_DELAY) != pdTRUE) return;
  std::memcpy(selfMac_, mac, 6);
  selfMacSet_ = true;
  xSemaphoreGive(asHandle(mutex_));
}

void WispRoster::recordPeerClaimFrame(const uint8_t* data, size_t len,
                                      uint32_t nowMs) {
  const lamp_protocol::command_auth::TaggedFrame tagged =
      lamp_protocol::command_auth::checkTaggedFrame(data, len);
  if (!tagged.verified) return;
  lamp_protocol::ParsedWispClaim wc;
  if (!lamp_protocol::parseWispClaim(data, tagged.bodyLen, wc)) return;
  recordPeerClaim(wc.sourceMac, wc.entries, wc.count, nowMs);
}

void WispRoster::recordPeerClaim(const uint8_t peerWispMac[6],
                                 const uint8_t* entries, uint8_t count,
                                 uint32_t nowMs) {
  // Bounded take, runs on the WiFi recv task. Drop on contention; the
  // wisp's broadcast cadence (2 s) gives 5× retries before peer aging
  // treats the wisp as silent.
  if (xSemaphoreTake(asHandle(mutex_), pdMS_TO_TICKS(2)) != pdTRUE) return;

  // Ignore self-broadcasts. Wisps don't hear their own ESP-NOW frames, but
  // the check guards against a gossip-relay loopback.
  if (selfMacSet_ && std::memcmp(peerWispMac, selfMac_, 6) == 0) {
    xSemaphoreGive(asHandle(mutex_));
    return;
  }

  size_t idx = findPeerLocked(peerWispMac);
  if (idx == peerCount_) {
    if (peerCount_ < WISP_ROSTER_MAX_PEERS) {
      idx = peerCount_++;
    } else {
      // Evict the peer seen longest ago; it's the most likely to have gone
      // silent, and the next prune would drop it anyway.
      uint32_t oldestAge = lampos::msSince(nowMs, peers_[0].lastSeenMs);
      idx = 0;
      for (size_t i = 1; i < peerCount_; ++i) {
        const uint32_t age = lampos::msSince(nowMs, peers_[i].lastSeenMs);
        if (age > oldestAge) {
          oldestAge = age;
          idx = i;
        }
      }
    }
    std::memcpy(peers_[idx].mac, peerWispMac, 6);
  }

  peers_[idx].lastSeenMs = nowMs;
  const uint8_t clamped = count > WISP_ROSTER_MAX_PEER_ENTRIES
                              ? WISP_ROSTER_MAX_PEER_ENTRIES
                              : count;
  peers_[idx].count = clamped;
  for (uint8_t i = 0; i < clamped; ++i) {
    const uint8_t* src = entries + i * kEntryBytes;
    std::memcpy(peers_[idx].entries[i].lampMac, src, 6);
    peers_[idx].entries[i].rssi = static_cast<int8_t>(src[6]);
  }

  xSemaphoreGive(asHandle(mutex_));
}

void WispRoster::recomputeClaims(const LampObservation* observations,
                                 size_t count, uint32_t nowMs) {
  if (xSemaphoreTake(asHandle(mutex_), portMAX_DELAY) != pdTRUE) return;

  // Aging first: any peer silent for > WISP_ROSTER_PEER_AGE_MS gets
  // dropped from the shared view. This makes failover implicit. When
  // a peer goes offline, its entries vanish and the survivor's claim
  // logic naturally adopts the orphans on the next tick.
  prunePeersLocked(nowMs);

  // Build a fresh own-claim set rather than mutating ownClaims_ in place.
  // The iteration order over `observations` differs from the existing
  // ownClaims_ order, and the previous ownership must be remembered for
  // hysteresis.
  OwnClaim* next = nextClaims_;
  size_t   nextCount = 0;

  // Carries prior paint and any drift fade forward; a fresh claim starts
  // unpainted. A finished fade is retired so its start stamp can't read as
  // recent again one millis() wrap later.
  auto appendClaim = [&](const LampObservation& o, size_t prevIdx) {
    OwnClaim& c = next[nextCount++];
    c = prevIdx != ownCount_ ? ownClaims_[prevIdx] : OwnClaim{};
    std::memcpy(c.lampMac, o.mac, 6);
    c.rssi = o.rssi;
    if (c.fadeMs != 0 && lampos::msSince(nowMs, c.fadeStartMs) >= c.fadeMs) {
      c.fadeMs = 0;
    }
  };

  const size_t cap = count > WISP_ROSTER_MAX_LAMPS
                         ? WISP_ROSTER_MAX_LAMPS
                         : count;
  for (size_t i = 0; i < cap; ++i) {
    const LampObservation& obs = observations[i];
    const size_t prevIdx = findOwnLocked(obs.mac);
    const bool weClaimedLast = prevIdx != ownCount_;
    if (obs.rssi == INT8_MIN && !weClaimedLast) continue;

    uint8_t bestPeerMac[6] = {0};
    const int8_t bestPeerRssi = bestPeerRssiLocked(obs.mac, bestPeerMac);

    // A held claim whose direct signal aged out yields to any peer that hears
    // the lamp directly, and is advertised without a signal.
    if (obs.rssi == INT8_MIN) {
      if (bestPeerRssi == INT8_MIN) appendClaim(obs, prevIdx);
      continue;
    }

    // No peer claims this lamp → claim it unconditionally.
    if (bestPeerRssi == INT8_MIN) {
      appendClaim(obs, prevIdx);
      continue;
    }

    const int advantage = static_cast<int>(obs.rssi) -
                          static_cast<int>(bestPeerRssi);

    if (advantage >= WISP_ROSTER_HYSTERESIS_DB) {
      appendClaim(obs, prevIdx);
      continue;
    }

    if (advantage <= -WISP_ROSTER_HYSTERESIS_DB) {
      // Strictly further → don't claim it.
      continue;
    }

    // Within the ±5 dB hysteresis band. Stickiness rule: whoever
    // claimed it last tick keeps it. If both this wisp AND a peer are
    // currently claiming it (simultaneous-claim window from packet
    // loss), the lower MAC wins.
    if (weClaimedLast) {
      // Defend the claim unless the peer is also claiming AND has the
      // lower MAC.
      if (selfWinsTiebreakLocked(bestPeerMac)) {
        appendClaim(obs, prevIdx);
      }
      // else: peer's MAC is lower and within hysteresis → yield.
      continue;
    }
    // This wisp did NOT claim it last tick; a peer did. Hysteresis keeps
    // the current owner; no claim here.
  }

  // Commit.
  std::memcpy(ownClaims_, next, sizeof(OwnClaim) * nextCount);
  ownCount_ = nextCount;

  xSemaphoreGive(asHandle(mutex_));
}

bool WispRoster::claims(const uint8_t lampMac[6]) const {
  if (xSemaphoreTake(asHandle(mutex_), pdMS_TO_TICKS(2)) != pdTRUE) {
    // Contention default: claim it. False would silently mute a
    // lamp's paint; missing the filter on contention is safer than
    // missing the paint.
    return true;
  }
  const bool result = const_cast<WispRoster*>(this)->findOwnLocked(lampMac) !=
                      ownCount_;
  xSemaphoreGive(asHandle(mutex_));
  return result;
}

size_t WispRoster::snapshotClaimsForBroadcast(uint8_t* outBuf,
                                              size_t outCapacity) {
  if (!outBuf) return 0;
  if (xSemaphoreTake(asHandle(mutex_), portMAX_DELAY) != pdTRUE) return 0;
  const size_t byBuf = outCapacity / kEntryBytes;
  const size_t n = ownCount_ < byBuf ? ownCount_ : byBuf;
  for (size_t i = 0; i < n; ++i) {
    uint8_t* dst = outBuf + i * kEntryBytes;
    std::memcpy(dst, ownClaims_[i].lampMac, 6);
    dst[6] = static_cast<uint8_t>(ownClaims_[i].rssi);
  }
  xSemaphoreGive(asHandle(mutex_));
  return n;
}

void WispRoster::OwnClaim::shownAt(uint32_t nowMs, uint8_t outBase[4],
                                   uint8_t outShade[4]) const {
  const uint8_t weight =
      driftFadeWeight(lampos::msSince(nowMs, fadeStartMs), fadeMs);
  lerpRing(fromBase, base, outBase, 4, weight);
  lerpRing(fromShade, shade, outShade, 4, weight);
}

uint32_t WispRoster::OwnClaim::fadeLeftMs(uint32_t nowMs) const {
  if (fadeMs == 0) return 0;
  const uint32_t elapsed = lampos::msSince(nowMs, fadeStartMs);
  return elapsed < fadeMs ? fadeMs - elapsed : 0;
}

void WispRoster::setLampPaint(const uint8_t mac[6], const uint8_t base[4],
                              const uint8_t shade[4]) {
  setLampDrift(mac, base, shade, /*nowMs=*/0, /*fadeMs=*/0);
}

void WispRoster::setLampDrift(const uint8_t mac[6], const uint8_t base[4],
                              const uint8_t shade[4], uint32_t nowMs,
                              uint32_t fadeMs) {
  if (xSemaphoreTake(asHandle(mutex_), portMAX_DELAY) != pdTRUE) return;
  const size_t idx = findOwnLocked(mac);
  if (idx != ownCount_) {
    OwnClaim& c = ownClaims_[idx];
    if (c.painted && fadeMs != 0) {
      uint8_t shownBase[4];
      uint8_t shownShade[4];
      c.shownAt(nowMs, shownBase, shownShade);
      std::memcpy(c.fromBase,  shownBase,  4);
      std::memcpy(c.fromShade, shownShade, 4);
      c.fadeStartMs = nowMs;
      c.fadeMs = fadeMs;
    } else {
      c.fadeMs = 0;
    }
    std::memcpy(c.base,  base,  4);
    std::memcpy(c.shade, shade, 4);
    c.painted = true;
  }
  xSemaphoreGive(asHandle(mutex_));
}

size_t WispRoster::snapshotStateForBroadcast(uint8_t* out, size_t cap,
                                             uint8_t* w, size_t wCap,
                                             uint32_t nowMs,
                                             DriftFadeRecords* fades) {
  if (!out || !w) return 0;
  if (xSemaphoreTake(asHandle(mutex_), portMAX_DELAY) != pdTRUE) return 0;
  constexpr size_t kStateEntry = lamp_protocol::WISP_STATE_ENTRY_SIZE;
  constexpr size_t kStateW = lamp_protocol::WISP_STATE_W_SIZE;
  size_t maxEntries = lamp_protocol::WISP_STATE_MAX_ENTRIES;
  if (cap / kStateEntry < maxEntries) maxEntries = cap / kStateEntry;
  if (wCap / kStateW < maxEntries) maxEntries = wCap / kStateW;
  size_t out_i = 0;
  uint8_t claimOf[lamp_protocol::WISP_STATE_MAX_ENTRIES];
  size_t fading = 0;
  for (size_t i = 0; i < ownCount_ && out_i < maxEntries; ++i) {
    const OwnClaim& c = ownClaims_[i];
    if (!c.painted) continue;
    uint8_t base[4];
    uint8_t shade[4];
    c.shownAt(nowMs, base, shade);
    uint8_t* dst = out + out_i * kStateEntry;
    std::memcpy(dst,     c.lampMac, 6);
    std::memcpy(dst + 6, base,      3);
    std::memcpy(dst + 9, shade,     3);
    w[out_i * kStateW]     = base[3];
    w[out_i * kStateW + 1] = shade[3];
    claimOf[out_i] = static_cast<uint8_t>(i);
    if (c.fadeLeftMs(nowMs) != 0) ++fading;
    ++out_i;
  }
  if (fades) {
    fades->count = 0;
    fades->partial = false;
    if (fading > 0 && fades->buf) {
      packDriftFadesLocked(*fades, claimOf, out_i, fading, nowMs);
    }
  }
  xSemaphoreGive(asHandle(mutex_));
  return out_i;
}

void WispRoster::packDriftFadesLocked(DriftFadeRecords& fades,
                                      const uint8_t* claimOf, size_t entries,
                                      size_t fading, uint32_t nowMs) {
  constexpr size_t kRecord = lamp_protocol::WISP_STATE_DRIFT_FADE_RECORD_SIZE;
  bool partial = false;
  size_t send =
      lamp_protocol::wispStateDriftFadeRecordsToSend(entries, fading, partial);
  if (send > fades.cap / kRecord) {
    send = fades.cap / kRecord;
    partial = true;
  }
  const size_t start = partial ? fadeCursor_ % entries : 0;
  size_t last = start;
  for (size_t step = 0; step < entries && fades.count < send; ++step) {
    const size_t e = (start + step) % entries;
    const OwnClaim& c = ownClaims_[claimOf[e]];
    const uint32_t leftMs = c.fadeLeftMs(nowMs);
    if (leftMs == 0) continue;
    uint32_t leftDs =
        (leftMs + lamp_protocol::WISP_STATE_DRIFT_FADE_LEFT_UNIT_MS - 1) /
        lamp_protocol::WISP_STATE_DRIFT_FADE_LEFT_UNIT_MS;
    if (leftDs > UINT16_MAX) leftDs = UINT16_MAX;
    uint8_t* r = fades.buf + fades.count * kRecord;
    r[0] = static_cast<uint8_t>(e);
    std::memcpy(r + 1, c.base, 4);
    std::memcpy(r + 5, c.shade, 4);
    r[9] = static_cast<uint8_t>(leftDs & 0xFF);
    r[10] = static_cast<uint8_t>(leftDs >> 8);
    ++fades.count;
    last = e;
  }
  fades.partial = partial;
  if (partial) fadeCursor_ = (last + 1) % entries;
}

size_t WispRoster::claimedCount() const {
  if (xSemaphoreTake(asHandle(mutex_), portMAX_DELAY) != pdTRUE) return 0;
  const size_t n = ownCount_;
  xSemaphoreGive(asHandle(mutex_));
  return n;
}

size_t WispRoster::peerCount() const {
  if (xSemaphoreTake(asHandle(mutex_), portMAX_DELAY) != pdTRUE) return 0;
  const size_t n = peerCount_;
  xSemaphoreGive(asHandle(mutex_));
  return n;
}

void WispRoster::prunePeersLocked(uint32_t nowMs) {
  for (size_t i = 0; i < peerCount_; ) {
    if (lampos::msSince(nowMs, peers_[i].lastSeenMs) > WISP_ROSTER_PEER_AGE_MS) {
      // Swap-with-back-and-pop.
      if (i != peerCount_ - 1) {
        peers_[i] = peers_[peerCount_ - 1];
      }
      peerCount_--;
      continue;
    }
    i++;
  }
}

size_t WispRoster::findPeerLocked(const uint8_t mac[6]) const {
  for (size_t i = 0; i < peerCount_; ++i) {
    if (std::memcmp(peers_[i].mac, mac, 6) == 0) return i;
  }
  return peerCount_;
}

size_t WispRoster::findOwnLocked(const uint8_t mac[6]) const {
  for (size_t i = 0; i < ownCount_; ++i) {
    if (std::memcmp(ownClaims_[i].lampMac, mac, 6) == 0) return i;
  }
  return ownCount_;
}

int8_t WispRoster::bestPeerRssiLocked(const uint8_t lampMac[6],
                                      uint8_t peerWispMacOut[6]) const {
  int8_t best = INT8_MIN;
  for (size_t p = 0; p < peerCount_; ++p) {
    const PeerWisp& peer = peers_[p];
    for (uint8_t e = 0; e < peer.count; ++e) {
      if (std::memcmp(peer.entries[e].lampMac, lampMac, 6) != 0) continue;
      const int8_t r = peer.entries[e].rssi;
      if (r != INT8_MIN && r > best) {
        best = r;
        std::memcpy(peerWispMacOut, peer.mac, 6);
      }
      break;  // a peer has at most one entry per lamp
    }
  }
  return best;
}

bool WispRoster::selfWinsTiebreakLocked(const uint8_t peerMac[6]) const {
  if (!selfMacSet_) return false;
  // Lexicographic byte comparison. Lower MAC wins.
  return std::memcmp(selfMac_, peerMac, 6) < 0;
}

}  // namespace wisp
