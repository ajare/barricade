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
(SIM-027) runs. The *plan* term now has its CONTEXT.md entry (the
**Planning** section): the triad's vocabulary lands with the behaviour it
names, and SIM-026 manages a plan over time (SIM-024 §4.1's recorded
sequencing, closed). Grounding, lens and planning-context are
implementation vocabulary of this layer and live here.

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
| `planner` | whose knowledge gates the plan (`AgentId` — SIM-043 widened it from `CharacterId`, resolving SIM-025 §5.1's reservation: `findMovement` and the `kMoving` lens take one, and an `AgentId` upcasts to `EntityId` for every knowledge/agent query; a `CharacterId`/`ThreatId` upcasts to the `AgentId` implicitly, SIM-001) |
| `objectiveType` / `target` | the goal-mapping key and its payload (held **by value** — a reference member would dangle whenever a concrete payload is passed where `const ObjectiveTarget&` is taken, the conversion's temporary dying with the constructing statement; value semantics also fix the goal at construction, plan principle 9's snapshot) |
| `objectiveId` | pass-through for SIM-026's association and replay |
| `bounds` | `maxSteps` / `maxStates` termination caps — the plan manager supplies `planningBoundsFor(intelligence)`: the shipped default caps {32, 4096} at or above neutral, shrinking `maxSteps` (floor 1) below it (SIM-036 D7) |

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
| `kSameRoomAs` (SIM-044) | knowledge | `findKnownEntity(planner, e)->lastKnownRoom` | believed room equals the simulated room; unknown or roomless belief → false (fail-closed — the information boundary is structural: the planner never reads another agent's authoritative position) |
| `kAttacked` (SIM-044) | simulated (struck set) | — | the sequence's struck-entity set (the `SimState` member below); `kAttack`'s planner-facing effect |

Three structural notes. **(1)** The only `findAgent` call in the planner is
`findAgent(context.planner)` — other entities are known *or unknown*, never
observed authoritatively (SIM-044's `kSameRoomAs` obeys: its planner lens
reads the *believed* room, never the authoritative one; the authoritative
lens is the executor's, `holdsPredicate` —
[action-execution.md](action-execution.md)). "Planning respects known constraints and does not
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
`DoorRef` field; follow's `EntityId` fills `KnowsAgentPredicate`'s agent
(and SIM-044's attack `EntityId` fills `kSameRoomAs`'s and `kAttacked`'s —
the type-matching rule, shared grounders).
A predicate whose payload the parameter cannot fill does not ground — the
candidate is silently ineligible (not a failure: its absence from a
successful plan is the finding).

Binding candidates per kind, in fixed enumeration order (the determinism
contract):

| Kind | Binding candidates | Order |
|---|---|---|
| `kMove` | every graph vertex but the simulated current room | `RoomId` ascending |
| `kOpenDoor` / `kCloseDoor` | doors the agent is *at* — all of them; the kind's preconditions do the filtering | `doorsRuntime()` authoring order |
| `kFollow` / `kAttack` | the goal-bound entity — one candidate (SIM-044: the goal-driven binding's provisional semantics are shared by follow and attack; the entity slot is the search's one `kEntity` binding); `kKnowsAgent` gates it | — |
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
| `kAttack` (SIM-044) | `{kAttacked{entity}}` | knowledge-gated like `kFollow`: the target must be known with a valid believed room — unknown is a plan-level truth (`kNoPlan`/`kGoalUnsatisfiable`, the entity named), not malformed input. The goal is `kAttack`'s own effect: the search grounds `kAttack(entity)` (its preconditions read the knowledge lens: the belief holds, the believed room equals the simulated room) and the `+kAttacked` effect satisfies it. The assumption records the belief the mapping consulted, exactly as `kFollow` does (the stale-assumption replan guards the attack's position premise) |
| `kRetreat` (SIM-044) | `{kInRoom{destination}}` | the destination policy (D7): the **lowest-`RoomId` navigation-adjacent room** of the agent's current room that is **not the target's believed room** (deterministic — the `RoomId` ordering; belief-vs-truth holds: the threat flees from where it *believes* the target is; a null/invalid belief forbids no room). No destination (the leaf-room edge — the agent's only neighbour is the target's room) → `kNoPlan`/`kGoalUnsatisfiable` (fail-closed, honest; the `kTransient` abandonment resolves the hold). Execution is `kMove` — shipped, no new action kind |

Type/target disagreement (a hand-built context — `ObjectiveInstance`
creation already validates the pairing) is `kInvalidContext`, fail-closed.

## The simulated state

The search's state is a small, totally-ordered value — the canonical
encoding the visited set keys on: the agent's room (`kInRoom` is
**functional**: one room, replacement is the only removal), the moving
flag, door passability **overrides only** (a `std::map` keyed by
`DoorRef`; a door absent from the map evaluates against live state, so the
state stays small regardless of blueprint size), and — SIM-044 — the
**struck-entity set** (`kAttack`'s `+kAttacked` effect's resolution
point; the doors map's pattern: ordered (`std::set<EntityId>`),
deterministic, and compared after the doors in the state's total order).

Applying a grounded action's declared effects: `+kInRoom{R}` replaces the
room; `±kMoving` sets/clears the flag; the door pair collapses to one
boolean per door (open's `{+kDoorPassable, −kDoorBlocked}` agree, close's
mirror agrees — SIM-024's exclusivity ruling made concrete); `+kAttacked`
inserts the entity into the struck set (SIM-044); `kWait` changes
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
    capability check (SIM-032): the kind is permitted for this body
      (snapshot condition, read once at entry) — a refusal skips the
      kind entirely, before any binding work
    for each binding candidate in the kind's fixed order:
      ground; drop if preconditions fail in the state
      successor = apply effects; cost' = cost + step cost
      relax into visited if unseen or cheaper; push
frontier exhausted -> kNoPlan (kGoalUnsatisfiable, or kDepthLimit if capped)
```

**The SIM-032 capability gate** runs before the binding loop: each
definition is checked against the planner's physical-condition snapshot —
`conditionPermitsAction(snapshot, kind)` — and a refusal produces zero
candidate steps for that kind and skips its whole candidate work (move's
Dijkstra included). The snapshot is read exactly once at `plan()` entry
(the world-read-once posture); condition is a fixed input, **not** a
`SimState` member — the search never simulates condition changing (a
plan's steps' own exertion is not predicted). The check is a direct call
into `physical_condition.hpp`, **not** a predicate (SIM-032 D12/Q7 — the
recorded deviation from SIM-024 D7's reserved shape): the lens table is
untouched. See [physical-condition.md](physical-condition.md).

**The bounds are intelligence-scaled** (SIM-036 D7): the plan manager
constructs the context with `planningBoundsFor(intelligenceFraction)` —
the planner's own definition resolved through `attributeFractionsOf`
(fail-closed to the neutral set — the shipped default caps, bit-for-bit).
At or above neutral the caps are the default {32, 4096} exactly;
below neutral `maxSteps` shrinks linearly toward a floor of 1
(`max(1, round(32 × 2f))`) while `maxStates` stays fixed. **Shrink-only by
design** (proposal Q4): the meaningful half of "planning quality" is
degradation, not super-search — the shipped caps are generous for M2, and
expanding them above neutral would multiply worst-case search for no
acceptance criterion. A shallow mind gets fewer steps to search its chains
in, and the bounded search reports it decisively (`kNoPlan`/`kDepthLimit`).
Intelligence does not touch specialised skill success (the ticket's
carve-out) and has no intra-search effect: `SimState` carries no attribute
fields, so the search never re-evaluates a step's feasibility mid-search.
See [attribute-modifiers.md](attribute-modifiers.md).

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
- **Termination**: bounded by `PlanningBounds` (intelligence-scaled from
  SIM-036 — the floor keeps even a mind at zero at one step); exhaustion
  or cap yields `kNoPlan` — never a hang, never unbounded memory. No
  wall-clock bounds: determinism forbids timing dependence, and the state
  cap is the deterministic analogue.
- **Fail-safe inputs**: invalid context elements yield `kInvalidContext`,
  never UB; null components answer the fail-safe way (no `MovementState` →
  not moving; unresolvable door address → not passable).
- **Independence from execution**: no event, movement, orders or execution
  surface in the include list — the plan value is inert data.
- **Independence from the objective lifecycle**: the planner reads
  `ObjectiveType`/`ObjectiveTarget` (values) and never touches an
  `ObjectiveManager`; the mapping is over the type, not the holder.

## Plan management (SIM-026)

The planner's product is inert; *managing* it over time is SIM-026.
`PlanManager` (`include/barricade/world/plan_manager.hpp`,
`src/world/plan_manager.cpp`) is a value-held `WorldState` manager (the
`ObjectiveManager` pattern): it stores each objective's plan as a
`ManagedPlan` — the inert `Plan` plus the step pursued next and a
lifecycle state — and exposes the lifecycle operations plus a validity
query. It is storage and rules only: it does not execute steps — SIM-027's
executor does, and bridges back here on completion (`advanceStep`) and on
start-validation failure (`failPlan`)
([action-execution.md](action-execution.md)) — and does not decide when to
replan — that is the decision loop's (SIM-028;
[decision-loop.md](decision-loop.md)). The
design record is
[docs/proposals/sim-026-plan-management.md](../proposals/sim-026-plan-management.md);
the `[plan-manager]` suite (`tests/test_plan_manager.cpp`) pins every
claim below behaviourally.

### The lifecycle

A managed plan rests in one of four states (`PlanState`): `kEngaged`
(pursued; `currentStep` is the step pursued next), `kInterrupted` (set
aside — the plan and its index survive intact), `kCompleted` (every step
consumed, or an empty plan at engage) and `kFailed` (execution or the
planner reported failure). The transitions, each published as an event
and each guarding the operations that may follow (the authoritative table
is plan_manager.hpp's file header):

| Operation | From | To | Records |
|---|---|---|---|
| `engage` | — | `kEngaged` | `PlanEngaged` |
| `engage` (replace) | engaged / interrupted / failed | `kEngaged` | `PlanReplanned` + `PlanEngaged` |
| `advanceStep` | engaged | engaged, or `kCompleted` on the last step | `PlanCompleted` when it completes |
| `completePlan` | engaged | `kCompleted` | `PlanCompleted` |
| `interruptPlan` | engaged | `kInterrupted` | `PlanInterrupted` |
| `resumePlan` | interrupted | `kEngaged` | `PlanResumed` |
| `failPlan` | engaged / interrupted | `kFailed` | `PlanFailed` |
| `replan` | any state but completed | `kEngaged` | `PlanReplanned` + `PlanEngaged` |
| `discardPlan` | any | (erased) | — (the objective's event is the record) |

Two invariants anchor the design. **Interruption never discards the
objective** (AC2): `interruptPlan` / `resumePlan` touch only the managed
plan — the objective is untouched, still held, still active, and the
resumed plan keeps its preserved index. **A completed plan absorbs** (the
terminal rule, SIM-018's): every operation from `kCompleted` is a silent
`kWrongState` — no state change, no event. Rejections everywhere change
nothing and publish nothing, and the check orders are fixed (first failure
wins), so a rejected operation is indistinguishable from one never
attempted.

### Validity: two lenses

`checkPlanValidity(world, agent, managedPlan)` is a const query — it
changes nothing and publishes nothing. It answers two questions in order:

1. **The world lens** — is the objective still valid, and still held by
   this agent? The objective layer's own identification
   (`checkObjectiveValidity`) plus the holding check; an invalid or
   unheld objective fails closed to `kObjectiveInvalid`. Identification
   only — it ends nothing (SIM-018's identify/terminate separation).
2. **The knowledge lens** — do the plan's assumptions still hold *in the
   agent's belief*? Each `Assumption` (an entity believed to be in a room,
   or a room believed known) is checked against the agent's
   `KnowledgeBase` — the only route, so plan principle 5 (the agent
   knowledge, not omniscience) holds in reverse. The first stale
   assumption wins (`kStaleAssumption`, with its index).

Staleness is a *replan signal*, never a failure and never an objective
invalidation: "target movement never invalidates — replanning, not
invalidation" (objectives.md), made operational. A stale plan stays
engaged until the caller replans it; a forgotten entity is staleness too
(the knowledge prune removes the belief, and the assumption goes stale
with it).

### The persistence differential

A failed plan is not an abandoned objective. `failPlan` records the plan
fact (`PlanFailed`) and then consults the objective's persistence policy —
the bridge between the plan layer and the objective lifecycle exists
exactly once:

- **`kPersistent`** — the objective is untouched. The plan sits `kFailed`,
  reconsiderable by `replan` ("invalid plans are reconsidered", AC3).
- **`kTransient`** — the plan failure ends the objective through the
  objective layer's own terminal path (`abandonObjective` with the
  reserved `ObjectiveAbandonReason::kPlanFailed`), and the plan entry goes
  with the holding.

`PlanFailed` is always published before any `ObjectiveAbandoned` it causes
(cause before effect). Nothing else in the plan layer writes objective
state.

### The record channel

Every transition rides the event bus ([event-system.md](event-system.md));
reasons ride on the events and are stored nowhere else. Six payloads, each
published only after the state it describes is populated: `PlanEngaged`,
`PlanInterrupted` (with its `PlanInterruptReason`), `PlanResumed`,
`PlanCompleted`, `PlanFailed` (with the `PlanFailureReason` and the
planner's structured sub-reasons), and `PlanReplanned`. The manager never
auto-discards and never self-replans: discarding is an explicit
`discardPlan` (or the transient-failure bridge above), and replanning is
the caller's decision — which is what keeps a valid plan from being
discarded without meaningful reason (AC4).

### Determinism

The manager inherits the planner's determinism untouched: `replan`'s only
planner interaction is `GOAPPlanner::plan`, pure and deterministic by
SIM-025's guarantees. The manager adds no RNG, no clock reads and no
unordered container to any decision path — ordered `std::map` storage
keyed by typed ids, fixed check orders, a single world read per operation.
Twin worlds run identical operation sequences to identical managed state
and identical event streams (the `[plan-manager]` suite pins this).

## What is deliberately absent

- **No execution** — the planner is a pure function and stays one: no
  `MovementState` write, no door mutation, no lifecycle events. Its product
  is a value; running it is SIM-027's executor
  ([action-execution.md](action-execution.md)), which validates
  preconditions against authoritative state at action *start* through the
  shared grounding/evaluation surface (`predicate_eval`).
- **No plan management** (SIM-026): the planner is a pure function and
  stays one — validity tracking, interruption, resumption and replanning
  live in `PlanManager` (the section above), which decides *when* to call
  the planner again; the planner never calls itself.
- **No diagnostic records** (SIM-029): the planner and the plan manager
  stay uninstrumented — the decision loop records each reconciliation
  row as a `kPlanReconciliation` diagnostic, and plan-failure records
  are event-derived from `PlanFailed`
  ([decision-diagnostics.md](decision-diagnostics.md)). The structured
  reason codes the results and events carry are what the store reads.
- **No backward-chaining registry index**: SIM-024's pre-authorised
  extension, unbuilt — the forward search did not need it.
- **No metric `kAtDoor`, no staleness-filtered knowledge**: seams recorded
  above, neither built until a consumer demands them.
- **No `kAvoidArea` goal predicate, no lock mechanics, no resource
  predicates**: vocabulary extensions that arrive with their first
  consumers (SIM-052 and friends) and slot into the lens table and
  grounding rule without search changes. SIM-032's capability gate shipped
  **without** extending the vocabulary — a direct call at the expansion
  check (D12/Q7, recorded deviation; items keep D7's predicate shape).