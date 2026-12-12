# Implementation Proposal — SIM-012: Implement movement system

| | |
|---|---|
| **Ticket** | [#12 — SIM-012](https://github.com/ajare/barricade/issues/12) |
| **Milestone** | M1 — Core simulation |
| **Status** | Proposed (rev. 7 — six reviewer decisions on record (§1.3: R1 always-present `MovementState`; R2 movement opens doors and restores them; R3 blocked agents re-plan or give up; R4 legs store a waypoint vector; R5 routes carry their door decisions; R6 doors are referenced by compile-time index — O(1) random access, no coordinate scans on any hot path); the remaining decisions in §1.4 are proposals, flagged for review) |
| **Depends on** | SIM-010 (#10, character runtime state) ✅, SIM-011 (#11, navigation graph) ✅, SIM-004 (#4, clock and scheduler) ✅ |
| **Blocks** | #15 (SIM-015, player movement orders), #16 (SIM-016, turn and time resolution), #24 (SIM-024, action definitions), #43 (SIM-043, threat planning and movement) |

## 1. Scope

Ticket purpose, verbatim:

> Move characters along valid routes over simulation time.

Ticket implementation details, verbatim:

> - Implement `MovementSystem` with explicit movement state and progress.
> - Represent movement as a time-consuming operation.
> - Track the current path segment and destination.
> - Detect arrival and invalidated paths.
> - Support interruption and cancellation.
> - Do not let the movement system choose character goals; it executes
>   movement requested by an action or other authorised simulation
>   operation.

Acceptance criteria, verbatim:

> - Characters move between rooms over simulation time.
> - Movement cannot pass through impassable objects.
> - Movement can be interrupted.
> - Arrival and path invalidation are reported reliably.

### 1.1 Terminology used in this proposal

- **Path** (`CONTEXT.md`, SIM-011): an ordered list of rooms, starting and
  ending at the movement endpoints, in which each consecutive pair is joined
  by a navigation edge. Movement consumes a route — an edge chain that
  induces a Path — and never produces one (R5).
- **Navigation edge** (SIM-011): the door-derived link between two rooms,
  carrying the door's authoring coordinates (`doorRoom`, `doorEdgeIndex`,
  `doorT`), the door's compile-time index (R6), and the neighbour room.
  A movement's route **is** a chain of navigation edges — the door
  choices Dijkstra made travel with the route
  (R5); no downstream re-selection exists.
- **Leg** (this proposal, implementation term): one sub-move of a
  movement, wholly inside a single room: a polyline of straight segments
  through one or more waypoints (R4 — M1 always builds two: start + end).
  Not a domain term; not added to `CONTEXT.md`.
- **Doorway crossing** (this proposal, implementation term): the discrete
  transition from one room to the next through a door. Not a domain term.
- **Waypoint** (this proposal, implementation term): a strictly-interior
  point of a room used as a leg vertex; doorway waypoints sit
  `kDoorwayClearance` metres inside the room from the door's wall point.
- **Movement** (new `CONTEXT.md` term): the domain concept this ticket
  implements — see §4.

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Characters move between rooms over simulation time | Legs and doorway crossings are consumed against elapsed simulation time; positions advance per step (§3.1, §3.4) |
| `MovementSystem` with explicit movement state and progress | The `MovementState` entt component (status, path, legs, crossings, `legIndex`, `distanceRemaining`) + the per-step `updateMovement` system (§3.2, §3.4) |
| Movement as a time-consuming operation | Per-agent time-delta accounting (`lastUpdateAt`); a doorway crossing consumes its geometric length even though it stores no intermediate position (§3.4, §3.7) |
| Track the current path segment and destination | `MovementState::legIndex` and `MovementState::destination` (§3.2) |
| Detect arrival and invalidated paths | Arrival: last crossing resolves ⇒ `MovementCompleted`. Invalidation: a blocked route triggers a re-plan to the same destination (R3); if no route exists the agent gives up in place ⇒ `MovementInterrupted{kNoRoute}` (§3.4, §3.8) |
| Support interruption and cancellation | `cancelMovement` and supersession stop movement and report; mid-route invalidation re-plans (R3) or, with no route, ends in place (§3.3, §3.4) |
| Movement does not choose goals | `startMovement` takes an explicit route — a chain of navigation edges, door choices included (R5); **initial** route selection is SIM-015/SIM-024's job. On infeasibility the system re-plans to the **same destination** via `findPath` (R3) — it never selects or changes a goal (D4 as revised) |
| Movement cannot pass through impassable objects | Every position write goes through `setLocation`'s strict-interior validation (walls); at every crossing the door is resolved live: closed doors are opened, passed and restored (R2); locked/missing doors interrupt (§3.4, §3.6) |
| Arrival and path invalidation reported reliably | `MovementCompleted` / `MovementInterrupted` (new event types) plus the existing `CharacterMoved` / `CharacterEnteredRoom` catalogue entries, which waited for a consumer since SIM-005 (§3.5) |

### 1.3 Decisions on record (reviewer)

1. **R1 — `MovementState` is always present; `status` carries idleness**
   (reviewer): the component is attached to every character at spawn with
   `MovementStatus::kIdle` and is never detached — arrival, interruption
   and cancellation reset it to idle rather than erasing it. Queries
   therefore never answer `nullptr` for a valid character, and the state
   is inspectable uniformly for moving and stationary characters alike.
   (`findMovement` returns null only for invalid/stale/foreign tokens and
   non-character entities — the registry fail-safe posture, unchanged.)
2. **R2 — the movement system opens doors at crossings, and restores them**
   (reviewer): "The movement system has to handle opening doors. If a door
   is passable (eg closed but unlocked), then navigate the character
   through it, returning the door state to previous if required (eg
   closing it, if it was closed before)." Adopted behaviour: at crossing
   resolution, a `kClosed` door is opened (`Environment::openDoor`), the
   character passes, and the door is closed again — a `kOpen`/`kBroken`/
   `kDestroyed` door is passed untouched ("if required" — no requirement).
   This supersedes D1 and adopts D1′'s direction, with the restoration
   semantics the reviewer specified. (R3 later built on this: a genuinely
   blocked crossing — locked or missing door — no longer ends the
   movement outright but triggers a re-plan to the same destination;
   see R3.)
   Open sub-question: whether opening/closing charges extra simulation
   time (proposal: no — see §5).
3. **R3 — blocked agents re-plan; no route means give up** (reviewer):
   "The movement system should be able to handle passable doors. If an
   agent is genuinely blocked (eg a locked door they don't have the key
   for), then they must replan their route and start executing the new
   route. If there is no available route, then they give up and stay where
   they are, ending their movement." Adopted behaviour: passable doors are
   handled per R2 (open, pass, restore). When a crossing is **genuinely
   blocked** — the door is locked or missing, i.e. the hop cannot be
   executed — the movement system re-plans the route to the **same
   destination** via `Environment::findPath` and executes the new route;
   if no route exists, the agent gives up: stays at the current position,
   movement ends, reported. The destination is fixed at request time and
   never changed — the ticket's "do not choose goals" boundary holds (D4
   as revised).
4. **R4 — `MovementLeg` stores a waypoint vector** (reviewer): "MovementLeg
   should store a vector of Vec2, so it can have multiple waypoints if
   necessary in the future." Adopted shape: a leg is a **polyline** —
   `std::vector<Vec2> waypoints`, first point the start, last the end, all
   strictly inside the leg's room. M1 always builds exactly two waypoints
   per leg (start + exit); the vector shape is the extension point future
   sub-room routing (concave-room interior anchors, door-approach
   geometry) needs, so no API or struct-shape change lands with it.
5. **R5 — Routes carry their door decisions** (reviewer): "This seems
   like a problem: if Dijkstra can choose either Door, but Movement then
   always takes the first Door on the edge, then an Agent may go through
   a different Door to which the path-finding used." Adopted: the
   divergence is eliminated at the root — a movement's route **is** a
   chain of navigation edges, not a chain of room ids with hops
   re-resolved downstream. `findPath` gains an additive overload that
   also returns the predecessor edges it used (SIM-011 amendment, §3.6);
   `startMovement` takes that edge chain; `replan()` consumes the same
   overload. The door decision is made once, by navigation, and never
   re-made — D7 (first-in-definition-order hop re-resolution) is
   **withdrawn**. Door *state* is still read live at crossings (R2/R3
   unchanged): the edge fixes *which* door, live state decides *how* the
   crossing goes.
