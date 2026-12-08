# Implementation Proposal — SIM-011: Implement navigation graph

| | |
|---|---|
| **Ticket** | [#11 — SIM-011](https://github.com/ajare/barricade/issues/11) |
| **Milestone** | M1 — Core simulation |
| **Status** | Proposed (rev. 6 — closed doors passable at base + 1; locked ∞; connectivity store removed) |
| **Depends on** | SIM-008 (#8, room definitions) ✅, SIM-009 (#9, world objects and doors) ✅ |
| **Blocks** | #56, #25, #12 |

## 1. Scope

Ticket purpose, verbatim:

> Find routes through the room network.

Ticket implementation details, verbatim:

> - Build or query a graph of traversable room connections.
> - Implement an initial shortest-path algorithm appropriate to the graph.
> - Account for closed doors and other impassable connections.
> - Return a path result that distinguishes success, no route and invalid endpoints.
> - Keep pathfinding separate from movement execution and AI preference evaluation.

Acceptance criteria, verbatim:

> - A route is found between connected rooms when one exists.
> - Disconnected rooms return no route.
> - Closed doors are respected.
> - Path results can be validated and tested against known graphs.

### 1.1 Terminology used in this proposal

- **Ring edge** (geometry, SIM-009): the segment between two consecutive
  vertices of a room's ring. Doors are authored against ring edges via
  `edgeIndex`.
- **Wall** (SIM-008/009, `CONTEXT.md`): an atomic straight segment of the
  built boundary. The domain glossary explicitly avoids "edge" for this.
- **Navigation edge** (this proposal): the weighted, undirected link of the
  navigation graph joining two rooms that a door connects. **One edge per
  door**; a room pair connected by two doors has two edges. Edges exist only
  where doors exist.
- **Path**: an ordered list of rooms, starting and ending at the query
  endpoints, in which each consecutive pair of rooms is joined by a
  navigation edge.

### 1.2 Requirement mapping

| Acceptance criterion | Where it lands |
|---|---|
| A route is found between connected rooms when one exists | "Connected" means **joined by at least one door**; `Environment::findPath` runs Dijkstra over the graph, whose edge weights come from the `edgeWeight` seam (§3.4, §3.6) |
| Disconnected rooms return no route | Dijkstra exhausts the reachable component without reaching the goal ⇒ `PathResult::kNoRoute` (§3.5) |
| Closed doors are respected | Closed doors are respected **by cost, not by exclusion**: base + 1 (§3.4.1). Only `kLocked` doors are impassable (∞, never relaxed) — a route through a locked door does not exist |
| Path results can be validated and tested against known graphs | Known graphs built from real blueprints + a path-validation helper asserting endpoints, consecutive edges, and optimality (§6) |

### 1.3 Decisions on record (reviewer, in ticket discussion)

1. **Edges exist only where doors exist.** "An edge will only exist if there
   is a door between two Rooms … You cannot have a door-less edge. It is
   impossible." Door-less `connectRooms` connections are not navigation edges.
2. **Edges are weighted, not removed, on state change** — but the graph is
   *not* rebuilt on open/close: "We can't rebuild the graph every time a Door
   opens/closes. An edge should have a reference to a door … make the edge
   'impassible' by checking if the door is closed/locked and … give it a very
   large weight." Implemented as **infinite-strict**: impassable ⇒ ∞, never
   relaxed (a finite huge weight would return blocked routes as success and
   pollute float sums; least-bad routing is M2 territory, and the edge's door
   reference keeps it reachable later without restructuring).
3. **One connectivity structure.** "A navigation graph should be enough to
   hold all the required information" — therefore SIM-008's explicit
   connectivity store (`connectRooms` / `isConnected` / `exits` / `exits_`)
   is **removed**. Two stores answering "which rooms are connected" was the
   duplication being eliminated; after removal, doors are the single source
   of connectivity and the graph is the single query surface.
4. **Weights are uniform for now.** "Create a function which returns edge
   weight, given a vertex and an edge to another vertex. Set the value to 1
   for passable doors. So all rooms are the same for now. We will implement a
   better function later." The weight is therefore a **seam function**
   (`edgeWeight`, §3.4.1), currently `1.0` for passable edges and `∞`
   otherwise. Room-size weighting (areas, manhattan door distances) is
   deliberately deferred — and with it the previously planned
   `RoomRuntime::area` addition: **no geometry or existing-struct changes are
   needed for weighting anymore.** (Superseded in part by decision 5: closed
   doors now carry base + 1 rather than the base weight.)
5. **Closed doors are passable at a cost; only locked doors are impassable**
   (reviewer, rev. 6): "closed doors should be passable, but give them a +1 on
   the edge weight function. only locked doors should be impassible/infinite
   weight." Weight table: `kOpen`/`kBroken`/`kDestroyed` ⇒ base `1.0`,
   `kClosed` ⇒ `2.0`, `kLocked` ⇒ ∞. Consequences: routes through closed doors
   are legitimate `kOk` results — the ticket's "closed doors are respected" is
   honoured **as a routing cost, not a barrier**; and navigation's cost policy
   is deliberately distinct from SIM-009's physical passability
   (`statusAllowsPassage` is unchanged): a closed door means "crossable after
   an opening operation", which SIM-012 will have to orchestrate. Broken /
   destroyed are assumed base — the reviewer specified only closed and locked.

### 1.4 Out of scope

- Movement execution, arrival, interruption (SIM-012).
- Cost models beyond uniform-1 (room areas, manhattan door distances,
  preference-aware routing): the seam function is the extension point.
- Least-bad routing through blocked doors (M2 GOAP concern).
- Door-state *prediction* during a walk: the graph reflects structure at
  compile time; door state is read live at query time; SIM-012 owns path
  invalidation.
- Sub-room waypoints; corridor geometry; multi-floor connections.
- No changes to `Blueprint`, `WorldState`, or the event bus.

## 2. Ground rules inherited

From SIM-001…SIM-009, unchanged:

- `Status` (`kOk` / `kFailure`) with out-parameters for *operations*; read-only
  queries return values. A three-way query outcome gets an enum (precedent:
  `DoorStatus`), not `Status`.
- Determinism: every backing store is ordered; iteration follows key order; no
  hash order, no pointer values.
- Validate-once: invalid endpoints are rejected at the query edge; a graph
  built from a valid `Environment` contains only compiled rooms.
- Strong exception guarantee where mutation exists; the compile commit and the
  graph build both assemble locals and move-assign (moves are no-throw).
- Fail-safe defaults: unknown ids answer `false` / `kInvalidEndpoints`, never
  throw.

## 3. Design

### 3.1 The graph model

- **Vertices are rooms.** Each vertex is a compiled room, identified by
  `RoomId` — the same identity `roomsRuntime()` uses. Rooms with no doors are
  isolated vertices.
- **Edges are doors.** One navigation edge per `DoorRuntime`, referencing its
  door by authoring coordinates `(doorRoom, doorEdgeIndex, doorT)` — the
  house's stable door identity. Two rooms joined by two doors have two edges.
  The graph is **undirected** (each door yields both directions).
- **Edges carry no stored weight.** Weight is computed at query time by the
  `edgeWeight` seam (§3.4.1), because the cost depends on live door state and
  the cost model is still in flux. An edge's *effective* weight is base `1.0`
  for an open/broken/destroyed door, `2.0` (base + 1) for a closed door, and
  `∞` for a locked door.
- **Structure changes only at compile.** Doors are added only through the
  blueprint, so the edge set changes only when `compile` runs. Opening or
  closing a door changes *state*, not structure: the edge stays, its effective
  weight flips to/from ∞ at query time. The graph is therefore never rebuilt
  on door mutation — and can never go stale from it.

```mermaid
graph LR
  A((Room A)) --- |"edge: one per door;<br/>weight: 1 open · 2 closed · ∞ locked"| B((Room B))
  B --- C((Room C))
  D((Room D)) x-.-x B
```

Room D has no door to anything: no edges, regardless of any other store.

### 3.2 Ownership: built by the Environment, queried through it

`NavigationGraph` is a **derived runtime structure owned by the `Environment`**
and rebuilt inside `compile()` — the codebase's established single-writer
pattern: walls, room runtimes, and door runtimes are all discarded and rebuilt
there, and the graph joins them in the same locals-build-then-move-commit
pass (strong exception guarantee preserved: a failed build leaves the previous
runtime state intact).

```cpp
// include/barricade/world/navigation.hpp
struct NavigationEdge {
  RoomId to;              ///< The neighbouring vertex.
  // Door reference — authoring coordinates (stable identity):
  RoomId doorRoom;
  std::size_t doorEdgeIndex;
  float doorT;
};

enum class PathResult { kOk, kNoRoute, kInvalidEndpoints };

class NavigationGraph {
 public:
  NavigationGraph() = default;

  /// Build from the environment's compiled state: one edge per door.
  static NavigationGraph build(const Environment &env);

  /// Dijkstra over live-weighted edges; fail-safe on invalid input.
  PathResult shortestPath(const Environment &env, RoomId from, RoomId to,
                          std::vector<RoomId> &outPath) const;

  /// Read-only structural view (diagnostics, tests, SIM-012).
  std::span<const NavigationEdge> edges(RoomId id) const noexcept;
  bool hasRoom(RoomId id) const noexcept;

 private:
  /// Room id -> edges, in door definition order (deterministic).
  std::map<RoomId, std::vector<NavigationEdge>> edges_;
};
```

Consumer surface (on `Environment`, which owns the graph):

```cpp
// environment.hpp (additions)
PathResult findPath(RoomId from, RoomId to,
                    std::vector<RoomId> &outPath) const;
const NavigationGraph &navigation() const noexcept;
```

`WorldState` needs no changes: consumers reach the graph via
`worldState.environment()`. The graph is *not* a free-floating snapshot: it
lives as long as the environment and is refreshed exactly when the structure
changes (compile).

### 3.3 Graph construction (inside `compile`)

`build` derives everything from the freshly compiled runtime state — no new
`Environment` data is needed:

1. **Vertices.** Every key of `roomsRuntime()` (RoomId order).
2. **Edges.** For each `DoorRuntime` in definition order, one edge in each
   direction: `{to: partner, doorRoom: def.room, doorEdgeIndex: def.edgeIndex,
   doorT: def.t}`, where the *partner* is the room whose ring contains the
   door's resolved `wallIndex` (walls are shared boundaries — the same
   derivation SIM-009's compile already performs; `wallOwners` inversion over
   `roomsRuntime().wallIndices`). A door whose wall has no other owner would
   violate compile's invariant; skipped defensively, never fatal.
3. **Determinism.** Adjacency per room follows door definition order; the map
   iterates in RoomId order. Same environment ⇒ byte-identical graph.

Complexity: O(W + D·k + E log E) for the build; Dijkstra O(E log V). At
authored scale, consistent with compile's documented cost posture.

### 3.4 The weight seam

#### 3.4.1 `edgeWeight` — the one function that encodes the cost model

```cpp
/// \brief The cost of crossing a door in a given state: the cost policy as a
/// pure function. All five statuses are reachable here even though only
/// kOpen/kClosed are mutable through today's API (no lock/damage operations
/// exist yet), so the policy table is fully testable.
double doorCrossingCost(DoorStatus status) noexcept;

/// \brief Effective weight of \c edge traversed from vertex \c from: the
/// edge's door state mapped through \c doorCrossingCost (unknown door ⇒ ∞,
/// fail-safe). The cost-model seam for SIM-011: future cost models (room
/// areas, manhattan door distances, …) replace the body without touching the
/// graph, the algorithm, or the result type.
double edgeWeight(const Environment &env, RoomId from,
                  const NavigationEdge &edge);
```

| Door status | Effective weight | Meaning |
|---|---|---|
| `kOpen` | `1.0` (base) | unassisted crossing |
| `kBroken` / `kDestroyed` | `1.0` (base) | the opening no longer seals *(assumed base — the reviewer specified only closed and locked)* |
| `kClosed` | `2.0` (base + 1) | crossable, but an opening operation must happen first |
| `kLocked` | `+∞` | no opening operation exists yet (lock mechanics are a later ticket) |
| unknown door | `+∞` | fail-safe; cannot happen for compiled edges |

- `from` is part of the signature for future asymmetric cost models; unused
  today.
- The pure `doorCrossingCost` split exists because `kLocked`/`kBroken`/
  `kDestroyed` are **unreachable through today's public API** (compile resets
  everything to `kClosed`; only `openDoor`/`closeDoor` exist): the policy
  table gets complete test coverage on the pure function, while integration
  tests cover the reachable `kOpen`/`kClosed` cases end-to-end.
