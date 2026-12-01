# ADR 0001: ESP-NOW broadcast mesh for lamp-to-lamp networking

Lamps talk to each other over connectionless ESP-NOW broadcast with a custom
framed protocol, relaying only the message types that need reach past one hop
(deduped per type), because the fleet must work in a venue with no WiFi and no
hub, a lamp must join by powering on, and BLE already holds the app-control
role on the same radio. The costs are a 250-byte frame (firmware is chunked,
ADR 0002), no acknowledgement (reliable transfers bring their own recovery),
and a wire format frozen behind the receive-range version and the TLV-first
rule. Mechanism: [`docs/dev/networking.md`](../dev/networking.md).

## Considered options

- WiFi AP mesh (ESP-WIFI-MESH, painlessMesh): rejected as heavier (every node
  AP+STA), slower to join and worse for BLE coexistence, for routing a
  room-scale fleet does not need.
- BLE mesh: rejected for throughput too low for OTA and provisioning
  complexity.
- The wisp as hub or sole relay: rejected as a single point of failure. The
  wisp joins the mesh, but the fleet does not depend on it.
