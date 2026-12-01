# Architecture Decision Records

One file per decision that is hard to reverse, surprising without context and a
real trade-off, numbered `NNNN-short-title.md`: the context, the decision and
why, in a few sentences, plus the considered options someone would suggest
again. Mechanism lives in [`docs/dev/`](../dev/README.md) and the code; an ADR
points at it. A changed decision gets a new record naming the dropped approach,
and the old one is deleted.

| # | Title |
|---|---|
| [0001](0001-esp-now-mesh-networking.md) | ESP-NOW broadcast mesh for lamp-to-lamp networking |
| [0002](0002-ota-over-mesh.md) | Firmware OTA over the ESP-NOW mesh |
| [0003](0003-dual-core-concurrency-model.md) | Dual-core concurrency model (Core 0 radio, Core 1 loop) |
| [0004](0004-config-decomposition.md) | Config decomposition: model, codec, store, façade |

Not yet written, and the likeliest to be broken by accident: protocol
versioning (the emit/receive range and TLV-first), firmware signing with the
`{type}-{channel}` OTA gate, the frozen BLE GATT layout, and the variant
architecture (injected `HwConfig`). The first three are stated as lock-ins in
[`CLAUDE.md`](../../CLAUDE.md).