6. **R6 — Doors referenced by compile-time index, not coordinate scan**
   (reviewer): "We shouldn't use a linear scan based on 't' value. Use
   indices instead. The indices can be calculated at compile time, and
   won't change. Random access is O(1) and linear scan is O(N)."
   Adopted design: every door gets a **compile-time index** — its
   position in the compiled door list, in authoring order — stable
   across recompiles under the recorded M1 invariants (blueprint only
   grows; geometry immutable ⇒ compile deterministic). Navigation edges
   and door crossings carry the index; every lookup on a movement hot
   path — Dijkstra's per-edge weight resolution, crossing resolution,
   the open/close during a crossing — becomes O(1) bounds-checked
   random access via `doorByIndex` (§3.6). The coordinate-addressed
   public API (`doorStatus`/`openDoor`/`closeDoor(room, edgeIndex, t)`)
   is kept unchanged as the authoring/action surface — its lookups are
   low-frequency and off every movement hot path; indexing those too is
   a separate follow-up if wanted (flagged). Side benefit: the scan's
   epsilon first-match ambiguity (two doors within 1e-6 on one edge)
   disappears — each door is its own exact address.

### 1.4 Decisions proposed (flagged for review)

Beyond R1–R6, every judgement call below is **proposed**, not on record.
The load-bearing ones:

1. **D1 — withdrawn; superseded by R2.** The original proposal had
   movement refuse closed doors at crossing (`kDoorImpassable` interrupt),
   reading navigation.md's "the opening operation a closed door implies
   [is] SIM-012's business" as detect-and-report, and deferring the
   opening to SIM-024's open-door action. The reviewer overruled: the
   movement system executes the opening itself at crossing, restoring the
   door's state afterwards (R2, §3.4). What survives of the original
   reasoning: *player-facing* open/close-door actions — preconditions,
   durations, interruption policies — remain SIM-024's; movement's opening
   is part of executing a move, not a standalone action.
2. **D2 — Straight-line legs, strict-interior enforcement.** A leg is a
   polyline of straight segments between waypoints inside one room (R4 —
   M1 builds exactly two waypoints per leg). Every position write
   is validated (via `setLocation`) against the strict-interior invariant
   `pointInPolygon(position, room.vertices())` — SIM-010's recorded
   obligation on this ticket. A leg that would leave the room's interior
   (possible in concave rooms — the interior of a simple polygon need not be
   convex) is **interrupted** (`kPathInvalid`) rather than silently
   violating the invariant. Sub-room waypoint routing is deferred, matching
   SIM-011's documented boundary ("no sub-room waypoints") — but the
   polyline shape (R4) is the seam it will land on: future interior
   waypoints extend `MovementLeg::waypoints` with no API change.
3. **D3 — Doorway crossings consume time but no stored position.** The
   strict-interior invariant forbids storing a position in the doorway
   itself (the door point lies on a wall). A crossing therefore consumes
   its geometric length (2 × `kDoorwayClearance`) from the movement budget
   while the character's position stays at the exit waypoint, then flips
   room and position atomically to the entry waypoint. The doorway
   traversal is instantaneous in position, continuous in time.
4. **D4 — Explicit destination; reactive re-routing (revised per R3, R5).**
   `startMovement` accepts a route: a `std::vector<NavigationEdge>` — the
   door choices included (R5); it validates the edge chain against the
   navigation graph. **Initial** route selection is the caller's
   (SIM-015's order interpreter, SIM-024's move action, via
   `Environment::findPath`); there is no destination-only convenience
   overload — that boundary stands. The revision R3 brings: when the
   requested route becomes infeasible mid-execution, the movement system
   re-plans **to the same destination** via `findPath` and executes the
   new route. Re-routing is recovery of a requested goal, not goal
   selection: the destination is fixed at request time and never changed,
   abandoned or improvised; with no route available the agent gives up
   (R3) rather than inventing a partial alternative.
5. **D5 — Request semantics.**
   - Requesting movement while already moving **supersedes**: the old
     movement is interrupted with reason `kSuperseded` (reported), the new
     one starts. Latest request wins — the ergonomics SIM-015's order
     interpreter needs.
   - `cancelMovement` on a character that exists but is not moving is a
     **successful no-op** (the `openDoor`-on-open-door precedent); on an
     invalid/foreign token it is `kFailure`.
   - Destination == current room is **invalid**: a path must have ≥ 2
     rooms and `path.back() != path[0]`; since `path[0]` must equal the
     character's current room, "already there" is simply not a valid
     movement request. This discharges navigation.hpp's note that
     "`from == to` is a character-location question (SIM-012)": the answer
     is that movement to one's own room is rejected, not a no-op success.
6. **D6 — Speed is a constant seam; time is measured per agent.**
   `kDefaultMovementSpeed` (1.0 m/s) converts elapsed simulation time into
   distance. `CharacterProperties` is deliberately empty until SIM-030/032;
   the constant is the named seam those tickets replace. Movement consumes
   `world.now() − lastUpdateAt` per agent, so movement consumes exactly the
   simulation time that elapsed, whatever advanced it (scheduler step or
   direct `advance`).
7. **D7 — Parallel doors (WITHDRAWN by R5).** The original proposal had
   movement re-resolve each room-hop to the first edge in door definition
   order; the reviewer identified the divergence that creates (Dijkstra
   may have chosen a different, cheaper door for the same room pair, and
   the agent would cross a door route-finding never selected). Routes now
   carry their edges (R5), so no hop re-resolution exists — parallel doors
   are handled entirely inside SIM-011: Dijkstra picks by cost, ties break
   to the first in definition order (strict-improvement relaxation over
   definition-ordered edges), and the chosen edges travel with the route.
8. **D8 — Explicit iteration order.** `EntityRegistry`'s documentation
   warns that entt iteration order depends on create/destroy history and
   "code that needs an order must sort explicitly". `updateMovement`
   collects the moving entities and sorts by token every step, so multi-
   agent updates (and their event order) are deterministic by construction.

### 1.5 Out of scope

- **Goal selection, initial route selection**: SIM-015 (orders), SIM-024
  (actions), SIM-043 (threat planning). Movement executes given paths;
  its only routing is the reactive re-plan to the same destination when a
  route becomes infeasible (R3).
- **Door operations as player-facing actions**: movement opens and
  restores doors as part of crossing (R2); registering open/close-door as
  planner *actions* (preconditions, durations, interruption policies)
  remains SIM-024's.
- **Door events**: door state transitions publish no events — the
  `doors.md` boundary ("no door events") stands; observers poll
  `doorStatus`. (Consequence, noted for the record: within one step the
  open→pass→close window is not externally observable; if SIM-013/065
  ever need it, the catalogue types are a deliberate addition.)
- **Sub-room pathfinding / corridor geometry**: legs are straight; room
  convexity is assumed for leg feasibility, enforced fail-safe (D2).
- **Movement speed from character attributes**: SIM-030/032 fill
  `CharacterProperties`; the constant is the seam (D6).
- **Threat movement**: the API is character-scoped this milestone
  (`CharacterId`); SIM-039/043 generalise the legs/crossings machinery to
  agents (the crossing/leg structures carry no character-specific data).
- **Movement for world-object obstacles**: no obstacle entities exist yet;
  "impassable objects" today means walls (containment invariant) and
  impassable doors (crossing check).
- **Automatic system registration**: callers register `updateMovement`
  with the `Scheduler`; the update *sequence* across systems is SIM-016.
- **No changes** to `Blueprint`, `Scheduler`, `WorldState` layout,
  `NavigationGraph`, `CharacterState`, `AgentCatalog`, `RandomService`
  (movement consumes no randomness), or the editor.

## 2. Ground rules inherited

From SIM-001…SIM-011, unchanged:

- `Status` (`kOk` / `kFailure`) with out-parameters for *operations*;
  read-only queries return values. A multi-valued query outcome gets an
  enum (precedents: `DoorStatus`, `PathResult`) — hence
  `MovementInterruptReason`.
- Validate-once: `startMovement` validates the whole plan up front; a
  failed request changes nothing and fires no events (the
  `spawnCharacter` posture).
- The SIM-003 access contract: every entry point takes `WorldState&`;
  systems never own state; no globals.
- Identity is the entity token, never a component field (`CharacterState`
  precedent): `MovementState` carries no id.
- Determinism: ordered stores, explicit sort where iteration order
  matters, fixed float operation order, no hash order, no pointer values,
  no randomness.
- Fail-safe defaults: unknown ids answer `kFailure` / `nullptr`, never
  throw; the only theoretical throw is `std::bad_alloc`.
- Strong exception guarantee where mutation exists; events are enqueued,
  never dispatched from a publisher.

## 3. Design

### 3.1 The movement model: legs and crossings

Navigation answers *which rooms*; SIM-010 fixed *where* an agent is (a
world-space `Vec2`, strictly inside its room). Movement connects the two:
a Path is expanded once, at request time, into a deterministic sequence of
**legs** (straight moves inside one room) separated by **doorway
crossings** (discrete room transitions through a door).

