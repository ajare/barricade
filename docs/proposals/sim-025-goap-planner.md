# Implementation Proposal — SIM-025: Implement GOAP planner

| | |
|---|---|
| **Ticket** | [#25 — SIM-025](https://github.com/ajare/barricade/issues/25) |
| **Milestone** | M2 — Objectives and decision-making |
| **Status** | Implemented (D1–D10 as proposed with the four recorded deviations of §7.2; implementation record §7) |
| **Depends on** | SIM-024 (#24, action definitions and registry) ✅, SIM-021 (#21, objective candidate generation) ✅, SIM-014 (#14, character knowledge) ✅, SIM-011 (#11, navigation graph) ✅ |
| **Blocks** | SIM-026 (#26, plan management) and SIM-027 (#27, action execution) directly; SIM-028 (#28, integration) and the M2 exit gate (SIM-029, decision diagnostics) behind them; SIM-030, SIM-042/043 and later tickets list SIM-025 in the plan's dependency lines — the planner is what turns objectives into executable sequences for all of them |

## 1. Scope

Ticket purpose, verbatim:

> Find a feasible sequence of actions that satisfies an objective.

Ticket implementation details, verbatim:

> - Implement `GOAPPlanner` using world-state predicates, goal conditions,
>   action preconditions and effects.
> - Search action sequences and evaluate plan cost.
> - Provide explicit planning context containing only relevant agent
>   knowledge and physical constraints.
> - Return success, no-plan and invalid-context results distinctly.
> - Keep the planner independent of action execution.

Acceptance criteria, verbatim:

> - The planner finds a sequence for simple reachable objectives.
> - Impossible objectives produce a clear no-plan result.
> - Planning respects known constraints and does not use omniscient
>   information.
> - Planning results are deterministic for the same context.

**The gap this fills.** The M2 decision chain now ends at *selection*:
SIM-023's `commitSelection` changes what an agent holds, and SIM-024 minted
the action layer's type vocabulary — but between a selected objective and
the world there is still nothing. SIM-024's own scope note is explicit:
*"No planner, no search, no predicate evaluation, no grounding, no
goal-condition mapping"* (docs/systems/actions.md) — every one of those is
this ticket. SIM-024 §5.1 then wrote the contract in the planner's favour:
it names the three obligations the vocabulary anticipates but does not
build — **(a)** grounding (binding a kind's parameter to predicate payloads
by the type-matching rule, including the objective-target → goal-predicate
mapping), **(b)** the evaluation lens per predicate (world state vs
knowledge vs own state), **(c)** move-cost refinement from `NavigationGraph`
path cost — plus one pre-authorised extension (a backward-chaining registry
query, *"a first-consumer extension when the search needs it, not built
now"*). This ticket is the first consumer of the action layer and the
first *behaviour* of the M2 chain: it is where an objective stops being a
held value and starts being a proposed sequence of actions.

The codebase already anticipates the ticket in six places:

- `action.hpp` names it twice: the `kAtDoor` predicate's evaluation is
  *"distance-based (SIM-025's planning context)"*, and the grounding
  payloads (*"pure value data ready for it"*) wait for a binder.
- `docs/systems/actions.md` assigns the lens decision (*"the planner's
  decision, never encoded here"*), the grounding rule and the move-cost
  obligation, and records `kFollow` as provisional: *"its room-level
  outcome derives from the target's **known** position at grounding"*.
- `objective.hpp`'s `PointTarget` defers its reduction: *"Navigation is
  room-granular, so pursuing a point reduces to the room containing it — a
  SIM-021/025 concern."*
- `docs/systems/objectives.md` assigns the knowledge-failure outcome:
  *"whether an agent can still plan without fresh knowledge is SIM-025's
  no-plan, not the candidate layer's business"*, and rules that target
  movement is *"replanning, not invalidation"* — load-bearing for this
  ticket's D2.
- `navigation.hpp` pre-builds the consumer side: the `edgeWeight` seam
  (*"future cost models … are unused today"*) and SIM-011's note that the
  planner's fan-out queries take *"the upgrade path … consumer-side"*.
- `movement.hpp` (SIM-012 R5) fixed that route execution reproduces the
  route's *door decisions* — the plan shape this ticket proposes (D6) hands
  SIM-027 exactly that.

Like SIM-017 and SIM-024, the ticket is one system tier deep: no events
fire, no turn semantics change, nothing installs per turn. The difference
is that this is the first M2 ticket with *search* in it — the design risk
is not representation (SIM-024 settled that) but termination, determinism
and the information boundary. This proposal ships a bounded, ordered,
total search and makes the no-omniscience rule structural (§3.1–3.2) rather
than a convention.

### 1.1 Terminology used in this proposal

- **Planning context** (this ticket): the explicit input bundle — world
  state, planner identity, objective, navigation graph, bounds. The ticket
  demands *"an explicit planning context containing only relevant agent
  knowledge and physical constraints"*; the struct is that context, and the
  lens table (§3.2) is the *only relevant* half of it: the planner code
  path reaches the world exclusively through it.
- **Grounding** (SIM-024 §5.1(a), implemented here): binding a concrete
  parameter — an objective target, a planner choice — to an action kind,
  by the type-matching rule docs/systems/actions.md records (*"the kind's
  parameter fills the payload field of matching type"*). Grounding is also
  where a kind's ungrounded declarations gain their payloads: grounding
  `kMove` with room `R` yields effects `{+kMoving, +kInRoom{R}}`.
- **Lens** (SIM-024 §3.3, decided here): *which* source evaluates a
  predicate — authoritative world state, the planner's knowledge, or the
  planner's own state. One lens per predicate, fixed by table (§3.2), never
  per call site.
- **Goal condition** (this ticket): the concrete predicate set an objective
  maps to (§3.4) — `kMoveToLocation`'s `RoomTarget{room}` maps to the goal
  `{kInRoom{room}}`. The mapping lives planner-side so the action
  vocabulary stays objective-free (SIM-024 D8).
- **Simulated state** (this ticket): the planner's own model of what the
  world looks like *after* a candidate sequence — the agent's room, the
  moving flag, door passability overrides. Search runs over simulated
  states; the authoritative world is read once, at entry (§3.5).
- **Plan step** (SIM-024 §5.1, honoured here): `(ActionId, parameter
  binding)` — the shape SIM-026's `Plan` is expected to hold. Plan cost is
  the sum of step costs, with move steps refined per obligation (c) (§3.7).
- **Uniform-cost forward search** (this ticket, D1): expand the cheapest
  reachable simulated state, one grounded action at a time, until the goal
  holds or the frontier is exhausted/bounded. GOAP in the sense the ticket
  names it — goal-directed, over preconditions/effects — with the grounding
  twist SIM-024's vocabulary imposes.
- **Executor** (SIM-027, *not* here): runs a plan over simulation time.
  This ticket's output is a value; nothing executes, no `MovementState` is
  written, no event fires.

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `GOAPPlanner` using world-state predicates, goal conditions, action preconditions and effects | `class GOAPPlanner` + `PlanningContext` (§3.1); the search consumes the registry's declarations and the predicate vocabulary as shipped by SIM-024 (§3.5–3.6); goal conditions from the objective→goal mapping (§3.4) |
| Search action sequences | Uniform-cost forward search over grounded simulated states, deterministic expansion and tie-breaks (§3.6, D1) |
| …and evaluate plan cost | `Plan::totalCost` — sum of step costs; move steps refined from `NavigationGraph` path cost under the simulated door view (§3.7, D6; discharges SIM-024's obligation (c)) |
| Provide explicit planning context containing only relevant agent knowledge and physical constraints | `PlanningContext` is the sole world-access surface (§3.1); the lens table routes every predicate to exactly one source (§3.2, D2); other agents' information is knowledge-only — `findAgent` is never consulted for a non-planner entity |
| Return success, no-plan and invalid-context results distinctly | `enum class PlanStatus { kSuccess, kNoPlan, kInvalidContext }` + structured diagnostics with reason codes (§3.8, D7–D8) |
| Keep the planner independent of action execution | Pure function of its context: no writes, no events, no scheduler, no `MovementState` access beyond the read-only `kMoving` lens; the include list contains no event or execution surface (§3.10) |
| AC: finds a sequence for simple reachable objectives | §6 tests 2–3 (move-only plan, multi-hop plan, closed-door plan with an explicit open step) |
| AC: impossible objectives produce a clear no-plan result | `kNoPlan` + reason codes (`kNoRoute`, `kGoalUnsatisfiable`, `kGoalUnsupported`, `kDepthLimit`, `kNoActions`) (§3.8, D8); §6 tests 4, 8 |
| AC: respects known constraints, no omniscient information | The lens table's knowledge-only rule for other agents (§3.2, D2) + the structural context boundary (§3.1); §6 test 5 |
| AC: deterministic for the same context | Ordered expansion, `(cost, state, insertion)` total order, deterministic route tie-breaks mirroring SIM-011, no RNG, no clocks (§3.9); §6 test 6 |

### 1.3 Decisions on record (design discussion)

This proposal inherits shipped commitments that bind its shape — all cited
in the sections below:

1. **SIM-024 §5.1** names this ticket's three contracts — grounding by the
   type-matching rule (with the objective-target → goal-predicate mapping
   planner-side, so `action.hpp` *"cannot even name an `ObjectiveType`"*),
   the per-predicate evaluation lens, and move-cost refinement — plus the
   pre-authorised backward-chaining extension (*"when the search needs it,
   not built now"*). It also pre-commits SIM-026's input: *"a plan step is
   expected to be `(ActionId, parameter binding)`; plan cost is the sum of
   action estimates (possibly refined, per SIM-025)"*. This proposal honours
   both verbatim.
2. **SIM-024's structural rulings** carry into the search: `kInRoom` is
   functional (an agent is in exactly one room — `+kInRoom(x)` replaces
   any other, so the simulated state holds one room, not a set), the
   `kDoorPassable`/`kDoorBlocked` pair is exclusive per door and *derived
   from `statusAllowsPassage`* (door.hpp's single passability truth —
   *"so the planner and the navigation graph agree on what 'blocked'
   means"*), and `kStop`'s `{kMoving}` precondition is a planner-model
   constraint (§3.4 of that proposal): stop is planned only while moving.
3. **SIM-011 (navigation)**: route queries are deterministic with
   `(distance, RoomId)` tie-breaks; `doorCrossingCost` is the cost policy
   (open/broken/destroyed = base 1.0, closed = base **+1** — *"crossable —
   an opening operation must happen first"*, locked = never relaxed);
   `NavigationEdge` carries its door's compile-time index (R6), giving
   O(1) access to the exact `DoorRuntime` — which is what makes a
   simulated-state route query consumer-side possible (§3.7, D6) without
   amending navigation. SIM-011's own note records that the planner's
   queries take the upgrade path consumer-side.
4. **SIM-014 (knowledge)**: the non-omniscience boundary is *structural* —
   belief queries (`findKnowledge`/`findKnownEntity`/`knowsRoom`) answer
   from the observer's `KnowledgeBase` and never from authoritative state;
   a null answer means *unknown*, full stop. Staleness is a separate,
   query-time policy (`factIsStale`); SIM-021's recorded split holds —
   belief *filtering* is the candidate layer's business, belief *use* is
   the consumer's (D2's staleness posture is flagged there).
5. **`docs/systems/objectives.md`**: target movement never invalidates an
   objective — *"replanning, not invalidation … load-bearing for SIM-025"*;
   and knowledge staleness is not world-validity. The planner therefore
   re-plans from current context rather than tracking plan drift (plan
   *tracking* is SIM-026's).
6. **Plan principles** (plan §1.3): 5 (*"AI decisions use information
   available to the agent, not omniscient world state"* — the ticket's AC3,
   made structural by D2), 8 (determinism and explainability — D1/§3.9 and
   the structured reason codes, D8), 9 (consistent decision snapshots — the
   planner reads the world exactly once, at entry, and never writes).
   Principle 6 (the triad) is honoured by keeping plan *management* out
   (§1.5): this ticket produces the sequence, SIM-026 manages it over time.

### 1.4 Decisions proposed (flagged for review)

- **D1 — Uniform-cost forward search over grounded simulated states.**
  The declarations are kind-level (SIM-024 D4): *which* door, *which* room
  is decided by the search itself, from the context's candidate sets. So
  expansion is over `(action, binding)` pairs: for each action kind in
  ActionId order, enumerate candidate bindings in a fixed order (§3.3),
  ground them by the type-matching rule, drop those whose preconditions
  fail in the simulated state, apply the effects, push the successor.
  Uniform-cost (Dijkstra over states) yields the cheapest feasible plan —
  the ticket's *"evaluate plan cost"* — with a total order
  `(cost, canonical state, insertion sequence)` making the choice between
  equal-cost plans deterministic (AC4). Bounded by D9; exhaustion is
  `kNoPlan`, never a hang. Alternative — **backward chaining** from the
  goal (SIM-024's pre-authorised extension): rejected as the primary
  mechanism — grounding needs context-side candidate enumeration anyway,
  and forward search keeps lens evaluation and effect application in one
  place; the registry query stays a first-consumer extension if the
  forward search measurably needs it. Alternative — **A\***: rejected —
  an admissible heuristic over a small M2 state space buys little and adds
  an admissibility obligation the house has no precedent for; uniform-cost
  is already optimal.
- **D2 — The lens table: physical facts are world-lens, other agents are
  knowledge-lens, the planner's own state is self-lens.** One row per
  predicate (§3.2), fixed for M2:
  - `kInRoom` — **self** for the planner (`AgentState::room` via
    `findAgent(planner)`); **knowledge** for any *other* entity
    (`KnownEntity::lastKnownRoom` via `findKnownEntity`). The planner
    never calls `findAgent` on a non-planner entity — the AC3 rule made
    structural: the only agent-state read in the code path is the
    planner's own.
  - `kDoorPassable` / `kDoorBlocked` — **world**, from
    `statusAllowsPassage(door.status)` as SIM-024 ruled, overridden by the
    simulated state during search (a planned `kOpenDoor` flips the model).
    Doors are *physical constraints*, not agent information: authoritative
    door state is legitimate planning input (SIM-024 D3's alignment with
    navigation requires it).
  - `kAtDoor` — **self**, adjacency rule (D3).
  - `kMoving` — **self**, `MovementState::status == kMoving` at entry;
    the simulated flag thereafter (D4).
  - `kKnowsAgent` — **knowledge**, `findKnownEntity(planner, agent) !=
    nullptr`. No staleness filter in M2: SIM-014's prune owns ageing,
    objectives.md assigns belief filtering to SIM-021, and a stale-but-held
    belief still beats no belief for M2 planning. **Flagged**: if stale
    beliefs ever produce absurd plans, the filter belongs here as a
    context option, not a lens change.
  Alternative — stricter knowledge gating (rooms must be `knowsRoom`
  before planning through them): rejected — it contradicts player-ordered
  `kMoveToLocation` (the order *names* the room; the agent need not have
  seen it) and SIM-024's world-lens ruling on doors. Topology (rooms,
  walls, doors, the graph) is a physical constraint the planner may use;
  *other agents'* locations and states are the gated half.
- **D3 — `kAtDoor` is the adjacent-room rule, not a metric distance.**
  The agent is *at* door *d* iff `d.wallIndex` is in the agent's (current,
  simulated) room's `RoomRuntime::wallIndices` — i.e. the room shares the
  door's wall. Rationale: derivable from shipped runtime data with no new
  queries and no tuning constant; it agrees with the navigation graph's
  own edge model (an edge exists exactly between rooms sharing a door's
  wall, and doors whose wall has no owner contribute no edge — the rule
  inherits that defensiveness for free); and it is the coarsest rule that
  makes SIM-024's door-action preconditions evaluable. `action.hpp`
  records evaluation as *"distance-based (SIM-025's planning context)"* —
  the adjacency rule *is* that distance evaluation's M2 form (zero vs
  shared wall). Alternative — metric distance threshold (agent position to
  door midpoint, a tuned radius): deferred — a gameplay knob with no
  consumer demanding it; the seam is trivial to add when one does.
  Consequence recorded: a door on a wall shared by *two* rooms is "at"
  from either; a door whose wall has no room owner is never "at" (it also
  has no navigation edge — the two stay in agreement).
- **D4 — `kMoving`: read once at entry, simulated thereafter; arrival does
  not clear it.** The lens reads `findMovement(planner)->status` at
  context evaluation (null component → not moving, the fail-safe
  posture). During search the flag is pure bookkeeping: `kMove`/`kFollow`
  add it, `kStop` removes it (SIM-024's declared effects, ungrounded).
  Arrival at the destination does *not* clear `kMoving` in the planner
  model — the tables are authoritative (SIM-024 D4), and clearing on
  arrival is runtime behaviour (SIM-012/027's `MovementState` sync), not a
  declared effect. No M2 goal requires `¬kMoving`, so the omission is
  unobservable in plans today; if one ever does, the effect table is the
  place it lands (§3.9 recipe). `kStop`'s `{kMoving}` precondition keeps
  plans sound meanwhile: stop is planned only while moving, exactly as
  SIM-024 §3.4 ruled.
- **D5 — The objective→goal mapping, all five types, `kAvoidArea` deferred
  with a named reason.** The mapping is planner-side (§3.4, table) so the
  action vocabulary stays objective-free:
  - `kMoveToLocation` → goal `{kInRoom{RoomTarget.room}}` — SIM-024's
    worked example, verbatim.
  - `kInvestigate` → point→room reduction, then the same goal: the room
    whose ring strictly contains `PointTarget.point`
    (`pointInPolygon`, core/geometry.hpp — walls belong to no room, so a
    point *on* a wall reduces to no room and yields `kInvalidContext`);
    the reduction objectives.md already assigns here.
  - `kFollow` → provisional, per actions.md's recorded semantics: the
    plan is knowledge-gated — `kKnowsAgent{EntityTarget.entity}` must
    hold at entry (unknown target → `kNoPlan`/`kGoalUnsatisfiable`, the
    *"SIM-025's no-plan"* case objectives.md names), and the goal is
    `kInRoom{lastKnownRoom(entity)}` — the target's *known* room at
    grounding. Full tracking semantics stay SIM-027/028's.
  - `kStay` → goal `{kInRoom{planner's current room}}` — already true at
    entry: `kSuccess` with an **empty plan** (cost 0). GOAP's standard
    already-satisfied case; it also gives SIM-026 a well-defined empty
    plan instead of a sentinel.
  - `kAvoidArea` → **`kNoPlan` with `kGoalUnsupported`**: no predicate in
    the shipped vocabulary expresses "outside the area", and inventing one
    mid-search is exactly the vocabulary drift SIM-024 §3.9's recipe exists
    to prevent. The deferral is *named in the result*, not silent —
    SIM-029's records will say why. Alternative — reduce the area to its
    complement rooms and plan "any room not containing the centre":
    rejected — areas span walls and rooms in M2's geometry, and a
    room-granular complement is a different (weaker) goal than the target
    states; a real predicate is the right extension when a consumer lands.
- **D6 — Closed doors force explicit open-door steps; move routes run
  under the simulated door view.** Navigation charges closed doors base +1
  with the recorded meaning *"an opening operation must happen first"*.
  Absorbing that +1 atomically would make explicit `kOpenDoor` plans
  *strictly more expensive* than the absorbing move — so they would never
  be selected, and SIM-028's end-to-end requirement (*"moving through a
  closed door … requires open-door actions to be both plannable … and
  executable"*) would fail at the planning step. The rule instead: a move
  binding's route may only cross doors **passable in the simulated state**
  (live view at entry, flipped by planned door actions); a closed door on
  an otherwise-viable route is not absorbed — the search reaches it by
  enumerating `kOpenDoor` bindings for doors the agent is *at* (D3) and
  blocked in the simulated state, exactly as uniform expansion does for
  any action. No special-case route decomposition is needed: the sequence
  *[move to a room sharing the door's wall, open the door, move on]*
  falls out of the same expansion that finds every other plan. Locked
  doors are never relaxed (navigation's policy; lock mechanics are a later
  ticket) — a route through one does not exist, and the result is
  `kNoPlan`/`kNoRoute`. The route query itself is **planner-local
  Dijkstra** over `NavigationGraph::edges()` with weights resolved against
  the simulated view (`NavigationEdge::doorIndex` → `DoorRuntime` in O(1),
  SIM-012 R6), tie-breaks mirroring navigation's `(distance, RoomId)`:
  navigation's live-state contract is untouched (SIM-011's consumer-side
  upgrade path), and the graph is queried, never amended. Move cost = the
  route's `doorCrossingCost` sum (all-bases 1.0 under the simulated view,
  so path length in edges) — the refinement obligation discharged with the
  graph's own cost policy, not a new one.
- **D7 — The invalid/no-plan boundary, enumerated.** `kInvalidContext` is
  reserved for inputs that make planning *meaningless*, and the set is
  closed and small: the planner token is invalid or has no `AgentState`
  (not an agent); the target room is not a vertex of the navigation graph
  (unknown room ids — navigation's `kInvalidEndpoints` analogue; the graph
  is a reference, so "absent" cannot happen — an empty graph answers
  unknown); the objective's type and target disagree (a hand-built
  context; `ObjectiveInstance` creation already validates this, SIM-018);
  `PointTarget` lies in no room. Everything else that fails is `kNoPlan`
  with a reason code: no route (locked/no-path), goal unsatisfiable (no
  known follow target; preconditions that no binding can ground), goal
  unsupported (`kAvoidArea` deferral), depth cap reached (D9), or an empty
  registry (`kNoActions` — the builtin six always install, so this is a
  mutated-world configuration, and it is a plan-level truth, not malformed
  input). Already-satisfied goals are **success with an empty plan**, not
  either failure (§3.8). The distinction is testable per input (§6 test 7)
  — the ticket's *"return … distinctly"* AC.
- **D8 — Plan representation: steps, cost, assumptions, diagnostics.**
  `Plan` ships as `{steps, totalCost, assumptions}`; `PlannedAction` is
  `{ActionId action, ActionParameter parameter, float cost}` — the SIM-024
  §5.1 shape plus the per-step refined cost (SIM-026 sums them; SIM-029's
  records cite them; the sum *is* `totalCost`, one source of truth).
  `Assumption` records the *knowledge* the plan rests on — which known
  entities and which believed rooms grounding consulted (a follow plan
  assumes the target is where belief put it; objectives.md's "replanning,
  not invalidation" is SIM-026's to act on, but the dependencies must be
  named to be acted on). Physical dependencies (door states) are not
  assumptions: they are world-lens constraints re-read at execution.
  `PlanResult` = `{PlanStatus status, std::optional<Plan> plan,
  Diagnostics}`; diagnostics carry a closed reason-code enum per failure
  status with structured payloads (`RoomId`/`EntityId`/`DoorRef` as
  applicable) — SIM-024's note that *"ActionKind, PredicateKind and
  ActionId are stable structured keys for records"* extends to the failure
  codes; no free-form strings. `Plan` also carries the `ObjectiveId` it
  was planned for (pass-through; SIM-026's association and SIM-066's
  replay read it without re-deriving). Alternative — omit the id and let
  SIM-026 associate externally: rejected as a convenience the planner can
  give for free.
- **D9 — Bounds: max steps and max visited states, overflow is `kNoPlan`.**
  `PlanningBounds { maxSteps = 32, maxStates = 4096 }` — generous for M2
  (the builtin vocabulary and small blueprints cannot approach them),
  caller-tunable, values flagged as gameplay-adjacent defaults. Exceeding
  either yields `kNoPlan`/`kDepthLimit` with the partial frontier's goal
  predicate named — a bounded search must terminate *decisively*; the
  alternative (search until memory exhaustion) trades a diagnosable result
  for a crash. No wall-clock bounds: determinism (AC4) forbids timing
  dependence, and the state cap is the deterministic analogue.
- **D10 — Placement and naming: `goap_planner.hpp`/`.cpp`, the ticket's
  `GOAPPlanner` name kept.** `include/barricade/world/goap_planner.hpp` +
  `src/world/goap_planner.cpp` — the house pattern for systems with real
  logic (knowledge.cpp, movement.cpp, navigation.cpp precedents; only the
  pure-vocabulary tickets were header-only). The entry is
  `class GOAPPlanner { public: static PlanResult plan(const
  PlanningContext &); }` — the ticket's literal name survives as the stable
  type SIM-026/027/028 reference; stateless by construction (all state is
  in the context or on the stack), so a static entry costs nothing and no
  instance lifetime is minted. `plan` is not `noexcept`: the search
  allocates (the house posture — navigation's only throw is `bad_alloc`).
  The include-level mirror of SIM-017/024's independence guarantee:
  `goap_planner.hpp` may include `action.hpp`, `objective.hpp`,
  `navigation.hpp`, `knowledge.hpp` and friends (the mapping lives
  planner-side, SIM-024 D8); **no vocabulary header includes the
  planner** — `action.hpp` still cannot name an `ObjectiveType`, and now
  cannot name a planner either. Alternative — a free function
  `planActions(context)` matching the house's system-entry style
  (`updateMovement`, `generatePersonalObjectives`): recorded, reviewer's
  choice; the class form is proposed because the ticket names the type.

### 1.5 Out of scope

- **Execution** (SIM-027): no `MovementState` write, no door mutation, no
  `ActionInstanceId`, no lifecycle events. The planner's product is a
  value.
- **Plan management** (SIM-026): no validity tracking, no interruption, no
  resumption, no replanning loop. The planner is a pure function; SIM-026
  decides *when* to call it again (objectives.md's replanning-not-
  invalidation rule is SIM-026's to implement).
- **The `Plan` term in `CONTEXT.md`**: deferred to SIM-026, per SIM-024
  §4.1's recorded sequencing (*"the triad's middle member — plan — gets
  its entry when SIM-026 lands and can define it against real behaviour"*).
  This ticket adds no CONTEXT.md term; grounding/lens/planning-context are
  implementation vocabulary, documented in `docs/systems/planning.md`.
  Flagged: if the reviewer wants *grounding* in CONTEXT.md now, it is a
  one-entry addition — but the triad sequencing argues for waiting.
- **Backward-chaining registry index** (SIM-024 §5.1's pre-authorised
  extension): not built unless the forward search needs it (D1).
- **Metric `kAtDoor`** (D3's deferred alternative) and **staleness-filtered
  knowledge** (D2's flagged posture): seams recorded, neither built.
- **`kAvoidArea` goal predicate** (D5): a vocabulary extension under
  SIM-024 §3.9's recipe when a consumer lands.
- **Lock mechanics**: `kLocked` doors are simply never routable (D6); the
  state exists, the mechanics do not (door.hpp's recorded posture).
- **Resource/item predicates** (SIM-032/051/052): SIM-024 D7's folding
  stands — they arrive as vocabulary extensions and slot into the lens
  table and grounding rule without planner changes.
- **Decision diagnostics records** (SIM-029): this ticket emits structured
  reason codes *in the result*; writing diagnostic records/events is
  SIM-029's.
- **Order-interpreter / selection integration** (SIM-028): the planner is
  a callable library this ticket; composing it into the turn is SIM-028's
  end-to-end ticket.

## 2. Ground rules inherited

- **Plan principle 5 (authoritative world vs agent knowledge)**: *"AI
  decisions use information available to the agent, not omniscient world
  state"* — the ticket's AC3. D2 makes it structural: the lens table is
  the only route to information, and the only agent-state read in the code
  path is the planner's own.
- **Plan principle 8 (determinism and explainability)**: ordered
  expansion, total tie-break order, deterministic route queries, no RNG, no
  clocks (§3.9); failures explain themselves through closed reason codes
  (D8) — SIM-029's structured keys from day one.
- **Plan principle 9 (consistent decision snapshots)**: the planner reads
  the world exactly once, at entry (lens evaluation), and never writes; a
  plan is a function of the state at its call instant. Processing-order
  fairness is the caller's (SIM-028 invokes planning in the turn's
  decision phase); nothing in the planner grants or loses information
  mid-search.
- **Plan principle 6 (the triad)**: this ticket produces the *proposed
  sequence*; plan management over time is SIM-026's (§1.5). The planner
  reaches neither toward execution (no SIM-027 surface) nor toward
  objective lifecycle (no `ObjectiveManager` write).
- **SIM-014's structural belief boundary**: knowledge queries answer from
  the observer's `KnowledgeBase` only; null means unknown. The planner
  adds no side channel: `findAgent` is planner-entity-only (D2), and the
  navigation graph is a *physical* constraint source, not an information
  leak (it encodes the building, not the agents).
- **SIM-011's determinism and consumer-side rules**: route tie-breaks
  mirror `(distance, RoomId)`; the graph is queried, never amended;
  `NavigationEdge::doorIndex` is the O(1) door access the simulated-view
  route query needs (D6).
- **SIM-024's vocabulary rulings**: `kInRoom` functional; door pair
  exclusive and `statusAllowsPassage`-derived; grounding by the
  type-matching rule; plan steps `(ActionId, parameter)`; the goal mapping
  planner-side. The search is a *consumer* of all of it — nothing here
  re-decides representation.
- **Closed-enum / closed-sum discipline**: `PlanStatus`, reason codes and
  assumption kinds are closed enums, append-only; `ObjectiveTarget` is
  visited fail-closed (a new objective type the mapping does not handle
  does not compile — the mapping table is exhaustive over
  `kAllObjectiveTypes`, the SIM-017/024 pattern applied to D5).
- **SIM-001 typed ids**: `ActionId`/`RoomId`/`EntityId`/`ObjectiveId` from
  `ids.hpp`; no new id domain (a plan step needs none — SIM-024 D1's
  deferral holds; `ActionInstanceId` stays unborn until a consumer needs
  it).
- **No hidden global state** (SIM-006/012 rule): every search input is in
  the context or on the stack; two planners running concurrently on
  different contexts cannot interfere.

## 3. Design

One new header, `include/barricade/world/goap_planner.hpp`, plus
`src/world/goap_planner.cpp` (D10). The header declares the context, the
result types and the planner entry; the `.cpp` holds the search. The
include list is the integrator's, and deliberately wider than a vocabulary
ticket's: `barricade/world/action.hpp` (registry, predicates, grounding
payloads), `barricade/world/objective.hpp` (`ObjectiveType`,
`ObjectiveTarget` — the mapping's keys), `barricade/world/world_state.hpp`
(the world view), `barricade/world/navigation.hpp` (`NavigationGraph`,
`NavigationEdge`, `doorCrossingCost`), `barricade/world/knowledge.hpp`
(belief queries), `barricade/world/character.hpp` (`findAgent`,
`AgentState`), `barricade/world/movement.hpp` (`findMovement` — the
`kMoving` lens), `barricade/world/door.hpp` (`statusAllowsPassage`,
`DoorRuntime`), `barricade/core/*` (ids, geometry's `pointInPolygon`,
time). No event header, no scheduler, no orders header — the independence
from execution (ticket detail 5) is an include-list fact, as SIM-024's was
for independence from objectives.

### 3.1 `PlanningContext` — the structural information boundary

```cpp
/// The explicit planning input: world, planner identity, objective,
/// navigation graph, bounds. The planner's ONLY world access.
struct PlanningContext {
  const WorldState &world;          ///< Physical constraints + own state.
  const NavigationGraph &nav;       ///< Route/cost source (D6); built by
                                    ///< the caller via NavigationGraph::
                                    ///< build(world.environment()).
  EntityId planner{};               ///< Whose knowledge gates the plan.
  ObjectiveType objectiveType{};    ///< The goal-mapping key (D5).
  const ObjectiveTarget &target;    ///< The goal payload (D5).
  ObjectiveId objectiveId{};        ///< Pass-through for SIM-026/066 (D8).
  PlanningBounds bounds{};          ///< maxSteps / maxStates (D9).
};
```

The context is a non-owning view — references, valid for the duration of
the `plan` call, the house's query posture (`findSenses`/`findAgent` take
`const WorldState &` the same way). The caller builds it (SIM-026 holds it
per planning agent; the navigation graph is built once per environment
compile and shared — `NavigationGraph::build` is O(doors) and deterministic,
so rebuilding per call would be wasteful but never wrong).

**The boundary rule**: every world read the planner performs is through a
context-supplied view, and every *agent-information* read is through the
planner's `KnowledgeBase` (D2's lens table). The search code contains no
other query path — the no-omniscience AC is then a property of the code,
not of discipline, and §6 test 5 pins it behaviourally (a plan aims at the
*believed* room of a target whose true room differs).

`PlanningBounds` (D9):

```cpp
struct PlanningBounds {
  std::size_t maxSteps = 32;    ///< Plan-length cap.
  std::size_t maxStates = 4096; ///< Visited-state cap.
};
```

### 3.2 Lenses: how each predicate is evaluated

The lens table — SIM-024 §3.3's "SIM-025 decides" column, decided. Entry
evaluation reads live state once; during search, the simulated state
(§3.5) answers instead, except knowledge predicates (belief does not
change within a plan — the target does not move mid-search; the world does
not advance mid-search, principle 9).

| Predicate | Lens | Entry source | During search |
|---|---|---|---|
| `kInRoom` (planner) | self | `findAgent(planner)->room` | simulated room (functional) |
| `kInRoom` (other entity) | knowledge | `findKnownEntity(planner, e)->lastKnownRoom` | unchanged (belief is static within a plan) |
| `kDoorPassable` / `kDoorBlocked` | world | `statusAllowsPassage(doorsRuntime()[i].status)` | simulated view: live, minus overrides from planned door actions |
| `kAtDoor` | self | D3 adjacency vs `findAgent(planner)->room` | D3 adjacency vs simulated room |
| `kMoving` | self | `findMovement(planner)->status == kMoving` | simulated flag (D4) |
| `kKnowsAgent` | knowledge | `findKnownEntity(planner, agent) != nullptr` | unchanged |

Three structural notes. **(1)** The only `findAgent` call in the planner is
`findAgent(context.planner)` — other entities are known *or unknown*,
never observed authoritatively (D2; the AC3 pin). **(2)** Door state is
physical, not informational: reading live door status is using the
building, not omniscience — the same category as the navigation graph
(SIM-024 D3's alignment ruling depends on it). **(3)** The lens functions
are planner-internal for M2: SIM-027's validate-at-start re-derives
preconditions against authoritative state through its own path (first-
consumer rule — if it wants the lens functions shared, they are exposed
then, not speculatively now; §5.1).

### 3.3 Grounding: bindings and the type-matching rule

SIM-024's rule, applied: *the kind's parameter fills the payload field of
matching type* — move's `RoomId` fills `kInRoom`'s room and
`RoomParameter`'s room; the door parameter's `DoorRef` fills every
`DoorRef` field (`AtDoorPredicate`, `DoorPassablePredicate`,
`DoorBlockedPredicate`, `DoorParameter`); follow's `EntityId` fills
`KnowsAgentPredicate`'s agent and `EntityParameter`'s entity. Worked
example (actions.md's own): grounding `kMove` with room `R` yields effects
`{+kMoving, +kInRoom{R}}`.

Binding candidate sets, per kind, in fixed enumeration order (the
determinism contract — §3.9):

| Kind | Binding candidates | Order |
|---|---|---|
| `kMove` | destination rooms: every graph vertex (`nav.hasRoom`), minus the simulated current room (already there → the goal, not a step) | `RoomId` ascending |
| `kOpenDoor` / `kCloseDoor` | doors the agent is *at* (D3 adjacency vs the simulated room) — all of them; the kind's preconditions (`kDoorBlocked` / `kDoorPassable`) do the filtering, so the enumeration stays uniform | `doorsRuntime()` authoring order (navigation's edge order) |
| `kFollow` | the goal's `EntityTarget.entity` — one candidate; `kKnowsAgent` gates it | — |
| `kWait` / `kStop` | `NoParameter` — one candidate; `kStop`'s `{kMoving}` precondition filters | — |

A candidate is *grounded* by building its `ActionParameter` and checking
the kind's declared preconditions (`kActionPreconditions[kind]`,
SIM-024's tables) against the simulated state, each precondition evaluated
through its lens (D2 table). Grounded candidates expand; ungrounded ones
are dropped silently — *not* a failure: a plan simply does not use them
(their absence from a successful plan is the finding, and D8's diagnostics
name the unreachable goal predicate when nothing succeeds).

Move candidates deserve one note: every vertex is a candidate, not just
adjacent ones, because the route query (D6) already compresses a multi-hop
journey into one step — a move binding *is* "go to room R by the best
route under the simulated view". The intermediate rooms of that route are
navigation's business (SIM-012 R5: execution reproduces the route's door
decisions), not separate plan steps.

### 3.4 Objective→goal mapping

Planner-side (SIM-024 D8 — the mapping may include both vocabulary
headers; neither includes the planner). Exhaustive over
`kAllObjectiveTypes` (the closed-enum discipline: a seventh objective type
without a mapping row does not compile — the SIM-017/023 table pattern
applied here):

| `ObjectiveType` | Target | Goal predicates | Notes |
|---|---|---|---|
| `kMoveToLocation` | `RoomTarget{room}` | `{kInRoom{room}}` | SIM-024's worked example |
| `kFollow` | `EntityTarget{entity}` | `{kInRoom{lastKnownRoom(entity)}}` | provisional (actions.md); unknown entity → `kNoPlan`/`kGoalUnsatisfiable` (D5) |
| `kStay` | `StayTarget{}` | `{kInRoom{planner's room}}` | already true → empty plan, `kSuccess` (D5) |
| `kInvestigate` | `PointTarget{point}` | `{kInRoom{room(point)}}` | point→room via `pointInPolygon` (strict interior); no containing room → `kInvalidContext` (D7) |
| `kAvoidArea` | `AreaTarget{…}` | — | `kNoPlan`/`kGoalUnsupported` — vocabulary deferral, named not silent (D5) |

The mapping's output is a small vector of concrete `Predicate`s (payloads
bound) — the goal test (§3.6) is "every goal predicate holds in the
simulated state", written generically so a multi-predicate goal (a future
type, or `kAvoidArea`'s eventual predicate) needs no search change.

Type/target disagreement (e.g. `kMoveToLocation` carrying an
`EntityTarget`) is `kInvalidContext` (D7): `ObjectiveInstance` creation
already validates the pairing (SIM-018), so a mismatch means a hand-built
context — fail closed, the fail-safe posture.

### 3.5 Simulated state and action application

The search's state is a small, totally-ordered value — the canonical
encoding the visited set keys on:

```cpp
struct SimState {                 // internal (detail namespace)
  RoomId room;                    // kInRoom — functional: one room
  bool moving = false;            // kMoving
  std::map<DoorRef, bool> doors;  // door passability overrides; empty = live view
};
```

`std::map` (ordered, `DoorRef`-keyed) gives canonical form and cheap
equality for free — determinism's visited-set requirement (AC4) is a
container choice, not a discipline. The door map holds *overrides only*:
a door absent from the map evaluates against live state (D2's world
lens), so the simulated state stays small regardless of blueprint size.

Applying a grounded action's effects (SIM-024's declarations, ground by
§3.3's rule):

- `+kInRoom{R}` / any `+kInRoom` → replace `room` (functional — SIM-024's
  structural rule; no removal declaration needed).
- `+kMoving` → `moving = true`; `−kMoving` → `moving = false`.
- `+kDoorPassable{d}` → `doors[d] = true`; `−kDoorBlocked{d}` → no-op
  (the pair is exclusive — one truth, recorded in the map once);
  `+kDoorBlocked{d}` → `doors[d] = false`; `−kDoorPassable{d}` → no-op.
  (The door actions declare both polarities per SIM-024 §3.4 — open =
  `{+kDoorPassable, −kDoorBlocked}` — and the map collapses them to one
  boolean: the exclusivity ruling made concrete.)
- `kWait` → no state change (its planner-visible content is its duration
  estimate, actions.md's note; the search may use it where a step must
  exist but changes nothing — M2 has no such goal, so it surfaces only as
  a cost observation: a wait step is never *needed*, and uniform-cost
  correctly prefers plans without it).

The initial simulated state is entry evaluation: `room` from the self
lens, `moving` from D4, `doors` empty. The goal is checked against the
simulated state at every successor (and once against the initial state —
the already-satisfied case, D5's empty plan).

### 3.6 The search: uniform-cost forward, bounded and total

```
frontier: min-heap over (cost, SimState, insertion-sequence), total order
visited:  map<SimState, float> best cost seen
loop:
  pop cheapest (cost, state, seq)
  if state satisfies every goal predicate -> reconstruct plan, kSuccess
  if steps == bounds.maxSteps or visited.size() == bounds.maxStates
       -> kNoPlan / kDepthLimit (D9)
  for each action kind in ActionId order (registry definitions(), ordered):
    for each binding candidate in the kind's fixed order (§3.3):
      ground; if preconditions fail in state -> drop
      successor = apply effects; cost' = cost + stepCost(kind, binding, state)
      if successor unseen or cheaper -> relax, push (seq = parent seq + this step)
frontier exhausted -> kNoPlan (reason: kGoalUnsatisfiable, D8)
```

Properties, each pinned by a test (§6):

- **Optimal**: uniform-cost over a finite graph finds the minimum-cost
  feasible plan — the ticket's *"evaluate plan cost"* with teeth: SIM-025
  can compare plans, and plan comparisons are not degenerate (SIM-024's
  recorded worry, answered by §3.7).
- **Total**: the state space is finite (one room — functional `kInRoom` —
  times the moving flag, times door overrides, all bounded by blueprint
  size and D9's caps); edge costs are non-negative (the registered
  estimates, with `kStop` at 0.0 included); and the visited set expands
  each state at most once — standard Dijkstra discipline, which terminates
  on a finite graph with non-negative edges even with zero-cost edges
  present. The frontier is exhausted or capped; termination is structural,
  not hopeful.
- **Deterministic**: the heap's total order `(cost, SimState, seq)` —
  `SimState` compares by its ordered fields, `seq` is the insertion
  sequence (a `std::vector` of step indices, compared lexicographically) —
  makes equal-cost choices a function of the context alone. No RNG, no
  clock, no unordered container in the decision path (AC4). Two identical
  contexts produce byte-identical plans; two *identical worlds* produce
  identical plans (the SIM-024 registry-order pattern at planner scale).
- **Consistent-snapshot** (principle 9): the world is read once at entry;
  the search mutates nothing.

Plan reconstruction: each frontier entry carries its parent (or the step
sequence directly — M2 plans are short; the sequence form keeps the heap
entry small and the reconstruction trivial). The output steps are
`(ActionId, ActionParameter)` pairs — SIM-024 §5.1's shape — in execution
order, with per-step refined costs (D8).

### 3.7 Cost: the refinement obligation

Step cost by kind:

| Kind | Step cost |
|---|---|
| `kMove` | the route's edge count under the simulated view (D6): each traversed edge costs the base 1.0 — `doorCrossingCost`'s value for a passable door — and doors not passable in the simulated view are never relaxed, so the route's cost is its length; a closed door's +1 is *not* charged here (the explicit `kOpenDoor` step's own estimate is the opening's cost — charging both would double-count, D6); no route → the binding is ineligible (and `kNoPlan` if the goal needs it) |
| all others | the registered `ActionDefinition::estimatedCost` (SIM-024's tables — placeholders pending gameplay review, D5 there; the planner consumes them as data, amends nothing) |

`kMove`'s refinement is SIM-024's recorded obligation, discharged with
the navigation graph's *own* cost policy — base 1.0 per passable crossing
is `doorCrossingCost`'s value, so planner and router can never disagree
about what a route costs (the D3 alignment ruling's cost-side twin). The
route query is planner-local Dijkstra over `nav.edges()` (D6): weights
resolved against the simulated door view via `NavigationEdge::doorIndex`,
tie-breaks `(distance, RoomId)` mirroring `NavigationGraph::shortestPath`,
results deterministic. The graph itself is never amended — SIM-011's
live-state contract stands, and the simulated view is the planner's, not
navigation's.

Durations: the planner does not consume them. `estimatedDuration` stays
SIM-027's input (execution over simulation time); `Plan` carries cost,
not time — a plan's wall-clock length is the executor's sum, and baking
it into the plan value would pre-empt SIM-027's resolution-point decisions.

### 3.8 Results: three statuses, structured diagnostics

```cpp
enum class PlanStatus { kSuccess, kNoPlan, kInvalidContext };

struct PlannedAction {
  ActionId action{};          ///< Registry id — SIM-026's step shape.
  ActionParameter parameter;  ///< The grounded binding.
  float cost = 0.0f;          ///< Refined step cost (D8); sums to total.
};

struct Assumption {           ///< Knowledge the plan rests on (D8).
  enum Kind { kEntity, kRoom } kind;
  EntityId entity{};          ///< kEntity: the believed entity.
  RoomId room{};              ///< kRoom / kEntity: the believed room.
};

struct Plan {
  ObjectiveId objective{};    ///< Pass-through (D8).
  std::vector<PlannedAction> steps;  ///< Execution order; empty = already satisfied.
  float totalCost = 0.0f;     ///< Sum of step costs.
  std::vector<Assumption> assumptions;  ///< Ordered, deduplicated.
};

enum class NoPlanReason { kNoActions, kGoalUnsupported, kGoalUnsatisfiable,
                          kNoRoute, kDepthLimit };
enum class InvalidContextReason { kUnknownAgent, kUnknownRoom,
                                  kTargetMismatch, kPointOutsideRooms };

struct PlanDiagnostics {
  NoPlanReason noPlan = NoPlanReason::kNoActions;      // valid iff kNoPlan
  InvalidContextReason invalid = InvalidContextReason::kUnknownAgent;
  RoomId room{};                // structured payload as applicable
  EntityId entity{};
  DoorRef door{};
  PredicateKind stuckGoal{};    // the goal predicate nothing could reach
};

struct PlanResult {
  PlanStatus status;
  std::optional<Plan> plan;     // engaged iff kSuccess
  PlanDiagnostics diagnostics;  // meaningful iff not kSuccess
};
```

The statuses are the ticket's three, distinctly (D7's boundary):
`kSuccess` (plan engaged — possibly empty, D5's already-satisfied case),
`kNoPlan` (the context is meaningful but the goal is unreachable — reason
coded), `kInvalidContext` (the context itself is malformed — reason coded).
Diagnostics carry closed enums and structured payloads — SIM-024's
structured-keys note applied to failures; SIM-029 writes records from
them without string-parsing, ever.

### 3.9 Determinism

Every ordered choice in the pipeline is enumerated here, because AC4 is
the ticket's and determinism is a property list, not a vibe:

1. Action expansion: ActionId order (the registry's `definitions()`
   iteration — SIM-024's id-ordered guarantee).
2. Binding enumeration: the fixed orders of §3.3 (RoomId ascending;
   `doorsRuntime()` authoring order — navigation's own edge order).
3. Route queries: planner-local Dijkstra with `(distance, RoomId)`
   tie-breaks, mirroring `NavigationGraph::shortestPath` (SIM-011's
   determinism ruling).
4. Frontier order: `(cost, SimState, insertion-sequence)` total order —
   no equal-cost ambiguity (D1).
5. State representation: ordered fields and `std::map`-keyed overrides —
   canonical equality for the visited set (§3.5).
6. No RNG, no clock, no thread-local state, no unordered container in any
   decision path; the world is read once, at entry.

Consequence: same context → byte-identical `PlanResult` (plan steps,
costs, assumptions, or diagnostics). The §6 determinism test pins it by
comparing two runs field-for-field, and pins world-scale reproducibility
with two identical worlds.

### 3.10 Guarantees

- **Purity**: `GOAPPlanner::plan` writes nothing — no world mutation, no
  events, no scheduler interaction, no component writes. It is a function
  of its context (the only allocation is the result and the search's
  internal containers).
- **Termination**: bounded by D9's caps; exhaustion or cap yields `kNoPlan`
  — never a hang, never unbounded memory (§3.6).
- **Fail-safe inputs**: invalid context elements yield `kInvalidContext`,
  never UB and never a throw (the `findSenses`/`findAgent` posture); the
  only throw is `std::bad_alloc` (D10).
- **Independence from execution**: no event, movement, orders or
  execution surface in the include list (§3's preamble); the plan value is
  inert data SIM-026/027 consume.
- **Independence from objectives' lifecycle**: the planner reads
  `ObjectiveType`/`ObjectiveTarget` (values) and never touches
  `ObjectiveManager`, `ObjectiveInstance` lifecycle or the catalog — the
  mapping is over the type, not the holder.
- **No id minting**: no new id domain (`ids.hpp` untouched; SIM-024 D1's
  deferral holds — a plan step is `(ActionId, parameter)`, and instance
  identity stays unborn until SIM-026's consumer needs it).

### 3.11 Extensibility: the recipes this design leaves open

Recorded so extensions land without re-deciding anything (the §3.9/§3.6
recipe pattern of SIM-024, planner-side):

- **A new objective type**: add the mapping row (§3.4's table — the
  exhaustiveness check forces the row), plus goal predicates if the
  vocabulary needs new ones (SIM-024 §3.9's recipe for that half).
- **A new action kind**: SIM-024 §3.9 end to end; the planner needs *no
  change* — expansion is over registry declarations and the parameter
  triangle, and a new kind's bindings follow its parameter kind (a new
  parameter kind adds a candidate-enumeration row, §3.3 — the one place
  the planner is kind-aware).
- **A new predicate**: SIM-024 §3.9 + a lens row (§3.2). The lens is the
  planner's half; the vocabulary is not amended by search code.
- **Resource requirements** (SIM-032/052): resource predicates are
  preconditions and effects like any other — lens row, grounding, done.
  SIM-024 D7's folding was designed for exactly this.
- **Metric `kAtDoor`** (D3) and **staleness-filtered knowledge** (D2):
  context options or lens-table edits; no search change.
- **Threats** (SIM-039/043): a threat is an agent with its own
  `KnowledgeBase`; the same context shape plans for it — the lens table's
  knowledge rules are per-planner by construction.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/goap_planner.hpp` | New: `PlanningContext`, `PlanningBounds`, `PlanStatus`, `Plan`, `PlannedAction`, `Assumption`, `PlanDiagnostics`, `PlanResult`, `GOAPPlanner` (D10) |
| `src/world/goap_planner.cpp` | New: the search, lens evaluation, grounding, route queries, goal mapping (§3.2–3.8) |
| `tests/test_goap_planner.cpp` | New: the `[planner]` suite (§6) |
| `tests/CMakeLists.txt` | One line (the suite source) |
| `CMakeLists.txt` (root) | One line — the explicit source list ("Add new .cpp files here as they appear") |
| `docs/systems/planning.md` | New: the planning system page — context, lens table, mapping, search, results (the house's one-page-per-system convention) |
| `CONTEXT.md` | **Unchanged** — the *plan* term is SIM-026's (SIM-024 §4.1's sequencing; §1.5's flagged note) |
| Proposal | This document + §7 at implementation time |

No existing header is amended. `action.hpp`, `objective.hpp`,
`navigation.hpp`, `knowledge.hpp`, `world_state.hpp`, `door.hpp` are
consumed as shipped — the ticket is pure addition, which is the include-
level guarantee's other half: nothing downstream of SIM-024 moved.

### 4.1 `CONTEXT.md`

No addition this ticket (§1.5). The reasoning, recorded for SIM-026's
proposal: the triad's vocabulary lands with the behaviour it names —
SIM-017 defined *objective* before instances existed, SIM-024 defined
*action* before execution existed; *plan* is defined against real
behaviour when SIM-026 manages one over time. Grounding, lens and
planning-context are implementation vocabulary of this layer and live in
`docs/systems/planning.md`, where the next reader will look.

### 4.2 New API surface at a glance

| Name | Kind | Role |
|---|---|---|
| `PlanningContext` | struct | The explicit planning input — the only world access; non-owning view (§3.1) |
| `PlanningBounds` | struct | `maxSteps`/`maxStates` caps (D9) |
| `GOAPPlanner` | class | The ticket-named entry: stateless, `static PlanResult plan(const PlanningContext &)` (D10) |
| `PlanStatus` | enum class | `kSuccess` / `kNoPlan` / `kInvalidContext` — the ticket's three, distinctly |
| `PlanResult` | struct | Status + `std::optional<Plan>` + diagnostics |
| `Plan` | struct | `objectiveId`, `steps`, `totalCost`, `assumptions` (D8) |
| `PlannedAction` | struct | `{ActionId, ActionParameter, cost}` — SIM-024 §5.1's step shape |
| `Assumption` | struct | Knowledge dependency: `kEntity` / `kRoom` + payloads (D8) |
| `NoPlanReason` / `InvalidContextReason` | enum class | Closed failure codes — SIM-029's structured keys (D8) |
| `PlanDiagnostics` | struct | Reason + structured payloads (`RoomId`/`EntityId`/`DoorRef`/`PredicateKind`) |
| (internal) `SimState`, lens fns, mapping table, route query | — | Detail namespace / `.cpp` — not public surface; SIM-027's re-validation exposure is a first-consumer decision (§3.2) |

## 5. Resolved questions

- **Why uniform-cost forward search and not A\* or backward chaining?**
  A*: an admissible heuristic over M2's small state space buys little and
  adds an admissibility obligation with no house precedent; uniform-cost
  is already optimal for the cost model. Backward chaining (SIM-024's
  pre-authorised extension): grounding needs context-side candidate
  enumeration anyway, and forward search keeps lens evaluation and effect
  application in one place — the registry query stays unbuilt until the
  search measurably needs it (D1). Both alternatives are recorded in D1
  so the choice is reviewable, not silent.
- **Why a planner-local route query instead of `NavigationGraph::
  shortestPath`?** The graph resolves weights against *live* door state
  (SIM-011's contract); the planner needs routes under the *simulated*
  door view (D6). `NavigationEdge::doorIndex` (SIM-012 R6) gives O(1)
  `DoorRuntime` access, so the planner runs its own bounded Dijkstra over
  `nav.edges()` with the simulated weights — SIM-011's recorded
  consumer-side upgrade path, graph untouched, tie-breaks mirrored so the
  two routers can never disagree about a route's shape.
- **Why absorb nothing — why must closed doors be opened explicitly?**
  Absorbing navigation's +1 would price explicit open-door plans above the
  absorbing move, making them unreachable by cost — and SIM-028's
  end-to-end test requires them plannable (D6). The simulated-view rule
  makes "an opening operation must happen first" literally true inside the
  plan, which is the policy's recorded meaning.
- **Why does the planner use belief without a staleness filter?** SIM-014
  owns ageing (prune + `factIsStale`), objectives.md assigns belief
  filtering to SIM-021, and an M2 plan from a stale belief beats no plan
  from no belief; the posture is flagged in D2 with its revisit trigger
  (absurd plans → filter as a context option).
- **Why is `kAvoidArea` a named no-plan and not a silent skip or a
  room-complement hack?** The vocabulary has no predicate for it;
  inventing one mid-ticket is the drift SIM-024 §3.9 exists to prevent;
  and a room-granular complement is a *different, weaker* goal than the
  target states. `kGoalUnsupported` names the deferral in the result —
  diagnosable (SIM-029) and honest (the AC2 "clear no-plan").
- **Does this ticket amend the ticket text (as SIM-015 did)?** No. The
  shipped scope tracks the ticket text exactly. Two interpretive notes,
  both anticipated by shipped docs: *"world-state predicates"* is
  implemented as the lens table (SIM-024's vocabulary is lens-neutral by
  design — *"which lens evaluates one … is the planner's decision"*), and
  `GOAPPlanner`'s name is kept as the entry type (D10) even though the
  house leans free functions for stateless system entries.
- **What makes the search terminate?** Finite state space (functional
  `kInRoom`, converging door overrides, boolean moving), positive step
  costs, and D9's caps — exhaustion is `kNoPlan`, cap is
  `kNoPlan`/`kDepthLimit`. There is no path through the design where a
  context hangs the planner (§3.6, §3.10).

### 5.1 Notes for downstream tickets

- **SIM-026 (plan management):** `Plan` is your input, in the shape you
  were promised — `(ActionId, ActionParameter)` steps, summed refined
  cost, plus `assumptions` (the knowledge the plan rests on: believed
  entities and rooms) and the `ObjectiveId` pass-through. Interruption,
  resumption, validity and the *replanning trigger* are yours:
  objectives.md's "target movement never invalidates — replanning, not
  invalidation" means an assumption going stale (a believed room changed)
  is a replan signal, and `Assumption` names what to watch. An empty plan
  (`kStay`, already-satisfied goals) is `kSuccess` with zero steps —
  decide whether an empty plan completes the objective immediately or
  holds it (your call, well-defined input either way).
- **SIM-027 (action execution):** steps resolve through the registry
  (`get(ActionId)`) and ground via `DoorRef` → `Environment::findDoor`
  (SIM-024 §5.1's mapping). Validate preconditions at start against
  *authoritative* state — the planner's simulated evaluation is a model,
  your validation is the truth (if you want the lens functions shared
  rather than re-derived, that is a first-consumer exposure, §3.2). Keep
  `kMoving` in sync with `MovementState` (D4: the planner does not clear
  `kMoving` on arrival — your arrival resolution does). Routes: a `kMove`
  step's parameter is the destination room; the route under the *live*
  door state is navigation's query at execution (SIM-012 R5's edge
  reproduction applies to the route you execute, and D6's plans only
  contain moves whose doors the plan has already opened — validate and
  reject at start if the world changed under the plan, the
  validate-once posture).
- **SIM-028 (integration):** the end-to-end scenario ("moving through a
  closed door to a destination room") is now plannable — D6's explicit
  open-door steps are exactly what SIM-024's note required. Your
  composition: selection (SIM-023) → `PlanningContext` from the selected
  objective → `GOAPPlanner::plan` → hand `Plan` to SIM-026. Principle 9's
  snapshot fairness is your invocation point (plan in the turn's decision
  phase, one world state per agent per phase).
- **SIM-029 / SIM-066 (diagnostics, replay):** `NoPlanReason`,
  `InvalidContextReason` and the structured payloads are stable keys for
  records — no string parsing, ever. `Plan.assumptions` is the material
  for "why did it replan" records; `PlanResult` is deterministic, so a
  replayed context reproduces the same diagnostics.
- **SIM-039/043 (threats):** threats plan through the same context with
  their own `KnowledgeBase` — the lens rules are per-planner by
  construction; no planner change is expected for threat planning.
- **SIM-032/051/052/055/056 (resources, items, interactions):**
  resource predicates slot into the lens table and grounding rule with no
  search change (SIM-024 D7's folding, §3.11's recipe).
- **SIM-021 (candidate generation), a note back:** the candidate layer's
  belief filtering and this ticket's belief *use* are the two halves
  objectives.md split — candidates propose from filtered belief, planning
  consumes held belief. If D2's staleness flag ever bites, the filter
  lands context-side here, not in generation.

## 6. Verification

`tests/test_goap_planner.cpp` (tagged `"[planner]"`, `TEST_CASE`s prefixed
`"Planner: …"`), following the `test_action_definitions.cpp` suite style —
system-tier: real `WorldState`s with compiled blueprints (the
`test_world_state.cpp` programmatic-world pattern), real `KnowledgeBase`s
populated through the shipped belief path where the test is about belief.

1. **Goal mapping (D5)** — each of the five objective types maps as the
   §3.4 table says: `kMoveToLocation` → `kInRoom{room}` plan; `kStay` →
   `kSuccess` with empty steps and zero cost; `kInvestigate` point→room
   reduction (point inside a room plans to it; point on a wall / outside
   all rooms → `kInvalidContext`/`kPointOutsideRooms`);
   `kFollow` with belief → plan to the believed room; `kFollow` without
   belief → `kNoPlan`/`kGoalUnsatisfiable` with the entity named;
   `kAvoidArea` → `kNoPlan`/`kGoalUnsupported` (the deferral is *named*,
   not silent); type/target disagreement → `kInvalidContext`.
2. **Reachability (AC1)** — adjacent-room goal: one `kMove` step; the plan
   is exactly the builtin `kMove` ActionId with the target's `RoomParameter`
   grounded; multi-hop goal (three rooms away): one `kMove` step whose
   route spans the hops (route compression, §3.3), cost = route length —
   **not** the nominal 1.0 (the refinement obligation, pinned numerically);
   a goal already satisfied: empty plan, `kSuccess`.
3. **Door plans (D6)** — closed door on the only route: the plan contains
   a `kOpenDoor` step with the door's `DoorRef` grounded, ordered before
   the move past it; open door: no open step (the move routes through);
   locked door: `kNoPlan`/`kNoRoute`; door state flipped between planning
   and a second plan → the second plan reflects the new state (the
   simulated view starts from live).
4. **No-plan clarity (AC2)** — each `NoPlanReason` produced by a distinct
   construction: no route (locked), unsatisfiable (follow target never
   observed; a precondition no binding can ground), unsupported
   (`kAvoidArea`), depth limit (a deliberately small `maxSteps`), no
   actions (an emptied registry). Diagnostics carry the structured
   payloads (room/entity named), and every no-plan result is *decisive* —
   the search terminates, bounded by D9.
5. **No omniscience (AC3)** — the headline test: target entity's *true*
   room (authoritative `AgentState`) differs from its *believed* room
   (`KnownEntity::lastKnownRoom`); the follow plan aims at the **believed**
   room. A second agent's location never influences any plan (move-only
   goals produce identical plans whether or not other entities exist/move
   — build two worlds differing only in a bystander's position, plans
   byte-identical). The planner-entity-only `findAgent` rule is structural
   (§3.2) and pinned by these tests.
6. **Determinism (AC4)** — same context planned twice → `PlanResult`
   identical field-for-field (steps, ActionIds, parameters, costs,
   assumptions, diagnostics); two *identical worlds* (independent
   `WorldState`s, same blueprint, same spawns, same beliefs) → identical
   plans; the equal-cost tie-break exercised (two routes of equal cost →
   the same one chosen every time, by `(distance, RoomId)` then the
   frontier's total order).
7. **Invalid-context distinctness (D7)** — each `InvalidContextReason`
   from its construction: invalid/stale planner token or agent-less
   planner entity (`kUnknownAgent`); target room unknown to the graph,
   including the empty-graph case (`kUnknownRoom`); type/target mismatch
   (`kTargetMismatch`); point outside all rooms (`kPointOutsideRooms`) —
   and every one is `kInvalidContext`, *never* `kNoPlan` (the ticket's
   "distinctly" AC, pinned per input).
8. **Simulated-state semantics (§3.5)** — `kInRoom` functional: a plan
   through two rooms models exactly one current room (the second replaces
   the first — no stale-room leak into a later precondition); door-pair
   exclusivity: opening then closing in one plan leaves one truth (the
   override map holds one boolean); `kMoving`: a plan ending in `kStop`
   removes the flag, one ending in `kMove` leaves it set (D4 — no arrival
   clearing); `kWait` never appears in a minimal plan (zero content,
   positive cost — uniform-cost prefers its absence).
9. **Registry integration** — plans reference builtin ids 1..6 through
   the world's registry (`world.actions().get(step.action)` resolves,
   kind matches the step's shape); a registered custom action (SIM-024's
   extension path) is searched like any builtin (the planner consumes the
   registry, not the builtin table — ids are data).
10. **Purity** — planning mutates nothing: world snapshot before/after
    (entity states, door statuses, time) byte-identical; no events on the
    bus; two sequential plans over one world see each other's *absence*
    (the planner writes nothing for later plans to find).

**Mutation battery** (the SIM-017/024 §7.4 discipline, house practice):
each structural claim gets a demonstrated mutant applied to a copy of the
planner source, built under the house flags — expected **all rejected**:
lens swap (evaluate `kInRoom` for others via `findAgent` instead of
knowledge) → test 5 rejects; goal-predicate dropped from a mapping row →
test 1 rejects; `kInRoom` made non-functional in the simulated state →
test 8 rejects; closed doors absorbed into move cost without an open step
(D6 inverted) → test 3 rejects; expansion order permuted (ActionId order
broken) → test 6's tie-break rejects; depth cap removed → test 4's depth
case hangs/overflows → the bounded-termination pin rejects; move cost
reverted to nominal (refinement removed) → test 2's cost pin rejects.
Negative control: the unmutated source compiles clean and the suite
passes.

**Gates** (plan §6.2 definition of done, mapped):

- Clean build, zero warnings under `-Wall -Wextra` (house bar); the new
  header also clean under `-Werror` in isolation.
- Full suite green (`ctest`), plus the **asan preset** run —
  sanitizer-clean is the house bar (the search allocates; leaks and
  over-reads are the risks the sanitizer run exists for).
- Public interfaces and ownership documented: header file-level docs +
  `docs/systems/planning.md`.
- Invalid inputs explicit: D7's closed invalid set, fail-safe lens reads
  (null components answer the fail-safe way), no validation ceremony the
  type can't need.
- No rendering/UI/platform dependency; the planner is pure simulation
  logic; definitions/runtime separation respected (the plan is a value;
  nothing installs, nothing persists).
- Events/state changes follow update rules: none fire; nothing writes;
  the only outputs are the result value and the test-visible world-snapshot
  equality (test 10).
- Diagnostics: reason codes and payloads are structured keys (SIM-024's
  note honoured — no free-form strings anywhere in the result).

## 7. Implementation record

Shipped as designed: the uniform-cost forward search, the lens table, the
grounding rule, the objective→goal mapping, the simulated-state semantics,
the three statuses and the determinism property list are all §3's, and the
include-level independence guarantees hold in both directions (no vocabulary
header includes the planner; no existing header was amended). Four recorded
deviations in §7.2 — two API refinements (§3.1's context shape, §3.6's
frontier order), one reason-code removal, one termination-semantics
refinement.

### 7.1 Files

- `include/barricade/world/goap_planner.hpp` — new: `PlanningBounds`,
  `PlanningContext`, `PlanStatus`, `PlannedAction`, `AssumptionKind` /
  `Assumption`, `Plan`, `NoPlanReason`, `InvalidContextReason`,
  `PlanDiagnostics`, `PlanResult`, `GOAPPlanner` (D10's static entry).
- `src/world/goap_planner.cpp` — new: the search (uniform-cost forward,
  bounded, lazy-visited), lens evaluation (D2/D3's adjacency rule),
  grounding and candidate enumeration (§3.3), the exhaustive goal mapping
  (§3.4), effect application (§3.5), planner-local route queries under the
  simulated and openable door views (§3.7, D6), result construction.
- `tests/test_goap_planner.cpp` — new; 10 `TEST_CASE`s tagged `"[planner]"`,
  the §6 verification areas one case each, plus the three shape fixtures
  (chain, parallel-door, isolated-room).
- `tests/CMakeLists.txt` — one line (the suite source).
- `CMakeLists.txt` (root) — one line (the explicit source list).
- `docs/systems/planning.md` — new: the planning system page (context,
  lenses, grounding, mapping, simulated state, search, cost, results,
  determinism, guarantees, deliberate absences).
- `CONTEXT.md` — **unchanged**, per §1.5/§4.1: the *plan* term is SIM-026's.
- Proposal — status line + this section.

No existing header or source file is amended; the ticket is pure addition
(§4), verified by the working tree.

### 7.2 Deviations from the proposal text

1. **`PlanningContext::target` is held by value, not by reference** (§3.1's
   snippet had `const ObjectiveTarget &target`). Found by the suite itself:
   a reference member dangles whenever a concrete payload (`RoomTarget{r}`
   &c.) is passed where `const ObjectiveTarget&` is taken — the implicit
   conversion's temporary dies with the constructing statement, and a
   named-`PlanningContext` local made `plan` read freed memory (two test
   cases failed with garbage results until the fix). The payload is a small
   value variant, so value semantics cost nothing and enforce plan
   principle 9's snapshot reading: the goal is fixed at context
   construction, never mutated under the search. `world`/`nav` remain
   references — the view half of the context is unchanged.
2. **`PlanningContext::planner` is a `CharacterId`, not an `EntityId`**
   (§3.1's snippet). The shipped `findMovement` — the `kMoving` lens's
   entry source — takes a `CharacterId`, and `ids.hpp` has no downcast; a
   `CharacterId` upcasts to `EntityId` for every knowledge/agent query, the
   reverse does not exist. Recorded in the header; threat planning
   (SIM-039/043) will need an `EntityId`-based variant when threats are no
   longer characters-only.
3. **`NoPlanReason::kNoActions` removed** (§3.8's enum). The registry only
   grows (SIM-024's store contract — builtins install once per registry,
   `add` never removes), so an empty registry is unconstructable and the
   code would be noise the house rule rejects. §6 test 4's "emptied
   registry" construction went with it; in its place test 4 gained a second
   `kDepthLimit` construction (the state cap). The removal is named in the
   header's enum docs.
4. **The frontier's total order is `(cost, steps)`, not `(cost, canonical
   state, insertion sequence)`** (§3.6/§3.9 item 4). The shipped frontier
   `Node` carries its step sequence; equal-cost plans resolve
   lexicographically by steps — `(ActionId, parameter)` order — a stronger
   determinism than the insertion-sequence form (a function of the context
   alone, not of expansion history). Development note kept in the source:
   with the tie direction inverted, `kStop`'s 0.0 estimate let filler steps
   leak into plans; only the total order keeps them out — the mutation
   battery's M5 pins it. Termination-semantics refinement riding along:
   the *state* cap ends the search decisively at the cap (returning
   `kDepthLimit` from the expansion), while the *step* cap settles nodes
   without expanding them and reports `kDepthLimit` at exhaustion — the
   search still completes, and the result still distinguishes capped from
   exhausted. Bounded and deterministic either way (D9's guarantees).

D2's staleness flag and D5's placeholder-estimate consumption stand
unchanged: belief is used unfiltered (SIM-014's prune owns ageing), and
`estimatedCost` is consumed as data, amends never.

### 7.3 Review round

One verification pass against the issue body and this proposal (2026-12-17):
every §1.2 requirement and all four acceptance criteria mapped to shipped
code and tests; the gates re-run (§7.4); the include-level independence
checked in both directions; the mutation battery applied to a copy of the
shipped source, all seven rejected. Findings: the four deviations above —
the first a real bug the suite caught (a dangling goal reference producing
non-deterministic planner results, AC4's exact failure mode), the rest
recorded refinements. No finding was dismissed without a recorded reason.
The issue was left open for the maintainer to close (not a session action).

### 7.4 Verification

- Full suite: **328 cases / 258,085 assertions, all passing** (baseline
  before SIM-025: 318 / 257,728 — the delta is exactly the new `[planner]`
  suite, 10 cases / 357 assertions).
- `[planner]` suite in isolation: **10 cases / 357 assertions**.
- `ctest`: 1/1 passed.
- ASan preset (`-fsanitize=address,undefined
  -fno-sanitize-recover=all`, leak detection on): full suite clean — the
  house bar.
- Header under `-std=c++20 -Wall -Wextra -Werror` in isolation: clean;
  repo-wide flags (`-Wall -Wextra`) produce zero warnings.
- Mutation battery (§6, seven mutants), each applied to a copy of the
  shipped source and built under the house flags: **7/7 rejected** —
  - M1 lens swap (the follow goal reads `findAgent` instead of belief) →
    rejected by the no-omniscience case (the plan aimed at the true room).
  - M2 goal predicate dropped from the `kMoveToLocation` row → rejected by
    the mapping and reachability cases (vacuous empty plans).
  - M3 `kInRoom` made non-functional in the simulated state → rejected by
    the simulated-state case (the three-step door plan became unreachable).
  - M4 closed doors absorbed into move routes → rejected by the door-plan
    and determinism cases (the open-door step vanished).
  - M5 frontier tie direction inverted → rejected by the determinism case's
    parallel-door tie-break pin.
  - M6 depth cap removed → rejected by the no-plan case's depth-limit
    construction (the capped search returned success).
  - M7 move cost reverted to the nominal estimate → rejected by the
    refinement cost pins (multi-hop cost 1.0 instead of the route's 2.0).
  - Negative control: the unmutated source compiles clean and the suite
    passes (above).
- Environment: clang 19.1.7 — the preset's pinned `clang++-19` is present
  on this host; the stale out-of-tree build cache was reconfigured fresh
  per `build.sh`'s documented procedure.
