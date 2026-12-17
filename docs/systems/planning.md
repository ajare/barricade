# Planning

SIM-025 (M2 — Objectives and decision-making) adds the GOAP planner: given
an objective and the world as the agent knows it, find the cheapest feasible
sequence of actions that satisfies it. This is the first *behaviour* of the
M2 decision chain — orders become objectives, candidates are scored and
committed (SIM-023), and planning is where a committed objective stops being
a held value and starts being a proposed sequence (plan principle 6's
triad: objective = *what*, plan = *proposed sequence*, action = *concrete
operation*). The vocabulary it searches over is the action layer's
([actions.md](actions.md)); the goals it maps come from
[objectives.md](objectives.md); the route costs come from the navigation
graph ([navigation.md](navigation.md)).

What ships is one entry point — `GOAPPlanner::plan(const
PlanningContext&)` in `include/barricade/world/goap_planner.hpp` /
`src/world/goap_planner.cpp` — a **pure function of its context**: no world
writes, no events, no scheduler interaction. The product is `Plan`, inert
data that plan management (SIM-026) tracks over time and the executor
(SIM-027) runs. The *plan* term itself is deliberately not in CONTEXT.md
yet: the triad's vocabulary lands with the behaviour it names, so it gets
its entry when SIM-026 manages a plan over time (SIM-024 §4.1's recorded
sequencing). Grounding, lens and planning-context are implementation
vocabulary of this layer and live here.

The design rationale, decision record and verification plan are in
[docs/proposals/sim-025-goap-planner.md](../proposals/sim-025-goap-planner.md);
the `[planner]` test suite (`tests/test_goap_planner.cpp`) pins every
claim below behaviourally.

## The idea

The search is a **uniform-cost forward search over grounded simulated
states**. SIM-024's declarations are kind-level — preconditions and effects
state predicate *kinds* — so expansion is over `(action, binding)` pairs:
the search decides *which* room, *which* door, *which* entity from the
context's candidate sets, grounds the binding by the type-matching rule,
drops candidates whose preconditions fail, applies the effects to a small
model state, and pushes the successor onto a min-heap frontier. The first
goal state popped is the cheapest feasible plan; the frontier exhausted or
bounded yields a reason-coded no-plan.

Uniform-cost rather than A\* or backward chaining: an admissible heuristic
over M2's small state space buys little, and uniform-cost is already
optimal for the cost model. The state space is finite (one room — `kInRoom`
is functional — times the moving flag, times door overrides, all bounded by
blueprint size and the search caps), edge costs are non-negative, and each
state settles at most once, so termination is structural, not hopeful.

## The planning context

`PlanningContext` is the planner's **only** world access — the ticket's
"explicit planning context containing only relevant agent knowledge and
physical constraints", made structural:

| Member | Role |
|---|---|
| `world` | physical constraints + the planner's own state |
| `nav` | route/cost source — `NavigationGraph::build(world.environment())`, shared |
| `planner` | whose knowledge gates the plan (`CharacterId`: `findMovement`, the `kMoving` lens, takes one; a `CharacterId` upcasts to `EntityId` for every knowledge/agent query) |
| `objectiveType` / `target` | the goal-mapping key and its payload (held **by value** — a reference member would dangle whenever a concrete payload is passed where `const ObjectiveTarget&` is taken, the conversion's temporary dying with the constructing statement; value semantics also fix the goal at construction, plan principle 9's snapshot) |
| `objectiveId` | pass-through for SIM-026's association and replay |
| `bounds` | `maxSteps` (32) / `maxStates` (4096) termination caps |

The context is a non-owning view over `world`/`nav`, valid for the duration
of the `plan` call — the house's query posture (`findAgent` /
`findKnowledge` take `const WorldState&` the same way).

## The lenses: how each predicate is evaluated

