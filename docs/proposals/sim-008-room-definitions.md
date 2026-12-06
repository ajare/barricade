# Implementation Proposal — SIM-008: Room definitions

**Ticket:** [#8 — SIM-008](https://github.com/ajare/barricade/issues/8) · **Milestone:** M1 — Core simulation
**Status:** Implemented. The open questions in §9 were resolved with the
recommended defaults (sign-off by approval to implement).
**Depends on:** SIM-001 (done), SIM-003 (done) · **Blocks:** SIM-009 (#9), SIM-010 (#10), SIM-011 (#11), SIM-013 (#13)

---

## 1. Scope

From the ticket:

> Represent the building or environment as connected spaces.

**Acceptance criteria (verbatim):**

1. Rooms can be created and connected.
2. Disconnected regions are representable.
3. Room connectivity can be queried deterministically.
4. Room data can be constructed in tests.

Ticket requirements mapped: immutable `RoomDefinition` + vertex-ring shape →
§3.1–3.3; room IDs → §3.4; connectivity queries without navigation logic →
§3.5; disconnected areas → §3.4; test construction → §7–8.

**Out of scope (deliberately):** doors and passability (SIM-009 — this ticket
provides the structural connections doors will later gate); pathfinding and
the navigation graph (SIM-011 — adjacency here is plain data, no algorithms);
room mutation at runtime (rooms have no mutable state in M1); events for room
operations (nothing consumes them yet; revisit in SIM-009 if doors need it);
`RoomProperties` content beyond an empty placeholder (M3/M5 add flags when a
consumer exists).

## 2. Ground rules inherited

- **Scope rule (SIM-002):** rooms are explicit data structures, never
  entities. They never touch `EntityRegistry` or entt.
- **Ownership (SIM-003):** `Environment` inside `WorldState` is the single
  owner of environment data. SIM-008 adds members to `Environment`; it never
  introduces a second environment owner.
- **SIM-001 types:** `RoomId` (typed id domain, already defined), `Status`
  (`kOk`/`kFailure`; out-param pattern, no `Result<T>` per `status.hpp`),
  `Vec2`/`Position`, `approxEqual` (1e-6f tolerance for metre-scale floats).
- **Room shape decision (2026-12-06):** room shape is a validated polygon
  ring, part of the core definition — not a property, not optional.

## 3. Design

### 3.1 `RoomDefinition` — immutable value

```cpp
struct RoomProperties {};  // empty placeholder; M3/M5 add flags

class RoomDefinition {
public:
  static std::optional<RoomDefinition> tryCreate(std::string name,
                                                 std::vector<Vec2> vertices);
  // accessors: name(), vertices(), properties()

private:
  RoomDefinition() = default;  // private: only tryCreate constructs
  std::string name_;               // diagnostic label; duplicates allowed
  std::vector<Vec2> vertices_;     // ordered ring; validated (see 3.2)
  RoomProperties properties_;
};
```

*Implementation note:* the original sketch used a `Status` + out-param
signature, but a private default constructor (which the validate-once
invariant requires) makes an out-param undeclarable at the call site.
`std::optional` is the codebase-sanctioned alternative (`status.hpp`:
"no Result<T> wrapper… use std::optional").

- **No `RoomId` inside the definition.** The definition is a pure value;
  `Environment` issues the id at registration (§3.4). Connectivity references
  ids that only exist after registration — the two-phase order (build
  definition → register) keeps that explicit.
- **Vertices are copied** at construction; the definition never aliases
  caller memory.
- `name` is for diagnostics and test readability (plan principle 8); it is
  not an identity and uniqueness is not enforced.

### 3.2 Shape validation — invalid rooms are unconstructable

`tryCreate` is the only way to obtain a `RoomDefinition`. It rejects:

| Rule | Check |
|---|---|
| R1: at least 3 vertices | `vertices.size() >= 3` |
| R2: no cospatial vertices | any pair equal under `approxEqual` (1e-6f) |
| R3: no collinear consecutive walls | for every consecutive triple **with wraparound** (the ring is closed): the perpendicular distance of `next` from the line through `previous, current`, normalised by the incoming wall length (equivalently \|next − cur\|·sin(turn); a shallow turn on a short outgoing wall counts as collinear — such vertices are redundant anyway) |
| R4: no self-intersection | no two non-adjacent wall segments intersect; adjacent segments may meet only at their shared vertex |
| R5: implicit closing wall | the caller must **not** repeat the first vertex at the end — that is rejected as R2 (cospatial pair) |

R3's wraparound matters: the implicit last→first wall makes the triple
`(last, first, second)` a real wall triple and must be checked like the rest.

Once `tryCreate` returns `kOk`, the ring is a **simple polygon** (standard
term for what the ticket calls "manifold": closed, non-self-intersecting, no
degenerate vertices). Downstream consumers — SIM-010 spawn checks, SIM-013
perception, SIM-011 navigation — may trust the invariant without
re-validating.

**Conventions fixed by sign-off:**

- **No holes.** A room is a single ring; courtyard-shaped spaces are
  approximated with multiple rooms.
- **Winding accepted as authored.** CW and CCW rings are both valid; nothing
  is normalized. `signedArea` (§3.3) is exposed for future lighting/normal
  work.
- **Tolerances** reuse `vec2.hpp`'s `approxEqual` (1e-6f) for point equality;
  collinearity uses a length-normalised cross-product tolerance (exact
  constant fixed at implementation, tested at the boundary).

### 3.3 Core geometry helpers — `include/barricade/core/geometry.hpp`

Header-only, next to `vec2.hpp` (which explicitly deferred this logic to M1):

- `cross(a, b)` — scalar z-component of the 2D cross product.
- `signedArea(vertices)` — shoelace formula; sign encodes winding.
- `pointInPolygon(point, ring)` — ray cast; **strict interior**: points on a
  wall are *not* inside (a wall belongs to the room's boundary, and SIM-010
  must reject spawning on one).
- `segmentsIntersect(a0, a1, b0, b1)` — with the shared-endpoint rule for
  adjacent segments.
- `isSimplePolygon(ring)` — composes the R2–R4 checks; used by `tryCreate`
  and directly testable.

### 3.4 `Environment` gains the room store (Q3: connectivity is owned by the Environment)

Rooms do **not** own exit lists. `Environment` holds one authoritative store
and adjacency set; everything else is a query. This keeps SIM-009's "room
connections and door state cannot disagree silently" achievable: a door will
gate an edge in *this* store rather than duplicate it.

`Environment` moves from `world_state.hpp` into its own
`world/environment.hpp` as part of this ticket (it is the first ticket to
give it members; ownership is unchanged — `WorldState` still holds it by
value, and `Environment` never references `WorldState`, so the split has no
circular dependency). Rationale: one-header-per-type like the rest of the
codebase, and consumers that only need rooms (SIM-011, SIM-013, the tests
below) should not pull in `EntityRegistry`/`EventBus`/`RandomService` via
`world_state.hpp`.

```cpp
class Environment {
public:
  Status addRoom(const RoomDefinition &def, RoomId &out);  // issues id
  bool hasRoom(RoomId) const;
  const RoomDefinition *room(RoomId) const;  // null for unregistered ids
  Status connectRooms(RoomId a, RoomId b);    // both must exist
  bool isConnected(RoomId a, RoomId b) const;
  // exits sorted ascending by RoomId; empty if none
  std::span<const RoomId> exits(RoomId) const;
  std::size_t roomCount() const;
};
```

- **RoomId issuance:** `Environment`'s own counter. Rooms are not entities
  (scope rule), so `EntityRegistry` cannot issue these ids. The counter starts
  above `RoomId::kInvalidRaw`'s exclusion (registry-style: never hand out the
  sentinel).
- **Determinism (criterion 3):** backing stores are `std::map<RoomId, …>` /
  ordered sets, so iteration, `exits()` order and id allocation are
  deterministic — no unordered-container iteration order leaks anywhere.
- `connectRooms`: rejects self-connection and already-connected pairs with
  `kFailure` (callers cannot silently assume idempotence); symmetric —
  `isConnected(a, b) == isConnected(b, a)`.
- **Disconnected regions (criterion 2)** need no special modelling: a room
  with no edges is simply a room in a disconnected component.
- `exits()` is **structural** in SIM-008 (does an edge exist). SIM-009 adds
  passability-aware queries gated on door state; it does not redefine this one.

### 3.5 No navigation logic (ticket requirement)

`Environment` stores edges and answers existence/order questions. No
shortest paths, no traversal, no graph algorithms — SIM-011 builds the
navigation graph from this data. `Environment` exposes enough for that
iteration without knowing what callers do with it: `rooms()` iterates all
registered rooms in ascending id order (ordered map, deterministic), and
`exits(id)` returns each room's sorted adjacency.

## 4. API sketch

See §3.1 and §3.4. Exact spelling (e.g. `tryCreate` vs free function) is
fixed at implementation; the guarantees are what matter: validated-once
definitions, Environment-owned ids and edges, deterministic queries.

## 5. Module layout

| Path | Change |
|---|---|
| `include/barricade/core/geometry.hpp` | new, header-only |
| `include/barricade/world/room.hpp` | new: `RoomDefinition`, `RoomProperties` |
| `src/world/room.cpp` | new: `tryCreate` validation body |
| `include/barricade/world/environment.hpp` | new: `Environment` moves here from `world_state.hpp` and gains members (§3.4) |
| `src/world/environment.cpp` | new: `Environment` method bodies |
| `include/barricade/world/world_state.hpp` | includes `environment.hpp`; `WorldState` itself unchanged |
| `CMakeLists.txt` | register `src/world/room.cpp` and `src/world/environment.cpp` |
| `tests/test_room_definitions.cpp` | new suite, tag `[room]` |
| `tests/CMakeLists.txt` | register the new test file |

Layering preserved: `core` (geometry) depends on nothing; `world` depends on
`core`; no new dependencies, no UI/rendering types.

## 6. Deliverables

1. `geometry.hpp` with the seven helpers (`cross`, `signedArea`, `lineSide`,
   `pointOnSegment`, `segmentsIntersect`, `pointInPolygon`,
   `isSimplePolygon`), each unit-tested.
2. `RoomDefinition` with validating factory; invariant documented in the
   header.
3. `Environment` room store: registration, id issuance, connection, queries.
4. Test suite covering §8.
5. `docs/systems/` reference note for rooms (matching the existing pattern) —
   optional, alongside implementation.

## 7. Acceptance-criteria mapping (criterion → design → test)

1. **Rooms can be created and connected** → §3.4 `addRoom`/`connectRooms` →
   tests: create, connect, query both directions.
2. **Disconnected regions are representable** → §3.4 (no edges = component
   boundary; nothing special-cased) → test: three rooms, one isolated;
   `exits()` empty, `isConnected` false across the gap.
3. **Room connectivity can be queried deterministically** → §3.4 ordered
   backing stores, sorted `exits()` → test: same construction sequence in two
   worlds yields identical ids, exits order and query results.
4. **Room data can be constructed in tests** → §3.1 pure-value definitions,
   no world required for shape validation → tests: geometry and validation
   run on plain `RoomDefinition`s.

## 8. Test plan (`tests/test_room_definitions.cpp`, tag `[room]`)

**Geometry helpers:** cross/signedArea signs for CW vs CCW; point-in-polygon
inside/outside/on-boundary for convex and **concave** (L-shaped) rooms;
segment intersection incl. shared-endpoint and collinear-overlap cases.

**Validation (each a named rejection test):** 2-vertex ring; repeated first
vertex (R5); cospatial pair (R2); collinear middle vertex, incl. the
wraparound triple (R3); figure-eight / crossing walls (R4); valid triangle
and valid concave ring accepted. Tolerance boundary: vertices 1e-7 apart
rejected, 1e-3 apart accepted.

**Environment:** addRoom issues distinct increasing ids; room() round-trips
the definition; connectRooms both directions visible; self-connection and
duplicate connection fail; exits sorted ascending; unknown-room queries fail
cleanly; disconnected component test; determinism test (criterion 3).

## 9. Open questions — resolved with recommended defaults

| Question | Resolution |
|---|---|
| Q1: `RoomProperties` content | Empty placeholder type; M3/M5 add flags when a consumer exists |
| Q2: spatial model | Ordered `Vec2` vertex ring, mandatory (user decision) |
| Q3: where connectivity lives | `Environment` owns rooms + edges; rooms expose queries only |
| Q4: validation location | `isSimplePolygon`-style checks in core geometry, called from `RoomDefinition::tryCreate` |
| Winding order | Accepted as authored; no normalization; `signedArea` exposed |
| RoomId issuance | `Environment` counter (rooms are not entities) |
| Holes | Not representable; single ring only |
| Boundary points | Not "inside" for `pointInPolygon` (walls reject spawns) |

## 10. Verification

Build (`build/` or a fresh configure dir) and run `barricade_tests`; all
existing suites must stay green; new `[room]` suite passes. Determinism
check: construct the same scenario twice, assert identical id/exit
sequences.