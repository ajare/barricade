# Blueprint and compilation

SIM-009 (M1 — Core simulation) splits the environment into two owners:
the **Blueprint** holds the authored, edit-form data (room and door
definitions), and the **Environment** holds the runtime forms derived from
it (walls, room runtimes, door runtimes, the navigation graph). This doc explains
the split, the shapes on each side, and what `compile()` does.

## The idea: edit forms vs runtime forms

Every environment concept exists twice, once on each side of the split:

| Concept    | Edit form (Blueprint)        | Runtime form (Environment)      |
| ---------- | ---------------------------- | ------------------------------- |
| Room       | `RoomDefinition`             | `RoomRuntime`                   |
| Door       | `DoorDefinition`             | `DoorRuntime`                   |
| Wall       | — (not authored directly)    | `WallRuntime`                   |

- **Edit forms** are what authors write: vertex rings, door placements,
  widths. They are validated once at creation (`RoomDefinition::tryCreate`,
  `Blueprint::addDoor`) and **never mutated** afterwards. The blueprint
  only grows.
- **Runtime forms** are what systems read during the simulation: the
  built boundary as atomic walls, each room's boundary as wall references,
  each door's resolved placement and live status. They are **rebuilt from
  scratch on every compile** — the only mutable layer of the environment.

The split exists so nothing can go stale: when rooms or doors are added,
the caller recompiles, and every derived structure is regenerated from the
definitions. There is no incremental update path to keep in sync, and no
way for runtime state to contradict the authored inputs — the inputs *are*
the truth, and the runtime is a pure function of them.

Neither side is an entity: per the SIM-002 scope rule, rooms and doors are
explicit data structures. The `EntityRegistry` never sees them; entity
*instances* (characters, threats, objects) remain registry-backed and are
unrelated to this split.

## The Blueprint

`Blueprint` owns:

- the room store — a `std::map` keyed by issued `RoomId`, ascending;
- the door definitions — a vector in authoring (insertion) order;
- the id issuer — `addRoom` mints `RoomId`s from 1 upward, never the
  invalid sentinel.

`addDoor(room, edgeIndex, t, width)` validates everything once: known
room, in-range edge, `t ∈ [0, 1]`, positive finite width, no other door on
the same edge within `kGeometryEpsilon` of this `t`, and a **shared edge** —
another room's ring must
contain an edge collinear with and overlapping the authored one (a door on
an exterior edge connects nothing and is rejected). Sharing is an
**edge-level** property: on a partially-shared (T-junction) edge, a door is
accepted anywhere along the edge; position-level refinement is a deliberate
follow-up beyond SIM-009.

Doors have **no id**. Their identity is the authoring coordinate triple
(`room`, `edgeIndex`, `t`), which never changes once authored — that is
what keeps them addressable across recompiles.

## The Environment

`Environment` owns only runtime data:

- `walls()` — the atomic walls in a deterministic compile order; wall
  indices elsewhere refer into this list;
- `roomsRuntime()` — each compiled room's boundary as wall indices, in
  ring order;
- `doorsRuntime()` — the compiled doors in blueprint definition order;
- the navigation graph — a weighted, undirected graph of rooms and doors,
  **rebuilt on every compile** in the same locals-build-then-commit pass.
  Doors are the single source of connectivity: SIM-011 removed the former
  `connectRooms` / `exits` store and its pruning pass (see
  [navigation.md](navigation.md)).

Rooms and doors are **not entities** here either — the environment holds
no parallel object store.

## Compilation

`Environment::compile(const Blueprint&)` is the single writer of runtime
state, and the caller orchestrates the cycle explicitly:

```
mutate the blueprint  →  compile  →  read/query the runtime
```

The environment never observes blueprint mutations; until `compile` runs,
the runtime reflects the last compiled blueprint.

The pipeline, in order:

1. **Collect vertex positions.** Every vertex of every room, deduplicated
   within the 1e-6 geometric tolerance (`kGeometryEpsilon`). These are the
   only points walls may end at.
2. **Cut every room edge.** Each edge is cut at the projections of every
   vertex position lying on it (within tolerance, inside the edge's
   parameter range). Cut points are projections onto the edge line, so
   each emitted segment lies exactly on its source edge. Segments are
   emitted in ring order — rooms in `RoomId` order, edges in ring order,
   subsegments along the edge — which is what makes the whole pass
   deterministic.
3. **Merge shared boundaries.** Segments are canonicalized to one
   orientation (east, or north when vertical), sorted by endpoint
   coordinates, and near-identical segments within the tolerance collapse
   into a single wall. Two rooms sharing a boundary reference the *same*
   wall — door state cannot silently diverge from the room structure.
4. **Build room runtimes.** Each room's ring becomes its wall indices, in
   ring order; an edge cut into several walls appears as consecutive
   entries.
5. **Resolve doors.** Each door definition's authored point is matched to
   the wall subsegment containing it — in the source edge's parameter
   space, so no geometric round-trip error is introduced; the runtime door
   records the wall index, the position along that wall, and a fresh
   `DoorStatus::kClosed`.
6. **Build the navigation graph.** One edge per door (both directions),
   derived from the freshly compiled room and door runtimes; the graph is
   assembled in locals alongside the other runtime state (see
   [navigation.md](navigation.md)).
7. **Commit.** Everything is built in locals and move-assigned at the end
   (moves are no-throw), so an exception mid-compile — an allocation
   failure, say — leaves the previous runtime state fully intact.

Two consequences worth stating plainly:

- **Compile resets door statuses.** Runtime state is derived, not
  persisted: after a recompile every door is `kClosed` again. Authoring
  happens before play, not during it.
- **Compile is pure and deterministic.** The same blueprint always
  produces the same runtime state, byte for byte — no hash order, no
  pointer values, no dependence on when compilation was called.

## Guarantees at a glance

- **Validate-once**: a definition that exists is valid; compile treats
  them as invariants and contains no re-validation.
- **Strong guarantee** on `compile` (build-then-move); path queries
  (`findPath`) fail safe on invalid input (the only throw is `std::bad_alloc`
  on allocation failure).
- **Fail-safe queries**: unknown door coordinates are impassable; unknown
  ids return empty spans or `nullptr`/`nullopt`.
- **Determinism**: identical blueprints compile identically, including
  when a shared boundary is authored from either side or in either
  winding.

## Boundaries

- **No door events, no locks/keys, no physical traversal** in SIM-009:
  status mutation and passability queries only. SIM-011 consumes doors for
  navigation *planning* (weighted routes, see [navigation.md](navigation.md));
  physical traversal is SIM-012's movement system (see
  [movement.md](movement.md)).
- **No incremental compile**: a full rebuild per compile is deliberate at
  authored scale (rooms have tens of vertices); optimisation belongs to a
  profiling ticket, not to correctness.
- **No runtime room mutation** in M1: the blueprint grows, it does not
  edit.

## References

- Ticket: [#9 — SIM-009](https://github.com/ajare/barricade/issues/9)
- Proposal: `docs/proposals/sim-009-world-objects-and-doors.md`
- Tests: `tests/test_doors.cpp` (tag `[door]`),
  `tests/test_room_definitions.cpp` (tag `[room]`)
- Related: [doors.md](doors.md) (SIM-009 door layer),
  [rooms.md](rooms.md) (SIM-008 room store),
  [navigation.md](navigation.md) (SIM-011 routing graph),
  [world-state.md](world-state.md) (SIM-003 ownership),
  `CONTEXT.md` (Room/Wall/Door/Blueprint glossary)