One lens per predicate — *which* source evaluates it — fixed by table,
never per call site (SIM-024 §3.3's "the planner's decision"):

| Predicate | Lens | Entry source | During search |
|---|---|---|---|
| `kInRoom` (planner) | self | `findAgent(planner)->room` | simulated room (functional) |
| `kInRoom` (other entity) | knowledge | `findKnownEntity(planner, e)->lastKnownRoom` | unchanged — belief is static within a plan |
| `kDoorPassable` / `kDoorBlocked` | world | `statusAllowsPassage(door.status)` | simulated view: live, minus overrides from planned door actions |
| `kAtDoor` | self | adjacency rule (below) | adjacency vs the simulated room |
| `kMoving` | self | `findMovement(planner)->status == kMoving` | simulated flag |
| `kKnowsAgent` | knowledge | `findKnownEntity(planner, agent) != nullptr` | unchanged |

Three structural notes. **(1)** The only `findAgent` call in the planner is
`findAgent(context.planner)` — other entities are known *or unknown*, never
observed authoritatively. "Planning respects known constraints and does not
use omniscient information" is therefore a property of the code path, not
of discipline. **(2)** Door state is physical, not informational: reading
live door status is using the building, not omniscience — the same category
as the navigation graph. **(3)** The `kAtDoor` rule is the *adjacency*
rule, not a metric distance: the agent is at door `d` iff `d`'s wall is in
the agent's (simulated) room's boundary ring — derivable from shipped
runtime data, and in agreement with the navigation graph's own edge model
(a door whose wall has no room owner is never "at", and contributes no edge
either).

Knowledge is used without a staleness filter in M2: SIM-014's prune owns
ageing, objective candidate filtering is SIM-021's business, and a
stale-but-held belief beats no belief for planning. If stale beliefs ever
produce absurd plans, the filter lands context-side as an option — a lens
change is not the place.

## Grounding: bindings and the type-matching rule

SIM-024's rule, applied: *the kind's parameter fills the payload field of
matching type* — move's `RoomId` fills `kInRoom`'s room and
`RoomParameter`'s room; the door parameter's `DoorRef` fills every
`DoorRef` field; follow's `EntityId` fills `KnowsAgentPredicate`'s agent.
A predicate whose payload the parameter cannot fill does not ground — the
candidate is silently ineligible (not a failure: its absence from a
successful plan is the finding).

Binding candidates per kind, in fixed enumeration order (the determinism
contract):

| Kind | Binding candidates | Order |
|---|---|---|
| `kMove` | every graph vertex but the simulated current room | `RoomId` ascending |
| `kOpenDoor` / `kCloseDoor` | doors the agent is *at* — all of them; the kind's preconditions do the filtering | `doorsRuntime()` authoring order |
| `kFollow` | the goal's `EntityTarget.entity` — one candidate; `kKnowsAgent` gates it | — |
| `kWait` / `kStop` | `NoParameter` — one candidate; `kStop`'s `{kMoving}` precondition filters | — |

Every vertex is a move candidate, not just adjacent ones: the route query
compresses a multi-hop journey into one step — a move binding *is* "go to
room R by the best route under the simulated view". The intermediate rooms
are navigation's business; execution reproduces the route's door decisions
(movement.hpp R5), they are not separate plan steps.

## The objective→goal mapping

Planner-side (SIM-024 D8 — the action vocabulary stays objective-free),
exhaustive over the objective types: a type without a mapping row does not
compile.

| `ObjectiveType` | Goal predicates | Notes |
|---|---|---|
| `kMoveToLocation` | `{kInRoom{room}}` | the worked example |
| `kInvestigate` | `{kInRoom{room(point)}}` | point→room reduction, strict interior (`pointInPolygon`); a point on a wall or in no room is `kInvalidContext` |
| `kFollow` | `{kInRoom{lastKnownRoom(entity)}}` | provisional: knowledge-gated — an unobserved target is `kNoPlan`/`kGoalUnsatisfiable`, the entity named; full tracking semantics are SIM-027/028's |
| `kStay` | `{kInRoom{planner's room}}` | already true at entry → `kSuccess` with an **empty plan**, cost 0 |
| `kAvoidArea` | — | `kNoPlan`/`kGoalUnsupported`: no predicate expresses "outside the area"; the deferral is *named in the result*, not silent, and a real predicate is the extension when a consumer lands |

Type/target disagreement (a hand-built context — `ObjectiveInstance`
creation already validates the pairing) is `kInvalidContext`, fail-closed.

## The simulated state

The search's state is a small, totally-ordered value — the canonical
encoding the visited set keys on: the agent's room (`kInRoom` is
**functional**: one room, replacement is the only removal), the moving
flag, and door passability **overrides only** (a `std::map` keyed by
`DoorRef`; a door absent from the map evaluates against live state, so the
state stays small regardless of blueprint size).