```text
 Room A                                    Room B
┌───────────────────────────┐  ┌───────────────────────────┐
│                           │  │                           │
│  p0 ●──────────────▶ exit ●│  │● entry ──────▶ …          │
│   (start)      leg 0      │  │  (leg 1 / arrival)        │
│                           │  │                           │
└───────────────────────────┤  ├───────────────────────────┘
                        door ●   ← door point P on the shared wall;
                          (P)      exit/entry sit ±δ inside, δ = kDoorwayClearance
```

For a Path `[R0, R1, …, Rn]` (n hops):

- **n legs**: leg *i* lies wholly inside `R[i]` — a polyline from the
  character's current position (leg 0) or the previous crossing's entry
  waypoint (legs 1…n−1) to the exit waypoint of hop *i*'s door. M1 builds
  each leg with exactly two waypoints (start, end); the polyline shape is
  R4's extension point for future sub-room routing.
- **n crossings**: crossing *i* goes `R[i] → R[i+1]` through route edge
  *i*'s door; it consumes 2δ of movement
  budget and then flips room and position atomically (D3).
- **One arrival point**: the destination room's entry waypoint at the last
  door — strictly interior by construction, so arrival needs no extra
  geometry. Arrival *position* is room-granular; SIM-015+ may refine
  destinations to specific points later.

Waypoint placement (§3.6): the door point `P` lies on the shared wall; the
exit/entry candidates are `P ± n·δ` (n = the wall's unit normal), and the
candidate strictly inside each room wins. Every waypoint is validated
against the room's authored ring at request time; a door whose waypoints
cannot be placed fails the request (fail-safe).

Why not simpler/finer models, on record:

- *Room-granular positions only (update position on arrival)*: contradicts
  SIM-010's established `Vec2` location model and "explicit movement state
  and progress"; also gives perception (SIM-013) no mid-move positions.
- *Continuous traversal through the doorway (positions in the doorway)*:
  violates the strict-interior invariant — the door point is on a wall,
  and `setLocation` rejects boundary points. D3 is the honest compromise:
  continuous in time, discrete in position.
- *Per-room anchors to dodge concavity*: speculative geometry for a
  limitation D2 already handles fail-safe; deferred with sub-room routing.

### 3.2 `MovementState`: the explicit movement state

An entt component attached through the `enttRegistry()` seam (the
`CharacterState` pattern), **always present on every character**
(reviewer decision R1): `spawnCharacter` attaches it with
`MovementStatus::kIdle` alongside the `CharacterState`, and it is never
detached — `startMovement` overwrites the plan and sets `kMoving`;
arrival, interruption and cancellation reset it to `kIdle` and clear the
plan fields. `status` is the query: `kMoving` means a plan is active, and
`findMovement` answers null only for invalid tokens and non-characters.

```cpp
// include/barricade/world/movement.hpp (sketch)

/// \brief Why a movement ended before arrival.
enum class MovementInterruptReason {
  kNoRoute,      ///< Genuinely blocked and no available route to the
                 ///< destination — the character gives up (R3). Also the
                 ///< outcome when a re-plan cannot be built.
  kPathInvalid,  ///< The current leg is not physically executable and a
                 ///< re-plan cannot help: a leg write would leave the
                 ///< room's interior (concave clip, D2) — unchanged
                 ///< geometry reproduces the failure deterministically.
  kCancelled,    ///< cancelMovement() was called.
  kSuperseded,   ///< A newer movement request replaced this one.
};
// (kDoorImpassable removed by R3: a blocked crossing is no longer
// terminal — it triggers a re-plan; the give-up reason is kNoRoute.)

/// \brief One sub-move, wholly inside one room: a polyline of straight
/// segments through its waypoints (R4). M1 always builds two waypoints
/// (start, end); the vector shape is the extension point for future
/// sub-room routing.
struct MovementLeg {
  RoomId room; ///< The room this leg is inside.
  std::vector<Vec2> waypoints; ///< ≥ 2 points, first = start, last = end,
                               ///< each strictly inside `room`.
};

/// \brief One doorway crossing: the hop between consecutive legs.
/// Built from the route's navigation edge (R5).
///
/// The door is referenced by its compile-time index (R6) — O(1),
/// bounds-checked random access into the compiled door list. The index
/// names the exact DoorRuntime instance: no scan, no epsilon matching,
/// no first-match ambiguity. Indices are stable across recompiles under
/// the recorded M1 invariants (blueprint only grows; geometry
/// immutable), and every use is bounds-checked fail-safe.
struct DoorCrossing {
  RoomId to;              ///< The room entered after the crossing.
  std::size_t doorIndex;  ///< The door's compile-time index — copied
                          ///< from the route edge (R6).
};

/// \brief What `distanceRemaining` is counting down.
enum class MovementPhase {
  kLeg,      ///< Walking legs[legIndex]'s polyline (first → last waypoint).
  kCrossing, ///< Paying crossings[legIndex]'s 2δ length (position parked
             ///< at the leg's last waypoint until the crossing resolves).
};

/// \brief Whether a movement plan is active.
enum class MovementStatus {
  kIdle,   ///< Not moving; the plan fields hold no active movement.
  kMoving, ///< A movement plan is active and being consumed.
};

/// \brief Per-character movement state (SIM-012). Inert data — behaviour
/// lives in updateMovement. No identity field (SIM-010 rule). Always
/// present on characters (R1); `status` distinguishes idle from moving.
struct MovementState {
  MovementStatus status = MovementStatus::kIdle; ///< Active plan or not.
  std::vector<RoomId> path;            ///< Requested path, [start … destination];
                                       ///< empty while idle.
  RoomId destination;                  ///< Arrival room (== path.back()).
  std::vector<MovementLeg> legs;       ///< One leg per room before the destination.
  std::vector<DoorCrossing> crossings; ///< One crossing per leg (same index).
  Vec2 arrivalPoint;                   ///< Final position, strictly inside destination.
  std::size_t legIndex = 0;            ///< Current leg — the "path segment".
  MovementPhase phase = MovementPhase::kLeg; ///< What is being paid for.
  float distanceRemaining = 0.0f;      ///< Metres left in the current phase
                                       ///< (leg length, or the crossing's 2δ).
  SimTimePoint lastUpdateAt{};         ///< Last time movement consumed time (D6).
};
```

Ownership follows the SIM-003 contract: the component lives on the
character's registry entity (state via the entt seam); nothing in the
movement code holds a second copy or a world reference. Resetting to idle
clears the plan vectors, so an idle `MovementState` is small and inert.
Destroying the character destroys the component with it — silently (no
`MovementInterrupted` for a dead character; `EntityDestroyed` already
reports the fact, §3.8).

### 3.3 The request API: `startMovement`, `cancelMovement`, `findMovement`

Free functions taking `WorldState&` (the `character.hpp` pattern), callable
from anywhere — scheduler tasks, future action handlers, tests:

```cpp
Status startMovement(WorldState &world, CharacterId id,
                     std::vector<NavigationEdge> route);
Status cancelMovement(WorldState &world, CharacterId id);
const MovementState *findMovement(const WorldState &world,
                                  CharacterId id) noexcept;
```

`startMovement` takes the route as a chain of navigation edges (R5) —
exactly what `findPath`'s edge-returning overload outputs (§3.6). The
caller hands over the door choices Dijkstra made; movement validates them
but never re-picks. Validate-first, nothing mutates on failure (no events,
no component change, the existing movement — if any — untouched):

1. The character exists and carries a `CharacterState` (`findCharacter`).
2. `route.size() ≥ 1` (at least one hop) and the destination —
   `route.back().to` — differs from the character's current room (D5).
3. Freshness: `route[0]` is incident to the character's current room
   (`route[0] ∈ navigation().edges(currentRoom)`); a stale route (the
   character moved since selection) is rejected, not repaired.
4. Chain continuity: `route[i+1] ∈ navigation().edges(route[i].to)` for
   every consecutive pair, and every visited room is a compiled room
   (`navigation().hasRoom`). Edges not in the graph, or a broken chain,
   fail here.
5. Geometry (validate-once): resolve each edge's door runtime
   (`Environment::doorByIndex(edge.doorIndex)`, §3.6 — bounds-checked;
   an out-of-range index fails the request), compute the exit/entry
   waypoints and the arrival point, and verify each is strictly inside
   its room's authored ring. A door whose waypoints
   cannot be placed (degenerate corner geometry at the chosen δ) fails the
   request.

On success: if the character was already moving, publish
`MovementInterrupted{kSuperseded}` for the old movement first (D5); build
the legs/crossings in locals (the room path is derived: current room, then
each edge's `to`; each crossing copies its edge's door index);
commit them into the character's `MovementState` (always present, R1 —
the plan is overwritten), set `status = kMoving` and
`lastUpdateAt = world.now()`.