- With a two-valued base/closed cost, Dijkstra genuinely chooses between
  routes: it prefers open crossings, falls back to closed-crossing routes when
  necessary, and never routes through locked doors.

#### 3.4.2 ∞ semantics, and the layering over SIM-009

Dijkstra never relaxes an ∞ edge, so **locked** doors are indistinguishable
from absent ones *at query time*: two rooms reachable only through a `kLocked`
door yield `kNoRoute`. Closed doors, by contrast, are fully routable at base +
1 — a route through a closed door is a legitimate `kOk` result, so the
ticket's "closed doors are respected" is honoured as a **routing cost**, not a
barrier.

This policy is layered **on top of** SIM-009, not a replacement for it:
`statusAllowsPassage` (and `isPassable`) keep their physical meaning — a
closed door blocks *unassisted* passage. Navigation answers the planning
question "is there a feasible route, given that characters can open closed
doors?"; the +1 is the planning proxy for the opening effort. SIM-012 will
reconcile the two when it implements movement (opening a closed door along a
route is an operation, not free passage). Every fact still lives in one home:
structure in the graph, state on the door, policy in `doorCrossingCost`.

### 3.5 Path result

```cpp
enum class PathResult {
  kOk,               ///< Route found; \c outPath holds it.
  kNoRoute,          ///< Endpoints valid; no finite-weight route exists.
  kInvalidEndpoints, ///< Unknown room id(s), or \c from == \c to.
};
```

