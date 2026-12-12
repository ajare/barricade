# Navigation

SIM-011 (M1 — Core simulation) adds the navigation graph: weighted routing
between rooms through doors (see [CONTEXT.md](../../CONTEXT.md) for the Path
term). The graph answers one question for the rest of the simulation:
**which rooms can be reached from which, and at what cost?** It is built on
the door layer — see [doors.md](doors.md) — and rebuilt by the compile
pipeline described in
[blueprint-compilation.md](blueprint-compilation.md).

## The idea

The navigation graph is a weighted, undirected graph whose **vertices are
rooms** (identified by `RoomId`, the same identity `roomsRuntime()` uses)
and whose **edges are doors**: one navigation edge per door, emitted in both
directions. An edge exists **only where a door exists** — a door-less
connection is impossible, and a room with no doors is an isolated vertex.
Two rooms joined by two doors have two edges. Each edge references its door
by authoring coordinates `(doorRoom, doorEdgeIndex, doorT)` — the stable
door identity of SIM-009 — so its weight resolves against live door state at
query time.

```mermaid
graph LR
  A((Room A)) --- |"edge: one per door;<br/>weight: 1 open · 2 closed · ∞ locked"| B((Room B))
  B --- C((Room C))
  D((Room D)) x-.-x B
```

Room D has no door to anything: no edges, regardless of any other store.

## The cost policy

Navigation's cost policy is a pure function of door status:

| Door status            | Effective weight | Meaning                                          |
| ---------------------- | ---------------- | ------------------------------------------------ |
| `kOpen`                | base `1.0`       | unassisted crossing                              |
| `kBroken` / `kDestroyed` | base `1.0`     | the opening no longer seals the doorway          |
| `kClosed`              | base + 1 (`2.0`) | crossable, but an opening operation must happen first |
| `kLocked`              | `+∞`             | impassable: no opening operation exists yet      |
| unknown door           | `+∞`             | fail-safe; cannot happen for compiled edges      |

The policy is layered **on top of** SIM-009's physical passability, not a
replacement for it. `statusAllowsPassage` answers "can this door be passed
*unassisted*?"; navigation answers the planning question "is there a
feasible route, given that characters can open closed doors?" The +1 on a
closed door is the planning proxy for the opening effort. A route through a
closed door is therefore a legitimate `kOk` result — "closed doors are
respected" as a **routing cost**, not a barrier. Only a **locked** door
removes a route: Dijkstra never relaxes an infinite-weight edge, so a locked
door is indistinguishable from an absent one at query time. SIM-012
reconciled the two layers when it implemented movement: opening a closed
door along a route is an operation, not free passage — movement opens
closed doors at crossings and restores their state
([movement.md](movement.md)).

## The weight seam

The cost policy is exposed as a swappable seam: `doorCrossingCost(status)`
maps a door status to its crossing cost, and `edgeWeight(env, from, edge)`
resolves an edge's effective weight against live environment state through
it. The algorithm never inspects doors itself; the seam function is the
whole cost model.

Weights are **computed at query time and never stored on edges**, because
cost depends on live door state and the cost model is still in flux. The
uniform base weight of `1.0` is deliberate — a "better function later"
posture. Richer cost models (room areas, manhattan door distances) are
future work; the seam is the extension point, and replacing its body touches
neither the graph, the algorithm, nor the result type. `from` is part of the
signature for future asymmetric cost models and is unused today.

## Query semantics

`Environment::findPath` (and `NavigationGraph::shortestPath` directly) run
Dijkstra and return a three-way `PathResult`:

| Outcome             | Meaning                                                  |
| ------------------- | -------------------------------------------------------- |
| `kOk`               | Route found; `outPath` holds it.                         |
| `kNoRoute`          | Endpoints valid; no finite-weight route exists.          |
| `kInvalidEndpoints` | Unknown room id(s), or `from == to`.                     |

On `kOk`, `outPath` is `[from, …, to]` inclusive, with every consecutive
pair joined by a navigation edge whose door is unlocked. On any other result
`outPath` is cleared — a failed query never leaves a stale path. `from == to`
is `kInvalidEndpoints` ("already there" is a character-location question for
SIM-012, not a pathfinding outcome), and unknown ids fail for either
endpoint, including the invalid sentinel; nothing throws on bad input.