`cancelMovement`: character exists and is moving ⇒ publish
`MovementInterrupted{kCancelled}`, reset the state to `kIdle` (plan
cleared), `kOk`. Character exists but is idle ⇒ `kOk` no-op
(idempotent-cancel ergonomics; the `openDoor`-on-open-door precedent).
Invalid/foreign token, or a live non-character entity ⇒ `kFailure`,
nothing changes.

`findMovement`: the fail-safe query — the character's `MovementState`, or
`nullptr` for invalid, stale, foreign tokens and live non-character
entities. Non-null for every character, moving or idle (R1); `status`
answers "is it moving?".

### 3.4 The system: `updateMovement`

The ticket's `MovementSystem` is the per-step system entry point — a free
function in the repo's system shape (`SimTask` = `void(WorldState&)`,
registered by the caller with `Scheduler::addSystem`; no automatic
registration in M1 — the update sequence across systems is SIM-016). A
system class would buy nothing today and would fight the access contract's
stateless-function shape; the named deliverables (movement state,
progress, arrival/invalidation detection) all live in `MovementState` +
this function.

Per step, per **moving** agent — the registry's `MovementState` view
filtered to `status == kMoving`, processed in ascending token order (D8)
— with `budget = kDefaultMovementSpeed × (world.now() − lastUpdateAt)`
in metres:

```text
pre-check:  position strictly inside legs[legIndex].room?      (D2 safety net;
            no ⇒ re-plan (R3): current room == destination     also catches
            ⇒ ARRIVE (goal reached however the agent got here);
            else replan() or give-up)                          external relocation
                                                                and recompile staleness
loop while budget > 0:
  if phase == kLeg:
    consume = min(budget, distanceRemaining)
    write position `consume` further along legs[legIndex]'s polyline
          (internal pointAtDistance: walks the segments in order from the
           leg start — fixed float order, deterministic; M1 = one segment)
          through setLocation(legs[legIndex].room, p)
          (per-write validation: a write failing ⇒ interrupt kPathInvalid —
           terminal, NO re-plan: unchanged geometry reproduces the same
           leg deterministically, see the re-planning property below)
    publish CharacterMoved{from, to} for the write
    budget −= consume; distanceRemaining −= consume
    if distanceRemaining > 0: break              (leg not finished)
    -- leg finished: enter the crossing phase --
    phase = kCrossing; distanceRemaining = 2δ    (crossing length, D3)
    continue
  -- phase == kCrossing --
  consume = min(budget, distanceRemaining)
  budget −= consume; distanceRemaining −= consume
  if distanceRemaining > 0: break                (mid-doorway at step end;
                                                   the partial payment is kept)
  -- crossing fully paid: resolve it (the door window — R2) --
  door := doorByIndex(crossing.doorIndex)   (O(1), bounds-checked — R6)
  if door == nullptr or door->status == kLocked:
      -- genuinely blocked (R3): re-plan to the same destination --
      replan(); break        (replan gives up in place if no route exists)
  opened := false
  if door->status == kClosed:
      openDoorByIndex(crossing.doorIndex)   (kClosed → kOpen;
                                             must succeed — defensive
                                             failure ⇒ interrupt
                                             kPathInvalid, nothing to
                                             restore yet)
      opened := true
  setLocation(crossing.to, next leg's waypoints.front() — or
              arrivalPoint on the last leg)   (flip fails ⇒ if opened,
              closeDoorByIndex first, then interrupt kPathInvalid)
  publish CharacterMoved + CharacterEnteredRoom
  if opened: closeDoorByIndex(crossing.doorIndex)  (restore: the crossing
                                                    found it kClosed)
  if legIndex + 1 == legs.size(): ARRIVE; break
  legIndex++; phase = kLeg; distanceRemaining = len(legs[legIndex])
  (polyline length = Σ segment lengths, fixed order)
ARRIVE: publish MovementCompleted{character, destination};
        reset to kIdle (status, plan cleared)
```

`replan()` and `giveUp()` — the R3 recovery procedures, triggered by a
genuinely blocked crossing (door locked or missing at resolution) or a
failed pre-check:

```text
replan():
  from := the character's current room (AgentState)
  if from == destination: ARRIVE           (goal reached — e.g. external
                                            relocation into the destination)
  findPath(from, destination, route) ≠ kOk ⇒ giveUp(kNoRoute)
      (the edge-returning overload — the new route carries its own door
       choices, §3.6; same buildPathFromEdges as startMovement: chain
       validation is trivially satisfied by construction, geometry and
       waypoint checks still run)
      ⇒ build fails ⇒ giveUp(kNoRoute)
  commit into MovementState: new path/legs/crossings/arrivalPoint,
  legIndex = 0, phase = kLeg,
  distanceRemaining = len(first leg)
  publish MovementReplanned{character, destination}
  (execution continues with the new plan — remaining budget included;
   lastUpdateAt untouched: re-planning consumes no time)

giveUp(reason):
  publish MovementInterrupted{character, reason}; reset to kIdle;
  character stays at the current position — "stay where they are"
```

Interruptions (any reason) follow the same shape: publish
`MovementInterrupted`, reset to `kIdle`, character stays at its last
validated position.

Properties of the loop, on record:

- **Time accounting (D6)**: `lastUpdateAt` advances to `world.now()` on
  every processed step. Leftover budget *within* a step carries across
  leg→crossing→leg boundaries through the loop; budget that the step
  cannot spend is not stored — movement consumes exactly the elapsed
  time. A step that ends mid-leg or mid-doorway keeps its progress in
  `distanceRemaining`/`phase` and resumes next step.
- **Zero/negative delta** (system run without time advancement): no
  movement, no events, `lastUpdateAt` untouched.
- **The invariant holds at all times** (SIM-010's obligation on this
  ticket, discharged): *every* position write goes through `setLocation`,
  which validates room and position together; the pre-check and the
  per-write validation make mid-route invalidation (recompile, external
  relocation, concave clip) an interruption, never a corrupt state.
- **Door handling at the crossing (R2)**: the door is touched **only at
  the resolution instant** — check → (open if `kClosed`) → position flip
  → (close if we opened it). The whole sequence runs inside the system
  step, in token order, so no other operation can interleave between a
  character's open and close. Consequences, by construction:
  - A `kClosed` door is opened, passed and **restored to `kClosed`**; a
    passable door (`kOpen`/`kBroken`/`kDestroyed`) is passed untouched —
    "returning the door state to previous if required" means a door
    **always ends a crossing in the state the crossing found it**.
  - The check happens at resolution, not at crossing *start*, so the state
    acted on is the state at the moment of passage: an external
    close/open between steps, or another character's crossing earlier in
    the same step, is seen and handled — concurrent characters serialise
    through open→pass→close with no closed-door window.
  - Every exit from resolution leaves the door as it was found: if the
    position flip ever failed after an open (unreachable given validated
    waypoints, but fail-safe), the close fires before the interruption.
  - Cancellation or destruction during the crossing *payment* touches no
    door: the operations are confined to resolution.
- **No door state is cached**: every crossing resolves the door live via
  `doorByIndex` at the moment of passage (O(1) random access, R6) — the
  same single source of
  passability truth SIM-009 established. A door closed mid-route no longer
  interrupts: it is opened, passed and restored (R2); a recompile (which
  resets every door to `kClosed`) has the character open and restore
  doors as the route continues.
- **Re-planning (R3)**: a genuinely blocked crossing (locked/missing
  door) and a failed pre-check trigger `replan()` — a fresh `findPath` to
  the **same destination**, validated and built exactly like a fresh
  request, with execution continuing from the current position (remaining
  budget included; re-planning consumes no time). Termination: the new
  route is the optimal route over the current door state, and `findPath`
  never relaxes a locked door — so the blocked hop cannot reappear in the
  new route; with no lock mechanics in M1, re-plans cannot chain at all.
  (Future lock/unlock mechanics could in principle chain re-plans under
  adversarial door toggling — revisit then; no retry cap is added in M1.)
  Segment-write failures (concave clips) deliberately do **not** re-plan:
  the room graph and geometry are unchanged at failure, so a re-plan
  deterministically reproduces the identical leg — terminal `kPathInvalid`
  is the only honest outcome.
- **Termination**: each loop iteration either exhausts the budget, breaks,
  or advances `legIndex`/arrives/re-plans; within a step the plan's units
  are finite and a re-plan swaps in one finite plan, so the loop is
  finite by construction.
