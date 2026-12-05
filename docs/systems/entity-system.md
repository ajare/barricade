# Entity system

SIM-002 (M0 — Architecture and foundations) establishes entity identity on
top of the vendored [entt](https://github.com/skypjack/entt) ECS library
(v4.0.0, MIT, `third_party/entt/`).

## Scope rule

entt entities are used **only for characters, threats and world objects**.
Rooms, doors, the navigation graph and environment definitions are **not
entities** — they are explicit data structures (see SIM-008/SIM-009 tickets).

## Architecture

`EntityRegistry` (`include/barricade/core/entity_registry.hpp`,
`src/core/entity_registry.cpp`) is the single authority for entity identity:
creation, destruction, lookup and lifecycle observation. It owns an
`entt::registry`; nothing else in the codebase creates, destroys or resolves
entity identity.

The registry is **identity only** — no components, payloads or type tags.
State-owning systems attach entt components through the documented
`enttRegistry()` seam (guardrail: identity operations never route through
it; systems receive the registry via `WorldState`, SIM-003 — see
[world-state.md](world-state.md)).

## ID scheme and the SIM-001 bridge

entt's packed **generational handles** are the scheme: `entt::entity` is a
32-bit value (20-bit index + 12-bit version), and `entt::registry::valid`
checks the version — so destroyed handles never resolve again and slot reuse
can never alias an old handle to a new entity. This is structural, not
conventional.

SIM-001's typed ids (`EntityId`, `CharacterId`, `ThreatId`) are unchanged:
they remain opaque `uint64` tokens, and the registry stores entt's packed
handle in the low 32 bits. The SIM-001 invalid sentinel (`uint64` max) can
never collide with a real handle. `RoomId`, `ObjectiveId` and `ActionId` are
unrelated to entt and stay plain typed ids.

**Subtype relationships:** `CharacterId` and `ThreatId` implicitly convert
to `EntityId` (a character/threat *is* an entity). This is static
polymorphism via `IdUpcastTraits` — zero-cost type reinterpretation, no
registry involvement. The reverse direction does not compile. See
[core-types.md](../types/core-types.md#entity-ids-and-the-registry-sim-002).

Tokens are forgeable (`EntityId(5)` compiles); every registry operation
rejects unissued, foreign or garbage tokens safely.

## API

| Member | Behaviour |
|---|---|
| `create()` | New entity; returns a live token; fires `onEntityCreated` |
| `destroy(id)` | `kOk` + `onEntityDestroyed` if live; `kFailure` otherwise (no state change, no callbacks) |
| `valid(id)` | True iff the token resolves to a live entity; safe for every input |
| `aliveCount()` | Number of alive entities |
| `addObserver` / `removeObserver` | Lifecycle observers, notified in registration order (synchronous) |
| `enttRegistry()` | Controlled seam for component storage (SIM-003+) |

## Validity: two notions

- `EntityId::valid()` (SIM-001): "not the invalid sentinel" — says nothing
  about liveness.
- `EntityRegistry::valid(id)`: "resolves to a live entity" — false for
  every non-live token (invalid, stale, never-issued, foreign, garbage),
  with no UB. A "was allocated once" (`stale()`) distinction is deliberately
  not provided: entt does not expose ever-existed information, and safe
  detection is what the ticket requires.

## Limits and determinism

- ~1M live entities (20-bit index); slot version wraps after 4096 reuses
  (12-bit version) — both accepted and documented in the header.
- entt is single-threaded with no internal randomness: same operation
  sequence ⇒ same state.
- **Iteration order is deterministic but history-dependent.** Code that
  needs an order must sort explicitly (e.g. by token); never assume creation
  order. This obligation carries into SIM-016's reproducibility criterion.

## References

- Ticket: [#2 — SIM-002](https://github.com/ajare/barricade/issues/2)
- Proposal: `docs/proposals/sim-002-entity-registry.md`
- Tests: `tests/test_entity_registry.cpp`
- Vendored library: `third_party/entt/` (see `VERSION`, `MANIFEST.sha256`)