The algorithm is Dijkstra rather than BFS because the cost model is not
uniform: a closed hop costs base + 1, so a longer route through open doors
can legitimately beat a shorter one through a closed door. The seam is the
cost model, and the algorithm must minimise total weight, not hop count.
Priority-queue ties resolve by `(distance, RoomId)`: a total order with no
hash or pointer dependence, so genuine ties (one closed hop versus two open
hops) have a deterministic winner. Each query is a full Dijkstra, O(E log
V), with **no result caching**. That is deliberate at the planned scale:
the search costs microseconds, weights are read live so there is no
cache-invalidation surface, and identical queries over identical state
always yield bit-identical answers. Caller-side caching — per-source
Dijkstra trees ("routing tables") or per-step memoization — is the
API-compatible upgrade path if profiling later shows hot usage, keeping the
graph itself stateless.

## Lifecycle

`NavigationGraph` is a **derived runtime structure owned by the
`Environment`** and rebuilt inside `compile` — the codebase's established
single-writer pattern. Walls, room runtimes and door runtimes are all
discarded and rebuilt there, and the graph joins them in the same
locals-build-then-move-commit pass, so a failed build leaves the previous
runtime state intact. Consumers reach the graph through
`worldState.environment()` — via `Environment::findPath` and
`Environment::navigation()`; `WorldState` needs no changes.

The graph is **never rebuilt on door open/close**: doors are added only
through the blueprint, so the edge set changes only when `compile` runs.
Opening or closing a door changes *state*, not structure — the edge stays,
and its effective weight flips at query time through the edge's door
reference. The graph can never go stale from a door mutation.

## Determinism

Every backing store is ordered: vertices iterate in `RoomId` order and each
room's adjacency follows door definition order. Relaxation order is fully
determined by the sorted graph, and Dijkstra breaks ties by
`(distance, RoomId)`; float arithmetic runs in a fixed operation order. The
same environment state always produces bit-identical graphs, distances and
paths. No hash order, no pointer values.

## What this removed

SIM-011 removes SIM-008's explicit connectivity store: `connectRooms`,
`isConnected`, `exits` and the backing `exits_` list (including compile's
pruning pass). **Doors become the single source of connectivity**, and the
navigation graph becomes the single query surface. Two stores answering
"which rooms are connected" was the duplication being eliminated; after
removal, SIM-009's guarantee — *room connections and door state cannot
disagree silently* — becomes trivially true, because there is no second
store. (The removal rationale is in proposal §3.7.)

## Boundaries

- **Room-level only**: paths are `std::vector<RoomId>`; there are no
  sub-room waypoints or corridor geometry — SIM-012's legs add their own
  waypoint geometry on top of the room chain ([movement.md](movement.md)).
- **No movement execution**: arrival, interruption, and the opening
  operation a closed door implies are SIM-012's business
  ([movement.md](movement.md)).
- **No preference routing**: AI preference evaluation is separate.
- **No least-bad routing through locked doors**: a locked door removes the
  route entirely; "find the least-bad blocked route" is an M2 GOAP concern.
- **Extension points**: the `edgeWeight` seam (richer cost models) and the
  door references carried on each edge — SIM-012 consumes both: routes
  carry their `NavigationEdge` chains (door choices included), and edge
  weights resolve through each edge's compile-time door index.

## References

- Ticket: [#11 — SIM-011](https://github.com/ajare/barricade/issues/11)
- Proposal: `docs/proposals/sim-011-navigation-graph.md`
- Tests: `tests/test_navigation.cpp` (tag `[navigation]`)
- Related: [doors.md](doors.md) (the door layer the graph is built from),
  [rooms.md](rooms.md) (rooms and environment ownership),
  [blueprint-compilation.md](blueprint-compilation.md) (the compile pipeline
  that rebuilds the graph), [world-state.md](world-state.md) (SIM-003
  ownership), `CONTEXT.md` (Path glossary),
  `include/barricade/world/navigation.hpp`