Applying a grounded action's declared effects: `+kInRoom{R}` replaces the
room; `±kMoving` sets/clears the flag; the door pair collapses to one
boolean per door (open's `{+kDoorPassable, −kDoorBlocked}` agree, close's
mirror agrees — SIM-024's exclusivity ruling made concrete); `kWait` changes
nothing (its planner-visible content is its duration estimate — uniform-cost
correctly never *needs* a wait step).

`kMoving` is read once at entry (a null `MovementState` answers not-moving,
the fail-safe posture); during search it is pure bookkeeping. Arrival at the
destination does *not* clear it in the planner model — the tables are
authoritative, and clearing on arrival is runtime behaviour (SIM-012/027's
`MovementState` sync), not a declared effect.

## The search

```
frontier: min-heap over (cost, steps) — the total order
visited:  map<SimState, float> best cost settled
loop:
  pop cheapest (cost, steps)
  if the state satisfies every goal predicate -> reconstruct, kSuccess
  if steps == maxSteps -> the node settles but expands no further (cap)
  for each registry definition in ActionId order:
    for each binding candidate in the kind's fixed order:
      ground; drop if preconditions fail in the state
      successor = apply effects; cost' = cost + step cost
      relax into visited if unseen or cheaper; push
frontier exhausted -> kNoPlan (kGoalUnsatisfiable, or kDepthLimit if capped)
```

Two details worth naming. **Closed doors are never absorbed.** Navigation
charges a closed door base +1 meaning "an opening operation must happen
first"; a move route under the simulated view may only cross doors
*passable in that view*, so the search reaches a closed door by enumerating
`kOpenDoor` bindings for doors the agent is at — the sequence *[move to a
room sharing the door's wall, open the door, move on]* falls out of the
same expansion that finds every other plan. Locked doors are never relaxed
(navigation's policy): a route through one does not exist, and the result
is `kNoPlan`/`kNoRoute`. **The `kNoRoute` pre-check** runs before the
search: a goal room unreachable even allowing every closed door to be
opened is unreachable full stop, whatever the search does.

Route queries are **planner-local Dijkstra** over `nav.edges()` with
weights resolved against the simulated door view (`NavigationEdge::doorIndex`
→ `DoorRuntime` in O(1)), tie-breaks `(distance, RoomId)` mirroring
`NavigationGraph::shortestPath`. The graph is queried, never amended —
navigation's live-state contract stands, and the simulated view is the
planner's.

## Cost

| Kind | Step cost |
|---|---|
| `kMove` | the route's edge count under the simulated view — each traversed edge costs the base 1.0, `doorCrossingCost`'s value for a passable door. A closed door's +1 is *not* charged here (the explicit `kOpenDoor` step's own estimate is the opening's cost; charging both would double-count) |
| all others | the registered `ActionDefinition::estimatedCost` — consumed as data, amended never |

The move refinement is SIM-024's recorded obligation, discharged with the
navigation graph's *own* cost policy: planner and router can never disagree
about what a route costs. `Plan::totalCost` is the sum of the step costs —
one source of truth. Durations are not consumed: `estimatedDuration` stays
the executor's input; a plan carries cost, not time.

## Results

Three statuses, distinctly — the ticket's requirement:

| Status | Meaning |
|---|---|
| `kSuccess` | plan engaged — possibly **empty** (an already-satisfied goal, `kStay`) |
| `kNoPlan` | the context is meaningful but the goal is unreachable — reason-coded |
| `kInvalidContext` | the context itself is malformed — reason-coded |

`Plan` is `{objectiveId, steps, totalCost, assumptions}`; each step is
`(ActionId, ActionParameter, cost)` — the shape SIM-024 §5.1 pre-commits.
`Assumption` records the *knowledge* the plan rests on (which believed
entities and rooms grounding consulted — a follow plan assumes the target
is where belief put it; objectives.md's "replanning, not invalidation" is
SIM-026's to act on, but the dependencies must be named to be acted on).
Physical dependencies (door states) are *not* assumptions: they are
world-lens constraints re-read at execution.

The failure codes are closed, structured keys — SIM-029's records cite
them without string-parsing, ever:

- `NoPlanReason`: `kGoalUnsupported` (no mapping — `kAvoidArea`'s
  deferral), `kGoalUnsatisfiable` (mapped but unreachable — e.g. a follow
  target never observed), `kNoRoute` (unreachable even allowing every
  closed door to be opened), `kDepthLimit` (a bounds cap was exceeded).
  There is deliberately no "empty registry" code: the registry only grows,
  so an empty one is unconstructable.
- `InvalidContextReason`: `kUnknownAgent` (invalid/stale token, or no
  `AgentState`), `kUnknownRoom` (target not a graph vertex — an empty
  graph answers unknown), `kTargetMismatch` (type/target disagree),
  `kPointOutsideRooms` (a `PointTarget` in no room).

`PlanDiagnostics` carries the reason plus the applicable structured
payloads (`RoomId` / `EntityId` / `DoorRef`, and the goal predicate
nothing could reach — `stuckGoal`).

## Determinism

Every ordered choice in the pipeline is enumerated, because the ticket's
determinism AC is a property list, not a vibe:

1. Action expansion: ActionId order (the registry's id-ordered iteration).
2. Binding enumeration: the fixed orders above (`RoomId` ascending;
   `doorsRuntime()` authoring order).
3. Route queries: `(distance, RoomId)` tie-breaks, mirroring navigation.
4. Frontier order: `(cost, steps)` total order — equal-cost plans resolve
   lexicographically by steps, a function of the context alone.
5. State representation: ordered fields, `std::map`-keyed overrides —
   canonical equality for the visited set.
6. No RNG, no clock, no thread-local state, no unordered container in any
   decision path; the world is read once, at entry.

Consequence: the same context always produces the byte-identical
`PlanResult`, and two identically-constructed worlds produce identical
plans.

## Guarantees

- **Purity**: `plan` writes nothing — no world mutation, no events, no
  component writes. The only allocation is the result and the search's
  internal containers; the only throw is `std::bad_alloc`.
- **Termination**: bounded by `PlanningBounds`; exhaustion or cap yields
  `kNoPlan` — never a hang, never unbounded memory. No wall-clock bounds:
  determinism forbids timing dependence, and the state cap is the
  deterministic analogue.
- **Fail-safe inputs**: invalid context elements yield `kInvalidContext`,
  never UB; null components answer the fail-safe way (no `MovementState` →
  not moving; unresolvable door address → not passable).
- **Independence from execution**: no event, movement, orders or execution
  surface in the include list — the plan value is inert data.
- **Independence from the objective lifecycle**: the planner reads
  `ObjectiveType`/`ObjectiveTarget` (values) and never touches an
  `ObjectiveManager`; the mapping is over the type, not the holder.

## What is deliberately absent

- **No execution** (SIM-027): no `MovementState` write, no door mutation,
  no lifecycle events. The planner's product is a value; preconditions are
  validated against authoritative state at action *start*, through the
  executor's own path.
- **No plan management** (SIM-026): no validity tracking, interruption,
  resumption or replanning loop — the planner is a pure function; SIM-026
  decides *when* to call it again.
- **No decision-chain integration** (SIM-028): composing selection →
  planning → plan management into the turn is the end-to-end ticket.
- **No diagnostic records** (SIM-029): the result carries structured reason
  codes; writing records/events from them is SIM-029's.
- **No backward-chaining registry index**: SIM-024's pre-authorised
  extension, unbuilt — the forward search did not need it.
- **No metric `kAtDoor`, no staleness-filtered knowledge**: seams recorded
  above, neither built until a consumer demands them.
- **No `kAvoidArea` goal predicate, no lock mechanics, no resource
  predicates**: vocabulary extensions that arrive with their first
  consumers (SIM-032/052 and friends) and slot into the lens table and
  grounding rule without search changes.