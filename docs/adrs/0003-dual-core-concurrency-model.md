# ADR 0003: Dual-core concurrency model (Core 0 radio, Core 1 loop)

Core 0 runs the radio receive path (ESP-NOW callbacks, frame parsing, the OTA
chunk write) and never blocks; Core 1 runs the render loop and every multi-step
state machine; shared state crosses through typed single-slot handoffs, tight
spinlocks and an acquire/release published-handle gate on the OTA partition. A
blocked receive path drops frames silently, and the ESP32's weak cross-core
ordering makes a plain shared flag unsafe. Mechanism:
[`docs/dev/lamp-framework.md`](../dev/lamp-framework.md) (Lifecycle: Core 0 vs
Core 1) and the comments on `publishedOtaHandle_`, `writesInFlight_` and
`eraseMux_` in `components/firmware/firmware_receiver.hpp`.

## Considered options

- Single core: rejected, since a large OTA would starve rendering.
- One mutex over all shared state: rejected, since it invites holding a lock
  across flash or mesh I/O, which stalls the radio.
- A task per subsystem with queues: rejected as more machinery than the
  sharing needs.
- Erasing flash on the other core: impossible, since an erase disables cache
  and interrupts on both cores (ADR 0002).