- `outPath` is `[from, …, to]` inclusive, ≥ 2 entries on `kOk`; consecutive
  entries are joined by navigation edges. On any non-`kOk` result `outPath`
  is cleared (atomic: a failed query never leaves a stale path).
- `from == to` is `kInvalidEndpoints`, matching `connectRooms`' former
  rejection of self-loops. "Already there" is a character-location question
  for SIM-012, not a pathfinding outcome.
- Unknown ids fail for *either* endpoint, including the invalid sentinel id;
  nothing throws on bad input.

### 3.6 Algorithm: Dijkstra consuming the seam

Weighted-graph shortest path, so the algorithm is Dijkstra rather than BFS —
even though uniform weights make today's results identical to BFS. The seam
function is the whole cost model; the algorithm never inspects doors itself.

Determinism (the house rule, applied):

- Adjacency lists iterate in door definition order; relaxation order is fully
  determined by the sorted graph.
- The priority queue breaks ties by `(distance, RoomId)` — total order, no
  pointer or hash dependence; the predecessor recorded for a vertex is the
  first strict improver under that order.
- Float arithmetic runs in a fixed operation order, so the same graph and
  environment state always yield bit-identical results. With a two-valued
  cost (1 vs 2) genuine ties exist — e.g. one closed hop versus two open
  hops — and the `(distance, RoomId)` order makes the winner deterministic.
