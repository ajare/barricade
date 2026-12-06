# Rooms and environment

SIM-008 (M1 — Core simulation) fills the `Environment` ownership boundary
with the room store: immutable room definitions, issued room identities, and
structural connectivity between rooms.

SIM-009 splits that store in two: the authored room definitions live in a
`Blueprint` (the edit form), while the `Environment` keeps connectivity and
the compiled runtime forms (walls, room runtimes). See
[blueprint-compilation.md](blueprint-compilation.md) for the split and
[doors.md](doors.md) for the door layer built on top.

## The idea

A **room** is a contiguous interior space enclosed by a closed,
non-self-intersecting boundary — an ordered ring of vertices, concave
permitted, where the wall from the last vertex back to the first is
**implicit** (see [CONTEXT.md](../../CONTEXT.md) for the Room/Wall terms).
Shape is part of the room's core definition, not an optional property:
every room has one, and it is validated once, at construction.

The environment is the building the simulation happens in. Rooms are
**not entities** (SIM-002 scope rule): they are explicit data structures
owned by `Environment`, which lives inside `WorldState` like every other
state category (see [world-state.md](world-state.md)).

## Validate-once

The only way to obtain a `RoomDefinition` is
`RoomDefinition::tryCreate(name, vertices)`, which returns
`std::nullopt` unless the ring is a valid **simple polygon**:

- at least 3 vertices;
- every vertex coordinate finite (no NaN/inf — SIM-009 hardening:
  non-finite coordinates make every tolerance comparison downstream
  silently unreliable);
- no two cospatial vertices (within the 1e-6 geometric tolerance) — this
  also rejects the classic authoring bug of repeating the first vertex at
  the end;
- no three consecutive vertices collinear, **including the wraparound
  triple** (last, first, second): the implicit closing wall makes that
  corner a real wall corner;
- no two non-adjacent walls intersect, touching included.

Consequences of the invariant:

- **Invalid rooms are unconstructable**, not merely discouraged. Once a
  definition exists, SIM-010 (spawn validity), SIM-013 (perception) and
  SIM-011 (navigation) may trust the shape without re-validating.
- **Winding is accepted as authored** (CW and CCW both valid); `signedArea`
  exposes the sign for future lighting/normal work. Nothing normalises.
- **No holes**: a room is a single ring; a courtyard-shaped space would be
  approximated with multiple rooms.
- **Strict interior**: a point on a wall is not *inside* the room, so
  `pointInPolygon` lets SIM-010 reject spawning on a wall.

## Identity split

A `RoomDefinition` carries **no id** — it is a pure value, buildable and
validatable without a world (tests construct room data standalone). Identity
is issued at registration: `Blueprint::addRoom` hands out `RoomId`s from its
own ascending counter, starting at 1. Rooms are not entities, so the
`EntityRegistry` cannot mint these ids — the blueprint's counter is the
single issuer, and the invalid sentinel is never allocated.

## Connectivity

Connectivity lives in the **Environment**, not in rooms: rooms never hold
exit lists. `connectRooms(a, b)` records one structural edge, mirrored in
both adjacency lists; `exits(id)` returns a room's edges sorted ascending by
id. Since SIM-009 both endpoints must exist in the most recently compiled
blueprint (the environment only knows compiled rooms). This single source of
truth is what makes SIM-009's rule — *room connections and door state cannot
disagree silently* — achievable: a door **gates traversal on top of an edge
in this store**, never duplicates it (see [doors.md](doors.md)).

`exits()` is structural (does an edge exist); passability-aware queries live
on the door side (`Environment::isPassable`) without redefining it.

`compile` also **prunes connectivity to the compiled rooms**: re-compiling
the same blueprint keeps every edge (the normal grow-only flow), but
compiling a blueprint that dropped a connected room removes that edge, so
`exits_` never references a room the environment does not know.

Disconnected regions need no special modelling: a room with no edges is
simply in another component.

## Determinism

All backing stores are ordered (`std::map` keyed by `RoomId`, adjacency
vectors kept sorted). Ids issue ascending, exits iterate ascending, and
`rooms()` iterates all rooms in id order — identical operation sequences
produce identical ids, exits and query results in every environment, and
connection *order* never changes the result. No hash order, no pointer
values.

## Geometry helpers

`core/geometry.hpp` provides the pure primitives (header-only, next to
`vec2.hpp`, which explicitly deferred this logic to M1): `cross`,
`signedArea`, `lineSide`, `pointOnSegment`, `segmentsIntersect`,
`pointInPolygon` (ray cast with boundary rejection) and `isSimplePolygon`
(the validation rules above). Ring checks are O(n²) in vertex count —
deliberate: room rings have tens of vertices, and correctness and
testability beat cleverness.

## Boundaries

- **No navigation logic**: the Environment stores edges and answers
  existence/order questions; SIM-011 builds algorithms on top.
- **No runtime room mutation** in M1: doors (SIM-009) carry the mutable
  state; rooms themselves have nothing mutable yet.
- **No events** for room operations: nothing consumes them yet.
- **Layering**: geometry is `core` (depends on nothing); rooms, blueprint
  and environment are `world` (depend on core). No new dependencies.

## References

- Ticket: [#8 — SIM-008](https://github.com/ajare/barricade/issues/8)
- Proposal: `docs/proposals/sim-008-room-definitions.md`
- Tests: `tests/test_room_definitions.cpp` (tag `[room]`)
- Related: [blueprint-compilation.md](blueprint-compilation.md) (the
  SIM-009 edit/runtime split), [doors.md](doors.md) (SIM-009),
  [world-state.md](world-state.md) (SIM-003 ownership),
  [entity-system.md](entity-system.md) (SIM-002 scope rule),
  [core-types.md](../types/core-types.md) (SIM-001 ids, `Vec2`),
  `CONTEXT.md` (Room/Wall glossary)