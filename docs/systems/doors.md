# Doors

SIM-009 (M1 — Core simulation) adds doors: openings through a shared wall
that connect two rooms and carry a state governing whether the connection
may be traversed (see [CONTEXT.md](../../CONTEXT.md) for the Door term).
Doors live on the SIM-009 edit/runtime split — see
[blueprint-compilation.md](blueprint-compilation.md) for the Blueprint /
Environment division and the compile pipeline.

## The idea

A **door** is an opening through a wall that connects two rooms. It exists
only where two rooms share a wall, and its one mutable fact is its status:
whether the connection may currently be traversed. Doors are **not
entities** (SIM-002 scope rule) and have **no id domain**: a door is
addressed by its authoring coordinates — the room it was authored against,
the edge index of that room's vertex ring, and the position `t ∈ [0, 1]`
along that edge.

## Authoring: DoorDefinition

Doors are authored on the blueprint side:
`Blueprint::addDoor(room, edgeIndex, t, width)` validates everything once:

- the room exists and the edge index is in range;
- `t` lies in `[0, 1]` (NaN rejected);
- `width` is positive and finite;
- no other door on the same edge within `kGeometryEpsilon` of this `t` —
  runtime queries match `t` with that tolerance, so two doors closer than
  it would be indistinguishable (the authoring coordinate triple *is* the
  door's identity, and the two notions of "same door" must agree);
- the edge is **shared**: some other room's ring contains an edge collinear
  with and overlapping it by more than a point. A door on an exterior edge
  has nothing to connect and is rejected; two exterior edges merely meeting
  at a corner do not count as shared.

Sharing is an **edge-level** property: on a partially-shared (T-junction)
edge a door is accepted anywhere along the edge, including positions
outside the overlap itself. Position-level refinement is a deliberate
follow-up beyond SIM-009.

A definition that exists is a valid author input; compile never
re-validates.

## Resolving: DoorRuntime

`Environment::compile` rebuilds every door from its definition:

- the authored point `a + t·(b − a)` (edge endpoints `a`, `b`) is matched
  to the wall subsegment containing it — the wall the door sits on — and
  the runtime door records that wall's index plus the position `wallT`
  along it;
- the authoring coordinates are copied verbatim, so the door stays
  addressable across recompiles;
- the status starts at `DoorStatus::kClosed`.

Because shared boundaries collapse to single walls at compile time
(see blueprint-compilation.md), a door's wall is the same wall both rooms
reference — there is no second copy of the boundary for the door to
disagree with.

## Status and passability

```mermaid
stateDiagram-v2
    [*] --> kClosed: compile
    kClosed --> kOpen: openDoor
    kOpen --> kClosed: closeDoor
    note right of kClosed: kLocked / kBroken / kDestroyed exist\nbut have no operations yet
```

| Status      | Passable | Meaning for now              |
| ----------- | -------- | ---------------------------- |
| `kOpen`     | yes      | traversable                  |
| `kClosed`   | no       | blocks traversal             |
| `kLocked`   | no       | reserved for lock mechanics  |
| `kBroken`   | yes      | no longer seals the opening  |
| `kDestroyed`| yes      | the doorway is gone          |

Passability is **derived from the status**, never stored separately:
`statusAllowsPassage(status)` is the single source of truth, so
`isPassable` can never disagree with the door's state.

The state machine is deliberately minimal:

- `openDoor`: `kClosed → kOpen`; re-opening an open door is a successful
  no-op; any other status (or an unknown coordinate) fails with no state
  change.
- `closeDoor`: the mirror image.
- `kLocked`, `kBroken`, `kDestroyed` are reachable in the vocabulary but
  have no transitions yet — the states exist so future lock/damage tickets
  need no migration.

Queries are fail-safe: unknown coordinates (wrong room, wrong edge, `t`
outside tolerance) mean *no door* — impassable, no status, mutations fail.
Note that a door is addressed by **its authoring coordinates only**: a door
authored from room A's edge is not addressable from room B's edge, even
though both rooms reference the same wall. Authoring both sides creates two
doors, which is legitimate (two definitions, one wall).

## Compile lifecycle

Compiling **resets every door status to `kClosed`**: runtime state is
derived, not persisted. Authoring happens before play, not during it.
Doors are the **single source of connectivity**: SIM-011 removed the former
`exits` store and builds the navigation graph from doors (see
[navigation.md](navigation.md)), which is what makes *room connections and
door state cannot silently diverge* trivially true — there is only one
source.

## Determinism

Door definitions keep blueprint insertion order, and `doorsRuntime()`
follows it. Identical blueprints compile to identical runtime state,
including when a shared boundary is authored from either side or in either
winding. No hash order, no pointer values.

## Boundaries

- **No door events**: door transitions remain event-bus-silent — nothing
  publishes or subscribes door changes. SIM-048 added an acoustic
  consumer, not an event: the executor's completion of a successful
  `kOpenDoor`/`kCloseDoor` emits a `kDoor` sound through the sound module
  (a consumer of door state, not a door event —
  [sound.md](sound.md)). Door *state* is also the acoustic topology: the
  live `DoorStatus` sets the crossing penalty for sound propagation.
- **No locks, keys or damage**: the statuses exist; the operations do not.
- **No physical traversal**: SIM-009 provides `isPassable` as the query
  surface. SIM-011 consumes doors for navigation *planning* — weighted
  routes whose cost policy treats a closed door as passable-at-cost
  (base + 1) and a locked door as impassable (see
  [navigation.md](navigation.md)); physical traversal is SIM-012's movement
  system, which opens closed doors at crossings and restores their state
  ([movement.md](movement.md)).
- **No door removal** in M1: the blueprint grows; a removed doorway is
  modelled as `kDestroyed` when the mechanics ticket arrives.

## References

- Ticket: [#9 — SIM-009](https://github.com/ajare/barricade/issues/9)
- Proposal: `docs/proposals/sim-009-world-objects-and-doors.md`
- Tests: `tests/test_doors.cpp` (tag `[door]`)
- Related: [blueprint-compilation.md](blueprint-compilation.md) (the
  edit/runtime split), [rooms.md](rooms.md) (rooms, environment
  ownership), [navigation.md](navigation.md) (SIM-011 routing through
  doors), [sound.md](sound.md) (SIM-048 — door state as the acoustic
  crossing penalty),
  [world-state.md](world-state.md) (SIM-003 ownership),
  [entity-system.md](entity-system.md) (SIM-002 scope rule),
  `CONTEXT.md` (Door glossary)