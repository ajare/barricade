# Implementation Proposal — SIM-009: Implement world objects and doors

| | |
|---|---|
| **Ticket** | [#9 — SIM-009](https://github.com/ajare/barricade/issues/9) |
| **Milestone** | M1 — Core simulation |
| **Status** | Implemented. See docs/systems/blueprint-compilation.md and docs/systems/doors.md. |
| **Depends on** | SIM-003 (#3, typed ids) ✅, SIM-008 (#8, room definitions) ✅ |
| **Blocks** | #55, #48, #24, #11 |

## 1. Scope

Ticket purpose, verbatim:

> Introduce objects that affect connectivity and movement.

Ticket implementation details, verbatim:

> - Define a base `WorldObject` representation and object identity.
> - Implement `DoorState`, including connected spaces and open/closed state.
> - Define passability queries separately from door mutation.
> - Provide operations to open and close doors; later these operations will be exposed as actions.
> - Ensure room connections and door state cannot disagree silently.

Acceptance criteria, verbatim:

> - Doors connect the intended rooms or spaces.
> - Closed doors prevent traversal.
> - Door state can be changed through simulation operations.
> - Passability queries reflect current door state.

### Requirement mapping

| Acceptance criterion | Where it lands |
|---|---|
| Doors connect the intended rooms or spaces | `Blueprint::addDoor` places a door only on a wall shared by two rooms; `Environment::compile` resolves each `DoorDefinition` to an atomic wall plus a position on it (§3.3, §3.6) |
| Closed doors prevent traversal | `DoorStatus::kClosed` / `kLocked` are non-passable; `isPassable` is the single read side (§3.5) |
| Door state can be changed through simulation operations | `Environment::openDoor` / `closeDoor` mutate the runtime door's status (§3.5) |
| Passability queries reflect current door state | `isPassable` reads the live `DoorStatus`; there is no cached or separate passability flag (§3.7) |

### Deviations from the ticket text

- **No `WorldObject` base class.** The ticket's first bullet is superseded by the
  SIM-002 scope rule already recorded in `CONTEXT.md` and the rooms system doc:
  rooms and doors are *not entities*; they are explicit data structures owned by
  a `Blueprint` (edit side) and an `Environment` (runtime side). Introducing a
  base-class hierarchy would contradict that decision. Object identity, insofar
  as doors need one, is placement-based (§3.7).
- **`DoorState` becomes `DoorStatus`** — an enum of door conditions rather than a
  state object — because the only mutable fact a door carries is its condition
  (open/closed/locked/broken/destroyed). "Connected spaces" is not stored on the
  door at all: connectivity is derived at compile time from geometry (§3.6), so
  room connections and door state *cannot* disagree silently — there is one
  geometry-derived source of truth, rebuilt from scratch on every compile.

### Out of scope

- Physical traversal and movement integration (pathfinding consuming door state
  arrives with later M1 tickets).
- Door removal, door events, locks and keys, barricade damage mechanics.
- Any `DoorTag` / `WallTag` id domain — walls and doors get no typed ids.
- New system doc updates beyond `docs/systems/doors.md` (written during
  implementation, following the `rooms.md` template).

## 2. Ground rules inherited

From SIM-001…SIM-008, unchanged:

- Rooms and doors are not entities (SIM-002). They are explicit data structures:
  definitions owned by a `Blueprint`, runtime forms owned by an `Environment`.
- Typed `Id<Tag>` only where an id domain exists (`RoomId`). Walls and doors are
  addressed geometrically / by placement, not by id.
- `Status` (`kOk` / `kFailure`) with out-parameters; `std::optional` only where
  an out-parameter is undeclarable.
- Determinism: every backing store is ordered; iteration follows key order.
- Validate-once: invalid inputs are rejected at the edge (`Blueprint::addDoor`
  fails atomically; invalid runtime states are unconstructable).

## 3. Design

### 3.1 The edit / runtime split

The system splits into two owners:

- **`Blueprint`** — owns the **edit forms**: stable authored inputs, never
  mutated once added. `RoomDefinition` (existing, SIM-008) and the new
  `DoorDefinition` (§3.2). Issues `RoomId`s.
- **`Environment`** — owns **only the runtime forms**: `WallRuntime`,
  `RoomRuntime`, `DoorRuntime` (§3.4). Holds no definitions.

The bridge is one function: `Environment::compile(const Blueprint&)` (§3.6),
which discards all runtime state and rebuilds it from the blueprint. Because
runtime structures are rebuilt wholesale, nothing can go stale: a door added
after a room always sees the final wall layout, and there is no incremental
update path to get wrong.

```mermaid
graph LR
    BP[Blueprint<br/>RoomDefinition + DoorDefinition<br/>edit forms] --> C[Environment::compile<br/>Blueprint const&]
    C --> E[Environment<br/>WallRuntime + RoomRuntime + DoorRuntime<br/>runtime forms]
```

### 3.2 Edit form: `DoorDefinition`, owned by `Blueprint`

A door is authored against one room, one edge of that room's vertex ring, and a
position along that edge:

```cpp
// include/barricade/world/door.hpp
struct DoorDefinition {
  RoomId room;             // the room the door was authored against
  std::size_t edgeIndex;   // edge from vertices[i] to vertices[(i + 1) % n]
  float t;                 // position along that edge, in [0, 1]
  float width;             // door width, > 0
};
```

`Blueprint` holds both edit stores and the room-id counter:

```cpp
// include/barricade/world/blueprint.hpp
class Blueprint {
 public:
  // Moves here from Environment (SIM-008 had it there):
  Status addRoom(std::string name, std::vector<Vec2> vertices, RoomId* outRoom);
  Status addDoor(RoomId room, std::size_t edgeIndex, float t, float width);

  const std::map<RoomId, RoomDefinition>& rooms() const;
  const std::vector<DoorDefinition>& doors() const;

 private:
  std::map<RoomId, RoomDefinition> rooms_;            // was Environment::rooms_
  std::vector<DoorDefinition> doorDefinitions_;       // insertion order
  std::size_t nextRoomId_ = 1;                        // was Environment's counter
};
```

`Blueprint::addDoor` validates before accepting:

1. `room` exists.
2. `edgeIndex < room.vertices().size()`.
3. `t ∈ [0, 1]` and `width > 0` (finite).
4. **The edge is shared**: at least one other room's ring contains an edge that
   is collinear with and overlaps this edge segment (within
   `kGeometryEpsilon`). An exterior edge has nothing to connect — `addDoor`
   returns `kFailure` and nothing is recorded.

On success the definition is appended. Compilation is a separate, explicit
step (§3.6) — a failing `addDoor` never touches the `Environment` at all.

### 3.3 Edit forms are immutable once added

Neither `RoomDefinition` nor `DoorDefinition` is mutated after insertion
(no setters, no removal). The blueprint only grows; the runtime is the only
mutable layer.

### 3.4 Runtime forms, owned by `Environment`

```cpp
// include/barricade/world/wall.hpp
struct WallRuntime {
  Vec2 start;
  Vec2 end;
};

// include/barricade/world/room.hpp (alongside RoomDefinition)
struct RoomRuntime {
  // Ring order, one entry per atomic wall the room's boundary is cut into.
  std::vector<std::size_t> wallIndices;  // into Environment's ordered wall list
};

// include/barricade/world/door.hpp
struct DoorRuntime {
  // Authoring coordinates — the door's stable identity, copied from the
  // DoorDefinition so Environment can address doors without the blueprint.
  RoomId room;
  std::size_t edgeIndex;
  float t;
  float width;

  // Compile output:
  std::size_t wallIndex;  // into Environment's ordered wall list
  float wallT;            // position along that resolved wall, in [0, 1]
  DoorStatus status;      // the only mutable fact a door carries
};
```

Naming note: the *domain* term remains **Wall** in `CONTEXT.md` (the glossary
stays implementation-free); the *struct* is `WallRuntime` to make the
edit/runtime split explicit, consistent with `RoomRuntime` / `DoorRuntime`.

Walls and runtime doors carry no ids. A wall is identified by its position in
`Environment`'s ordered wall list; a door by its authoring coordinates (§3.7).

### 3.5 Door status and mutation

```cpp
enum class DoorStatus {
  kOpen,       // passable
  kClosed,     // blocked
  kLocked,     // blocked (lock mechanics not implemented; state exists for future tickets)
  kBroken,     // passable
  kDestroyed,  // passable
};
```

Passable: `kOpen`, `kBroken`, `kDestroyed`. Blocked: `kClosed`, `kLocked`.

| Operation | `kOpen` | `kClosed` | `kLocked` / `kBroken` / `kDestroyed` |
|---|---|---|---|
| `openDoor`  | ok (no-op) | → `kOpen`, ok | `kFailure` |
| `closeDoor` | → `kClosed`, ok | ok (no-op) | `kFailure` |

No door events are emitted in SIM-009; mutation is a plain state change.
Doors are created `kClosed` (a door that starts open would make "closed doors
prevent traversal" untestable at the default state, and closing is the safe
default for a barricade game).

### 3.6 Compile: `Environment::compile(const Blueprint&)`

```cpp
class Environment {
 public:
  void compile(const Blueprint& blueprint);
  // ... door operations and accessors, §3.7
};
```

`compile` takes the blueprint by const reference, discards all previous runtime
state, and rebuilds it:

1. **Collect edges.** For every blueprint room, every ring edge
   (`vertices[i] → vertices[(i + 1) % n]`) becomes a segment. The closing edge
   back to the first vertex is a real edge here, exactly like any other.
2. **Merge collinear runs.** Group segments that lie on the same infinite line
   (within `kGeometryEpsilon`), merge overlapping/adjacent intervals, and keep
   each maximal run `{ a, b, direction }`. Two rooms sharing a boundary
   therefore contribute to the *same* run.
3. **Cut at vertices.** Collect every distinct vertex position across all rooms
   (deduplicated within epsilon). For each run, cut at the projections of all
   vertex positions lying on that run's line. The result is a set of **atomic
   walls**: segments that contain no interior vertex position and lie entirely
   within one maximal run.
4. **Order deterministically.** Sort walls by a canonical form of their line
   (normalized direction + offset), then by position along the line. Store in
   `std::vector<WallRuntime> walls_`. Wall index order is therefore stable for
   a given blueprint.
5. **Build `RoomRuntime`s.** For each blueprint room, walk its ring edges; each
   edge is covered by the atomic walls it was cut into. Record those wall
   indices in ring order.
6. **Build `DoorRuntime`s.** For each `DoorDefinition`, resolve the door point
   `p = lerp(vertices[i], vertices[(i + 1) % n], t)`, find the atomic wall that
   contains `p` (within epsilon), and record the authoring coordinates plus
   `{ wallIndex, wallT, kClosed }`. If no wall contains `p` the door is
   unplaceable — this cannot happen for an accepted `DoorDefinition` (step 4 of
   §3.2 guarantees a shared edge, and every edge is covered by construction),
   so the compile treats it as an internal invariant failure.

**Compile is explicit.** The caller orchestrates: mutate the blueprint, then
call `environment.compile(blueprint)`. `Environment` does not observe blueprint
mutations and never auto-recompiles; until `compile` is called, the runtime
reflects the last compiled blueprint. Cost is polynomial in the total vertex
count, fine at authored scale. The whole pass is pure: same blueprint ⇒
byte-identical runtime state.

### 3.7 Addressing doors without ids

Doors have no id domain, and `Environment` no longer holds the definitions.
Runtime doors therefore carry their authoring coordinates (§3.4), which never
change after authoring, so they survive recompiles. Every door operation takes
those coordinates:

```cpp
Status openDoor(RoomId room, std::size_t edgeIndex, float t);
Status closeDoor(RoomId room, std::size_t edgeIndex, float t);
bool isPassable(RoomId room, std::size_t edgeIndex, float t) const;
```

Lookup finds the runtime door whose stored coordinates match
`(room, edgeIndex, t)` within epsilon; no match ⇒ `kFailure` / `false`.

### 3.8 `Environment` surface (final)

```cpp
class Environment {
 public:
  // Build runtime state from a blueprint (§3.6). The only writer of
  // runtime state besides openDoor/closeDoor.
  void compile(const Blueprint& blueprint);

  // Door mutation and queries (addressed by authoring coordinates):
  Status openDoor(RoomId room, std::size_t edgeIndex, float t);
  Status closeDoor(RoomId room, std::size_t edgeIndex, float t);
  bool isPassable(RoomId room, std::size_t edgeIndex, float t) const;
  std::optional<DoorStatus> doorStatus(RoomId room, std::size_t edgeIndex, float t) const;

  // Read-only runtime views:
  const std::vector<WallRuntime>& walls() const;
  const std::map<RoomId, RoomRuntime>& roomsRuntime() const;
  const std::vector<DoorRuntime>& doorsRuntime() const;

 private:
  std::vector<WallRuntime> walls_                // ordered, compile output
  std::map<RoomId, RoomRuntime> roomsRuntime_;   // compile output
  std::vector<DoorRuntime> doorsRuntime_;        // compile output, definition order
};
```

`addRoom` / `addDoor` and the room map / id counter move out of `Environment`
into `Blueprint`. `WorldState` holds both by value: the `Blueprint` (edit) and
the `Environment` (runtime).

### 3.9 Guarantees

- **Rooms and doors cannot disagree silently** (ticket bullet 5): there is no
  stored connectivity to disagree with. Room adjacency and door placement are
  both derived from the same blueprint geometry in one compile pass.
- **Atomicity**: a failing `Blueprint::addDoor` changes nothing in the
  blueprint, and the `Environment` is untouched until an explicit `compile`.
- **Determinism**: wall order, room runtime order, and door runtime order are
  all total orders derived from sorted/insertion-ordered inputs.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/blueprint.hpp`, `src/world/blueprint.cpp` | new — `Blueprint` class; absorbs `addRoom`, room map, id counter from `Environment`; adds `addDoor` + door definitions |
| `include/barricade/world/door.hpp` | new — `DoorStatus`, `DoorDefinition`, `DoorRuntime` |
| `include/barricade/world/wall.hpp` | new — `WallRuntime` |
| `include/barricade/world/environment.hpp`, `src/world/environment.cpp` | drop room/door edit members; add `compile(const Blueprint&)`, door operations, runtime members |
| `include/barricade/world/room.hpp` | add `RoomRuntime` (wall-index ring) next to `RoomDefinition` |
| `include/barricade/world/world_state.hpp` | hold `Blueprint` + `Environment`; retire SIM-009 reservation comment |
| `tests/test_room_definitions.cpp` | migrate to the `Blueprint` API (SIM-008 tests called `environment.addRoom`) |
| `tests/test_doors.cpp` | new — tag `[door]` |
| `tests/CMakeLists.txt` | register `test_doors.cpp` |
| `docs/systems/doors.md` | new system doc (rooms.md template) |
| `CONTEXT.md` | `Door` and `Blueprint` terms added (done with this proposal) |

## 5. Resolved questions

| Question | Resolution |
|---|---|
| Door position model | Authored as (room, edge index into the room's `Vec2` ring, `t ∈ [0, 1]` along that edge). The earlier distance-along-edge and shared-wall-only proposals were retracted. |
| Wall representation | Runtime geometry only: `WallRuntime { Vec2 start, Vec2 end }`, cut from collinear runs at every vertex position across all rooms. |
| Wall / door ids | None. No `WallTag` / `DoorTag`. Walls referenced by list index; doors addressed by authoring coordinates. |
| Who owns the edit forms | A `Blueprint` class. `Environment` holds only runtime structs. |
| Who issues `RoomId`s | `Blueprint` (it owns the rooms); the counter moves out of `Environment`. |
| When does compile run | Explicit caller invocation of `Environment::compile(const Blueprint&)` after blueprint mutations — no automatic rebuild, because `Environment` cannot observe blueprint changes. |
| How doors are addressed after compile | `DoorRuntime` copies the authoring coordinates (`room`, `edgeIndex`, `t`, `width`) so `Environment` can match doors without the blueprint. |
| Exterior edges | `Blueprint::addDoor` fails: nothing to connect. |
| Initial door status | `kClosed`. |
| `WorldObject` base class | Not followed — superseded by the SIM-002 rooms/doors-are-not-entities rule. |
| Naming | Structs use the `*Runtime` suffix (`WallRuntime`, `RoomRuntime`, `DoorRuntime`); `CONTEXT.md` keeps the implementation-free domain term "Wall". |

## 6. Verification

- Build clean: `cmake --build build -j$(nproc)`; all existing tests pass after
  the SIM-008 test migration to the `Blueprint` API (behaviour under test is
  unchanged: validate-once room construction, id issuance from 1, ordering).
- New `tests/test_doors.cpp` (tag `[door]`), covering at least:
  - door on a shared edge connects the two rooms (wall resolution);
  - `addDoor` on an exterior edge fails, nothing recorded;
  - invalid `edgeIndex` / `t` / `width` rejected;
  - `openDoor` / `closeDoor` state machine incl. no-ops and failures from
    `kLocked` / `kBroken` / `kDestroyed`;
  - `isPassable` reflects every status;
  - recompiling after adding a second room that shares an edge re-cuts walls
    correctly and the existing door stays addressable (full rebuild);
  - T-junction / vertex-on-edge cases produce atomic walls with no interior
    vertices;
  - determinism: two environments compiled from the same blueprint produce
    identical wall and runtime orders.
- `docs/systems/doors.md` written alongside implementation.