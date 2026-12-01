# ADR 0002: Firmware OTA over the ESP-NOW mesh

Each lamp offers its own running, ed25519-signed image to nearby peers on an
older version of the same `{type}-{channel}`, one peer per session, so the fleet
updates itself with no server or WiFi and an unsigned image never boots. The
receiver erases the whole image region before it accepts, so the chunk path
only writes: a flash erase stalls both cores for 50 to 750 ms, and erasing while
receiving overflowed the ESP-NOW receive queue. The sender spaces chunks 30 ms
apart (`kStreamingChunkSpacingMs`), a sender-only setting: faster spacing gained
little speed and showed LED flicker during OTA. Mechanism:
[`docs/dev/networking.md`](../dev/networking.md) (Firmware-distribution
messages), `components/firmware/`, and the bench pass in
[`qa/ota.md`](../../qa/ota.md).

## Considered options

- HTTP OTA from a server: rejected, since a venue may have no WiFi.
- The wisp as sole distributor: rejected as a single point; the wisp is
  USB-flash only.
- Pipelined pre-erase during the stream: tried and reverted after a signature
  verify regression. There is no free core during an erase (ADR 0003).
- NAK bitmap or fountain-coded recovery: deferred. The contiguous-range
  `MSG_FW_REQ` over-asks on scattered loss, but at 30 ms spacing OTA is a
  background process and the cost does not show.
