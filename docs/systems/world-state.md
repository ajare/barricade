# World state

SIM-003 (M0 — Architecture and foundations) establishes `WorldState`: the
single authoritative owner of simulation state and the one root every system
reaches state through.

## The idea

All authoritative simulation state lives inside one object, the `WorldState`.
Nothing else holds a copy, and there are no global or singleton state
holders. A system that needs state receives the world as a parameter; it
never owns it. When the world is destroyed, so is everything in it — there
is no state that outlives its world.

## Ownership

One owner per state category, each held **by value** inside the world:

| State category | Owner |
|---|---|
| Entity identity (characters, threats, world objects) | `EntityRegistry` (SIM-002) |
| Entity component state (position, health, …) | entt storages on registry entities, via the `enttRegistry()` seam |
| Authored environment (room and door definitions, room ids) | `Blueprint` (SIM-009) |
| Environment runtime (walls, room/door runtime forms, the navigation graph) | `Environment`, compiled from the `Blueprint` |
| Typed events (the queue and the subscription table) | `EventBus` (SIM-005) |
| Random streams (the master seed and every stream's generator state) | `RandomService` (SIM-006) |
| Simulation time | the world's own `SimTimePoint` |
| Decision diagnostics (the per-agent record rings) | `DiagnosticsStore` (SIM-029) |

Two consequences of the SIM-002 scope rule shape this table:

- **World objects are entities**, so they need no separate store — their
  identity and state live in the registry and its components like any other
  entity's.
- **Rooms and doors are not entities.** They belong to the environment
  owner, an explicit data structure that is deliberately empty in SIM-003.
  Its only job right now is to pin the ownership decision: SIM-008 (room
  definitions) and SIM-009 (doors + the Blueprint/Environment split, see
  [blueprint-compilation.md](blueprint-compilation.md)) added members
  *here*, never inventing a second environment owner.

## Access contract

- A system's entry point takes `WorldState&` — or `const WorldState&` for a
  read-only phase — **as a parameter**. Systems are stateless or own only
  their own scratch data.
- Reads go through the const accessors; writes go through the owning
  category's accessor (`entities()`, `events()`, `random()`, `advance()`).
  There is no "mutate anything" handle.
- Component state is attached and read through the existing SIM-002 seam:
  `world.entities().enttRegistry()`. `WorldState` adds no second seam.
- Who invokes systems, and in what order, is the scheduler's business
  (SIM-004 — see [scheduler.md](scheduler.md)). SIM-003 only guarantees the
  state is reachable and unambiguously owned.

## Time

The world starts at the epoch and only moves forward, via `advance()`:
positive deltas advance time, zero is a no-op, negative deltas are rejected
(`kFailure`, no change) — simulation time never runs backwards. (A delta
so large it would overflow the duration range is rejected the same way;
practically unreachable, but the guarantee holds for every input.) In
production the sole advancer is the SIM-004 scheduler (by convention —
see [scheduler.md](scheduler.md)); tests advance
the world directly, which is also how test worlds get built: construct an
empty `WorldState`, populate it through `entities()`, advance it, inspect it.
No renderer or external I/O is involved. Since SIM-007 tests usually do
this through the `SimHarness` fixture — see
[test-harness.md](test-harness.md).

## Boundaries

- **Layering:** `world` depends only on `core` (ids, time, status,
  registry); nothing in `core` depends on `world`. The dependency graph is
  acyclic by construction, and future systems only ever depend downward.
- **No UI:** the world layer contains no rendering, windowing, input or
  asset types. The simulation model is independent of any representation.
- **Single instance:** `WorldState` is non-copyable and non-movable —
  entity tokens and component references are only meaningful within one
  world. Two worlds are fully independent; a token from one is safely
  rejected as garbage by the other.

## References

- Ticket: [#3 — SIM-003](https://github.com/ajare/barricade/issues/3)
- Proposal: `docs/proposals/sim-003-world-state.md`
- Tests: `tests/test_world_state.cpp`
- Related: [scheduler.md](scheduler.md) (SIM-004),
  [event-system.md](event-system.md) (SIM-005),
  [randomness.md](randomness.md) (SIM-006),
  [entity-system.md](entity-system.md) (SIM-002),
  [core-types.md](../types/core-types.md) (SIM-001)
