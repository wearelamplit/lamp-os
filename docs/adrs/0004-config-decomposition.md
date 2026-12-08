# ADR 0004: Config decomposition: model, codec, store, façade

`Config` is split into pure model structs (`config_types.hpp`), a pure JSON
codec (`ConfigCodec`), a `DispositionStore`, a `ConfigStore` interface whose one
production implementation `NvsConfigStore` is the only `Preferences` user, and
`Config` as the façade that keeps the policy (debounce, hash dedup, the section
cache). The parse and migration logic is where a subtle bug drives the wrong
hardware, and with NVS inside the class the native suite could not test it.
`ConfigStore` is an interface because the in-memory test fake is a real second
implementation and it inverts the dependency on NVS, so it is not speculative
generality ([`docs/dev/code-smells.md`](../dev/code-smells.md)).

## Considered options

- A concrete store with no interface: rejected, since it loses the test seam
  that motivated the split.
- A big-bang rewrite: rejected for a validated boot and persistence path; the
  split landed step by step behind the façade.
