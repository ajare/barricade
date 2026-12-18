# Implementation Proposal — SIM-026: Implement plan management

| | |
|---|---|
| **Ticket** | [#26 — SIM-026](https://github.com/ajare/barricade/issues/26) |
| **Milestone** | M2 — Objectives and decision-making |
| **Status** | Proposed (D1–D12 flagged for review; §7 opens at implementation time) |
| **Depends on** | SIM-025 (#25, GOAP planner) ✅, SIM-018 (#18, objective instances and lifecycle) ✅ |
| **Blocks** | SIM-027 (#27, action execution) and SIM-028 (#28, integration) directly; SIM-068 (#68, simulation invariant checks) lists this ticket as a dependency — the plan-state invariants it checks are minted here |

## 1. Scope

Ticket purpose, verbatim:

> Manage a plan over time while preserving the objective that motivated it.

Ticket implementation details, verbatim:

> - Implement `Plan`, current action index and `PlanManager`.
> - Associate every plan with an objective.
> - Track validity and assumptions.
> - Support interruption, resumption, completion and replanning.
> - Distinguish a failed plan from an abandoned objective.

Acceptance criteria, verbatim:

> - A plan is associated with an objective.
> - Plan interruption does not automatically discard the objective.
> - Invalid plans are reconsidered.
> - Valid plans are not repeatedly discarded without a meaningful reason.

**The gap this fills.** The M2 decision chain now ends at a *value*: SIM-023
commits a selection, SIM-025 turns the committed objective into a `Plan` —
but the plan is inert data with nowhere to live. Nothing knows which step an
agent is on, nothing notices when the knowledge a plan rested on goes
stale, nothing distinguishes "the sequence stopped being feasible" from "the
agent gave up on the goal", and nothing decides that a broken plan should be
re-planned rather than held. planning.md says it plainly: *"No plan
management (SIM-026): no validity tracking, interruption, resumption or
replanning loop — the planner is a pure function; SIM-026 decides *when* to
call it again."* This ticket is where a plan stops being a return value and
becomes state with a lifecycle — the triad's middle member, managed.

The codebase has been reserving this exact ground for four tickets, and
this proposal discharges every reservation:

- **SIM-025 §5.1** wrote the handoff: *"`Plan` is your input, in the shape
  you were promised — `(ActionId, ActionParameter)` steps, summed refined
  cost, plus `assumptions` … and the `ObjectiveId` pass-through.
  Interruption, resumption, validity and the *replanning trigger* are
  yours: objectives.md's 'target movement never invalidates — replanning,
  not invalidation' means an assumption going stale (a believed room
  changed) is a replan signal, and `Assumption` names what to watch."* And
  it left one question open: *"decide whether an empty plan completes the
  objective immediately or holds it (your call, well-defined input either
  way)"* — answered in D10.
- **SIM-018** reserved the abandon-reason slot twice: `ObjectiveAbandonReason`
  is *"Closed enum, appended to only — plan failure (SIM-026/027) appends
  its reason when that consumer lands"*, and objectives.md records that the
  differential persistence semantics (*"`kTransient` objective ending when
  its *plan* fails, a `kPersistent` one surviving replanning"*) *"arrive
  with SIM-026/027, where the plan-failure signal exists"*. This ticket is
  the first of the two; the signal is `failPlan` (§3.8), the append is
  `kPlanFailed` (D9), the differential is executed there.
- **SIM-017/018** fixed the rules this ticket may not weaken: suspension
  never ends an objective under either persistence policy; invalidity ends
  it only through the composed `checkObjectiveValidity` →
  `abandonObjective(kTargetInvalid)` path; *"progress reaching 1.0
  auto-completes nothing: what counts as done is a planner/executor
  judgement (SIM-027's), and this transition is its explicit report"* —
  the manager likewise reports, never auto-completes the *objective*.
- **SIM-024 §4.1 / SIM-025 §1.5** deferred the vocabulary: *"The *plan*
  term … gets its entry when SIM-026 manages a plan over time (SIM-024
  §4.1's recorded sequencing)"* (planning.md §intro). The CONTEXT.md entry
  is drafted in §4.1.
- **SIM-019** established the manager pattern this ticket mirrors: a
  per-agent state category held by value inside `WorldState`, non-copyable,
  with check-order-fixed result enums, pointer-stable `find` accessors and
  the *find + delegate* wrapper shape.

One structural note up front: this is the first M2 ticket that amends a
shipped header (`goap_planner.hpp`, D1) — the vocabulary/system extraction
the include graph forces (§3.1). The move is non-breaking (the planner
header re-exports the types) and behaviour-free; it is flagged as the
ticket's one deviation from pure addition, with the alternative recorded.

### 1.1 Terminology used in this proposal

- **Managed plan** (this ticket): the ticket's *plan* — a planner `Plan`
  (SIM-025's value) plus the management state around it: the current
  action index and the plan's lifecycle state (§3.2, D2). The bare `Plan`
  value remains the planner's inert product; *managed plan* is what
  `PlanManager` stores, advances and retires. The CONTEXT.md entry (§4.1)
  defines **Plan** against this behaviour, per the deferred sequencing.
- **Current action index** (this ticket): `ManagedPlan::currentStep` —
  the index of the step being pursued next; `steps.size()` means every
  step is consumed. Owned by the manager, advanced only through the
  guarded `advanceStep` operation (SIM-027's executor is the future
  caller).
- **Plan state** (this ticket): `PlanState { kEngaged, kInterrupted,
  kCompleted, kFailed }` — where a managed plan stands in *its* lifecycle.
  Deliberately parallel to, and independent of, `ObjectiveStatus`: the two
  states move only through their own layers' operations, composed by the
  caller (SIM-028), never automatically (SIM-018's no-hidden-destruction
  posture).
- **Plan validity** (this ticket) vs **objective validity** (SIM-018):
  `checkPlanValidity` answers *"can this plan still be pursued?"* — a
  const query over two lenses (the objective's world-validity, delegated
  to `checkObjectiveValidity`; the plan's assumptions against the agent's
  knowledge). Objective validity remains the *identification* query of
  SIM-018, ended through its own composed path; plan validity is a
  *replanning signal* (§3.5, D5).
- **Assumption staleness** (this ticket, acting on SIM-025's `Assumption`):
  a plan's recorded knowledge dependency no longer matches what the agent
  believes — the believed room of a recorded entity changed, or the entity
  is no longer known at all. Staleness is *not* failure and *not*
  invalidation: it is the replan trigger objectives.md's
  "replanning, not invalidation" rule names (§3.5, D5).
- **Replanning** (this ticket): discarding a managed plan and engaging a
  fresh `GOAPPlanner::plan` result for the same objective. The manager
  owns the *how* (context construction, guards, result mapping — §3.7);
  the *when* stays with the caller (SIM-028's composition; planning.md's
  "SIM-026 decides when to call it again" is about the planner not
  self-invoking, and the decision-loop policy is the integration
  ticket's — §1.5).
- **Reasoned removal** (this ticket): every operation that discards or
  replaces a plan takes a closed reason, and every meaningful removal is
  published as an event. The structural half of AC4 (§3.6–3.8, D8).
- **Persistence differential** (SIM-017's `ObjectivePersistence`,
  discharged here): a failed plan ends a `kTransient` objective and is
  survived by a `kPersistent` one (§3.8, D9) — the semantics objectives.md
  dated to "SIM-026/027".
- **Executor** (SIM-027, *not* here): runs plan steps over simulation
  time, validates preconditions at action start, enforces
  `ActionInterruptionPolicy`. This ticket stores and guards plan state;
  nothing executes, no `MovementState` is written, no action starts.

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `Plan`, current action index and `PlanManager` | The `Plan` value ships from SIM-025, extracted verbatim into the new `plan.hpp` vocabulary header (§3.1, D1); `ManagedPlan { plan, currentStep, state }` (§3.2, D2); `class PlanManager` (§3.6, D6) |
| Associate every plan with an objective | `engage`'s contract: the objective must be held by the engaging agent and `kActive`, and `Plan.objectiveId` (SIM-025's pass-through) is checked against it (§3.4, D4); `find` accessors key on the same id |
| Track validity and assumptions | `checkPlanValidity` — two-lens const query: objective validity delegated to SIM-018's, assumptions re-read against the agent's `KnowledgeBase` (§3.5, D5); `Assumption` entries are the tracked dependencies, staleness is the replan signal |
| Support interruption, resumption, completion and replanning | The `PlanState` transition table (§3.3, D3) and the operation set (§3.6, D6): `interruptPlan` / `resumePlan` / `completePlan` + `advanceStep`-driven completion / `replan` (§3.7, D7) |
| Distinguish a failed plan from an abandoned objective | `failPlan` records a plan fact (`kFailed` + `PlanFailed` event) and applies the persistence differential: `kPersistent` objectives survive, `kTransient` ones end via the appended `ObjectiveAbandonReason::kPlanFailed` (§3.8, D9) — a failed plan is never silently an abandoned objective, and an abandoned objective is never a plan-layer event |
| AC: a plan is associated with an objective | §6 test 1 (engage contract + every rejection class) |
| AC: plan interruption does not automatically discard the objective | Structural: no operation other than D9's differential touches objective status; interruption touches plan state only (§3.3). §6 test 2 pins the instance byte-intact across an interruption cycle |
| AC: invalid plans are reconsidered | `replan` over a stale-assumption or invalid plan (§3.7); invalid-objective plans refuse planning (`kObjectiveInvalid`) and route to the composed abandon path (§3.5). §6 tests 3, 4, 6, 7 |
| AC: valid plans are not repeatedly discarded without a meaningful reason | No automatic discard exists anywhere (no TTL, no sweep, no invalidity-triggered cleanup — §3.6, D8); every removal path is reasoned and published; the validity query gives callers the material for "meaningful". §6 tests 8, 13 |

### 1.3 Decisions on record (design discussion)

This proposal inherits shipped commitments that bind its shape — all cited
in the sections below:

1. **SIM-025 §5.1's handoff** (quoted in §1 above): the `Plan` shape is
   the promised input; `Assumption` entries name the knowledge
   dependencies to watch; a stale assumption is a *replan signal*; the
   empty-plan decision is SIM-026's; the planner stays pure and SIM-026
   decides when to call it again. This proposal honours all of it — the
   planner is untouched behaviourally (D1 moves its value types without
   touching its search).
2. **SIM-018's lifecycle and reservations**: `ObjectiveAbandonReason` is
   append-only and *"plan failure (SIM-026/027) appends its reason when
   that consumer lands"*; suspension never ends an objective; invalidity
   ends it only via the composed `checkObjectiveValidity` →
   `abandonObjective(kTargetInvalid)` path; completion is *"the outcome of
   pursuit … its explicit report"*, never automatic; *"the reason rides on
   the event and is stored nowhere else: the instance is live state, the
   event is the record channel"* — the channel rule this ticket inherits
   for plan reasons (D8, D9, D11).
3. **SIM-017's `ObjectivePersistence`** (`kPersistent` default,
   `kTransient`): the policy rides on every definition; the *differential*
   semantics are dated to SIM-026/027 by objectives.md ("Persistence at
   this layer"). D9 executes them; the enum values are not refined.
4. **SIM-019's manager pattern**: state category held by value in
   `WorldState` (non-copyable, non-movable — a copied manager would
   duplicate authority); check-order-fixed, success-first result enums
   where *"every rejection class names a fixed check-order step, so the
   same bad input always reports the same value"*; `find` handings out
   storage with a documented pointer-stability contract; dead-owner
   holdings invisible; wrappers that *find + delegate*, leaving transitions
   and their events to the layer that owns them.
5. **SIM-024's interruption data**: `ActionInterruptionPolicy` is
   per-definition data (`kMove`/`kWait`/`kFollow`/`kStop` interruptible;
   the door pair uninterruptible). It governs *action-level* interruption
   during execution — SIM-027's enforcement. Plan-level interruption is a
   state transition and is unconditional; the two levels never blur (D6's
   boundary note).
6. **objectives.md's replanning rule**: *"Target movement never
   invalidates … This is load-bearing for SIM-025: replanning, not
   invalidation"* — and SIM-025 named the mechanism (`Assumption`) for
   SIM-026 to act on. D5 implements the action: belief change is a replan
   signal, never a failure, never an invalidation.
7. **Plan principles** (implementation plan §1.3): 4 (*"systems own
   behaviour; state is held in model objects"*) — the manager owns plan
   state, the instance layer owns objective state; 5 (*"AI decisions use
   information available to the agent, not omniscient world state"*) — the
   validity query's two-lens split reads the objective against the world
   (identification, SIM-018's rule) and assumptions against the agent's
   knowledge only; 6 (the triad — objective/plan/action distinct) — the
   ticket's whole subject; 8 (determinism and explainability — closed
   reason codes, ordered check orders, §3.11); 9 (consistent decision
   snapshots — `replan` reads the world once, at its call instant, through
   the planner's own entry-read-once guarantee; processing-order fairness
   is SIM-028's invocation point).

### 1.4 Decisions proposed (flagged for review)

- **D1 — `plan.hpp`: extract the planning vocabulary; the include graph
  forces it.** `Plan`, `PlannedAction`, `Assumption` and the closed reason
  codes currently live in `goap_planner.hpp`, which includes
  `world_state.hpp`. Three structural needs of this ticket cannot reach
  through that edge: the event catalog must carry the plan reason codes
  (`events.hpp` may include vocabulary headers, never the reverse — the
  SIM-018 one-way rule), and `world_state.hpp` may hold a `PlanManager`
  member only if `plan_manager.hpp` does not transitively re-enter
  `world_state.hpp` (a `world_state → plan_manager → goap_planner →
  world_state` cycle compiles in exactly one of six include orders —
  discipline, not structure, is what the house rejects). So the vocabulary
  moves to a new `include/barricade/world/plan.hpp`: `PlannedAction`,
  `Assumption`, `AssumptionKind`, `Plan`, `NoPlanReason`,
  `InvalidContextReason` — verbatim, plus this ticket's management
  vocabulary `PlanState`, `PlanInterruptReason`, `PlanFailureReason`.
  `plan.hpp` includes only `ids.hpp` + `action.hpp` (for
  `ActionParameter`) — both vocabulary-only, neither reaching
  `world_state.hpp`. `goap_planner.hpp` includes `plan.hpp` and keeps
  everything else (`PlanningContext`, `PlanningBounds`, `PlanStatus`,
  `PlanDiagnostics`, `PlanResult`, `GOAPPlanner`): the move is a
  non-breaking re-export — SIM-025's suite and every downstream TU compile
  unchanged — and the vocabulary/system split mirrors SIM-024's own
  (`action.hpp` vocabulary vs `goap_planner.cpp` search). Alternative —
  keep the types in `goap_planner.hpp` and drop both the `WorldState`
  member (SIM-028 would own placement) and the events' reason enums
  (events would carry nothing plan-specific): rejected — the ticket's ACs
  are about *recorded* state and reasons, and a manager no state category
  can hold is a half-landed pattern. **This is the ticket's one amendment
  to a shipped header; flagged for explicit review.**
- **D2 — `ManagedPlan`: the plan plus index plus state; flat storage keyed
  by `ObjectiveId`; no `PlanId`.**
  `struct ManagedPlan { Plan plan; std::size_t currentStep = 0; PlanState
  state = PlanState::kEngaged; }` — the ticket's three named things in one
  value. Storage is a single `std::map<ObjectiveId, ManagedPlan>`:
  `ObjectiveId` is globally unique (SIM-019's single issuance authority),
  so a flat ordered map needs no per-agent nesting, and plans have no
  capacity or slot semantics to mirror `ObjectiveSet`'s shape — objective
  capacity (three holdings) already bounds how many plans an agent can
  have. The owner is *derived* (the objective instance's), never stored —
  a second copy is a second source of truth. No `PlanId` issuance: a plan
  is addressed by `(agent, objectiveId)`, the addressing SIM-025's
  pass-through already makes total, and no consumer demands a plan
  identity yet (SIM-029/066 can request one as a first-consumer addition).
  Deliberately absent, per the SIM-018 "waits for its first consumer"
  rule: an owner field, an engagement timestamp, a stored failure reason
  (reasons ride the `PlanFailed` event — the channel rule), interruption
  history. `ManagedPlan` is not trivially copyable (`Plan` holds vectors)
  — recorded deviation from the `ObjectiveEntry` assert, inherent to
  storing the planner's product by value.
- **D3 — `PlanState`: four values, a total transition relation, and two
  deliberate asymmetries.** `kEngaged` / `kInterrupted` are the
  non-terminal states; `kCompleted` absorbs everything (`kWrongState`);
  `kFailed` is *re-plannable* (a fresh plan may replace it — "invalid
  plans are reconsidered") but not resumable or advanceable. The two
  asymmetries worth naming: **(1)** `resume` is mechanical and never
  re-checks validity (SIM-018's composed posture — the holder composes
  `checkPlanValidity` around its own resume policy; an interruption cycle
  is never a hidden destruction *or* hidden re-planning path); **(2)**
  completion has two doors — the explicit `completePlan` report (the
  executor's judgement, SIM-018's rule honoured) and `advanceStep`
  consuming the last step (the sequence's own end) — both publish
  `PlanCompleted`, and neither auto-completes the *objective* (that
  remains `completeObjective`'s composed report).
- **D4 — Association: `engage` is the creation contract, and it is a
  contract.** Check order fixed (first failure wins, nothing mutated or
  published before the checks pass — SIM-018's order): **agent liveness**
  (`findCharacter` resolves a live character — the `interpretOrder` /
  `insertObjective` precedent) → **plan identity** (`plan.objectiveId` is
  not the invalid sentinel; each step's `ActionId` resolves in the world's
  action registry — *identity only*, not preconditions: precondition
  validation at action start is SIM-027's validate-once posture) →
  **holding** (the objective is held by *that* agent — `ObjectiveManager::
  find`, dead-owner invisible) → **status** (`kActive` only — a suspended
  objective is not pursued, so it has no engaging plan; the caller resumes
  first). On success: the plan engages (`currentStep = 0`), `PlanEngaged`
  publishes; engaging over an existing plan replaces it (the old plan is
  discarded and `PlanReplanned` records the replacement — §3.10). One plan
  per objective, structurally (the map key); the plan's `objectiveId` is
  the association AC1 names, and it is checked, not assumed.
- **D5 — `checkPlanValidity`: a const query over two lenses; staleness is
  a replan signal, never a failure.**
  `PlanValidity { kValid, kStaleAssumption, kObjectiveInvalid }`, checked
  in fixed order — objective first, then assumptions by index (first
  stale assumption wins): **(1) world lens** — `checkObjectiveValidity`
  (SIM-018's query, unchanged): an invalidated target makes the plan
  invalid, and ending the *objective* stays the composed
  `abandonObjective(kTargetInvalid)` path — this query identifies, it does
  not terminate (SIM-018's identify/terminate separation, inherited);
  **(2) knowledge lens** — each `Assumption` re-read against the agent's
  `KnowledgeBase` only (plan principle 5; the planner's own boundary,
  applied in reverse): a `kEntity` assumption is stale iff the entity is
  no longer known (`findKnownEntity` null) **or** its `lastKnownRoom`
  differs from the room grounding assumed; the reserved `kRoom` kind is
  stale iff the room is no longer known (`knowsRoom`) — no M2 mapping
  emits it today (SIM-025 D8), the rule is total anyway. Physical
  dependencies (door states) are *not* checked here: they are world-lens
  constraints re-read at execution (SIM-025's ruling, inherited).
  Staleness **never** fails a plan and **never** invalidates an objective —
  it is the signal to replan (§3.7), which is objectives.md's "replanning,
  not invalidation" implemented: a followed target that moved has a stale
  plan, not a dead objective. No staleness *ageing* filter is added (SIM-014
  owns ageing; SIM-025's no-filter posture carries; a belief that changed
  is checked, a belief that aged is not — the revisit trigger is the same
  one SIM-025 recorded).
- **D6 — The operation set: eight operations, fixed check orders, closed
  result enums.** `engage` (§3.4) · `advanceStep` · `completePlan` ·
  `interruptPlan(reason)` · `resumePlan` · `failPlan(reason)` (§3.8) ·
  `replan` (§3.7) · `discardPlan` (cleanup) — full table in §3.6. Every
  operation resolves the objective first (the event payloads need its
  owner; a dead owner's holding is invisible → `kUnknownObjective`,
  fail-closed — orphaned plans are SIM-068's invariant territory, §5.1).
  State guards are per the transition table (D3); rejections change
  nothing and publish nothing (the house rule). Boundary note:
  `interruptPlan` is unconditional at plan level — whether a *running
  action* may stop mid-flight is `ActionInterruptionPolicy`'s business,
  SIM-027's enforcement (SIM-024's data, consulted there, never here).
- **D7 — `replan`: the manager owns the how, the caller owns the when.**
  `replan(world, objectiveId) -> PlanReplanResult`: resolve the holding
  (→ `kUnknownObjective`) → guard objective validity (`checkObjectiveValidity`
  fails → `kObjectiveInvalid`, **no planner call** — don't plan for a dead
  objective; the caller composes the abandon path) → build the
  `PlanningContext` from `WorldState` alone (the objective instance's
  owner/type/target/id, `world.environment().navigation()` — the
  Environment owns the graph, rebuilt on compile, so the caller supplies
  nothing) → call `GOAPPlanner::plan` → map: `kSuccess` → engage (D4's
  replacement rule records the old plan's discard; empty plan → D10);
  `kNoPlan` → `failPlan(kPlannerNoPlan, …)` carrying the planner's
  `NoPlanReason`; `kInvalidContext` → `failPlan(kPlannerInvalidContext,
  …)` — a malformed context is a caller bug, fail-closed. Note what this
  does *not* decide: when to call `replan` (staleness detected, action
  failed, turn boundary — that policy is SIM-028's composition; the
  manager never self-invokes, and nothing auto-replans on invalidity).
- **D8 — Reasoned removal: every discard is a decision, and decisions are
  recorded.** AC4 — *"valid plans are not repeatedly discarded without a
  meaningful reason"* — is made structural, in three parts: **(1)** there
  is no automatic discard anywhere in the manager — no TTL, no sweep, no
  invalidity-triggered cleanup, no terminal-objective reaper (the SIM-018
  "nothing auto-terminates" posture, extended to plans); **(2)** every
  operation that discards or replaces a plan takes a closed reason —
  `PlanInterruptReason { kExplicit, kObjectiveSuspended, kSelectionSwitch,
  kConditionChanged }` and `PlanFailureReason { kPlannerNoPlan,
  kPlannerInvalidContext, kExecutionFailed }` (append-only) — and every
  meaningful removal publishes (D11); the API has no reason-less removal
  overload, by construction; **(3)** `discardPlan` is the bare cleanup
  primitive — erasure only, no event, for the one case where the record
  already exists: the objective has ended, and *its* terminal event
  (`ObjectiveCompleted` / `ObjectiveAbandoned`) is the discard's reason
  channel (the `ObjectiveAbandonReason` precedent: the reason rides an
  event and is stored nowhere else). A caller that discards a valid plan
  while its objective is live is out of contract; SIM-068's invariant
  check (§5.1) is where that assumption gets recorded.
- **D9 — Failed plan vs abandoned objective: the persistence differential,
  executed at `failPlan`.** `failPlan` (from `kEngaged`/`kInterrupted`)
  records the plan fact and applies the policy objectives.md dated to this
  ticket, in fixed order: **(1)** set `kFailed`; publish `PlanFailed`
  (reason + the planner's sub-reason where applicable); **(2)** resolve
  the objective: `kPersistent` → *nothing further* — the objective is
  untouched and still held, the plan sits `kFailed`, reconsiderable by
  `replan` (the differential's "surviving replanning" half); `kTransient`
  → delegate to `ObjectiveManager::abandonObjective(world, id,
  ObjectiveAbandonReason::kPlanFailed)` — the enum value SIM-018's D7 and
  SIM-025's notes reserved — and discard the plan entry on `kApplied`.
  The distinction the ticket names is thereby structural: **a failed plan
  is a plan-layer fact, recorded as one; an abandoned objective is an
  objective-layer fact, reached only through the objective layer** — and
  the only bridge between them is the persistence policy, which is data on
  the definition, never a caller's convenience. Alternative — expose the
  signal and let SIM-027/028 compose the differential: rejected, because
  the ticket text assigns the distinction here, objectives.md dates it to
  "SIM-026/027", and two callers re-deriving one rule is exactly the drift
  the docs exist to prevent. (SIM-027 may append its own action-failure
  *input* — `kExecutionFailed` — but not a second abandon reason: plan
  failure is one signal, whatever stage detects it.)
- **D10 — Empty plans complete at engage.** `engage` of a `Plan` with
  zero steps (`kStay`'s already-satisfied goal, SIM-025's `kSuccess` with
  cost 0) transitions to `kCompleted` immediately: `PlanEngaged` then
  `PlanCompleted` publish, `currentStep` stays 0. Reasoning: the goal is
  true *at plan time* — there is no step to pursue, and holding an empty
  plan would park a completed fact in a pursuing state, inviting exactly
  the churn AC4 forbids; the planner's `kSuccess`-with-empty-steps is the
  authoritative "already satisfied" verdict (SIM-025 mapped it, not a
  runtime observation). Reporting `completeObjective` on the *objective*
  remains the caller's composed report (SIM-018's rule — the manager
  reports plan facts; the objective's completion is pursuit's verdict, and
  SIM-028 composes the two). Alternative — hold the empty plan engaged
  until first advance: rejected as a state that can do nothing forever;
  recorded because SIM-025 explicitly left it open.
- **D11 — Six events, the three-place catalog change, `{objective, agent}`
  shapes.** `PlanEngaged { objective, agent }` · `PlanInterrupted {
  objective, agent, reason }` · `PlanResumed { objective, agent }` ·
  `PlanCompleted { objective, agent }` · `PlanFailed { objective, agent,
  reason, noPlan, invalid }` (the two planner sub-reasons meaningful per
  `PlanFailureReason` — SIM-025's `PlanDiagnostics` payload posture,
  flattened; SIM-029's structured keys, no string parsing ever) ·
  `PlanReplanned { objective, agent }` (records a replacement — published
  by `replan`'s engage path *and* by a bare `engage` over an existing
  plan, so every replacement is recorded, whoever initiated it). Each
  payload carries `{objective, agent}` so handlers route per-agent without
  a lookup (the `ActionStarted` / `ObjectiveStarted` shape); the catalog
  change is the recorded three-place one (payload + trait + `AnyEvent`);
  `events.hpp` includes `plan.hpp` for the reason enums — vocabulary one
  way, as SIM-018's catalog rule fixes. The set is trimmable (D-flagged
  for review): `PlanEngaged`/`PlanReplanned` are the two most droppable —
  each maps to a ticket clause (engagement is the plan's `ObjectiveStarted`
  counterpart; replacement is SIM-029's "why did it replan" record), but
  a four-event set (interrupted/resumed/completed/failed) still satisfies
  the ticket.
- **D12 — Placement and naming: `plan_manager.hpp`/`.cpp`; `WorldState`
  member; `plans()` accessor; the include rules made explicit.** The
  manager follows SIM-019's pattern exactly: held by value inside
  `WorldState` (one owner per state category), reached through
  `WorldState::plans()` (const + non-const), non-copyable and non-movable
  (all four special members deleted — a copied manager would duplicate
  authority), default-constructible. Header includes: `plan.hpp`,
  `ids.hpp`, `<cstddef>/<map>/<optional>` — and *never* `events.hpp`
  (the catalog depends on vocabulary, one way), *never*
  `objective_manager.hpp` or `world_state.hpp` (forward-declared; the
  `.cpp` takes what it calls). The `.cpp` includes the event catalog, the
  objective manager/instance headers (association + the D9 differential),
  `goap_planner.hpp` (replan), `knowledge.hpp`/`character.hpp` (the
  validity lenses). With D1's extraction the member placement is
  acyclic: `world_state.hpp → plan_manager.hpp → plan.hpp → action.hpp →
  door.hpp` — no edge re-enters `world_state.hpp`. Naming: the ticket's
  three names land as `Plan` (SIM-025's value, D1's home),
  `ManagedPlan::currentStep`, and `class PlanManager`; the method names
  mirror the lifecycle verbs the way SIM-019's mirror SIM-018's
  (`PlanManager::interruptPlan` vs the instance layer's
  `suspendObjective` — different layers, different verbs, no collision).

### 1.5 Out of scope

- **Execution** (SIM-027): no `MovementState` write, no action start or
  progress tracking, no precondition validation against authoritative
  state, no `ActionInstanceId`, no enforcement of
  `ActionInterruptionPolicy` on running actions, no `ActionStarted`/
  `ActionCompleted` publishing. `advanceStep` and `failPlan` exist as
  the executor's *inputs*, not as execution.
- **Integration** (SIM-028): no turn-loop wiring, no
  selection → planning → engagement composition, no when-to-reconsider
  policy (the manager never self-invokes `replan`), no auto-interrupt on
  objective suspension, no auto-discard on objective termination (the
  caller composes; SIM-068 checks).
- **Diagnostics records** (SIM-029): the events and reason codes ship as
  stable keys; writing records/tables from them is that ticket's.
- **Planner changes**: `GOAPPlanner`'s search, lenses, grounding and
  results are untouched — D1 moves value declarations between headers
  without altering a line of behaviour; SIM-025's suite must compile and
  pass unchanged (a verification item, §6).
- **Plan identity and history**: no `PlanId` domain, no plan history
  buffer (the event stream is the history), no engagement timestamps —
  first-consumer additions (SIM-029/066 can request them).
- **Threat planning**: `engage` takes a `CharacterId`; `PlanningContext`
  takes a `CharacterId` (SIM-025 §5.1's recorded threat-variant note).
  The manager's storage is agent-agnostic (`ObjectiveId`-keyed), so an
  `EntityId`-based variant lands with threats' first consumer, not now.
- **`kAvoidArea` planning, lock mechanics, resource predicates**: SIM-025's
  vocabulary deferrals stand; the manager sees their effects (`replan`
  maps their `kNoPlan`/`kGoalUnsupported` results) without extending the
  vocabulary.

## 2. Ground rules inherited

- **Plan principle 4 (systems own behaviour)**: plan state lives in the
  manager (a model object); the rules live in the operations. Nothing
  hides state in free functions with side effects.
- **Plan principle 5 (authoritative world vs agent knowledge)**: the
  validity query reads the objective against the world (identification —
  SIM-018's rule) and assumptions against the agent's `KnowledgeBase`
  only. The manager has no omniscient path: it never asks where an entity
  *is*, only whether the belief a plan rests on still stands.
- **Plan principle 6 (the triad)**: objective / plan / action stay
  distinct in code as well as vocabulary — `plan_manager.hpp` includes no
  execution surface; `ManagedPlan` cannot hold an action instance (only
  the planner's `(ActionId, ActionParameter)` proposals); the objective
  layer is reached through its manager's API, never by direct instance
  mutation (SIM-019's out-of-contract note, honoured).
- **Plan principle 8 (determinism and explainability)**: fixed check
  orders per operation (§3.6), ordered `std::map` storage keyed by typed
  ids, no RNG, no unordered containers in any decision path, no clock
  reads (D2 stores no timestamps), closed append-only reason enums, and
  every removal explained by an event or an existing objective-layer
  record (D8).
- **Plan principle 9 (consistent decision snapshots)**: `replan` reads
  the world once, at its call instant, through the planner's entry-read
  guarantee; validity checks are single-pass const queries. Processing
  order fairness (one decision phase per agent per turn) is the caller's
  (SIM-028).
- **SIM-018's channel and composition rules**: reasons ride events and are
  stored nowhere else; rejections change nothing and publish nothing;
  events publish *after* state is populated (a delivered event always
  describes a made state); identify-vs-terminate separation (queries
  identify, endings go through transitions).
- **SIM-019's manager contract**: `WorldState` value member; non-copyable;
  check-order result enums; pointer-stable `find` (valid until the holding
  is erased); dead-owner invisibility; the manager adds storage and rules,
  never re-decides a layer it delegates to (transitions belong to the
  instance layer; D9's abandon delegates to `ObjectiveManager`).
- **Closed-enum discipline**: `PlanState`, `PlanValidity`, both reason
  enums and every result enum are closed, success-first where they are
  operation outcomes, append-only; no `kCount` sentinels without an
  indexed table (the house rule — none exists here).
- **SIM-001 typed ids**: `ObjectiveId`, `CharacterId`, `ActionId` from
  `ids.hpp`; no new id domain (D2's deferral holds — `PlanId` stays unborn
  until a consumer needs it, as `ActionInstanceId` did until SIM-027).
- **No hidden global state** (SIM-006/012 rule): every input is a
  parameter or stored in the manager; two `PlanManager`s (or two replans
  on different worlds) cannot interfere.

## 3. Design

Two new headers — `plan.hpp` (vocabulary) and `plan_manager.hpp` (system)
— plus `src/world/plan_manager.cpp`, one catalog amendment and one enum
append. The header/`.cpp` split follows SIM-025 D10's rule: declarations
and the ticket's types in the header, logic in the TU.

### 3.1 `plan.hpp` — the planning vocabulary (D1)

The include graph today: `goap_planner.hpp` includes `world_state.hpp`
(the `PlanningContext`'s world reference), so *anything* that needs `Plan`
by value and is itself reachable from `world_state.hpp` — the event
catalog (to carry plan reason codes) or a `WorldState` member (to hold the
manager) — forms a cycle:

```
world_state.hpp ──> plan_manager.hpp ──> goap_planner.hpp ──┐
        ^                                                    │
        └────────────────────────────────────────────────────┘   ← cycle
```

The house's own answer is the vocabulary/system split SIM-024 made
(`action.hpp` declares; `goap_planner.cpp` searches; no vocabulary header
reaches the planner). `plan.hpp` extends that split one tier down:

| Header | Contents | Reaches `world_state.hpp`? |
|---|---|---|
| `plan.hpp` (new) | `PlannedAction`, `Assumption`, `AssumptionKind`, `Plan`, `NoPlanReason`, `InvalidContextReason` — moved verbatim from `goap_planner.hpp`; plus new: `PlanState`, `PlanInterruptReason`, `PlanFailureReason` | No — includes only `ids.hpp` + `action.hpp` (→ `door.hpp`, → `ids.hpp`) |
| `goap_planner.hpp` (amended) | includes `plan.hpp`, re-exports everything it moved; keeps `PlanningContext`, `PlanningBounds`, `PlanStatus`, `PlanDiagnostics`, `PlanResult`, `GOAPPlanner` | Yes — unchanged shape; SIM-025's TUs compile untouched |
| `plan_manager.hpp` (new) | `ManagedPlan`, `PlanManager`, result enums, `checkPlanValidity`, `PlanValidityCheck` | No — includes `plan.hpp` + `ids.hpp`; `WorldState` forward-declared |
| `events.hpp` (amended) | includes `plan.hpp` for the reason enums; six new payloads (§3.10) | No (already true — the catalog includes vocabulary only) |

Resulting graph, acyclic in every order:

```
plan.hpp ──> action.hpp ──> door.hpp ──> ids.hpp
   ▲               ▲
   │               │
events.hpp   goap_planner.hpp ──> world_state.hpp   (system side, unchanged)
   ▲
   │
plan_manager.hpp ──> plan.hpp          (never goap_planner.hpp, never events.hpp)
   ▲
   │
world_state.hpp ──> plan_manager.hpp   (value member, D12)
```

The two one-way rules this preserves are the ones already on record: the
catalog depends on vocabulary, never the reverse (SIM-018); no vocabulary
header includes the planner (SIM-024/025 — `action.hpp` still cannot name
an `ObjectiveType`, and `plan.hpp` names no system). The move is declared
verbatim — no field, default or doc text changes — and SIM-025's suite
passing unchanged is the verification that it was.

### 3.2 `ManagedPlan` and storage (D2)

```cpp
struct ManagedPlan {
  Plan plan;                   // the planner's product, by value
  std::size_t currentStep = 0; // step pursued next; == steps.size() → all consumed
  PlanState state = PlanState::kEngaged;
};
```

- `currentStep` semantics: the index of the step being pursued *next*.
  `0` with a non-empty plan means step 0 is up; `steps.size()` means every
  step is consumed (the completion condition, D3). An empty plan never
  rests at an index — D10 completes it at engage.
- Storage: `std::map<ObjectiveId, ManagedPlan>` inside `PlanManager` —
  ordered by typed id, deterministic iteration, no per-agent nesting
  (D2's reasoning: global id uniqueness, no capacity semantics to mirror).
- No owner field: the owner is the objective instance's (`ObjectiveEntry::
  instance.owner`), derived at every operation through the holding
  lookup — one source of truth.
- No `PlanId`: addressing is `(agent, objectiveId)`; the map key *is* the
  identity. SIM-025's `Plan.objectiveId` pass-through is checked at
  engage (D4), so the association is data, never a naming convention.
- `find(const WorldState&, ObjectiveId)` / mutable `find(WorldState&,
  ObjectiveId)` hand out storage with the `ObjectiveManager::find`
  pointer-stability contract (valid until that plan is replaced or
  discarded). Dead-owner invisibility applies transitively: an objective
  whose owner died is invisible through the holding lookup, so its plan
  reads as `kUnknownObjective` — fail-closed, and SIM-068's invariant
  territory (§5.1).

### 3.3 The lifecycle (D3)

```cpp
enum class PlanState { kEngaged, kInterrupted, kCompleted, kFailed };
```

The transition table is the spec (SIM-018's convention — the table *is*
the document):

| Operation            | From (plan state)        | To                          | Published                    |
|----------------------|--------------------------|-----------------------------|------------------------------|
| `engage`             | — (no plan)              | `kEngaged`, step 0          | `PlanEngaged`                |
| `engage` (replace)   | `kEngaged`, `kInterrupted`, `kFailed` | `kEngaged` (fresh plan) | `PlanReplanned` + `PlanEngaged` |
| `engage` (empty plan)| — or any replaceable state | `kCompleted` (D10)        | `PlanEngaged` + `PlanCompleted` |
| `advanceStep`        | `kEngaged`               | `kEngaged` (step + 1)       | —                            |
| `advanceStep` (last) | `kEngaged`, step = size−1 | `kCompleted`               | `PlanCompleted`              |
| `completePlan`       | `kEngaged`               | `kCompleted`                | `PlanCompleted`              |
| `interruptPlan(r)`   | `kEngaged`               | `kInterrupted`              | `PlanInterrupted`            |
| `resumePlan`         | `kInterrupted`           | `kEngaged` (step preserved) | `PlanResumed`                |
| `failPlan(r)`        | `kEngaged`, `kInterrupted` | `kFailed` (+ D9 differential) | `PlanFailed` (+ `ObjectiveAbandoned` under the differential) |
| `replan`             | —, `kEngaged`, `kInterrupted`, `kFailed` | `kEngaged` (fresh plan) | `PlanReplanned` + `PlanEngaged` (or the failure events, §3.7) |
| `discardPlan`        | any                      | erased                      | — (cleanup; D8's third part) |

Semantic edges, each pinned by a test (§6):

- **`kCompleted` absorbs**: every operation from it is `kWrongState`,
  silently — no state change, no event (the terminal rule, SIM-018's).
- **`kFailed` is re-plannable**: `replan` may replace it (the ticket's
  "invalid plans are reconsidered"); `resumePlan` and `advanceStep` may
  not (a failed sequence is not paused — it is broken; only a fresh plan
  resumes pursuit).
- **Interruption preserves everything**: `currentStep` and the whole
  `Plan` value survive `interruptPlan`/`resumePlan` intact — a suspended
  plan is set aside, not diminished (SIM-018's suspension rule, applied
  at the plan layer). And the objective is untouched by *both*
  operations — AC2, structurally (§3.6's boundary note).
- **`advanceStep` never validates an action**: it moves the index and
  applies the completion condition. Whether step `i` *could* execute —
  preconditions against authoritative state, interruption policy, world
  changes under the plan — is SIM-027's start-of-action validation (the
  validate-once posture SIM-025 §5.1 recorded). The manager is a ledger
  of pursuit position, not a gatekeeper of execution.
- **Plan state and objective status are independent**: no operation moves
  both, except D9's single differential bridge. Objective suspension does
  not auto-interrupt a plan; objective termination does not auto-discard
  one; the caller (SIM-028) composes — the SIM-018 "nothing auto-terminates"
  posture, extended to plans verbatim.

### 3.4 Association: the `engage` contract (D4)

`engage` is to a managed plan what `startObjective` is to an instance:
the only creation path, with an enforced contract rather than documented
ones. Check order fixed (first failure wins; `out`/state untouched;
nothing published):

1. **Agent** — `findCharacter` resolves a live character (the
   `interpretOrder` / `insertObjective` precedent: an agent operation
   never acts on an invalid, stale or non-character token).
2. **Plan identity** — `plan.objectiveId` is not the invalid sentinel;
   every step's `ActionId` resolves in `world.actions()` (registry `get`).
   *Identity, not semantics*: preconditions and effects are validated at
   action start by the executor (SIM-027); a plan whose steps resolve is
   engageable even if a precondition would fail today — the planner
   planned it under its own simulated view, and re-litigating that here
   would be a second, divergent validation.
3. **Holding** — `world.objectives().find(world, plan.objectiveId)`
   resolves (dead-owner invisible → `kUnknownObjective`), and the entry's
   owner equals the engaging agent (`kObjectiveOwnerMismatch` — a plan is
   associated with *its agent's* objective; AC1's "associated with an
   objective" reads per-agent, the way holdings are).
4. **Status** — the objective is `kActive` (`kObjectiveNotActive`
   otherwise: a suspended objective is not pursued; the caller resumes it
   first — composition, not auto-transition).

On success the plan engages at step 0 (`PlanEngaged` publishes *after*
the state is populated — the channel rule), or, over an existing plan,
replaces it (`PlanReplanned` + `PlanEngaged` — every replacement is
recorded, D8/D11), or, if empty, completes at engage (D10). Result enum:
`PlanEngageResult { kEngaged, kUnknownAgent, kInvalidPlan,
kUnknownObjective, kObjectiveOwnerMismatch, kObjectiveNotActive }` —
success-first, one value per check-order step (SIM-019's result shape).

### 3.5 Validity: `checkPlanValidity` (D5)

```cpp
enum class PlanValidity { kValid, kStaleAssumption, kObjectiveInvalid };

struct PlanValidityCheck {
  PlanValidity validity = PlanValidity::kValid;
  std::size_t assumption = 0;    // meaningful iff kStaleAssumption
  ObjectiveValidity objective;   // meaningful iff kObjectiveInvalid (SIM-018's enum)
};

PlanValidityCheck checkPlanValidity(const WorldState &world,
                                    CharacterId agent,
                                    const ManagedPlan &plan);
```

A const query — never mutates, never publishes, never caches (a cache
would be a second source of truth; SIM-018's query posture inherited).
Check order fixed: objective first, then assumptions by index (first
stale wins — deterministic, and the objective verdict is the more fatal
one):

| Lens | Checks | Rule |
|---|---|---|
| World (identification) | `checkObjectiveValidity(world, instance)` — SIM-018's query, delegated, unchanged | `kObjectiveInvalid` + the `ObjectiveValidity` payload; ending the objective stays the caller's composed `abandonObjective(kTargetInvalid)` path |
| Knowledge (assumptions) | each `Assumption` against the agent's `KnowledgeBase` only | `kEntity`: stale iff `findKnownEntity(world, agent, entity)` is null (forgotten) **or** its `lastKnownRoom` ≠ the assumed room. `kRoom` (reserved — no M2 mapping emits it): stale iff `knowsRoom` fails |

What the query deliberately does **not** do:

- **No physical checks.** Door states, topology, the agent's own room —
  world-lens constraints re-read at execution (SIM-025's ruling: *"Physical
  dependencies (door states) are not assumptions: they are world-lens
  constraints re-read at execution"*). A closed door found at action start
  is SIM-027's `kExecutionFailed` input, not a plan-validity verdict.
- **No staleness ageing.** A belief that *changed* is checked; a belief
  that merely *aged* is not (SIM-014 owns ageing; SIM-025's no-filter
  posture carries — revisit trigger recorded there: absurd plans → the
  filter lands context-side, not here).
- **No termination.** Invalidity identified here ends nothing — SIM-018's
  identify/terminate separation, one terminal abandon path, composed by
  the caller.

The staleness rule is objectives.md's replanning rule made operational:
*"Target movement never invalidates — an entity that moved is still the
entity the goal is about; where it is now is knowledge … replanning, not
invalidation."* A follow plan whose target's believed room changed is
`kStaleAssumption` — the plan is a proposal from old information, and the
manager's answer is `replan` (§3.7), never `failPlan` and never an
objective-layer event.

### 3.6 The operations (D6)

`PlanManager` surface (full signatures in §4.2; `world` first in every
fallible operation, per the house's system-entry style):

| Operation | Guard | Effect on publish |
|---|---|---|
| `engage(world, agent, plan)` | D4's four checks | engage / replace (D8) / complete-if-empty (D10) |
| `advanceStep(world, objectiveId)` | holding resolves; `kEngaged` | step + 1; at `steps.size()` → `kCompleted` + `PlanCompleted` |
| `completePlan(world, objectiveId)` | holding resolves; `kEngaged` | `kCompleted` + `PlanCompleted` |
| `interruptPlan(world, objectiveId, reason)` | holding resolves; `kEngaged` | `kInterrupted` + `PlanInterrupted` |
| `resumePlan(world, objectiveId)` | holding resolves; `kInterrupted` | `kEngaged` (step preserved) + `PlanResumed` |
| `failPlan(world, objectiveId, reason)` | holding resolves; `kEngaged`/`kInterrupted` | `kFailed` + `PlanFailed`, then D9's differential |
| `replan(world, objectiveId)` | holding resolves; objective validity (D7) | fresh plan engaged, or `failPlan`-mapped failure |
| `discardPlan(objectiveId)` | none (erasure only) | entry erased; no event (D8) |
| `find` (const + mutable) | — | pointer-stable storage handout |

Check orders are fixed per operation and documented at each signature (the
SIM-019 rule: *"every rejection class names a fixed check-order step, so
the same bad input always reports the same value"*); rejections change
nothing and publish nothing. Result enums: `PlanAdvanceResult {
kAdvanced, kCompleted, kWrongState, kUnknownObjective }`, `PlanCompleteResult
{ kCompleted, kWrongState, kUnknownObjective }`, `PlanInterruptResult {
kInterrupted, kWrongState, kUnknownObjective }`, `PlanResumeResult {
kResumed, kWrongState, kUnknownObjective }`, `PlanFailResult { kFailed,
kWrongState, kUnknownObjective }` — all success-first, closed.

Two boundary notes, recorded because they are where layers could blur:

- **Interruption is unconditional at plan level.** `ActionInterruptionPolicy`
  (SIM-024) governs whether a *running action* may be interrupted mid-flight —
  SIM-027's enforcement, against authoritative state. `interruptPlan` moves
  plan state and publishes; it consults no policy, because a plan is not an
  action (plan principle 6). An uninterruptible door operation running under
  an interrupted plan is SIM-027's reconciliation, not this table's.
- **No operation touches objective status** — except D9's single
  differential bridge (`failPlan` → transient → `ObjectiveManager::
  abandonObjective`). AC2 — *"plan interruption does not automatically
  discard the objective"* — is therefore a property of the code path, not
  of discipline: `interruptPlan`/`resumePlan` have no call into the
  objective layer at all, and §6 test 2 pins the instance byte-intact
  across a cycle.

### 3.7 Replanning (D7)

```cpp
enum class PlanReplanResult {
  kReplanned,             // fresh plan engaged (possibly completed — D10)
  kUnknownObjective,      // not held / dead owner
  kObjectiveInvalid,      // validity guard failed; no planner call
  kPlannerNoPlan,         // planner: kNoPlan — mapped to failPlan
  kPlannerInvalidContext, // planner: kInvalidContext — mapped to failPlan
};

PlanReplanResult replan(WorldState &world, ObjectiveId objectiveId);
```

Sequence (fixed order): resolve the holding (dead owner invisible) →
`checkObjectiveValidity`: invalid → `kObjectiveInvalid`, **no planner
call** (don't plan for a dead objective — the caller composes the abandon
path; planning it would mint a plan the world cannot honour) → build the
`PlanningContext` from `WorldState` alone: `planner` = the instance's
owner (`CharacterId`), `objectiveType`/`target` = the instance's
definition/type and target (by value — SIM-025 §7.2's deviation, honoured),
`objectiveId` = the id (the pass-through's second use: association on the
way in), `world`, `nav` = `world.environment().navigation()` (the
Environment owns the graph, rebuilt on compile — the caller supplies
nothing; planning.md's "built once per environment compile and shared"
holds through the accessor), default `PlanningBounds` →
`GOAPPlanner::plan` → map the result: `kSuccess` → `engage` (D4's rules;
the replacement records via `PlanReplanned` + `PlanEngaged`; an empty new
plan completes at engage — D10); `kNoPlan` → `failPlan(kPlannerNoPlan)`
carrying the planner's `NoPlanReason` on the event; `kInvalidContext` →
`failPlan(kPlannerInvalidContext)` carrying `InvalidContextReason` — a
malformed context is a caller bug, fail-closed, and the failure is still
*recorded* rather than swallowed.

Note what the operation does not do: it never decides *when* to run. The
manager has no watcher, no per-turn hook, no automatic trigger of any
kind — `checkPlanValidity` answers "is it stale?", the caller (SIM-028)
decides "reconsider now", and `replan` is the how. That split is planning.md's
own — *"the planner is a pure function; SIM-026 decides when to call it
again"* — read at the right tier: SIM-026 ends the planner's self-
invulnerability; the decision-loop policy is the integration ticket's
(SIM-028's "define when agents reconsider decisions", verbatim).

### 3.8 A failed plan vs an abandoned objective (D9)

```cpp
enum class PlanFailureReason {
  kPlannerNoPlan,         // replanning returned kNoPlan (sub-reason on the event)
  kPlannerInvalidContext, // replanning returned kInvalidContext (sub-reason on the event)
  kExecutionFailed,       // executor-reported action failure (SIM-027's input)
};
```

`failPlan(world, objectiveId, reason)`, fixed order:

1. Resolve the holding (→ `kUnknownObjective` if absent — an orphaned plan
   has no owner to report and no policy to apply; `discardPlan` is its exit).
2. Guard `kEngaged`/`kInterrupted` (→ `kWrongState` from `kCompleted`/`kFailed`).
3. Set `kFailed`; publish `PlanFailed { objective, agent, reason, noPlan,
   invalid }` — the sub-reasons meaningful per `PlanFailureReason`
   (`kPlannerNoPlan` → `noPlan`; `kPlannerInvalidContext` → `invalid`;
   `kExecutionFailed` → neither — SIM-027's own diagnostics are its
   records).
4. **The persistence differential** — resolve the objective (it is held;
   step 1 proved it):
   - `ObjectivePersistence::kPersistent` → **nothing further.** The
     objective is untouched, still held, still eligible; the plan sits
     `kFailed`, reconsiderable by `replan`. This is the differential's
     "surviving" half, and the ticket's distinction made concrete: a
     failed plan has not abandoned anything.
   - `ObjectivePersistence::kTransient` → delegate
     `world.objectives().abandonObjective(world, id,
     ObjectiveAbandonReason::kPlanFailed)` — the value SIM-018's D7
     reserved (*"plan failure … appends its reason when that consumer
     lands"*), the append happening here. On `kApplied` the holding is
     erased (the manager wrapper's rule) and the plan entry is discarded.
     Event order is fixed: `PlanFailed` first (the plan fact), then
     `ObjectiveAbandoned` (the objective fact) — a handler replaying the
     stream sees the cause before the effect.

The distinction is now structural on three axes: **layer** (plan state vs
objective status), **record** (`PlanFailed` vs `ObjectiveAbandoned` —
different events, different payloads, no shared string space), and
**persistence** (the policy — data on the definition — decides whether
plan failure is even allowed to end the objective). SIM-027 feeds the same
signal from execution (`kExecutionFailed`); SIM-029 reads both events as
stable keys; nothing else may end an objective on plan failure, because
the bridge exists exactly once, in step 4.

### 3.9 Empty plans (D10)

`engage` of a zero-step plan (`kStay`'s already-satisfied goal; any
`kSuccess`-with-empty-steps result) transitions to `kCompleted` at engage:
`PlanEngaged` then `PlanCompleted` publish, `currentStep` stays 0, the
plan is stored (terminal, inspectable — completion is a state, not an
erasure). Reasoning: the goal is true *at plan time* — the planner's
verdict, mapped in SIM-025 D5, not a runtime observation this ticket
re-litigates; there is no step to pursue, and holding a completed fact in
a pursuing state invites exactly the churn AC4 forbids. The *objective's*
completion report (`completeObjective`) remains the caller's composed
action (SIM-018: completion is the outcome of pursuit, its explicit
report — and for an empty plan, pursuit never began; SIM-028 composes
`engage` → report). Alternative — hold engaged until first advance —
rejected (a state that can do nothing forever) and recorded, since SIM-025
explicitly left the choice open.

### 3.10 Events (D11)

Six payloads join the event catalog (the three-place change: payload +
`kIsAnyEventAlternative` trait + `AnyEvent`):

| Event | Payload | Published by |
|---|---|---|
| `PlanEngaged` | `{ objective, agent }` | `engage` (fresh or replacement) |
| `PlanInterrupted` | `{ objective, agent, PlanInterruptReason }` | `interruptPlan` |
| `PlanResumed` | `{ objective, agent }` | `resumePlan` |
| `PlanCompleted` | `{ objective, agent }` | `completePlan`, `advanceStep` (last step), `engage` (empty plan) |
| `PlanFailed` | `{ objective, agent, PlanFailureReason, NoPlanReason, InvalidContextReason }` | `failPlan` (direct and replan-mapped) |
| `PlanReplanned` | `{ objective, agent }` | `engage`-over-existing and `replan`'s engage path |

`{objective, agent}` shapes route per-agent without a lookup (the
`ActionStarted`/`ObjectiveStarted` precedent); `PlanFailed`'s two sub-
reason fields are meaningful per `PlanFailureReason` (SIM-025's
`PlanDiagnostics` payload posture — structured keys, no string parsing,
SIM-029's contract from day one). `events.hpp` includes `plan.hpp` for
the two reason enums — the catalog depends on vocabulary, one way (D1's
extraction is what makes this legal). The set is trimmable: `PlanEngaged`
+ `PlanReplanned` are the droppable pair if the reviewer prefers four
events (interrupted/resumed/completed/failed still satisfies the ticket —
engagement is inferable from `ObjectiveSelected` + replan records); the
six-event set is proposed because each maps to a ticket clause and the
movement layer's three-event precedent (`MovementCompleted`/
`MovementInterrupted`/`MovementReplanned`) shows the house accepts this
granularity.

### 3.11 Determinism

Same posture as SIM-019/025, and cheap here — there is almost nothing to
behave nondeterministically:

1. **Fixed check orders** — every operation's guard sequence is documented
   and total (D4–D7); the same bad input always reports the same value.
2. **Ordered storage** — `std::map` keyed by typed `ObjectiveId`; no
   unordered container in any decision path; iteration (if ever needed)
   is id-ordered.
3. **No RNG, no clock** — no random draws anywhere; no timestamps stored
   (D2), so no clock reads in any operation; `replan`'s only time-adjacent
   input is the planner's, which reads the world's clock exactly once per
   call and writes nothing (SIM-025's guarantee).
4. **Single world read per operation** — validity checks and replan read
   the world once, at the operation's start (principle 9's snapshot, at
   the manager tier); processing-order fairness is SIM-028's invocation
   point.
5. **Event order** — publication order within an operation is fixed by
   the tables (D9's `PlanFailed` → `ObjectiveAbandoned`; D10/D11's
   `PlanEngaged` → `PlanCompleted`); events publish after state is
   populated (the channel rule).

Consequence: two identically constructed worlds, driven by the same
operation sequence, produce identical `PlanManager` state and an
identical event stream — byte-for-byte, the SIM-025 determinism AC's
plan-layer analogue.

### 3.12 Guarantees

- **The manager never auto-transitions anything**: no watcher, no sweep,
  no TTL, no invalidity-triggered cleanup, no objective-status writes
  except D9's bridge. Plan state moves only through operations; objective
  state moves only through the objective layer.
- **Rejections change nothing and publish nothing** (the house rule —
  every result enum is success-first with one value per check-order step).
- **Fail-safe inputs**: invalid agent/plan/objective tokens yield result
  values, never UB; an orphaned plan (objective gone) is inert —
  operations report `kUnknownObjective`, `discardPlan` erases it (SIM-068
  checks the orphan invariant, §5.1).
- **Purity at the planner boundary**: `replan` calls `GOAPPlanner::plan`
  as shipped — pure, deterministic, write-free (SIM-025's guarantees are
  inherited, not re-derived); the manager adds no planner state.
- **Include-level independence** (D1's graph): `plan_manager.hpp`
  includes no event header, no objective header, no planner header;
  `plan.hpp` names no system; `action.hpp` still cannot name a plan
  manager. The triad's separation is a compile-time fact.
- **The only throw is `std::bad_alloc`** (map operations; the house
  posture).

### 3.13 Extensibility: the recipes this design leaves open

- **Threat planning** (SIM-039/043): `engage`'s `CharacterId` widens to an
  `EntityId` variant when threats' first consumer lands (SIM-025 §5.1's
  recorded note); storage is already agent-agnostic (`ObjectiveId`-keyed),
  so nothing else moves.
- **Plan identity** (SIM-029/066): if records ever need a plan id beyond
  `(agent, objectiveId)`, issuance lands in the manager (SIM-019's
  counter precedent); the map key stays the addressing.
- **Timestamps**: `engagedAt`/`failedAt` fields are first-consumer
  additions (SIM-029's diagnostics); the manager stores none until then
  (D2's rule — and no clock read exists today to make them nondeterministic,
  which is why they are absent rather than zero).
- **Richer failure inputs** (SIM-027): `PlanFailureReason` is append-only;
  the executor's failure taxonomy lands there, and `PlanFailed`'s payload
  posture (reason + structured sub-reasons) extends without a new event.
- **Replan policy** (SIM-028): the manager's contract is
  `checkPlanValidity` → caller decides → `replan`; a cooldown/throttle
  policy (SIM-023's margin-housing instinct applied to replanning) is
  caller-side state, deliberately not in the manager (it would be stored
  switching history — the exact thing SIM-023's stateless policy rejected).
- **`ActionInterruptionPolicy` reconciliation** (SIM-027): interrupting a
  plan mid-uninterruptible-action is the executor's start-time validation
  meeting the plan's state change; the seam is `interruptPlan`'s
  unconditional semantics (D6) meeting the executor's rejection.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/plan.hpp` | New: the planning vocabulary — `PlannedAction`, `Assumption`, `AssumptionKind`, `Plan`, `NoPlanReason`, `InvalidContextReason` (moved verbatim from `goap_planner.hpp`) + `PlanState`, `PlanInterruptReason`, `PlanFailureReason` (new) (D1) |
| `include/barricade/world/goap_planner.hpp` | Amended: includes `plan.hpp` and re-exports the moved types; every other declaration unchanged; no behavioural change (D1) |
| `include/barricade/world/plan_manager.hpp` | New: `ManagedPlan`, `PlanManager`, the result enums, `PlanValidity`/`PlanValidityCheck`/`checkPlanValidity` (D2–D8) |
| `src/world/plan_manager.cpp` | New: the operations, the validity query, replan, the persistence differential, event publication (§3.4–3.10) |
| `include/barricade/world/events.hpp` | Six payloads + traits + `AnyEvent` (the three-place change, §3.10); includes `plan.hpp` |
| `include/barricade/world/objective_instance.hpp` | Append `ObjectiveAbandonReason::kPlanFailed` (the reserved slot; doc text updated to record the landing) |
| `include/barricade/world/world_state.hpp` + `src/world/world_state.cpp` | `PlanManager plans_` member + `plans()` accessors (const + non-const) + the component-list comment (D12) |
| `CMakeLists.txt` (root) | One line — `src/world/plan_manager.cpp` in the explicit source list |
| `tests/test_plan_manager.cpp` | New: the `[plan-manager]` suite (§6) |
| `tests/CMakeLists.txt` | One line (the suite source) |
| `docs/systems/planning.md` | New section: plan management — the lifecycle table, validity lenses, the differential, the event set; the "no plan management" absence note retired; the CONTEXT.md deferral note closed |
| `docs/systems/objectives.md` | Small amendments: the abandon-reason list gains `kPlanFailed`; the "Persistence at this layer" note records the differential landing |
| `docs/systems/event-system.md` | The six new payloads join the catalog listing |
| `CONTEXT.md` | The **Plan** entry (§4.1 below) — the deferred term, landed |
| Proposal | This document + §7 at implementation time |

No other shipped header is amended. `objective_manager.hpp`,
`objective.hpp`, `knowledge.hpp`, `character.hpp`, `action.hpp` are
consumed as shipped; `goap_planner.hpp`'s amendment is declaration-
preserving (D1) and pinned by SIM-025's suite compiling and passing
unchanged (§6 test 0).

### 4.1 `CONTEXT.md`

The term SIM-024 §4.1 and SIM-025 §1.5 deferred to this ticket, drafted
against the behaviour that now exists. A new **Planning** section, between
**Objectives** and **Actions** (the triad's order):

> **Plan**:
> A proposed sequence of actions pursuing an objective: an ordered list of
> grounded steps with their costs, and the knowledge assumptions the
> sequence rests on. A plan is a *proposal*, never a commitment — the
> objective is the agent's durable *why*, the plan one proposed way to
> pursue it, the action the concrete operation executed. Plans are managed
> over time: engaged, interrupted, resumed, completed, failed and
> replanned, each transition recorded — while the objective persists
> independently. Plan interruption never discards the objective; a failed
> plan ends only a `kTransient` objective (through its persistence policy,
> never by itself); and a plan whose assumed beliefs have gone stale is
> replanned, not discarded with the objective. _Avoid_: layout, scheme,
> schedule, intention

(The Blueprint entry's _Avoid_ list already names "plan" — the two terms
stay separated by construction. The Objective entry's existing triad
reference — "the plan proposes the sequence" — needs no change; it now
resolves to a real entry.)

### 4.2 New API surface at a glance

| Name | Kind | Role |
|---|---|---|
| `plan.hpp`: `Plan`, `PlannedAction`, `Assumption`, `AssumptionKind`, `NoPlanReason`, `InvalidContextReason` | types | The planning vocabulary — moved verbatim from `goap_planner.hpp` (D1) |
| `PlanState` | enum class | `kEngaged` / `kInterrupted` / `kCompleted` / `kFailed` (D3) |
| `PlanInterruptReason` | enum class | `kExplicit` / `kObjectiveSuspended` / `kSelectionSwitch` / `kConditionChanged` (D8) |
| `PlanFailureReason` | enum class | `kPlannerNoPlan` / `kPlannerInvalidContext` / `kExecutionFailed` (D9) |
| `ManagedPlan` | struct | `{ Plan plan; std::size_t currentStep; PlanState state; }` (D2) |
| `PlanManager` | class | Storage + operations + validity; `WorldState` value member; non-copyable (D12) |
| `PlanEngageResult` / `PlanAdvanceResult` / `PlanCompleteResult` / `PlanInterruptResult` / `PlanResumeResult` / `PlanFailResult` / `PlanReplanResult` | enum class | Success-first operation outcomes, one value per check-order step (D4–D7) |
| `PlanValidity` / `PlanValidityCheck` | enum class / struct | The validity verdict + payloads (D5) |
| `checkPlanValidity(world, agent, plan)` | free function | The two-lens const query (§3.5) |
| `PlanManager::engage` | member | The creation contract (§3.4) |
| `PlanManager::advanceStep` / `completePlan` | members | The executor's index input; the explicit completion report (§3.6) |
| `PlanManager::interruptPlan` / `resumePlan` | members | The interruption cycle — objective-untouching (D3, §3.6) |
| `PlanManager::failPlan` | member | The plan-failure signal + persistence differential (§3.8) |
| `PlanManager::replan` | member | Context construction + planner call + result mapping (§3.7) |
| `PlanManager::discardPlan` | member | Cleanup erasure; the objective's event is its record (D8) |
| `PlanManager::find` (const + mutable) | members | Pointer-stable storage handout (§3.2) |
| Six event payloads (§3.10) | structs | The record channel |
| `WorldState::plans()` | accessor | The state-category entry point (D12) |

## 5. Resolved questions

- **Why wrap `Plan` in `ManagedPlan` instead of adding `currentStep` to
  `Plan` itself?** `Plan` is the planner's inert product — SIM-025's purity
  guarantee ("the plan value is inert data") is what makes the planner a
  pure function and its results deterministic; an index field would make
  the planner's output mutable management state and drag SIM-027's
  execution concerns into the value. The triad's separation (principle 6)
  is cleaner as two types: the planner produces `Plan`; the manager stores
  `ManagedPlan` around it. The ticket's "implement `Plan`, current action
  index and `PlanManager`" reads against that split: the plan *value*
  ships (D1 gives it a structural home), the index and the manager are
  this ticket's.
- **Why a flat `map<ObjectiveId, ManagedPlan>` and not per-agent sets
  like `ObjectiveSet`?** `ObjectiveSet`'s shape exists because objectives
  have capacity and slot semantics (one primary, two secondaries). Plans
  have neither: an objective has at most one plan (the map key enforces
  it), and capacity is already bounded upstream (three holdings per agent).
  `ObjectiveId` is globally unique (SIM-019's single issuance authority),
  so a flat ordered map is total, deterministic, and honest about having
  no slot rules to encode; the owner is derived through the holding
  lookup, so nothing is duplicated. (Alternative — per-agent nesting —
  recorded; rejected as shape-for-shape mimicry without semantics behind
  it.)
- **Why no `PlanId`?** No consumer. `(agent, objectiveId)` addressing is
  total, the events carry both, and SIM-066's replay reads
  `Plan.objectiveId` as promised. Issuance is a first-consumer addition
  (the `ActionInstanceId` precedent — unborn until SIM-027 needed it).
- **Why does `failPlan` execute the persistence differential instead of
  exposing the signal for SIM-027/028 to compose?** The ticket text
  assigns the distinction here ("distinguish a failed plan from an
  abandoned objective"); objectives.md dates the differential to
  "SIM-026/027, where the plan-failure signal exists" — and `failPlan`
  *is* that signal's home. Two callers re-deriving one policy rule is the
  drift the docs exist to prevent; the bridge existing exactly once makes
  "a failed plan is never silently an abandoned objective" checkable
  (SIM-068) rather than aspirational. SIM-027 still feeds the same signal
  (`kExecutionFailed`); the rule does not move.
- **Why does `replan` call the planner instead of just flagging that a
  replan is owed?** planning.md's division — the planner is pure, *"SIM-026
  decides when to call it again"* — is about the planner never
  self-invoking; the *how* of re-planning (context construction from
  `WorldState`, the validity guard, result mapping onto plan states and
  events) is management machinery, and leaving it unbuilt would strand
  SIM-028 to re-invent it per call site. The *when* stays entirely with
  the caller (SIM-028's "define when agents reconsider decisions"): the
  manager never self-invokes, watches, or auto-triggers — D8's no-automatic-
  discard rule read in the positive direction.
- **Why six events and not fewer?** Each maps to a ticket clause:
  engagement is the plan's `ObjectiveStarted` counterpart (AC1's
  association made observable), replacement is SIM-029's "why did it
  replan" record, and the movement layer's three-event precedent
  (`MovementCompleted`/`Interrupted`/`Replanned`) shows the house accepts
  this granularity. The droppable pair is flagged in D11 rather than
  decided silently — a four-event set still satisfies the ticket.
- **Should `interruptPlan` consult `ActionInterruptionPolicy`?** No. The
  policy is per-action-definition data governing *action-level*
  interruption during execution — SIM-027's enforcement against
  authoritative state. Plan-level interruption is a state transition on a
  proposal, not an operation in flight; consulting the policy here would
  duplicate the executor's judgement and couple the plan layer to
  execution semantics (principle 6). The boundary is recorded in D6; an
  uninterruptible action under an interrupted plan is SIM-027's
  reconciliation.
- **Should `resumePlan` re-check validity?** No — SIM-018's composed
  posture, inherited: resume is mechanical, and the holder composes
  `checkPlanValidity` (and the objective-layer validity query) around its
  own resume policy. An interruption cycle must never be a hidden
  destruction path *or* a hidden replanning path; the query exists, the
  composition is visible at the call site.
- **Why is the `plan.hpp` extraction acceptable in a ticket whose scope is
  management?** Because the include graph forces the choice (D1's cycle
  analysis): without it, either the event catalog cannot carry plan reason
  codes, or `WorldState` cannot hold the manager, or both — and both are
  structural needs of the ticket's ACs, not conveniences. The move is
  declaration-preserving (verbatim types, re-exported through the planner
  header), behaviour-free (SIM-025's suite must pass unchanged — §6 test
  0), and follows the house's own vocabulary/system split (SIM-024). It
  is flagged as the ticket's one amendment to a shipped header, for
  explicit review.
- **Does this ticket amend the ticket text?** No — the shipped scope
  tracks the ticket text exactly. Two interpretive notes: *"Implement
  `Plan`"* is discharged by the value shipping from SIM-025 with a
  structural home (D1) — re-declaring it here would be drift — and
  *"current action index"* lands as `ManagedPlan::currentStep` (D2), the
  index being management state by nature.

### 5.1 Notes for downstream tickets

- **SIM-027 (action execution):** `advanceStep(world, objectiveId)` is
  your index input — call it when a step completes; reaching the plan's
  end is *your* completion condition feeding `PlanCompleted` (or call
  `completePlan` for an early, judged completion). `failPlan(world, id,
  PlanFailureReason::kExecutionFailed)` is your failure signal — the
  persistence differential runs there, so a transient objective ends
  through it exactly once. Precondition validation at action start against
  *authoritative* state is unchanged (SIM-025 §5.1's validate-once
  posture); `kMoving` sync stays yours; `ActionInterruptionPolicy`
  enforcement stays yours — `interruptPlan` is unconditional at plan
  level (D6), and reconciling an interrupted plan with a running
  uninterruptible action is your start-time validation meeting plan state.
  Plan steps resolve through the registry as shipped; the manager's engage
  check verified `ActionId` *identity* only — never assume preconditions
  hold.
- **SIM-028 (integration):** the composition is selection (SIM-023) →
  `PlanningContext` from the selected objective → `GOAPPlanner::plan` →
  `engage` (or let `replan` do context construction + engage in one
  step). On objective termination — completed, abandoned, reclaimed —
  compose `discardPlan` (the objective's terminal event is the plan's
  record, D8). When to reconsider decisions is your policy:
  `checkPlanValidity` → decide → `replan`; the manager never self-triggers
  (D7), and a throttle/cooldown belongs caller-side (SIM-023's stateless-
  policy precedent — no stored switching history). Empty-plan engagements
  (D10) mean the objective's goal was already true: compose the
  `completeObjective` report. Principle 9's fairness is your invocation
  point: one planning call per agent per decision phase, one world state
  per agent per phase.
- **SIM-029 (decision diagnostics):** every plan fact is a published
  event with closed structured keys — `PlanEngaged`/`Interrupted`/
  `Resumed`/`Completed`/`Failed`/`Replanned`; `PlanFailed` carries the
  planner's sub-reason (`NoPlanReason`/`InvalidContextReason`) where
  applicable. "Why did it replan" reads as the event stream around a
  `PlanReplanned`; "why did the objective die" distinguishes plan failure
  (`PlanFailed` → `ObjectiveAbandoned{kPlanFailed}`, in that order) from
  direct abandonment. No string parsing, ever; the reason enums are
  append-only.
- **SIM-066 (replay):** `Plan.objectiveId` is the association key
  (SIM-025's promise, checked at engage — D4); `replan`'s determinism is
  SIM-025's guarantee inherited through the same context build (§3.7);
  the manager stores no clock-derived state (D2), so a replayed operation
  sequence reproduces the manager state byte-identically.
- **SIM-068 (invariant checks):** the assumptions this ticket mints for
  the invariants to check: **(1)** no orphaned managed plan — every
  `ManagedPlan`'s `ObjectiveId` resolves to a held objective (orphans are
  inert but illegal; `discardPlan` is their exit); **(2)** no plan survives
  its objective's terminal state (the SIM-028 composition's
  postcondition); **(3)** `kCompleted`/`kFailed` plans are never advanced
  or resumed (the transition table's guard, D3); **(4)** the persistence
  bridge fires exactly once — a `kTransient` objective's plan failure
  produces one `PlanFailed` followed by one `ObjectiveAbandoned`
  (§3.8's fixed order).

## 6. Verification

`tests/test_plan_manager.cpp` (tagged `"[plan-manager]"`, `TEST_CASE`s
prefixed `"Plan manager: …"`), following the `test_goap_planner.cpp`
suite style — system-tier: real `WorldState`s with compiled blueprints
(the programmatic-world pattern), real `ObjectiveManager`s with holdings
made through `startObjective`, real `KnowledgeBase`s populated through the
shipped belief path where the test is about belief, `EventRecorder` for
the event stream, and the `GOAPPlanner` itself for replan tests (the
planner is the ticket's upstream — its results are fixtures, not mocks).

0. **The vocabulary move is behaviour-free** — SIM-025's suite
   (`tests/test_goap_planner.cpp`, `[planner]`) compiles and passes
   unchanged against the amended `goap_planner.hpp`; a compile-level pin
   that `plan.hpp`'s types are reachable through both headers (D1's
   re-export).
1. **Association (AC1)** — engage binds the plan to a held objective:
   `find` locates it; `plan.objectiveId` agrees with the holding's. Every
   rejection class produced by a distinct construction: dead/unknown
   agent (`kUnknownAgent`), invalid-sentinel `objectiveId` and an
   unresolvable step `ActionId` (`kInvalidPlan`), objective not held /
   held by another agent (`kUnknownObjective`, `kObjectiveOwnerMismatch`),
   suspended objective (`kObjectiveNotActive`). Rejections leave storage
   and the event stream untouched.
2. **Interruption preserves the objective (AC2)** — the headline test:
   interrupt → `PlanInterrupted` carries the reason; the objective
   instance is **byte-intact** (status, progress, definition, target,
   slot, priority) and still held; resume → `kEngaged` with `currentStep`
   preserved and `PlanResumed` published; a suspend → plan-interrupt →
   resume → objective-resume cycle ends with the objective exactly as it
   started. `resumePlan` from `kEngaged` and `interruptPlan` from
   `kInterrupted` are `kWrongState`, silent.
3. **Validity — world lens** — a follow plan whose target dies:
   `kObjectiveInvalid` with `ObjectiveValidity::kEntityDestroyed`; a
   `kStay` plan: `kValid`; the query mutates nothing and publishes
   nothing; the invalid verdict ends nothing (the objective is still held
   until the caller composes the abandon path).
4. **Validity — knowledge lens** — the replanning-not-invalidation test:
   a follow plan's target belief moves (new observation, different room) →
   `kStaleAssumption` naming the assumption index; the entity forgotten →
   `kStaleAssumption`; belief unchanged → `kValid`. In every stale case
   the plan stays `kEngaged` and the objective stays held — staleness is
   a signal, never a failure (D5); a second stale assumption later in the
   list is reported only after the first (fixed order).
5. **Advance and completion** — `advanceStep` walks the index under its
   guard; consuming the last step → `kCompleted` + `PlanCompleted`;
   `advanceStep`/`completePlan` from `kInterrupted` → `kWrongState`;
   `completePlan` from `kEngaged` → `kCompleted`; the empty plan engages
   to `kCompleted` with `PlanEngaged` + `PlanCompleted` in that order
   (D10).
6. **Replanning** — the stale-belief follow plan replans to a route under
   the *new* belief (the new plan's assumptions name the new belief;
   `PlanReplanned` + `PlanEngaged` publish; the old plan is gone); replan
   over `kCompleted` → `kWrongState`-class rejection; replan with no
   current plan engages fresh; replan on an objective with a dead target →
   `kObjectiveInvalid` with **no planner call** (the plan state is
   untouched — assert the old plan survives); a replan whose goal became
   unreachable → `kPlannerNoPlan` with the plan `kFailed` and `PlanFailed`
   carrying the planner's `NoPlanReason`.
7. **Failure vs abandonment (D9)** — the differential, both halves:
   `kPersistent` objective + `failPlan` → objective still held and
   `kActive`, **zero objective-layer events**, plan `kFailed`, `PlanFailed`
   published; a later `replan` succeeds (reconsideration). `kTransient` +
   `failPlan` → event order `PlanFailed` then `ObjectiveAbandoned` with
   `kPlanFailed`, holding erased, plan entry discarded. `failPlan` from
   `kCompleted` → `kWrongState`.
8. **Reasoned removal (AC4)** — every removal path is reasoned and
   recorded: interrupt reasons appear on `PlanInterrupted`; fail reasons
   on `PlanFailed`; replacements publish `PlanReplanned` (both via
   `replan` and via bare `engage`-over-existing); `discardPlan` erases
   silently *and only* silently (the cleanup contract — usable on an
   orphan); no operation exists that removes a plan without going through
   one of these (compile-level: the API surface is the table, §3.6 — no
   reason-less overload).
9. **Storage** — two agents' plans coexist and are independent; `find`
   hands out storage with the pointer-stability contract (pinned: the
   pointer stays valid until replace/discard); the flat map keys on
   `ObjectiveId` (two objectives of one agent hold two plans); an
   objective's plan is invisible-through-the-holding once its owner dies
   (fail-closed).
10. **Determinism** — same operation sequence on two identically built
    worlds → identical `PlanManager` state (field-for-field) and
    identical recorded event stream; no clock or RNG dependence (replan
    results are SIM-025-deterministic by inheritance — the same context
    produces the same plan every time).
11. **Events** — each operation's full payload asserted through the
    `EventRecorder` (ids, agent, reasons, sub-reasons); publication order
    within operations pinned where it matters (`PlanEngaged` →
    `PlanCompleted` for empty plans; `PlanFailed` → `ObjectiveAbandoned`
    for the differential).
12. **Orphans and guards (SIM-068's seams)** — an objective abandoned
    without discarding its plan: operations on the plan report
    `kUnknownObjective` (fail-closed, no publish); `discardPlan` erases
    it; a `kCompleted` plan rejects advance/resume/fail silently; a
    `kFailed` plan accepts `replan` but nothing else.

## 7. Implementation record

Shipped as designed: the lifecycle (D3's four states and the transition
table), the association contract (D4), the two-lens validity query (D5),
the operations surface (D6), replanning (D7), reasoned removal (D8), the
persistence differential (D9), empty-plan-completes-at-engage (D10), the
event set (D11) and the placement (D12) are all §3's, and the
determinism posture (§3.11) holds. The vocabulary move (D1) is verbatim
(diff-verified; SIM-025's suite compiles and passes unchanged). Five
recorded deviations in §7.2 — each a refinement or a forced completion of
the proposal's own text. Two review passes (a proposal-conformance review
and an adversarial bug hunt) found no blocker- or major-level defect;
their findings are dispositioned in §7.3.

### 7.1 Files

- `include/barricade/world/plan.hpp` — new: the planning vocabulary.
  `PlannedAction`, `Assumption`, `AssumptionKind`, `Plan`, `NoPlanReason`,
  `InvalidContextReason` (moved verbatim from `goap_planner.hpp`) +
  `PlanState`, `PlanInterruptReason`, `PlanFailureReason` (D1). Includes
  `ids.hpp` + `action.hpp` (+ `<vector>` for the moved `Plan`).
- `include/barricade/world/goap_planner.hpp` — amended: includes
  `plan.hpp`; the six moved type definitions are removed (re-exported
  through the include); `PlanStatus`, `PlanDiagnostics`, `PlanResult`,
  `PlanningContext`, `PlanningBounds`, `GOAPPlanner` unchanged.
  Declaration-preserving; no behavioural change.
- `include/barricade/world/plan_manager.hpp` — new: `ManagedPlan`
  (aggregate, static_assert), `PlanManager` (four special members deleted,
  default ctor restored), the seven result enums, `PlanFailure`,
  `PlanValidity` / `PlanValidityCheck` / `checkPlanValidity` (D2–D8).
  `WorldState` forward-declared.
- `src/world/plan_manager.cpp` — new: the operations (engage /
  advanceStep / completePlan / interruptPlan / resumePlan / failPlan /
  replan / discardPlan / find), the validity query, replanning (the
  planner call + result mapping), the persistence differential, event
  publication.
- `include/barricade/world/events.hpp` — six payloads (`PlanEngaged`,
  `PlanInterrupted`, `PlanResumed`, `PlanCompleted`, `PlanFailed`,
  `PlanReplanned`) + `kIsAnyEventAlternative` traits + `AnyEvent` arms
  (the three-place change, §3.10); includes `plan.hpp`.
- `include/barricade/world/objective_instance.hpp` — appends
  `ObjectiveAbandonReason::kPlanFailed` (the slot SIM-018's D7 reserved);
  the "Persistence is carried" paragraph now records the differential
  landing (SIM-026).
- `include/barricade/world/world_state.hpp` + `src/world/world_state.cpp`
  — `PlanManager plans_` member (after `objectives_`) + `plans()`
  accessors (const + non-const) + the component-list comment (D12).
- `CMakeLists.txt` (root) — one line: `src/world/plan_manager.cpp` in the
  explicit source list.
- `tests/test_plan_manager.cpp` — new: the `[plan-manager]` suite (the
  eleven §6 areas) + a review-round regression-pin case (ten sections;
  §7.3).
- `tests/CMakeLists.txt` — one line (the suite source).
- `tests/test_objective_selection.cpp` — the catalog-count `static_assert`
  bumped 18 → 24: mechanically forced by D11's three-place change (the
  guard exists to count catalog growth; unlisted in the proposal's file
  table, recorded here).
- `docs/systems/planning.md` — new "Plan management (SIM-026)" section
  (lifecycle table, the two validity lenses, the persistence differential,
  the event set, determinism); the "no plan management" absence note
  retired; the intro's CONTEXT.md deferral note closed.
- `docs/systems/objectives.md` — the abandon-reason list gains
  `kPlanFailed`; the "Persistence at this layer", source/persistence and
  absent-list notes record the differential landing.
- `docs/systems/event-system.md` — the six new payloads join the catalog
  listing.
- `CONTEXT.md` — the **Plan** entry (§4.1's draft plus one clarifying
  sentence).
- Proposal — this document + §7.

No other shipped header is amended. `objective_manager.hpp`,
`objective.hpp`, `knowledge.hpp`, `character.hpp`, `action.hpp` are
consumed as shipped; the `goap_planner.hpp` and `objective_instance.hpp`
amendments are declaration-preserving (the former pinned by SIM-025's
suite passing unchanged).

### 7.2 Deviations from the proposal text

1. **`failPlan` takes a `const PlanFailure&`** —
   `{PlanFailureReason, NoPlanReason, InvalidContextReason}` — rather than
   the proposal's shorthand single `reason` (§3.6's
   `failPlan(world, objectiveId, reason)`). The `PlanFailed` payload
   (§3.10) carries all three reason fields, so `failPlan` must receive all
   three: `replan`'s mapping of the planner's `kNoPlan` /
   `kInvalidContext` onto `failPlan` carries the structured sub-reasons
   through (SIM-025's `PlanDiagnostics` payload posture). The payload
   shape itself is exactly the proposal's.
2. **`engage` gained a fifth check (absorb) and `PlanEngageResult` gained
   `kWrongState`.** §3.4 fixed a four-step check order and a six-value
   enum, but the transition table (§3.3 — "the table *is* the document")
   lists engage-replace only from `kEngaged` / `kInterrupted` / `kFailed`,
   and its semantic edges state "**`kCompleted` absorbs**: every operation
   from it is `kWrongState`." §3.4's check order omitted the absorb step;
   the implementation follows the table — engaging over a completed plan
   is a silent `kWrongState` rejection.
3. **`replan` gained status and absorb guards; `PlanReplanResult` gained
   `kObjectiveNotActive` and `kWrongState`.** §3.7's sequence (holding →
   validity → planner) had neither. But (a) the absorb rule requires
   replanning a completed plan to be rejected (the transition table's
   replan row excludes `kCompleted`), and (b) replan's success path calls
   `engage`, which requires `kActive` — so replanning a suspended
   objective would consume a planner search only to be refused by engage.
   The two guards run before the planner call, refusing early and clearly
   without spending the search ("replan is total over engage's
   contract").
4. **`checkPlanValidity` fails closed on an unheld or owner-mismatch
   objective** → `kObjectiveInvalid`. D5/§3.5 does not specify the case
   where the objective is not held by this agent (there is no `instance`
   to render a verdict on); the implementation fails closed rather than
   claiming validity, and the `objective` payload is meaningful only when
   the holding resolves. Documented and tested.
5. **Include-list refinements (D1 / D12).** `plan_manager.hpp` includes
   `objective_instance.hpp` (needed for `PlanValidityCheck`'s
   `ObjectiveValidity` member) and `<type_traits>` (the aggregate
   static_assert); the proposed `<optional>` is dropped (unused — `find`
   returns pointers). D12's forbidden includes (`events.hpp`,
   `goap_planner.hpp`, `world_state.hpp`, `objective_manager.hpp`) are
   correctly absent; `WorldState` is forward-declared as promised.
   `plan.hpp` adds `<vector>` beyond D1's "only ids.hpp + action.hpp" —
   the moved `Plan` needs it; vocabulary-only, as promised.

### 7.3 Review round

Two review passes (2026-12-18): a code review against the proposal, the
house patterns and doxygen completeness; and an adversarial bug hunt that
traced every path and ran a throwaway probe harness (13 scenarios / 272
assertions, all passing, outside the repo). Verdict: **faithful** — no
blocker- or major-level defect; the implementation matches D1–D12, the
lifecycle transition table and all four acceptance criteria; the code is
deterministic and follows the house manager pattern. Findings and
dispositions:

- **§7 never opened** (review M1) — this section.
- **`PlanReplanned` published before the replacement was stored** (review
  M2; a letter-of-rule channel-rule violation, unobservable through the
  queued bus) — **fixed**: the publish now follows the store. Queue order
  and delivery order are unchanged (the relative order `PlanReplanned` →
  `PlanEngaged` is preserved), and a regression pin now asserts that
  order.
- **Five API deviations** (review M3) — recorded in §7.2; each is an
  improvement or a forced completion of the proposal's own text, and each
  is self-documented in the headers.
- **Test-coverage gaps** (review M4; the bug hunt's nine regression gaps)
  — **closed**: a new `[plan-manager]` regression-pin case (ten sections)
  pins double-fail, interrupted→failed, failed-replannable-only, the
  transient differential through the replan-mapped `kNoPlan` path (with
  the structured `noPlan` reason and the event order), first-stale-wins
  across two assumptions + objective-lens precedence, empty-plan-as-
  replacement (D10 × D8), engage-over-failed, `kStay`-plan validity,
  payload completeness + the `PlanReplanned`→`PlanEngaged` order,
  dead-agent check order, and composition ops against a suspended
  objective. The one bug-hunt gap left open is the `kRoom`-assumption
  staleness branch: it is reserved vocabulary (no M2 mapping emits it),
  and pinning it now would freeze behaviour a future knowledge-room goal
  may reshape.
- **`replan`'s ignored `engage` result** (review N1; the bug hunt's §6) —
  reviewed: engage's checks are a strict superset of replan's guards (the
  holding filter guarantees a live agent; the planner's output is
  registry-grounded; holding/status/absorb are re-checked), so the
  rejection is unreachable. House style carries no assert idiom (the
  unreachable-fallback precedent is `direction.hpp`), so no trap is added;
  the comment now states the subset argument explicitly. No behaviour
  change.
- **The stale "not yet differential" paragraph** in `objective_instance.hpp`
  (review N3) — updated to record the differential landing (SIM-026).
- **The catalog-count static_assert changed outside the proposal's file
  table** (review N4) — mechanically forced by D11's three-place change;
  recorded in §7.1.

No finding was dismissed without a recorded reason. The issue was left
open for the maintainer to close (not a session action).

### 7.4 Verification

- Full suite: **341 cases / 259,140 assertions, all passing.** The delta
  over the pre-ticket tree is exactly the new `[plan-manager]` suite:
  12 cases / 1,027 assertions (the eleven §6 areas + the review-round
  regression pins).
- `[plan-manager]` suite in isolation: **12 cases / 1,027 assertions.**
- `[planner]` suite (SIM-025): **10 cases / 357 assertions** — unchanged
  and passing (§6 test 0: the vocabulary move is behaviour-free; the
  extraction is diff-verified verbatim).
- `ctest`: 1/1 passed.
- ASan/UBSan preset (`-fsanitize=address,undefined
  -fno-sanitize-recover=all`, leak detection on): full suite clean — the
  house bar.
- The new headers (`plan.hpp`, `plan_manager.hpp`, `events.hpp`) under
  `-std=c++20 -Wall -Wextra -Werror` in isolation: clean; a full rebuild
  of the new translation units produces zero warnings.
- Environment: clang++-19 (the preset's pinned compiler); the ASan build
  was reconfigured fresh per `build.sh`'s documented procedure.