- **Reentrancy**: `updateMovement` publishes (enqueues) but never runs
  handlers; it is not reentrant (a system must not call itself), matching
  the scheduler's documented posture.

### 3.5 Events: arrival and invalidation, reported reliably

Three new catalogue types (the deliberate three-place change: payload
struct + `AnyEvent` alternative + `kIsAnyEventAlternative`
specialisation), plus the two location events the catalogue has carried
since SIM-005 *waiting for a consumer* (`characters.md`: "a
`CharacterMoved` event waits for a consumer" — this is it):

```cpp
// events.hpp (additions)

/// \brief A character completed its movement (SIM-012).
struct MovementCompleted {
  CharacterId character; ///< Who arrived.
  RoomId destination;    ///< The room reached (payload snapshot).
};

/// \brief A character's movement ended before arrival (SIM-012).
struct MovementInterrupted {
  CharacterId character;             ///< Who stopped.
  MovementInterruptReason reason;    ///< Why (movement.hpp).
};

/// \brief A character's movement re-planned its route mid-execution
/// (SIM-012, R3). The movement **continues**: the original route became
/// infeasible and a new route to the same destination is now executing.
/// Proposed for review — rejectable; without it, re-plans are silent.
struct MovementReplanned {
  CharacterId character; ///< Who re-planned.
  RoomId destination;    ///< The unchanged destination (snapshot).
};
```

Emission rules (the reliability contract):

| Happening | Events, in order |
|---|---|
| Position write within a leg | `CharacterMoved{character, from, to}` (the `setLocation`-validated write) |
| Doorway crossing | `CharacterMoved` (exit → entry) then `CharacterEnteredRoom{character, room}` |
| Arrival | …then `MovementCompleted{character, destination}`; status reset to `kIdle` |
| Interruption (any reason) | `MovementInterrupted{character, reason}`; status reset to `kIdle`; position stays at the last validated write |
| Route re-planned (blocked crossing recovered) | `MovementReplanned{character, destination}`; execution continues with the new route (R3) |
| Cancellation | `MovementInterrupted{kCancelled}` at the `cancelMovement` call |
| Supersession | `MovementInterrupted{kSuperseded}` for the old movement, at the `startMovement` call that replaces it |

Ordering: events publish in occurrence order during the system step; the
bus resolves them at phase 5 in publication order; agents are processed in
token order (D8), so the full event sequence of a run is deterministic.
`CharacterMoved`'s payload is a position snapshot (SIM-005 semantics);
handlers must not assume the payload id still resolves.

Door open/close during crossings publish **no events** (the `doors.md`
"no door events" boundary stands): the operations are instantaneous at the
resolution instant and observable through `Environment::doorStatus`, and
the movement's own events already report the consequences that matter
(`CharacterEnteredRoom` — through a door, now possibly one the character
just opened). Door *events* remain a deliberate future catalogue addition
(§1.5), not an implicit one.

### 3.6 Geometry helpers and the small existing-code additions

**Waypoint computation** (internal to `movement.cpp`, exercised through
the public API):

1. Resolve the hop's door runtime through `Environment::doorByIndex`
   with the edge's `doorIndex` (R6, §below) → `DoorRuntime{wallIndex,
   wallT}`.
2. Door point `P = lerp(walls[wallIndex].start, walls[wallIndex].end,
   wallT)` — on the shared wall, by SIM-009's resolution.
3. Unit normal `n` of the wall; candidates `P ± n·δ`,
   `δ = kDoorwayClearance` (0.25 m — a named constant, not derived from
   door width: it is clearance *into the room*, and door width bounds the
   doorway, not the interior depth).
4. For each of the two rooms on the hop, the waypoint is the candidate
   strictly inside that room's authored ring
   (`blueprint().room(id)->vertices()`, via `pointInPolygon`). The rooms
   lie on opposite sides of their shared wall, so exit and entry are
   distinct and the crossing length is exactly 2δ.
5. No strictly-interior candidate ⇒ the request fails (fail-safe; a door
   this close to a corner cannot host leg geometry at this δ).

**Addition 1 — compile-time door indices + `doorByIndex` (R6).** Every
door gets a dense index at compile time: the position of its compiled
`DoorRuntime` in `Environment::doorsRuntime_` (authoring order). Under
the recorded M1 invariants — blueprint only grows, geometry immutable —
compile is deterministic and doors are only ever appended, so an
assigned index never changes; that is the stability property R6 relies
on. New public surface:

```cpp
// environment.hpp (additions)
/// \brief The compiled door at its index, or nullptr (bounds-checked).
const DoorRuntime *doorByIndex(std::size_t doorIndex) const;
/// Index-addressed open/close: the same validate-once transitions as
/// openDoor/closeDoor, resolved in O(1) with no coordinate lookup.
Status openDoorByIndex(std::size_t doorIndex);
Status closeDoorByIndex(std::size_t doorIndex);
```

Implementation: the index operations share one private runtime core with
the coordinate operations (`openDoor` resolves via the existing `findDoor`
scan, then applies the same core), so each transition has exactly one
implementation. The coordinate-addressed API is kept unchanged
(authoring/action surface; SIM-009 semantics including epsilon matching) —
its lookups are off every movement hot path (see §5). The earlier
`doorAt` accessor proposal is **superseded** by this addition: movement
never looks doors up by coordinates any more.

**Addition 2 — `EntityRegistry::tokenFromEntt` public.** The system
iterates the entt view of `MovementState` and must turn handles back into
tokens to publish events and call `setLocation`. `tokenToEntt` was made
public in SIM-010 for exactly this kind of sharing; its inverse joins it
(symmetric, same guardrail documentation).

**Addition 3 — `findPath` edge overload (SIM-011 amendment, R5).** The
existing `findPath(from, to, outPath)` returns room ids only; with
parallel doors, downstream hop re-resolution can diverge from the edges
Dijkstra actually chose. An additive overload also outputs the predecessor
edges of the winning route:

```cpp
// environment.hpp / navigation.hpp (additive — the existing signature
// is untouched for existing callers)
PathResult findPath(RoomId from, RoomId to,
                    std::vector<RoomId> &outPath,
                    std::vector<NavigationEdge> &outEdges) const;
```

The implementation records the relaxing edge per vertex during the
existing Dijkstra pass and unwinds it on `kOk` — no new search, no new
policy. Determinism is already in place: strict-improvement relaxation
over definition-ordered edges breaks parallel-door cost ties to the
first-defined door. `startMovement` and `replan()` consume this overload,
so the door decision is made exactly once, by navigation, and executed —
never re-made (R5). Ticket hygiene: implemented alongside SIM-012 (its
motivating consumer) and documented in navigation.md's boundaries; if the
reviewer prefers ticket separation, this becomes a small SIM-011-revision
issue first — flagged for review.

**Addition 4 — `NavigationEdge.doorIndex` (SIM-011 amendment, R6).**
Edges are built from doors at compile time, so each edge carries the
index of the door it was derived from:

```cpp
struct NavigationEdge {
  RoomId to;                 ///< The neighbouring vertex.
  RoomId doorRoom;           ///< Door reference: the authoring room.
  std::size_t doorEdgeIndex; ///< Door reference: ring edge index.
  float doorT;               ///< Door reference: position along the ring edge.
  std::size_t doorIndex;     ///< New (R6): the door's compile-time index —
                             ///< the exact DoorRuntime instance.
};
```

The coordinate triple stays on the edge (SIM-011's recorded edge
semantics; the triple remains reachable and meaningful for existing
consumers and logging — the index is additive, not a replacement).
`edgeWeight` then resolves live status in O(1) —
`doorByIndex(edge.doorIndex)` — instead of a per-edge coordinate scan,
so Dijkstra (pinned for every `findPath` and every R3 re-plan) stops
paying the lookup entirely. All edge construction sites are updated
(graph builder; tests); the graph builder assigns each edge its door's
index as it emits the edge pair.

**Constants** (in `movement.hpp`):

```cpp
inline constexpr float kDefaultMovementSpeed = 1.0f; ///< m/s — the speed seam
                                                     ///< SIM-030/032 replace.
inline constexpr float kDoorwayClearance = 0.25f;    ///< m — waypoint inset
                                                     ///< from a door's wall point.