- Upgrade path (not built): a richer `edgeWeight` body changes only that
  function; A* inherits the same signature when a heuristic exists.

**Cost per query.** The graph *structure* is built only at compile time; what
runs per query is the search itself — a full Dijkstra, O(E log V), with no
result caching. That is deliberate at the planned scale (M1's "small
multi-room environment"; edges are doors): the search costs microseconds,
weights are read live so there is no cache-invalidation surface, and identical
queries over identical state always yield bit-identical answers. If profiling
later shows hot usage (SIM-012's many characters querying every decision tick,
M2's GOAP planner fanning out queries), the upgrade path is consumer-side and
API-compatible: per-source Dijkstra tree caching ("routing tables") or
per-step memoization of identical `(from, to)` queries — owned by the caller
that knows the freshness semantics, keeping SIM-011 itself stateless.

### 3.7 Removal of the connectivity store

Per decision 3 (§1.3), SIM-008's explicit connectivity is removed:

| Removed | Was |
|---|---|
| `Environment::connectRooms` | the only writer of `exits_` |
| `Environment::isConnected` | query on `exits_` |
| `Environment::exits` | query on `exits_` |
| `exits_` + `addExitSorted`/`removeExit` + compile's pruning pass | the store itself |

Consequences, stated plainly:

- **Doors become the single source of connectivity.** "Room connections and
  door state cannot disagree silently" (SIM-009's guarantee) becomes trivially
  true: there is no second store.
- **SIM-008's acceptance criterion "rooms can be created and connected" still
  holds** — rooms are connected *through doors* (SIM-009). The disconnected-
  regions criterion is unchanged: a room with no doors is isolated.
- **Test migration:** `test_room_definitions.cpp`'s connectivity cases move to
  door-based equivalents (isolated room, no-route-across-gap) or into
  `test_navigation.cpp`; `test_doors.cpp`'s one `connectRooms` fixture line is
  dropped (doors never needed it).
- **Docs updated in the same change:** `docs/systems/rooms.md` (connectivity
  section), `docs/systems/blueprint-compilation.md` (pruning mention),
  `docs/systems/doors.md` (gating wording), `environment.hpp` file comment.
- The blueprint editor is unaffected (it never touched connectivity).

### 3.8 Guarantees

- **Soundness**: every `kOk` path is a sequence of rooms whose every hop is
  backed by a door that is *not locked* at query time (closed doors are
  crossable at base + 1).
- **Optimality (within the query state)**: `shortestPath` returns a
  minimum-total-weight route under the current `edgeWeight` body.
- **Structure stability**: the graph changes exactly when `compile` runs;
  door mutation never touches it (weights are computed live).
- **Purity**: `build` reads only the compiled runtime state; querying does not
  mutate. Same inputs ⇒ bit-identical results.
- **Exception safety**: the graph is built in locals inside compile's
  build-then-commit pass; `findPath` fails safe on invalid input.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/navigation.hpp` | new — `NavigationEdge`, `PathResult`, `NavigationGraph`, `edgeWeight` |
| `src/world/navigation.cpp` | new — build, Dijkstra, weight seam |
| `include/barricade/world/environment.hpp` | add `findPath`/`navigation()`; remove connectivity API; file-comment updates |
| `src/world/environment.cpp` | compile builds + commits the graph; remove `exits_` machinery |
| `CMakeLists.txt` | add `src/world/navigation.cpp` to the `barricade_core` source list |
| `tests/test_navigation.cpp` | new — tag `[navigation]` |
| `tests/CMakeLists.txt` | register `test_navigation.cpp` |
| `tests/test_room_definitions.cpp` | migrate connectivity cases (§3.7) |
| `tests/test_doors.cpp` | drop the `connectRooms` fixture line |
| `docs/systems/navigation.md` | new system doc (doors.md template) |
| `docs/systems/rooms.md`, `blueprint-compilation.md`, `doors.md` | connectivity-removal updates (§3.7) |
| `CONTEXT.md` | add the **Path** term; no *Connection* term (the store is gone) |

No changes to `Blueprint`, `WorldState`, `RoomRuntime`, events, or the editor.

## 5. Resolved questions

| Question | Resolution |
|---|---|
| What are the graph's vertices and edges? | Vertices = rooms (`RoomId`). Edges = **one per door** (parallel doors ⇒ parallel edges), referencing the door by authoring coordinates. Undirected. (§3.1) |
| Do door-less `connectRooms` connections become edges? | No — and `connectRooms`/`exits` are **removed entirely**: one connectivity structure. (§3.7) |
| How are edges weighted? | **Base 1.0; closed +1; locked ∞** (rev. 6), behind the `edgeWeight`/`doorCrossingCost` seam. Room-size/area weighting deferred; `RoomRuntime` unchanged. (§3.4) |
| Graph lifetime and ownership | Owned by `Environment`, rebuilt inside `compile()` (same single-writer pass as walls/doors). Queried via `Environment::findPath`. Never rebuilt on door open/close — weights are live. (§3.2) |
| Who computes door↔room-pair mapping | `build`, from `roomsRuntime().wallIndices` inverted and matched against door `wallIndex`. (§3.3) |
| Algorithm | Dijkstra consuming the seam; uniform weights make today's results BFS-equivalent. (§3.6) |
| Path granularity | Room-level `std::vector<RoomId>`; door references live on edges for SIM-012's future use. |
| `from == to` | `kInvalidEndpoints` (§3.5). |
| Result type | `PathResult` enum + cleared-on-failure out-parameter; `Status` is not extended. |
| Domain term | **Path**: an ordered list of rooms, starting and ending at query endpoints, in which each consecutive pair is joined by a navigation edge; _Avoid_: route, trajectory. |
| Least-bad routing / A* / cost models | Out of scope (§1.4); the seam and the door references are the extension points. |

## 6. Verification

- Build clean: `cmake --build build -j$(nproc)`; all existing tests pass after
  the §3.7 migration (the connectivity removal is the only behavioural change
  to existing suites; everything else is additive).
- New `tests/test_navigation.cpp` (tag `[navigation]`), covering at least:
  - **Known graphs, success**: chain A–B–C finds `[A,B,C]` and `[C,B,A]`
    (freshly compiled environments have every door `kClosed`, so every edge
    carries base + 1 — routes are hop-optimal until doors are opened); a
    graph built twice yields identical adjacency and identical paths
    (bit-level determinism).
  - **No route**: two rooms with no door between them ⇒ `kNoRoute`,
    `outPath` empty — including the regression case "no door-less edges":
    rooms that *would* have been `connectRooms`-linked still return no route.
  - **Invalid endpoints**: unknown id, invalid sentinel id, `from == to`
    (both orders) ⇒ `kInvalidEndpoints`, `outPath` empty.
  - **Cost policy table**: `doorCrossingCost` returns base `1.0` for
    `kOpen`/`kBroken`/`kDestroyed`, `2.0` for `kClosed`, `+∞` for `kLocked` —
    covering all five statuses, which matters because only `kOpen`/`kClosed`
    are mutable through today's public API (no lock/damage operations exist).
  - **Door-state integration** (real blueprints + `Environment`): two rooms
    sharing a wall with a door — `kOpen` ⇒ route exists; `kClosed` ⇒ route
    *still* exists (closed is passable at base + 1); the locked-blocking case
    is covered by the policy table (unreachable through the API).
  - **Cost preference**: a graph offering both an all-open route and a
    closed-crossing route returns the all-open route (lower total weight); a
    tie (one closed hop vs two open hops) resolves deterministically under
    the `(distance, RoomId)` order.
  - **Open-then-query**: open the door, query without recompiling ⇒ the hop
    drops to base weight; close it ⇒ rises to base + 1 (live weights, no
    rebuild).
  - **Compile rebuild**: add a door to the blueprint and recompile ⇒ the edge
    exists; structure changes only via compile.
  - **Parallel doors**: two doors between one room pair ⇒ two edges
    (`edges(id)` shows both), one route.
  - **Weight seam**: `edgeWeight` returns `1.0` for open-door edges and
    `2.0` for closed-door edges (base + 1), and `+∞` for an unknown-door
    edge, checked directly.
  - **Degenerate cases**: empty environment (build succeeds; every query
    `kInvalidEndpoints`); isolated room (compiled, no doors) ⇒ `kNoRoute`.
  - **Path validation helper** (test-local): asserts `outPath[0] == from`,
    `outPath.back() == to`, no duplicates, every consecutive pair is joined by
    an edge whose door is unlocked, and the path's total `doorCrossingCost`
    equals the Dijkstra distance — run over every `kOk` result, satisfying
    "path results can be validated".
  - Fixture reuse: `tests/fixtures/blueprints/two_rooms_door.json`,
    `two_rooms_two_doors.json` and `t_junction.json` compile through
    `Environment` as graph inputs where they model the case.
- `docs/systems/navigation.md` written alongside implementation (doors.md
  template: model, seam, determinism, boundaries).