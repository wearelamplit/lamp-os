#pragma once

#include <cstddef>
#include <cstdint>

namespace wisp {

class WispRoster;

// Build a whole MSG_WISP_STATE frame into `buf`: the roster's painted claims
// as they show at `nowMs`, with their W plane and TLV trailer (its count byte
// and any drift fade records), when `painting`; no entries otherwise (lamps
// find themselves absent and ease home). The command-key tag ends every frame.
// `bufLen` of ESPNOW_V2_FRAME_MAX holds any frame. Returns the frame length, 0
// on a build or tag failure: the caller drops the frame.
size_t buildStateFrame(WispRoster& roster, uint8_t* buf, size_t bufLen,
                       uint16_t seq, const uint8_t srcMac[6],
                       uint8_t brightness, uint32_t driftRateMs,
                       uint8_t presenceFlags, bool painting, uint32_t nowMs);

}  // namespace wisp