```

### 3.7 The speed model

`CharacterProperties` is an empty placeholder until SIM-030/032, so speed
is the `kDefaultMovementSpeed` constant — a **named seam**, documented as
the replacement point when attributes land ("Agility modifies movement",
per the plan's SIM-032). Distance per unit time is a single float
multiplication in a fixed order: deterministic by construction, and the
same for every character (no per-definition speed exists yet to differ).

Time is measured per agent (`lastUpdateAt`, D6), so movement consumes
exactly the simulation time that elapsed regardless of who advanced it —
the scheduler's fixed step in production, direct `advance` in unit tests —
and a system step without time advancement moves nobody.

### 3.8 Failure modes and invalidation (the detection contract)

| Situation | Detection | Outcome |
|---|---|---|
| Door `kClosed` when the crossing is resolved | Live status via `doorByIndex` at the moment of passage (O(1), R6) | Opened (`openDoorByIndex`), passed, **restored to `kClosed`** (`closeDoorByIndex`) — the movement continues to arrival (R2) |
| Door `kOpen`/`kBroken`/`kDestroyed` at the crossing | Live status via `doorByIndex` | Passed untouched — no operation, no restoration ("if required") |
| Door `kLocked` or missing at the crossing | Live status via `doorByIndex` / bounds-checked null | **Genuinely blocked (R3):** re-plan to the same destination — a route exists ⇒ `MovementReplanned`, execution continues; no route ⇒ give up: `MovementInterrupted{kNoRoute}`, character stays put. Unreachable through today's API (no lock operation; doors are never removed) — defined ahead of the mechanics, like SIM-011's cost policy |
| Pre-check failure (external relocation across rooms; recompile staleness) | Position no longer strictly inside the leg's room | Current room == destination ⇒ `MovementCompleted` (goal reached); else re-plan (R3) — continue, or give up `kNoRoute` |
| Recompile resets doors to `kClosed` mid-move | Crossing check (row 1) | Doors are opened, passed and restored as the route continues — the character completes the move |
| Leg write would leave the room's interior (concave clip, D2) | Per-write `setLocation` validation fails | `MovementInterrupted{kPathInvalid}` — terminal, **no re-plan**: unchanged geometry reproduces the identical leg deterministically |
| Character relocated externally mid-move (cross-room) | Pre-check | Covered by the re-plan row above — re-planning treats the relocation as "the agent is now here; continue toward the goal if possible" |
| Character destroyed mid-move | Component dies with the entity; the view skips it | Silent — `EntityDestroyed` already reports it; no `MovementInterrupted` for a dead character |
| `cancelMovement` mid-move | Explicit call | `MovementInterrupted{kCancelled}` — no re-plan: an explicit stop is never recovered |
| New request while moving | `startMovement` supersedes | `MovementInterrupted{kSuperseded}`, then the new movement |
| Arrival | Last crossing paid | `MovementCompleted`; status reset to `kIdle` (component stays, R1) |

The invariant behind the table: **a movement either completes, continues
on a re-planned route, reports why it ended, or dies with its character —
there is no silent state.** Position is never left outside a room; the
movement system never writes a position that `setLocation` would reject;
and a blocked agent either finds another route to its (unchanged) goal or
stays where it is.

### 3.9 Determinism

- Legs, crossings and waypoints are computed once, at request time, in
  path order; no randomness anywhere in movement (`RandomService` is not
  touched).
- Per-step agent order is explicit: entities sorted by token (D8) — not
  entt's create/destroy-dependent iteration order.
- Float arithmetic runs in a fixed order (one distance, one
  interpolation per write); the same seed-free operation sequence yields
  bit-identical positions and event sequences (pinned by tests).
- Door transitions are part of the deterministic sequence: openings and
  restorations happen at resolution instants in token order, so the same
  operation sequence yields identical door-state histories.
- Event publication order is occurrence order; bus resolution is
  publication order (SIM-005 guarantees).

### 3.10 Guarantees

- **Soundness**: a character's stored position is always strictly inside
  its stored room (`pointInPolygon` holds at all times — SIM-010's
  invariant, enforced by routing every write through `setLocation`).
- **No impassable passage**: walls are enforced by the containment
  invariant; locked/missing doors block the crossing (R3: re-plan, or
  give up in place); closed doors are opened, passed and restored (R2). A
  character never ends up on the far side of a locked or missing door.
- **Goal persistence**: the destination is fixed at request time; the
  only routing movement performs is the reactive re-plan to that same
  destination when a route becomes infeasible (R3). It never selects,
  changes or abandons a goal, and a movement with no available route ends
  in place — never improvising a partial alternative.
- **Door-state preservation**: every crossing leaves its door in the
  state the crossing found it — `kClosed` doors come back closed,
  open/broken/destroyed doors are passed untouched (R2; holds by
  construction given the current door operations, including the
  fail-safe restore on a failed flip).
- **Complete reporting**: every movement ends in exactly one terminal
  event (`MovementCompleted` or `MovementInterrupted` with a reason), or
  dies with its character; route changes are reported as they happen
  (`MovementReplanned`, R3).
- **Validate-once**: a failed `startMovement`/`cancelMovement` changes no
  state and fires no events.
- **Fail-safe**: invalid tokens, unknown rooms, missing doors answer
  `kFailure`/`nullptr`/interruption; nothing throws on bad input.
- **Determinism**: same world setup + same operation sequence ⇒
  bit-identical positions, state and event log.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/movement.hpp` | new — `MovementInterruptReason`, `MovementStatus`, `MovementLeg`, `DoorCrossing`, `MovementState`, `startMovement`/`cancelMovement`/`findMovement`/`updateMovement`, the two constants |
| `src/world/movement.cpp` | new — request validation, waypoint geometry, the update loop, re-planning (`replan`/`giveUp`) |
| `src/world/character.cpp` | `spawnCharacter` attaches an idle `MovementState` alongside the `CharacterState` (R1); no API change to `character.hpp` |
| `include/barricade/world/events.hpp` | add `MovementCompleted`, `MovementInterrupted`, `MovementReplanned` (the three places each: struct, `AnyEvent` alternative, trait specialisation); includes `movement.hpp` for `MovementInterruptReason` (no cycle: movement.hpp never includes events.hpp) |
| `include/barricade/world/environment.hpp` / `src/world/environment.cpp` | **R6 (§3.6):** compile-time door indices; add `doorByIndex` + `openDoorByIndex`/`closeDoorByIndex` (shared private core with the coordinate operations); the coordinate-addressed API is unchanged. (The earlier `doorAt` accessor proposal is superseded.) |
| `include/barricade/world/navigation.hpp` / `src/world/navigation.cpp` | **SIM-011 amendments:** additive `findPath` overload outputting the route's predecessor edges (R5, §3.6); `NavigationEdge.doorIndex` + `edgeWeight` resolved via `doorByIndex` (R6, §3.6) |
| `tests/test_navigation.cpp` | extend: edge-overload coverage (single hop, multi-hop unwind order, parallel-door cost tie → first defined); `doorIndex` on built edges; equal-position duplicate doors get distinct indices (R6) |
| `include/barricade/core/entity_registry.hpp` / `src/core/entity_registry.cpp` | `tokenFromEntt` public (symmetric with `tokenToEntt`) |
| `CMakeLists.txt` | add `src/world/movement.cpp` to `barricade_core` |
| `tests/test_movement.cpp` | new — tag `[movement]` |
| `tests/CMakeLists.txt` | register `test_movement.cpp` |
| `docs/systems/movement.md` | new system doc (navigation.md/characters.md template: model, door policy, events, determinism, boundaries) |
| `docs/systems/navigation.md`, `doors.md`, `characters.md` | boundary wording updates: navigation.md's "the opening operation … SIM-012's business" resolved per R2 (movement opens closed doors at crossings and restores their state); characters.md's SIM-012 obligation marked discharged (`setLocation` routing); doors.md's "physical traversal … remains SIM-012" pointed at movement.md (the "no door events" boundary stands) |
| `CONTEXT.md` | add the **Movement** term (§4.1 below); *Leg*/*crossing*/*waypoint* stay implementation terms |

No changes to `Blueprint`, `Scheduler`, `WorldState` layout,
`NavigationGraph`'s structure or cost policy (the amendments are an
additive output and an additive edge field — not a new search and not a
new cost model), `character.hpp`, `door.hpp`, `room.hpp`,
`RandomService`, the event bus mechanics, or the editor.
(`spawnCharacter` gains one component attachment — implementation-only,
R1.)

### 4.1 `CONTEXT.md` addition (draft)

> **Movement**:
> A time-consuming operation that moves an agent along a Path over
> simulation time. Movement is requested by an action or another
> authorised simulation operation; the movement system executes it and
> never chooses an agent's goal.
> _Avoid_: travel, transit

### 4.2 New API surface at a glance

No state-owning **classes** are added — the repo's system shape is
structs + free functions over `WorldState&` (the `character.hpp`
pattern). The full new public surface:

