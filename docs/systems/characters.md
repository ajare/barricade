# Characters

SIM-010 (M1 — Core simulation) establishes the initial runtime
representation of characters: where they are, what kind they are, and the
controlled operations that move them (see [CONTEXT.md](../../CONTEXT.md)
for the Character and Agent terms). The design proposal is
[sim-010-character-runtime-state.md](../proposals/sim-010-character-runtime-state.md).

## The idea

A **character** is an entity (SIM-002 scope rule: characters, threats and
world objects are entt entities). Its runtime state is inert data — two
components:

- **`AgentState`** — the shared location state of every agent: the room it
  occupies (`RoomId`) and its world-space position (`Vec2`). Characters
  now, threats from SIM-039.
- **`CharacterState`** — the character-specific composition: a reference
  to the immutable definition (`AgentDefinitionId`) plus the composed
  `AgentState`.

Identity is **not** a field: the entity token minted by `EntityRegistry`
is the identity, and the components attach to it through the documented
`enttRegistry()` seam. There is no second source of truth to drift.

## Definitions: the AgentCatalog

Character *types* are authored data, never entities:

- **`CharacterDefinition`** — immutable value: a diagnostic `name`
  (describes the type, not the instance; duplicates allowed) and a
  deliberately empty `CharacterProperties` placeholder (the named home for
  SIM-030 attributes, SIM-031 personality, …).
- **`AgentCatalog`** — owned by `WorldState` (`world.catalog()`), the
  character-side analogue of the `Blueprint` for rooms. `add<Def>` moves
  the definition in and issues an `AgentDefinitionId` from 1; `get<Def>`
  answers `nullptr` on unknown id **or type mismatch**; the store only
  grows this milestone.

Storage is a `std::variant` over the concrete definition types, so the sum
stays type-safe. SIM-010 ships one alternative; SIM-039 adds
`ThreatDefinition` to the same catalog — agent-level plumbing,
character-level type, no `AgentDefinition` base class (composition over
inheritance, per the plan's principles).

## The definition/runtime split

Runtime state stores the definition **by id, by value** — never definition
data, never a pointer into the catalog:

```
CharacterId ──registry──▶ entity ──component──▶ CharacterState
                                                 ├─ agent.room / agent.position  ← mutable, per instance
                                                 └─ definition (id)              ← immutable, shared
                                                       │
                                         AgentCatalog.get<CharacterDefinition>(id)
                                                       ▼
                                             { name, properties }   ← authored once, many characters
```

Two characters spawned from one definition share one catalog entry and
have independent runtime state. Destroying a character removes its
component; the catalog entry is untouched — definitions outlive instances.
Mutating runtime state can never touch the definition, and there is no
synchronisation obligation between the two: the invariant is structural.

## Location model

`AgentState::position` is a **global world-space** `Vec2` (SIM-001: metres,
float precision) — the environment is one shared coordinate plane (adjacent
rooms reference the same walls; doors are authored against ring geometry).
No per-room coordinate frame exists, and cross-room movement (SIM-012),
perception distances (SIM-013) and geometry queries all need one space.
Room association is the *semantic* layer over the same space: navigation
and same-room perception are room-granular (SIM-011/013); exact location
is coordinate-granular.

The invariant tying the two fields together:

> `pointInPolygon(position, room.vertices())` holds at all times.

Strict-interior semantics (SIM-001/008): a point on a wall, on a vertex,
outside the ring, or non-finite is **not** inside. Every write path
validates room and position **together** and updates both atomically or
not at all — the fields cannot disagree silently.

## Controlled operations

State types are inert; behaviour lives in free functions taking
`WorldState&` (SIM-003 access contract — `WorldState` is a data container,
not an orchestrator):

| Operation | Behaviour |
|---|---|
| `spawnCharacter(world, defId, room, pos, out)` | Validate-first: definition exists, room registered, position strictly inside. **Only then** `EntityRegistry::create()` + `emplace<CharacterState>`. A failed spawn mints no entity, fires no event, leaks no slot; `out` untouched. Returns `CharacterId` (explicit upcast of the identical raw token). |
| `setLocation(world, id, room, pos)` | The only mutation path for `AgentState`. Same validation (definition irrelevant); atomic swap on success, nothing on failure. Rejects invalid/stale/foreign tokens and live entities without a `CharacterState` (kind confusion is rejected by the component check). |
| `findCharacter(world, id)` | The `CharacterState`, or `nullptr` for invalid/stale/foreign/garbage tokens and non-characters — the `EntityRegistry::valid` safety posture; never throws, never UB. |
| `findAgent(world, id)` | Cross-kind read for systems that treat characters and threats alike (SIM-013): resolves a character's composed `AgentState`, or a standalone `AgentState` component for future agent kinds. |

The `definition` field is immutable for life: an agent's kind does not
change mid-simulation, and no API exposes it for mutation.

## Obligations on later tickets

- **SIM-012 (movement)** must move agents through `setLocation` (or uphold
  the containment invariant itself) — recorded in the proposal so the
  obligation is on record. **Discharged**: movement writes positions
  exclusively through `setLocation`
  ([movement.md](movement.md)).
- **SIM-039 (threats)** adds `ThreatDefinition` to the catalog variant,
  `ThreatState` beside `CharacterState`, and `spawnThreat` beside
  `spawnCharacter` — sharing the id domain, catalog and `AgentState`.
- **SIM-030/031/032** fill `CharacterProperties` with validated content;
  a `tryCreate`-style validation factory becomes worth adding then (the
  name-plus-empty-struct present has nothing to validate).

## Determinism

The catalog is a `std::map` keyed by issued id: ascending issuance, ordered
iteration, no hash order and no pointer values. Spawning is a pure function
of (catalog, blueprint, arguments): the same operation sequence on two
worlds yields identical ids and state (pinned by
`tests/test_characters.cpp`).

## Boundaries

- No movement progress, path segments or interruption state **in this
  module** — SIM-012's `MovementState` component carries them beside
  `CharacterState` ([movement.md](movement.md)); `AgentState` itself
  stays location-only.
- No goals, knowledge or perception — SIM-013/014/017+.
- No location-change events published **by this module**: `EntityCreated`/
  `EntityDestroyed` already flow through the lifecycle bridge (SIM-005);
  `CharacterMoved`/`CharacterEnteredRoom` wait in the catalogue for their
  publisher — SIM-012's movement system is it
  ([movement.md](movement.md)).
- No per-instance naming, no definition removal, no definition mutation.

## References

- Proposal: [sim-010-character-runtime-state.md](../proposals/sim-010-character-runtime-state.md)
- Ticket: [#10 — SIM-010](https://github.com/ajare/barricade/issues/10)
- Code: `include/barricade/world/character.hpp`, `src/world/character.cpp`
- Tests: `tests/test_characters.cpp` (tag `[character]`)
- Precedents: [entity-system.md](entity-system.md) (identity and the
  seam), [doors.md](doors.md) (the definition/runtime split pattern),
  [rooms.md](rooms.md) (validate-once definitions)