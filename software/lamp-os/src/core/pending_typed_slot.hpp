#pragma once

// PendingTypedSlot<T> is a single-slot zero-allocation post/drain for POD
// payloads. Mirrors PendingJsonSlot's discipline (mux-guarded write,
// single-slot semantics, newest writer wins) but takes a copyable typed
// payload instead of a byte buffer.
//
// Used by transient override + wisp-hello ingest paths:
//   - MeshLink::handleRecv (WiFi recv task / Core 0) posts a T, or fills
//     one in place through postWith. Under portMUX it only copies, with no
//     heap; any decode runs before the post.
//   - The loop task on Core 1 drains the typed payload via drain() and
//     dispatches into the override / wisp-cache modules.
//
// Contract:
//   - post(mux, src) : copies src into payload under portMUX, sets valid.
//                      Always returns true (the bounds check is on T
//                      itself, which is required to be sized at compile
//                      time). Newest writer wins.
//   - postWith(mux, fill): as post, but fill(payload) writes the payload in
//                      place under portMUX, so the poster needs no staging
//                      copy of T. fill runs with interrupts off on this core,
//                      so it must be a bounded copy that never blocks, logs
//                      or allocates. payload holds the previous post's bytes on
//                      entry.
//   - drain(mux, out): if valid, copies payload into out, clears valid,
//                      returns true. If not valid, returns false without
//                      touching out.
//
// T MUST be trivially copyable so the memcpy semantics are well-defined
// across the portMUX boundary. It isn't static_asserted here so this
// template stays usable from the native test rig where TestMux replaces
// portMUX_TYPE; the production wire-payload types (PendingOverrideBrightness,
// PendingWispHello, etc.) are all POD-by-construction.

#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <portmacro.h>
#endif

namespace lamp {

template <typename T>
struct PendingTypedSlot {
  bool valid = false;
  T payload{};

  bool post(portMUX_TYPE& mux, const T& src) {
    return postWith(mux, [&src](T& dst) { dst = src; });
  }

  template <typename Fill>
  bool postWith(portMUX_TYPE& mux, Fill&& fill) {
    portENTER_CRITICAL(&mux);
#ifdef LAMP_DEBUG
    const bool overwriting = valid;
#endif
    fill(payload);
    valid = true;
    portEXIT_CRITICAL(&mux);
#ifdef LAMP_DEBUG
    // Overwrite diagnostic: fires when a new post() lands on a still-valid
    // slot (the pending event is lost). sizeof(T) discriminates which slot
    // without a per-slot tag parameter.
    if (overwriting) {
      Serial.printf("[slot.overwrite] size=%u\n", (unsigned)sizeof(T));
    }
#endif
    return true;
  }

  bool drain(portMUX_TYPE& mux, T& out) {
    if (!valid) return false;
    portENTER_CRITICAL(&mux);
    out = payload;
    valid = false;
    portEXIT_CRITICAL(&mux);
    return true;
  }
};

}  // namespace lamp