| Symbol | Kind | Role |
|---|---|---|
| `MovementStatus` | enum (`kIdle`/`kMoving`) | R1: the component is always present; status is the query |
| `MovementPhase` | enum (`kLeg`/`kCrossing`) | what `distanceRemaining` counts down |
| `MovementInterruptReason` | enum (`kNoRoute`/`kPathInvalid`/`kCancelled`/`kSuperseded`) | why a movement ended before arrival |
| `MovementLeg` | struct | one sub-move inside one room — a polyline (`room`, `waypoints`; R4) |
| `DoorCrossing` | struct | one doorway transition (door's compile-time index + `to` room — R6) |
| `MovementState` | struct (entt component) | the whole movement state; no identity field (SIM-010 rule) |
| `startMovement` | free function | validated request (route = navigation-edge chain, R5): build the plan, supersede any current one |
| `cancelMovement` | free function | explicit stop (idempotent) |
| `findMovement` | free function | fail-safe query — non-null for every valid character |
| `updateMovement` | free function | the per-step system entry (the ticket's "MovementSystem"); registered as a `SimTask` |
| `kDefaultMovementSpeed` | constant | 1.0 m/s — the seam SIM-030/032 replace |
| `kDoorwayClearance` | constant | 0.25 m — waypoint inset from a door's wall point |
| `MovementCompleted` / `MovementInterrupted` / `MovementReplanned` | event structs | catalogue additions (three places each) |
| `Environment::doorByIndex` + `openDoorByIndex`/`closeDoorByIndex` | new methods | R6: O(1) bounds-checked door access by compile-time index (the `doorAt` accessor proposal is superseded) |
| `Environment::findPath` (edge overload) | additive method | SIM-011 amendment (R5): route + the predecessor edges Dijkstra used |
| `EntityRegistry::tokenFromEntt` | visibility change | private → public (symmetric with `tokenToEntt`) |

Internal to `movement.cpp` (not public): `buildPlan` — the shared
request-time plan builder used by both `startMovement` and `replan`
(validation, edge resolution, waypoint geometry); per-agent step
processing; `replan`/`giveUp` (R3).

**Interactions** (all via the SIM-003 access contract — `WorldState&`
in, no stored references):

- `startMovement` **reads** `findCharacter` (current room/position),
  `blueprint().room()` (rings for strict-interior checks),
  `environment().navigation()` (`hasRoom`, `edges` for edge-chain
  validation — R5) and `environment().doorByIndex` + `walls()` (waypoint
  geometry); **writes** the `MovementState` component through the
  `entities().enttRegistry()` seam; **publishes** `MovementInterrupted`
  (supersession) on `events()`.
- `updateMovement` **reads** `now()` (time delta) and door state live
  (`doorByIndex`, O(1) — R6); **writes** positions exclusively through `setLocation`
  (SIM-010's obligation, discharged); **calls** `openDoorByIndex`/`closeDoorByIndex`
  at crossings (R2) and `findPath` on re-plans (R3); **publishes** all
  five event types on `events()`.
- `MovementState` **composes beside** `CharacterState` on the character's
  registry entity — no inheritance, no second source of truth; the
  entity token remains the only identity.
- The `Scheduler` knows nothing about movement: `updateMovement` is an
  ordinary `SimTask` the caller registers; events resolve through the
  existing phase-5 bus mechanics; `EventRecorder` picks up the new types
  automatically (`variant_size`-driven subscription).
- Dependency direction stays world → core: `movement.hpp` includes only
  core headers (ids, vec2, time, status); `events.hpp` → `movement.hpp`
  one-way (no cycle). `RandomService`, `Blueprint` writes, `Scheduler`
  semantics and `WorldState`'s layout are untouched.

## 5. Resolved questions

| Question | Resolution |
|---|---|
| What does movement execute? | An explicit route — a `std::vector<NavigationEdge>` chain handed to `startMovement` — initial route selection *and* door choice are SIM-015/SIM-024's (via `findPath`'s edge overload, R5). When the route becomes infeasible, movement re-plans to the **same destination** via `findPath` (R3); it never selects or changes a goal (D4 as revised). |
| What is the movement state? | The `MovementState` entt component: `status`, path, legs, crossings, arrival point, `legIndex`, `phase`, `distanceRemaining`, `lastUpdateAt`. (§3.2) |
| Why is `MovementLeg` a waypoint vector? | R4: a leg is a polyline; M1 always builds exactly two waypoints (start + exit). The shape is the seam future sub-room routing (concave-room interior anchors, door-approach geometry) lands on — no API change when it arrives. Multi-segment interpolation is deterministic (fixed-order walk from the leg start); in M1 it degenerates to one segment. |
| When is `MovementState` attached — and detached? | At spawn: `spawnCharacter` attaches it `kIdle`; it is **never detached** — arrival/interruption/cancellation reset it to `kIdle` (reviewer decision R1). |
| How is movement time-consuming? | Legs and doorway crossings consume a per-step budget of `speed × elapsed time`; crossings consume 2δ with no stored intermediate position (D3, D6). |
| What happens at a closed door on the route? | The character opens it (`openDoor`), passes, and closes it again — the door ends `kClosed`, its pre-crossing state (reviewer decision R2). The movement continues; no interruption. |
| What happens at a locked door? | **Genuinely blocked (R3):** the movement system re-plans to the same destination via `findPath` (which never relaxes locked doors) and executes the new route; with no route, the agent gives up — stays where it is, `MovementInterrupted{kNoRoute}`. Unreachable through today's API (no lock operation); defined ahead of the mechanics. |
| What triggers a re-plan? | A genuinely blocked crossing (door locked or missing at resolution) and a failed pre-check (external cross-room relocation, recompile staleness). **Not** segment-write failures (concave clips): unchanged geometry reproduces the identical leg deterministically, so those stay terminal `kPathInvalid`. Proposed generalisation beyond R3's letter — rejectable. |
| Can re-planning loop? | Not in M1: `findPath` excludes the blocked (locked) hop from the new route, the new route is built from current state, and no lock mechanics exist to re-block it. Future lock/unlock mechanics: revisit (no retry cap added now). |
| What if the agent is relocated into its destination? | The movement ends as `MovementCompleted` — the goal is reached however the agent got there (R3 edge rule; proposed — rejectable). |
| Is a re-plan reported? | Proposed: yes — `MovementReplanned{character, destination}` (R3's "path invalidation reported reliably" reading). Rejectable: silent re-planning is deterministic and replay-reproducible without it. |
| Does a crossing ever change a door's state? | No: the door always ends a crossing in the state it was found — closed doors come back closed, open/broken/destroyed doors are passed untouched (R2, §3.10). |
| Does opening a door cost time? | **Open — proposed: no.** Door operations are instantaneous at the resolution instant; the crossing phase consumes the doorway length (2δ). If charging is wanted, the seam is the crossing-phase length (a named allowance constant) — flagged for the reviewer. |
| Where does a character end up? | The destination room's entry waypoint at the last door — strictly interior, room-granular (§3.1). |
| Where does the character walk? | Straight legs between validated interior waypoints; concave clips interrupt fail-safe rather than violate the invariant (D2). Sub-room routing deferred. |
| What reports arrival/invalidation? | `MovementCompleted` / `MovementInterrupted` (new) plus `CharacterMoved` / `CharacterEnteredRoom` (existing, finally consumed) — §3.5. |
| How is interruption/cancellation supported? | `cancelMovement` (idempotent), supersession by a newer request, and mid-route invalidation — all terminal events, §3.8. |
| Moving character destroyed? | Component dies with the entity; `EntityDestroyed` reports it; no `MovementInterrupted` (§3.8). |
| Multiple doors between one room pair? | No re-selection anywhere: Dijkstra chooses by cost (ties → first defined), the chosen edges travel with the route, and movement executes them (R5 — D7's first-defined hop re-resolution withdrawn; it could cross a door route-finding never picked). With R6's indices the choice is also *exact*: each edge carries its door's index, so parallel doors are distinct addresses — no epsilon first-match ambiguity. |
| Why are door indices stable across recompiles? | Compile is deterministic (fixed iteration over the blueprint's door list) and M1's recorded invariants say the blueprint only grows and geometry is immutable — so the compiled door list's prefix never changes and an assigned index never does (R6). Reviewer confirmation on record: this is not a concern — once compiled, the indices do not change; they function as immutable identifiers. Uses remain bounds-checked fail-safe regardless (`doorByIndex` → nullptr ⇒ the R3 blocked path) — robustness, not doubt. |
| Is the coordinate-addressed door API indexed too? | Not in this ticket: `doorStatus`/`openDoor`/`closeDoor(room, edgeIndex, t)` keep their existing scan + epsilon semantics as the authoring/action surface — their calls are player/action-frequency, off every movement hot path (Dijkstra weights, crossing resolution and crossing door operations are all O(1) now). Indexing the coordinate API as well (e.g. a compile-time coordinate→index map) is a small, separate follow-up if wanted — flagged for the reviewer. |
| Iteration order for multi-agent updates? | Explicit sort by token every step (D8), per the registry's documented warning. |
| Speed source? | `kDefaultMovementSpeed` constant seam until SIM-030/032 fill `CharacterProperties` (D6). |
| Threat movement? | Out of scope this milestone; legs/crossings carry no character-specific data, so SIM-039/043 generalise without restructuring. |

## 6. Verification

- Build clean: `cmake --build build -j$(nproc)` (and the ASan build, per
  repo precedent); all existing suites pass — the only changes to existing
  code are additive (`doorByIndex` + index door operations, `NavigationEdge.doorIndex`,
  `tokenFromEntt`, three event types).
- New `tests/test_movement.cpp` (tag `[movement]`), on `SimHarness`
  (seeded world + scheduler + `EventRecorder`), covering at least:
  - **Happy path, single hop**: two 10×10 rooms sharing an edge (the
    `test_characters` fixture shape; door authored at t=0.5, width 1.0,
    `two_rooms_door.json` as the fixture-based variant), character spawned
    at (5,5), door opened via `openDoor`. After `startMovement` with the
    route from `findPath`'s edge overload (R5):
    position advances 1.0 m per step toward (9.75, 5); arrival at
    **(10.25, 5)** — the exact entry waypoint (bit-level geometry
    assertion); `findMovement` reports `kIdle` after arrival (component
    still present, R1); event log contains
    `CharacterMoved` per write, `CharacterEnteredRoom(B)`,
    `MovementCompleted(B)` — in that order.
  - **Time consumption**: after N steps the travelled distance equals
    N × speed within float tolerance; total steps to arrival equals
    `ceil(totalDistance / speed)` for the fixture (5.25 m ⇒ 6 steps).
  - **Multi-room path**: A→B→C through `t_junction.json` (or the
    programmatic equivalent): both crossings resolve, two
    `CharacterEnteredRoom` events, arrival in C; legs inside the correct
    rooms throughout.
  - **Closed door opened, passed, restored** (R2): route over a door left
    `kClosed` (the compile default) ⇒ the character reaches the crossing,
    the door is opened and passed, and ends `kClosed` again
    (`doorStatus` after the resolution step shows the restored state);
    the move **completes** (`MovementCompleted`) with the same arrival
    position as the happy path.
  - **Open door stays open**: route over an `openDoor`-ed door ⇒ the door
    is still `kOpen` after passage — no unnecessary restoration.
  - **Door closed mid-route**: start with the door open, `closeDoor` it
    after one step ⇒ at the crossing the character opens it, passes and
    closes it again (net `kClosed`) — live door state at the moment of
    passage, no caching.
  - **Concurrent characters, one door**: two characters crossing the same
    closed door ⇒ both complete; the door ends `kClosed`; their
    open→pass→close sequences serialise in token order (deterministic).
  - **External change during the crossing payment**: door open, character
    mid-crossing, `closeDoor` between steps ⇒ resolution sees `kClosed`,
    opens, passes, restores — net `kClosed`.
  - **Recompile invalidation**: start moving, recompile (doors reset to
    `kClosed`; geometry immutable in M1) ⇒ the character opens/restores
    doors and completes the move. With changed geometry (future
    mechanics) the pre-check fires and the agent re-plans (R3) or gives
    up — never a silent stall.
  - **Re-plan and give-up machinery (R3)**: exercised end-to-end through
    the relocation trigger below, which drives the identical
    `replan()`/`giveUp()` code path — re-plan with an alternative route
    available (`MovementReplanned` recorded, same destination, arrival);
    give-up with none (`MovementInterrupted{kNoRoute}`, stays put). The
    locked/missing-door *trigger condition* itself is unreachable through
    the public API in M1 (no lock operation; doors are never removed) —
    documented ahead of the mechanics like SIM-011's `kBroken`/
    `kLocked`/`kDestroyed` notes, and integration-tested when lock
    mechanics land.
  - **Re-plan after external relocation (R3)**: mid-route, relocate the
    character into another connected room via `setLocation` ⇒ the
    pre-check fires, the agent re-plans from the new room to the same
    destination and arrives; relocating into the **destination** room
    ends the movement as `MovementCompleted` (goal reached).
  - **Give up stays put (R3)**: relocate the character into a room with
    no route to the destination ⇒ `MovementInterrupted{kNoRoute}`,
    position unchanged (strictly inside the room it was relocated to),
    status `kIdle`; a later step moves nobody.
  - **Interruption — cancellation**: `cancelMovement` mid-route ⇒
    `MovementInterrupted{kCancelled}`; character stops; a later step moves
    nobody; `cancelMovement` again ⇒ `kOk` no-op, no duplicate event.
  - **Interruption — supersession**: `startMovement` twice while moving ⇒
    first movement reports `kSuperseded`, second completes; positions
    deterministic.
  - **Invalid requests** (all `kFailure`, no state change, no events):
    empty route; destination == current room;
    route not incident to the character's current room (stale);
    broken chain (an edge not in `edges(route[i].to)`);
    unknown room in the route; edge whose door fails waypoint placement;
    unknown/foreign character
    token; live non-character entity.
  - **Parallel doors — the R5/R6 test**: a room pair joined by two doors
    (the later-defined one open, the earlier one closed, so Dijkstra
    prefers the later door by cost) ⇒ `findPath`'s edge overload returns
    the later door's edge, and the agent crosses **that** door — not the
    first-defined one. The crossing's `doorIndex` equals the returned
    edge's `doorIndex`, and resolves (R6) to exactly that `DoorRuntime`.
    (Pre-R5, D7 would have sent the agent through the closed
    first door — the divergence the reviewer flagged, pinned as fixed.)
  - **Index stability across recompile (R6)**: start moving, recompile
    mid-route (doors reset to `kClosed`; blueprint grows only) ⇒ the
    crossing's `doorIndex` still names the same door (same authoring
    coordinates, same status transitions); the movement completes.
  - **Duplicate-position doors are distinct (R6)**: two doors authored
    within `kGeometryEpsilon` of each other on one edge ⇒ distinct
    indices, distinct edges; each is individually addressable and
    crossable — the scan's first-match shadow (pre-R6) is gone.
  - **`doorByIndex` fail-safety**: out-of-range index ⇒ `nullptr`;
    `openDoorByIndex`/`closeDoorByIndex` out of range ⇒ `kFailure`, no
    state change, no events (validate-once).
  - **SIM-011 edge overload** (in `test_navigation.cpp`): single-hop and
    multi-hop routes unwind edges in travel order; equal-cost parallel
    doors break ties to the first defined; `kNoRoute`/`kInvalidEndpoints`
    leave `outEdges` untouched.
  - **Polyline legs (R4)**: every leg built through the public API has
    exactly two waypoints — pinned by a plan-shape assertion in the
    happy-path test (all waypoints strictly interior, first = start
    position, last = exit waypoint). Multi-waypoint execution has no M1
    trigger (no sub-room routing); the struct shape is pinned now, the
    behaviour becomes testable when that feature lands.
  - **Impassable objects**: across every recorded `CharacterMoved`,
    `pointInPolygon(to, room.vertices())` holds (walls never breached);
    the concave-clip case (a leg whose straight line exits a concave
    room's interior) interrupts with `kPathInvalid` — terminal, no
    re-plan — the documented limitation (D2), pinned as behaviour.
  - **Destruction**: destroy a moving character ⇒ `EntityDestroyed`
    recorded, no movement events for it, no crash on subsequent steps.
  - **Multiple agents**: two characters moving simultaneously progress
    independently; their events interleave in ascending token order, and
    two runs with the same operations produce the identical interleaving
    (the explicit sort, D8, not entt's history-dependent iteration).
  - **Zero-delta guard**: a system step with no time advancement moves
    nobody and fires nothing.
  - **Determinism**: two identical harness runs (same seed, same
    operations) produce bit-identical recorder logs.
  - **Spawn attachment + query fail-safety**: every spawned character
    carries a `MovementState` with `kIdle` from spawn (R1 — pinned
    directly after `spawnCharacter`); `findMovement` on
    invalid/stale/foreign tokens and live non-character entities ⇒
    `nullptr`, never throws.
  - Fixture reuse: `tests/fixtures/blueprints/two_rooms_door.json` and
    `t_junction.json` compiled through `Environment` where they model the
    case.
- `docs/systems/movement.md` written alongside implementation
  (navigation.md template: model, door policy, events, determinism,
  boundaries), and the three boundary-wording updates in §4.
- Ticket close-out: `gh issue comment 12` summarising the implementation
  + `gh issue close 12`, per the issue-tracker conventions.