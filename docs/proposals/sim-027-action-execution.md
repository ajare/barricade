# Implementation Proposal — SIM-027: Implement action execution

| | |
|---|---|
| **Ticket** | [#27 — SIM-027](https://github.com/ajare/barricade/issues/27) |
| **Milestone** | M2 — Objectives and decision-making |
| **Status** | Proposed (D1–D13 flagged for review; §7 opens at implementation time) |
| **Depends on** | SIM-024 (#24, action definitions) ✅, SIM-026 (#26, plan management) ✅, SIM-004 (#4, simulation clock and scheduler) ✅ — all satisfied; the ticket can start now |
| **Blocks** | SIM-028 (#28, integration) and SIM-029 (#29, decision diagnostics) directly; several later tickets list SIM-027 in the plan's dependency lines (the M3/M5 action-routed group, per SIM-024's notes — SIM-051/052/053/055/056 all build on a dispatch this ticket mints) |

## 1. Scope

Ticket purpose, verbatim:

> Execute planned actions over simulation time.

Ticket implementation details, verbatim:

> - Implement `ActionExecutor` and `ActionSystem`.
> - Validate preconditions at action start.
> - Track action progress and duration.
> - Apply effects at the defined resolution point.
> - Support interruption, cancellation and failure.
> - Emit action lifecycle events.

Acceptance criteria, verbatim:

> - Actions execute over simulation time.
> - Preconditions are checked before execution.
> - Effects are applied at the specified point.
> - Actions can be interrupted by changing circumstances.
> - Action lifecycle transitions are tested.

**The gap this fills.** The M2 decision chain now ends at a *managed plan*:
SIM-023 commits a selection, SIM-025 turns it into a `Plan`, SIM-026 gives
the plan a lifecycle — engagement, an index, interruption, failure — but
nothing **runs** it. planning.md says it plainly: *"It is storage and rules
only: it does not execute steps (SIM-027)"* and *"No execution (SIM-027):
no `MovementState` write, no door mutation"* — the chain's last mile is
missing. actions.md names the same boundary: *"No executor, no effect
application, no new events — SIM-027."* This ticket is where a plan step
stops being a ledger entry and becomes a world operation: the triad's third
member (plan principle 6) finally moves.

The codebase has been reserving this exact ground for three tickets, and
this proposal discharges every reservation:

- **SIM-024 §5.1** wrote the handoff: *"dispatch on `ActionKind` through
  the §3.7 mapping; keep the `kMoving` contract and `MovementState` in sync
  (start/arrival/cancel resolution points); `openDoor`/`closeDoor` resolve
  `DoorRef` via `Environment::findDoor` and honour validate-once
  transitions (including the broken-door rejection, §3.3); interruption
  obeys `kActionInterruptionPolicies`; `ActionInterrupted`/`ActionFailed`
  events, if needed, follow SIM-005's three-place extension rule. Plan §7's
  deferred question 2 (action resolution model) is this ticket's to answer
  or keep open — nothing here pre-commits it."* The mapping (§3.6), the
  policies (§3.8), the events (§3.13) and the resolution-model answer
  (§3.11, D11) are all here.
- **SIM-025 §5.1** wrote the validation contract: *"Validate preconditions
  at start against **authoritative** state — the planner's simulated
  evaluation is a model, your validation is the truth (if you want the lens
  functions shared rather than re-derived, that is a first-consumer
  exposure, §3.2). Keep `kMoving` in sync with `MovementState` … validate
  and reject at start if the world changed under the plan, the
  validate-once posture."* The exposure decision is spent here (D6); the
  validate-once posture is the start pipeline (D5).
- **SIM-026 §5.1** wrote the integration contract: *"`advanceStep(world,
  objectiveId)` is your index input … `failPlan(world, id,
  PlanFailureReason::kExecutionFailed)` is your failure signal — the
  persistence differential runs there … `kMoving` sync stays yours;
  `ActionInterruptionPolicy` enforcement stays yours … reconciling an
  interrupted plan with a running uninterruptible action is your
  start-time validation meeting plan state. Plan steps resolve through the
  registry as shipped; the manager's engage check verified `ActionId`
  *identity* only — never assume preconditions hold."* The index input
  (§3.4), the failure bridge (§3.8) and the reconciliation (§3.9) are all
  here.
- **SIM-005** pre-declared `ActionStarted`/`ActionCompleted` with
  `{ActionId, CharacterId}` payloads — *"declared-but-unpublished, waiting
  on the executor"* (actions.md). This ticket publishes them (payloads
  unchanged; §3.13) and adds the two lifecycle events the ticket's
  "interruption, cancellation and failure" require.
- **SIM-018 D8 / objectives.md** reserved the progress write: *"Progress
  reaching 1.0 auto-completes nothing: what counts as done is a
  planner/executor judgement (SIM-027's); `completeObjective` is its
  explicit report"* — and objective_manager.hpp's mutable `find` names the
  sanctioned consumer: *"SIM-027's `progress` writes — SIM-018 D8: a plain
  field, no mutator; the manager adds none."* The progress path is
  discharged here (§3.12, D13); the `completeObjective` composition is
  flagged (D13).
- **movement.hpp R5** named this ticket's predecessor as move's route
  caller: *"Initial route selection is the caller's job (SIM-015's order
  interpreter, SIM-024's move action)"* — the executor is that caller for
  planned moves (§3.6).
- **Simulation.hpp** recorded the expectation: *"M2 decision systems
  (SIM-021+) will join the list"* — `updateActions` joins the canonical
  order here (D4), and SIM-028 revisits its placement when the decision
  phase lands.

One structural note up front: this is the first ticket that **publishes
previously-declared-but-unpublished events** (`ActionStarted`/
`ActionCompleted`) and the first that adds a second reason-carrying pair to
the action vocabulary. Both follow recorded rules (SIM-005's three-place
extension; SIM-024's append-only enums); neither amends a shipped
behaviour.

### 1.1 Terminology used in this proposal

- **Action execution** (this ticket): the running of a planned action over
  simulation time — validate at start, run the kind's mapped operation,
  track progress and duration, apply effects at the recorded resolution
  points, report lifecycle. Distinct from plan management (SIM-026 guards
  the sequence; this ticket runs its steps) and from the movement system
  (which runs routes; the executor *dispatches onto* movement for
  delegated kinds).
- **Action instance** (this ticket): one action being run by one
  character — the executor's in-flight record (§3.1, D2). One instance per
  character at a time; it ends through completion, interruption or
  failure, and every ending is a published lifecycle event (reasoned
  removal — no silent cleanup).
- **Action system** (this ticket): `updateActions(WorldState&)` — the
  per-step `SimTask` that drives execution (the movement.hpp precedent:
  `updateMovement` *is* "the ticket's MovementSystem"; the ticket's
  "ActionSystem" lands the same way).
- **Timed action** (this ticket): a kind whose duration the executor
  consumes itself against the simulation clock (wait, door operations —
  `ActionDefinition::estimatedDuration`). **Delegated action** (this
  ticket): a kind whose duration belongs to the movement system (move,
  follow — the executor starts movement and watches its outcome).
- **Resolution point** (SIM-024's, discharged here): the instant at which
  a kind's declared effects become true — `+kMoving` at movement start,
  `+kInRoom` at arrival, `−kMoving` at cancel or arrival, door effects at
  completion (§3.6).
- **Validate-once posture** (SIM-025's, inherited): preconditions are
  validated against authoritative state at action start; the world may
  change freely afterwards — the movement system's reactive re-plan covers
  route infeasibility mid-flight, and a step whose world changed under the
  plan fails honestly at *its* start, never retroactively.
- **Satisfaction skip** (this ticket): before a step starts, its per-kind
  satisfaction check asks whether the step's goal state **already holds**
  (door already passable; agent already in the destination room; not
  already stopped); if so the step is consumed by `advanceStep` without
  running (§3.4). This is the mechanism that makes resume reconciliation
  (D10) fall out of the normal start path.
- **Movement-outcome stamp** (this ticket): the record field the
  `installActionExecutor` bus handlers write when a delegated action's
  movement ends — arrival, or the interruption reason that ended it —
  which `updateActions` consumes to decide the action's ending (§3.7, D8).
- **Done-judgement** (SIM-018's, discharged here): *what counts as done*
  for a pursuit. This ticket's ruling: a plan whose steps are fully
  consumed (or an empty plan whose goal was already true) **is** done
  pursuit; the executor mints that fact (progress writes + the plan-layer
  completion) and the objective-layer report composes one level up
  (§3.12, D13 — flagged).
- **Executor** vs **plan manager** (the boundary SIM-026 D6 drew): the
  manager's `interruptPlan` is unconditional at plan level; whether a
  *running action* may stop mid-flight is `ActionInterruptionPolicy`'s
  business — *"SIM-027's enforcement against authoritative state."* This
  ticket is that enforcement.

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `ActionExecutor` and `ActionSystem` | `class ActionExecutor` — the world-owned manager holding in-flight `ActionInstance` records (§3.1, D1/D2); `updateActions(WorldState&)` — the `SimTask` driving execution, registered in the canonical order (§3.3, D4) |
| Validate preconditions at action start | The start pipeline's fixed check order — registry → door resolution → grounded preconditions against **authoritative** state via the shared evaluation surface (§3.4–3.5, D5/D6); SIM-025's validate-once posture |
| Track action progress and duration | `ActionInstance` carries `startedAt` + duration (timed kinds) or the delegation stamp (move/follow); timed progress is elapsed-vs-duration, delegated progress belongs to `MovementState` and is never duplicated (§3.1, D2); objective-layer `progress` writes ride the sanctioned mutable `find` (§3.12, D13) |
| Apply effects at the defined resolution point | The per-kind resolution-point table (§3.6, D7): effects are applied **through the mapped operations** (`startMovement`, `Environment` door transitions, `cancelMovement`) at start/completion instants — there is no predicate store, and none is added |
| Support interruption, cancellation and failure | The matrix (§3.8, D9): plan-level interruption stops interruptible actions and never stops uninterruptible ones; the caller-facing `interruptAction` honours `ActionInterruptionPolicy`; delegated-movement endings route by reason (give-up → failure, external takeover → interruption); the single failure bridge is `failPlan(kExecutionFailed)` |
| Emit action lifecycle events | `ActionStarted`/`ActionCompleted` published for the first time (SIM-005 payloads unchanged); new `ActionInterrupted`/`ActionFailed` with closed reason enums, via the three-place rule (§3.13) |
| AC: actions execute over simulation time | §3.3/§3.11 — `updateActions` runs every turn; timed actions consume elapsed simulation time (fixed-step consumption, D11's answer to plan §7 question 2) |
| AC: preconditions are checked before execution | §3.4–3.5 — the start pipeline; §6 tests 2, 3 |
| AC: effects are applied at the specified point | §3.6 — the resolution-point table; §6 tests 1, 5, 7 |
| AC: actions can be interrupted by changing circumstances | §3.7–3.9 — outcome detection + the matrix + resume reconciliation; §6 tests 9, 11, 12, 13 |
| AC: action lifecycle transitions are tested | §6 — the lifecycle, interruption, failure and determinism cases pin every transition |

### 1.3 Decisions on record (design discussion)

This proposal inherits shipped commitments that bind its shape — all cited
in the sections below:

1. **SIM-024 §3.7's execution mapping** (quoted in full in §3.6): move →
   route selection via navigation + `startMovement`; door ops →
   `Environment`'s validate-once transitions with effect resolution at
   completion; wait → time passes; follow → movement toward the *known*
   position; stop → `cancelMovement`. The executor **wires rather than
   invents** (SIM-024 D10: "SIM-027 wires rather than invents").
2. **SIM-024 D1**: `ActionId` means *definition*, not instance; *"instance
   identity, if it is ever needed, is an append-only `ids.hpp` change at
   SIM-026/027."* This is that moment; D2 rules it **not needed** (one
   instance per character makes `(ActionId, CharacterId)` unambiguous).
3. **SIM-024's broken-door edge** (actions.md, action.hpp): *"a broken
   door is passable, so close-door's precondition holds — but the
   executor's validated transition rejects closing it."* Planner-coarse,
   executor-precise; §3.6/§6 test 3 is where the rejection lands.
4. **SIM-025 §5.1's validation contract** (quoted in §1): authoritative
   state, validate-once, the first-consumer exposure reserved for this
   ticket, `kMoving` sync the executor owns, *"the planner does not clear
   `kMoving` on arrival — your arrival resolution does."*
5. **SIM-026 §5.1's integration contract** (quoted in §1): `advanceStep`
   the index input; `failPlan(kExecutionFailed)` the failure signal (the
   persistence differential runs there — *"a transient objective ends
   through it exactly once"*); `ActionInterruptionPolicy` enforcement the
   executor's; the interrupted-plan × uninterruptible-action reconciliation
   explicitly named the executor's; engage verified `ActionId` identity
   only.
6. **SIM-026 D6's boundary**: plan-level interruption is unconditional;
   action-level interruption obeys the policy; *"an uninterruptible action
   under an interrupted plan is SIM-027's reconciliation."* §3.8–3.9
   discharge it.
7. **SIM-018 D8 / objectives.md**: progress reaching 1.0 auto-completes
   nothing; the done-judgement is SIM-027's; the manager adds no mutator —
   the consumer writes `progress` through the sanctioned mutable `find`
   (objective_manager.hpp, quoted in §1). §3.12, D13.
8. **SIM-005's three-place extension rule** (events.hpp: payload struct +
   `kIsAnyEventAlternative` specialisation + `AnyEvent` variant
   alternative) governs the two new events; the two published ones keep
   their declared payloads verbatim.
9. **SIM-016's canonical order and fairness argument** (simulation.hpp):
   movement completes before anything downstream samples it; token order
   everywhere; *"M2 decision systems will join the list."* D4 extends the
   first rule to execution; the fairness argument is restated there.
10. **movement.hpp R5**: initial route selection is the caller's job —
    the executor is the planned-move caller (§3.6); `startMovement`'s
    validate-first and supersede-on-start behaviour are inherited
    verbatim, not redefined.
11. **The implementation plan §7, question 2** (*"Action resolution:
    fixed internal time steps, event-driven resolution or a hybrid"*),
    explicitly deferred to after *"movement and action execution have been
    tested"* — SIM-024 left the answer to this ticket (D11 answers it).

### 1.4 Decisions proposed (flagged for review)

**D1 — Shape: `ActionExecutor` as a world-owned manager; `updateActions`
as the Action system.** The ticket names two things; the house pattern
gives each one shape. `ActionExecutor` is a manager held by value in
`WorldState` (the `ObjectiveManager`/`PlanManager` precedent — SIM-019's
pattern): it owns the in-flight records, issues no ids (the character token
is the key — one slot per character), and exposes const `find` plus the one
caller-facing operation (`interruptAction`). `updateActions(WorldState&)`
is the free-function `SimTask` that is the ticket's "ActionSystem" —
movement.hpp's precedent verbatim (*"the per-step movement system: the
ticket's 'MovementSystem'"* is `updateMovement`). One new header
`action_executor.hpp` + `.cpp`; the include discipline is
`plan_manager.hpp`'s: vocabulary includes in the header, `events.hpp` and
the evaluation surface in the `.cpp`, `WorldState` forward-declared.
*Alternative rejected:* an entt component on characters (the
`MovementState` pattern) — co-location is real, but the ticket names the
executor, a manager gives dispatch and validation one home beside the
registry and the plan manager, and it avoids an always-attached /
never-detached component discipline for state that is only meaningful
while a plan is pursued. **Flagged:** the accessor name
(`WorldState::executions()` proposed — `actions()` is the registry's).

**D2 — One in-flight action per character; no `ActionInstanceId`.** A
character runs at most one action at a time — movement is singular too
(`kStop` speaks of *"the agent's current movement"*), and the single slot
is the model, not a limitation. `ActionInstance` records: action id, the
objective and step index being run, the kind and the grounded parameter
(copy), `startedAt`, the duration (timed kinds) or the delegation marker,
and the movement-outcome stamp (§3.1). This is the moment SIM-024 D1
anticipated for instance identity — and the ruling is **not needed**: with
one slot per character, SIM-005's declared `(ActionId, CharacterId)`
payload is unambiguous, and `ids.hpp` stays untouched. *Alternative
rejected:* minting `ActionInstanceId` now — a second identity domain with
no consumer-side ambiguity to resolve; the recipe stays open (§3.16) if
multi-action characters ever arrive.

**D3 — A character executes its primary objective's plan; secondaries
never execute.** `ObjectiveSet`'s slots carry the standing semantics
(objective_manager.hpp): `kPrimary` is *"the committed objective the agent
pursues"*; secondaries are *"held but not currently committed."* The
executor therefore runs exactly one plan per character per turn: the
**primary** objective's, when it is `kActive` and its managed plan is
`kEngaged`. Executing a secondary's plan would bypass SIM-023's selection
decision — commitment is the permission to pursue, and only the primary
slot carries it. If the primary has no engaged plan (none, interrupted,
failed, completed), the character does nothing this turn: reconsideration
is SIM-028's policy (*"the manager never self-triggers"*; the executor
equally never self-starts a non-primary pursuit). One engaged plan per
agent is caller discipline (SIM-023's selection-switch composition exists
precisely to interrupt the old plan when another commits —
`PlanInterruptReason::kSelectionSwitch`); the executor's lookup is
deterministic regardless, and out-of-contract multiplicity is SIM-068's
invariant territory (§3.2).

**D4 — Turn placement: `updateActions` directly after `updateMovement`.**
Registered in `installSimulationSystems`' phase 4, position 2 — the
canonical order becomes movement → **execution** → perception → knowledge
→ generation. Rationale: the fairness argument's first rule — *movement is
final before anything downstream samples it* — extends to execution: the
executor consumes **finalized** movement facts (arrivals, interruptions,
re-plans already published) rather than mid-turn state, and its own world
writes cannot leak into the turn's perception sampling: door-op effects
resolve at completion (≥ 1 s placeholder — never the starting turn),
movement starts consume from the *next* turn's budget, and `cancelMovement`
changes no position perception reads. **Note for SIM-028:** when the
decision phase joins the list, revisit whether plan → engage → execute may
happen within one turn or one-turn-lagged execution is the policy — the
one-turn belief lag precedent suggests the latter is fine, and this
ticket's placement does not pre-commit either (§3.3).

**D5 — The start pipeline: fixed check order, validate-once, fail
honestly.** For the current step of the current plan, every turn in which
the character has no in-flight action (§3.4):

1. **Satisfaction check** (per-kind, §3.6's table): does the step's goal
   state already hold authoritatively? If so → `advanceStep` (skip; no
   action runs, no action events — the ledger is the record).
2. **Registry**: the step's `ActionId` resolves (fail-closed re-check —
   engage verified identity, *"never assume preconditions hold"*).
3. **Door resolution** (door kinds): the `DoorRef` addresses a live door
   (the public `doorStatus` query — `nullopt` is "no door", fail-closed).
4. **Preconditions**: the kind's declared preconditions, grounded with the
   step's parameter (D6's surface), evaluated against **authoritative**
   state.
5. **Route** (delegated kinds): a route exists — navigation's query under
   the *live* door state; a missing route is its own failure class.
6. **Commit**: run the kind's mapped start operation, create the record,
   publish `ActionStarted` (after the state is populated — the house
   publish order).

**Any failure at 2–5 → `ActionFailed{reason}` + `failPlan(kExecutionFailed)`.**
No silent retries: the world changed under the plan and the sequence broke
— that is the honest signal, and the persistence differential (SIM-026 D9)
plus SIM-028's reconsideration handle what happens to the objective. This
is SIM-025 §5.1 verbatim: *"validate and reject at start if the world
changed under the plan, the validate-once posture."* The check order is
fixed (first failure wins; the same bad input always reports the same
reason — the success-first result-enum discipline).

**D6 — The validation surface: share the planner's grounding and lens
rules (SIM-025 §3.2's reserved first-consumer exposure, spent here).** The
executor must not re-derive the `kAtDoor` wall-in-ring rule, the door
resolution semantics, or the grounding binding rule — two sources of truth
mean plans that systematically pass planning and fail at start. Proposal:
a small new public surface (§3.5) — **(a)** `groundPredicate` (the
planner's detail-namespace grounding, made the single source;
`goap_planner.cpp` adopts it and drops its private copy — behaviour-
preserving, the `[planner]` suite passing unchanged is the gate), **(b)**
`holdsPredicate` — the **authoritative** evaluation of a grounded
predicate (live `CharacterState.room`, `MovementState.status`, live door
status via `statusAllowsPassage`, the shared structural door-in-room rule,
`kKnowsAgent` via the acting agent's `KnowledgeBase`), and **(c)** the
structural door-in-room rule itself (the `atDoor` wall-in-ring check,
shared by both lenses). The authoritative evaluator differs from the
planner's internal `holdsSim` in exactly one way: it reads live state
instead of `SimState`. *Alternative rejected:* executor re-derivation —
the drift risk is structural, and SIM-025 reserved the exposure precisely
for this consumer. **Flagged:** header placement (new `predicate_eval.hpp`
proposed vs re-export through `goap_planner.hpp`).

**D7 — The per-kind execution contract (the mapping wired, resolution
points as built).** §3.6's table is the as-built extension of SIM-024
§3.7: each kind's dispatch operation, its satisfaction check, and the
instants at which its declared effects become true. Two structural
rulings ride with it: **effects are applied through the mapped operations,
never through a predicate store** — there is no predicate store (predicates
are *"vocabulary, not truth"*, SIM-024), and none is added; and
**`kFollow` stays minimal** — walk to the target's known room at step
start, full tracking deferred to SIM-028's decision loop (D12).

**D8 — Movement-outcome detection: `installActionExecutor` bus handlers
stamp the record.** Delegated kinds (move, follow) hand their duration to
the movement system, and the executor must distinguish movement endings
because **the plan bridge depends on it**: `kNoRoute`/`kPathInvalid` (the
character gave up — the step is genuinely broken) route to plan failure;
`kCancelled`/`kSuperseded` (an external `startMovement` — today still
`interpretOrder`'s channel — took the movement) are **not the plan's
fault** and route to interruption with the plan untouched. Polling
`MovementState` cannot recover the reason (the events carry it, and the
executor does not read the bus's pending queue). Proposal:
`installActionExecutor(world)` — installed **once per world, before first
resolve** (the `installKnowledge` precedent, simulation.hpp's recipe) —
subscribes to `MovementCompleted`, `MovementInterrupted` and
`PlanReplanned`; the handlers stamp the character's in-flight record
(arrived / the ending reason / plan-replaced), and `updateActions`
consumes the stamps: arrival → `ActionCompleted` + `advanceStep`;
give-up → `ActionFailed{kMovementInterrupted}` + `failPlan(kExecutionFailed)`;
external takeover → `ActionInterrupted{kCancelled}`; plan replaced → per
policy (§3.8). The visibility lag is **one turn** (handlers run in phase
5's resolve; `updateActions` reacts the next turn) — deterministic and
documented; failures are exceptional, and the lag is uniform across
endings. *Alternatives rejected:* pure polling (reason-blind — it forces
either silent restart or fail-everything, both wrong); a `MovementState`
ownership field (mutates a shipped entt component through the `startMovement`
path both channels share). **Flagged:** the polling-arrival hybrid (same-
turn arrival via `status == kIdle ∧ room == destination`, handlers only
for the non-arrival reasons) as the latency-optimisation alternative.

**D9 — The interruption / cancellation / failure matrix.** §3.8 is the
table: plan-level interruption stops interruptible actions and **never**
stops uninterruptible ones (SIM-024 D6 — *"committed once begun"*); the
caller-facing `interruptAction` honours `ActionInterruptionPolicy`
(rejecting `kUninterruptible` with `kWrongPolicy` — the enforcement SIM-026
D6 assigned here); delegated-movement endings route by reason; an
objective that ends while an action runs clears the record with a
reasoned event (no silent sweep); and **replanning under execution** stops
interruptible actions (`kPlanReplaced`) and lets uninterruptible ones run
to completion, after which the record clears without advancing (the plan
the step belonged to is gone). The one caller-facing control is
`interruptAction`; like `PlanManager`, **the executor never self-invokes
policy** — it detects, records, and the single failure bridge is
`failPlan(kExecutionFailed)`. **Flagged:** interrupting a movement-delegated
action does **not** cancel the physical movement — it runs to its natural
end (cancelling would require a movement-ownership token; §3.8 records the
alternative, and the satisfaction skip already handles the
"arrived-while-interrupted" case).

**D10 — Resume reconciliation falls out of the start path.** SIM-026 §5.1
named the reconciliation the executor's: *"reconciling an interrupted plan
with a running uninterruptible action is your start-time validation
meeting plan state."* With D5's satisfaction check **first** in the start
pipeline, no special resume logic exists: an uninterruptible door op that
completed while the plan was interrupted leaves the door passable; on
resume, the current step's satisfaction check sees `+kDoorPassable`
already true → skip → the plan proceeds. Without it, resume would re-run
an open-door whose precondition `kDoorBlocked` now fails → `ActionFailed`
→ the plan would fail *after achieving its goal*. Same mechanism covers
every "the world moved under the plan" case (agent already at the
destination; movement already ended for a stop step).

**D11 — The time model: answer plan §7's deferred question 2 with
fixed-step consumption.** SIM-024 left the resolution model *"this ticket's
to answer or keep open."* **Answer: fixed-step consumption** — the
fixed-step turn (SIM-016) is the timing backbone; timed actions (wait,
door operations) consume elapsed simulation time against
`startedAt + estimatedDuration` exactly as movement consumes its per-turn
budget; delegated actions inherit movement's time model wholesale. A step
without time advancement completes nothing with a non-zero duration (the
movement precedent verbatim); `kStop` (duration 0) starts and completes
within one update. No new timing machinery, no event-driven resolution for
durations, and the decision is cheaply reversible (duration consumption is
one subtraction). Plan §7 asked for evidence before deciding; this ticket
*is* the evidence, and the answer keeps the architecture's options open
(the model changes only if the evidence later demands it). **Flagged**
since §7 framed it as a post-evidence decision.

**D12 — `kFollow` stays minimal (the ticket's biggest scope call).**
SIM-024 called follow provisional (*"its room-level outcome derives from
the target's known position at grounding; full tracking semantics are
SIM-027/028's"*), and SIM-024 §5.1 dated re-plan-on-target-movement to
*"SIM-027/028."* Proposal: **M2 follow = route to the target's known room
at step start** (the belief, from `KnowledgeBase` — never authoritative
state; SIM-024 §3.7's mapping verbatim), execute as delegated movement. If
the target moves, belief goes stale — and staleness is the **replan
signal** (`checkPlanValidity` → `kStaleAssumption`, SIM-026 D5), whose
*composition* is SIM-028's decision loop, which does not exist yet.
Building continuous tracking now would pre-empt "define when agents
reconsider decisions" (SIM-028's ticket text) with a policy that has no
owner. Full tracking is deferred, recorded, and **flagged for review** —
it is the one place this proposal could be read as under-building the
ticket, and the reading is deliberate: the ticket's ACs are all satisfied
by minimal follow, and the recorded obligation ("re-plan on target
movement is SIM-027/028's") is discharged by naming SIM-028 as the owner.

**D13 — Progress writes and the done-judgement.** The executor writes the
objective's `progress` field — SIM-018 D8's reserved consumer path, through
the sanctioned mutable `find` (objective_manager.hpp: *"SIM-027's progress
writes"*): progress tracks pursuit position (`consumedSteps / totalSteps`;
an empty plan's already-satisfied goal writes `1.0`), written when a step
is consumed and on plan completion. **Reaching 1.0 auto-completes nothing**
(SIM-018's rule, verbatim). The done-judgement: a plan whose steps are
fully consumed — or an empty plan whose goal was already true — *is* done
pursuit, and the executor mints that fact at the plan layer
(`advanceStep`/`completePlan` → `PlanCompleted`). The **objective-layer**
report (`completeObjective`) is **composed by SIM-028**, not called here:
SIM-026's composition posture (*"the manager reports plan facts, never
objective facts"*) extends to the executor — action and plan facts here,
objective facts one level up — and SIM-028's ACs own the ending
("The objective completes or is appropriately interrupted"). **Flagged:**
objectives.md's literal reading (*"`completeObjective` is its explicit
report"*) could instead have the executor call it directly; this proposal
reads the judgement as plan-consumption and the report as composition,
and flags the divergence for explicit review rather than applying it
silently.

### 1.5 Out of scope

- **No decision loop** (SIM-028): the executor never replans, suspends,
  switches, or reconsiders on its own; `replan` stays the caller's
  operation, and *"when agents reconsider decisions"* stays SIM-028's
  ticket text. No order rewiring — `interpretOrder` keeps creating
  objectives and movement as today (actions.md: *"No order wiring —
  SIM-028"*).
- **No full follow tracking** (D12) — re-plan-on-target-movement is
  SIM-028's composition of the staleness signal.
- **No predicate store, no effect-table writes** — effects are applied
  through the mapped operations at the resolution points (D7); predicates
  remain vocabulary.
- **No `ActionInstanceId`** (D2) — the `ids.hpp` recipe stays open.
- **No new timing machinery** (D11) — no event-driven duration resolution,
  no variable time slices (the M1 turn model stands).
- **No manual action-dispatch API** — execution is plan-driven; there is
  no public "perform this action now" (the order interpreter prescribes
  intentions, not low-level actions — SIM-028's rule, honoured early).
- **No objective-status transitions from the executor** — only the
  sanctioned `progress` writes (D13); `completeObjective`/`abandonObjective`
  composition is SIM-028's (the failure bridge's abandon runs inside
  `failPlan`, SIM-026 D9's, not here).
- **No diagnostics records** (SIM-029): the lifecycle events and the
  closed reason enums are the stable keys; writing records from them is
  that ticket's.
- **No threat execution** — character-scoped this milestone (the movement
  system's scope rule, verbatim); SIM-039/043 generalise the machinery
  (§3.16's recipe).
- **No movement-ownership token** (D9's flagged alternative) — interruption
  does not physically stop delegated movement.

## 2. Ground rules inherited

The house patterns this ticket binds itself to, each with its precedent:

- **Closed, success-first result enums** — every operation's outcome names
  a fixed check-order step; the same bad input always reports the same
  value (the `OrderResult`/`PlanEngageResult` pattern).
- **Events are the reason channel** — `ActionInterruptReason` /
  `ActionFailureReason` values ride the events and are stored nowhere else
  (the `ObjectiveAbandonReason` / plan-reason channel rule).
- **Publish after the state is populated** — an event describes a made
  fact: `ActionStarted` publishes after the record exists; completion
  events publish after the record clears and the plan ledger moves
  (cause before effect — the `PlanFailed` → `ObjectiveAbandoned` order
  precedent).
- **Rejections change nothing and publish nothing** — `interruptAction`
  rejections (`kUnknownCharacter`, `kNoAction`, `kWrongPolicy`) touch no
  state; the validate-first posture of `startMovement` is inherited, not
  redefined.
- **Validate-once** (SIM-025) — preconditions are checked at start against
  authoritative state; nothing re-validates mid-flight (the movement
  system's reactive re-plan is the only in-flight correction, and it is
  movement's own).
- **Idempotent-cancel ergonomics** (movement.hpp) — `cancelMovement` on a
  non-moving character stays the documented successful no-op; the
  executor's checks answer *whether to act*, not *whether the world allows
  it* (SIM-024 §3.4's two-layers note, verbatim).
- **Determinism** — ascending token order everywhere (the SIM-012 rule,
  explicit sort); fixed check orders; ordered `std::map` storage; no RNG;
  no clock reads beyond the world's simulation time; handlers' stamps are
  order-independent (one record per character).
- **World-owned managers by value** (SIM-019's pattern) — `ActionExecutor`
  is a non-copyable value member of `WorldState`; no entt store, no
  entities (SIM-002's scope rule: definitions and records are data).
- **Include rules** — vocabulary headers include only vocabulary
  (`action.hpp`'s reason enums); `events.hpp` includes vocabulary, never
  the reverse; the executor header includes vocabulary and forward-declares
  `WorldState`; `events.hpp`/evaluation-surface/planner includes live in
  the `.cpp` (the `plan_manager.hpp` graph verbatim).
- **Three-place event extension** (SIM-005) — payload struct +
  `kIsAnyEventAlternative` specialisation + `AnyEvent` variant, with the
  catalog-size pins updated in the same change.
- **No assert/trap idiom** — unreachable cases get a benign fallback and a
  comment (the `direction.hpp:60` precedent); fail-closed visits over the
  closed enums.
- **Aggregate asserts** — every new value type carries the house
  `static_assert(std::is_aggregate_v<...>)` family.

## 3. Design

### 3.1 `ActionExecutor` and the in-flight record (D1, D2)

`include/barricade/world/action_executor.hpp` — one header, the
movement.hpp shape (state + operations + the update function):

- **`ActionInstance`** — a plain aggregate (the `ManagedPlan` precedent,
  `is_aggregate` asserted): the action id, the objective id and step index
  being run, the kind (the dispatch-key snapshot), the grounded parameter
  (copy — the step's binding), `startedAt` (a `SimTimePoint` from the
  world's clock), the duration (timed kinds; zero for immediate), and the
  **movement-outcome stamp** for delegated kinds (an arrival flag and,
  where applicable, the `MovementInterruptReason` that ended the movement;
  a plan-replaced marker). Storage keyed by `CharacterId` in an ordered
  `std::map` — one slot per character (D2), deterministic iteration.
- **`class ActionExecutor`** — the world-owned manager
  (`WorldState::executions()`, name flagged): const `find(world,
  character)` (pointer-stable until the record clears — the
  `PlanManager::find` contract mirrored; no mutable form — the record is
  the executor's own state, never consumer-written); `interruptAction`
  (§3.8); the handler-facing stamp entry points used by
  `installActionExecutor`'s subscriptions (internal — the handlers are
  declared with the manager). No ids are issued; the character token is
  the key.
- **`updateActions(WorldState &world)`** — the `SimTask` (§3.3–3.4): the
  ticket's "ActionSystem". Processes every live character in ascending
  token order (explicit sort — the SIM-012 rule); per character, at most
  one transition per turn (start **or** consume **or** clear — never two),
  which keeps per-turn work O(1) per character and the turn's effects
  legible.
- **`installActionExecutor(WorldState &world)`** — the bus-handler
  installer (§3.7, D8): once per world, before first resolve — the
  `installKnowledge` precondition verbatim; simulation.hpp's setup recipe
  grows one line.

`WorldState` grows one value member (the `ObjectiveManager`/`PlanManager`
pattern — value-held, non-copyable, accessor pair). Nothing in the header
includes `events.hpp`, the planner, or `world_state.hpp`.

### 3.2 Which plan a character executes (D3)

Per turn, per character: `ObjectiveManager::findSet` → the **primary**
slot → the objective is `kActive` → `PlanManager::find(objectiveId)` →
the managed plan is `kEngaged` with `currentStep < steps.size()`. That
plan's step at `currentStep` is the character's current step. Everything
else — no primary, suspended, no plan, plan interrupted/failed/completed —
means the character does nothing this turn (§3.4's start pipeline runs
only on a resolved current step). The lookup path is the one SIM-026 §5.1
drew (*"the manager's mutable `find` is the access path SIM-027's executor
uses"*, SIM-019's note) and needs no new API.

Secondaries are **never executed** (D3): the slot semantics are the
ruling — commitment is the permission to pursue. The executor does not
even read secondary plans; the rule is structural, not a filter.

### 3.3 Turn placement and the turn's shape (D4)

`updateActions` is registered second in phase 4, after `updateMovement`:

```
phase 4: 1. updateMovement     — routes consume budgets; arrivals/interruptions published
         2. updateActions      — NEW: start/progress/clear actions against finalized movement
         3. updatePerception   — samples the post-movement world
         4. updateKnowledge    — belief prune
         5. generatePersonalObjectives — proposals commit
phase 5: event resolve — installKnowledge's handler + installActionExecutor's stamps
```

The fairness argument extends verbatim: **movement is final before
execution consumes it**, as it is final before perception samples it. The
executor's own writes cannot leak into the current turn's perception:
door-op effects resolve at completion (≥ 1 s placeholder — never the
starting turn); `startMovement` plans consume from the next turn's budget
(`lastUpdateAt` semantics); `cancelMovement` moves no position. The
executor publishes but never runs handlers (the scheduler's posture), and
is not reentrant.

**SIM-028's revisit point:** when the decision phase (selection → plan →
engage) joins the list, the question "may engage and execution share a
turn?" becomes live. This ticket's placement does not pre-commit the
answer; one-turn-lagged execution (engage this turn, first step next) is
consistent with the one-turn belief lag precedent.

### 3.4 The start pipeline (D5) and the per-turn work list

`updateActions` per character, in fixed order:

1. **Consume** — if a record exists: check the plan's state and the
   record's stamps (§3.8's matrix). Timed kinds: `now − startedAt ≥
   duration` → completion path; else wait. Delegated kinds: the stamp
   decides (arrived → completion; ending reason → interruption/failure);
   no stamp → still running, wait. Plan not `kEngaged` → the
   interruption/policy path.
2. **Clear** — the record's ending is decided: publish the lifecycle
   event (after the state is populated), clear the record, and where the
   step completed, call `advanceStep` (the index input — SIM-026 §5.1);
   where it failed, call `failPlan(kExecutionFailed)` (the failure
   bridge). Order: **lifecycle event first, then the plan-layer call** —
   `ActionCompleted` precedes any `PlanCompleted` from the advance;
   `ActionFailed` precedes `PlanFailed` (cause before effect, the D9
   bridge ordering).
3. **Start** — if no record exists and a current step resolved (§3.2):
   the start pipeline (D5's six checks, satisfaction skip first). A
   character never starts a second action while one is in flight — the
   single slot is structural (D2).

A character with an in-flight action never starts another; a character
with no current plan never starts anything. Per-turn work is O(1) per
character beyond the lookup.

### 3.5 The validation surface (D6)

A small new public surface — proposed `include/barricade/world/
predicate_eval.hpp` (placement flagged):

- `std::optional<Predicate> groundPredicate(PredicateKind, const
  ActionParameter &)` — SIM-024's type-matching rule, made the single
  source. `goap_planner.cpp` adopts it and drops its private copy (the
  `[planner]` suite passing unchanged is the gate — a behaviour-preserving
  move, SIM-026's `plan.hpp` extraction precedent).
- `bool holdsPredicate(const WorldState &, CharacterId agent, const
  Predicate &)` — the **authoritative** evaluation: `kInRoom` from the
  live `CharacterState.room`; `kMoving` from `MovementState.status`;
  `kDoorPassable`/`kDoorBlocked` from the live door's `statusAllowsPassage`
  (the DoorRef addressed through the public `doorStatus` query — the same
  `kGeometryEpsilon` semantics as the planner's private resolution);
  `kAtDoor` from the shared structural rule below; `kKnowsAgent` from the
  acting agent's `KnowledgeBase` (SIM-014's knowledge lens — never
  authoritative state, the planner's D2 rule honoured).
- `bool isDoorOfRoom(const WorldState &, RoomId, const DoorRef &)` — the
  structural door-in-room rule (the door's atomic wall lies in the room's
  boundary ring — the planner's `atDoor` rule, shared so both lenses agree
  by construction).

The authoritative evaluator and the planner's internal `holdsSim` differ
in exactly one way — live state vs `SimState` — and share the two
structural rules (grounding, door-in-room). The planner's `holdsSim` stays
internal (it evaluates simulated state; that is genuinely planner-side).
Fail-closed visits over the closed `Predicate` variant throughout; a
seventh predicate alternative does not compile at the visit sites (the
closed-sum discipline).

### 3.6 The per-kind execution contract (D7)

SIM-024 §3.7's mapping wired as an as-built table — each kind's
**satisfaction check** (D5's first step; skip = `advanceStep`, no action
runs), **start operation**, **completion condition**, and **resolution
points**:

| Kind | Satisfaction (skip if…) | Start operation | Completion | Resolution points | Policy |
|---|---|---|---|---|---|
| `kMove` | agent is already in the destination room | route via navigation (`Environment::findPath`'s edge-returning overload — live door state) → `startMovement` (validate-first, supersede-on-start inherited) | movement ends in arrival (stamp) | `+kMoving` at movement start; `+kInRoom` at arrival (movement's room-flip already does it) | interruptible |
| `kOpenDoor` | door already passable | record + `ActionStarted`; wait out `estimatedDuration` | elapsed ≥ duration → `Environment::openDoor(DoorRef coords)` — `kClosed → kOpen` | door state flips **at completion** | uninterruptible |
| `kCloseDoor` | door already blocked | record + `ActionStarted`; wait out duration | elapsed ≥ duration → `Environment::closeDoor(DoorRef coords)` — `kOpen → kClosed` | door state flips **at completion** | uninterruptible |
| `kWait` | **never** (no effects to check — the step's content is its duration) | record + `ActionStarted`; wait out duration | elapsed ≥ duration | none — the timing sink | interruptible |
| `kFollow` | agent already in the target's **known** room (the belief at grounding) | route to the known room → `startMovement` (D12: minimal tracking) | movement ends in arrival (stamp) | `+kMoving` at start | interruptible |
| `kStop` | agent not moving (`−kMoving` already true) | `cancelMovement` — start and complete within one update (duration 0) | immediate | `−kMoving` at cancellation | interruptible |

Notes that ride with the table:

- **Door addressing**: the step's `DoorRef` carries `(room, edgeIndex, t)`
  — exactly the coordinate-addressed form of `Environment::openDoor`/
  `closeDoor`/`doorStatus`. No private access is needed; SIM-024/025's
  "resolve via `Environment::findDoor`" is honoured through the public
  coordinate API (whose lookup shares the `kGeometryEpsilon` semantics).
- **The broken-door edge lands here** (SIM-024 §3.3, actions.md): a broken
  door is passable, so `kCloseDoor`'s preconditions hold at start — but
  `closeDoor`'s validate-once transition (`kOpen → kClosed` only) rejects
  it: the action fails at its resolution point with
  `kDoorTransitionRejected`. Planner-coarse, executor-precise, recorded
  and accepted.
- **`kStop`'s event trio**: `ActionStarted` → `MovementInterrupted
  {kCancelled}` (from `cancelMovement` itself) → `ActionCompleted`, in
  queue order — the movement event records the mechanism, the action
  events record the pursuit.
- **Route selection is caller-side** (movement.hpp R5): the executor runs
  navigation's query at execution under the live door state; SIM-012 R5's
  edge reproduction applies to the route it hands over, and the route's
  validity is `startMovement`'s documented validation — not redefined.
- **Effects are never written to a store**: every resolution point above
  is a mapped operation (`startMovement`, a door transition,
  `cancelMovement`) or an existing system's own work (movement's room
  flip). The executor keeps derived truth in sync and adds no predicate
  state (D7's structural ruling).

### 3.7 Movement-outcome detection (D8)

`installActionExecutor(world)` subscribes three events; the handlers are
thin — they find the character's record (by character token for the
movement events, by objective token for `PlanReplanned`) and stamp it;
all judgement stays in `updateActions`:

- `MovementCompleted{character}` → stamp **arrived** (delegated records
  only; a record for a non-delegated kind, or no record, is ignored —
  e.g. an order-driven movement's arrival while a `kWait` runs).
- `MovementInterrupted{character, reason}` → stamp the **reason**
  (delegated records only). `kStop`'s own `cancelMovement` event finds no
  record (the record cleared in the same turn's phase 4, before phase 5's
  resolve) — correctly ignored.
- `PlanReplanned{objective, …}` → stamp **plan-replaced** on the record
  whose objective matches (the old plan is gone; `engage`-over-existing
  publishes the same event — SIM-026 D8's "every replacement is recorded,
  whoever initiated it").

`updateActions` consumes the stamps on the next turn (§3.4's matrix). The
one-turn visibility lag is deterministic (same setup + operation journal →
same stream) and documented; the alternative polling-arrival hybrid is
flagged in D8.

### 3.8 The interruption / cancellation / failure matrix (D9)

The spec is the table — every row is a test (§6):

| Circumstance | Action ending | Plan effect |
|---|---|---|
| Plan interrupted; action **interruptible** (wait, move, follow, stop) | stops at the next update → `ActionInterrupted{kPlanInterrupted}`; record cleared; delegated movement **not cancelled** (runs to its natural end — its arrival stamp finds no record and is ignored) | stays `kInterrupted`, index preserved |
| Plan interrupted; action **uninterruptible** (door op) | **runs to completion** → `ActionCompleted`; record cleared; index **not** advanced (`advanceStep` guards to `kEngaged`) | unchanged until resume — §3.9's reconciliation handles it |
| Caller calls `interruptAction(world, character)` | honours `ActionInterruptionPolicy`: `kUninterruptible` → `kWrongPolicy`, nothing happens; else → `ActionInterrupted{kExplicit}`, record cleared; delegated movement not cancelled (same ruling) | caller's composition (SIM-028) — the executor makes no plan call |
| Delegated movement ends: stamp `kNoRoute` / `kPathInvalid` | `ActionFailed{kMovementInterrupted}` + `failPlan(kExecutionFailed)` — the character gave up; the sequence is broken | the differential runs (SIM-026 D9): transient ends via `kPlanFailed`, persistent survives |
| Delegated movement ends: stamp `kCancelled` / `kSuperseded` (external takeover — an order's `startMovement`) | `ActionInterrupted{kCancelled}`; record cleared | **untouched** — the plan is not at fault; the superseding caller composes the objective-level response (SIM-028) |
| Plan replaced under execution (`PlanReplanned` stamp) | interruptible → `ActionInterrupted{kPlanReplaced}`, record cleared; uninterruptible → runs to completion, then the record clears **without advancing** (the plan the step belonged to is gone) | the new plan is the pursuit from here |
| Objective ended / owner dead while a record exists (holding invisible) | record cleared → `ActionInterrupted{kObjectiveEnded}` — reasoned removal, no silent sweep | the plan's discard is the caller's composition (SIM-028: *"the objective's terminal event is the plan's discard record"*) |

`interruptAction`'s result enum: `kInterrupted` / `kUnknownCharacter` /
`kNoAction` / `kWrongPolicy` — the fixed check order (character → record →
policy), success-first, rejections change nothing and publish nothing.

**The flagged sub-decision** (D9): interrupting or cancelling a
movement-delegated action does **not** cancel the physical movement.
Cancelling would require knowing the movement belongs to the action —
nothing on `MovementState` says which action started it, and an
order-driven movement must not be collateral damage. The alternative
(a movement-ownership token — an additive `MovementState` field or an
`ActionInstanceId` binding, §3.16's recipe) is recorded; the satisfaction
skip already handles the "arrived while interrupted" case, so the
no-cancel ruling is sound for M2 and flagged for gameplay review.

**The external-takeover edge, recorded:** after an external takeover, the
plan stays engaged at the unfinished step; on the next eligible turn the
start pipeline runs again and the action restarts (its `startMovement`
supersedes the external movement — the plan's pursuit wins). Callers that
supersede deliberately are expected to compose the plan-level response
(suspend/interrupt/discard) — that composition is SIM-028's, and after
SIM-028 the order channel stops prescribing low-level movement at all
(*"creates or modifies intentions rather than prescribing a sequence of
low-level actions"*). The restart behaviour is deterministic and pinned
(§6 test 11).

### 3.9 Resume reconciliation (D10)

No special resume logic exists — the start pipeline's satisfaction check
**is** the reconciliation. An uninterruptible door op that completed while
the plan was interrupted leaves the door passable; on resume, the current
step's check (`kOpenDoor`: door already passable?) sees the goal state
already true → skip → `advanceStep` → the plan proceeds from the next
step. The pathological alternative — re-running an open-door whose
precondition `kDoorBlocked` now fails, failing the plan *after achieving
its goal* — is structurally excluded. The same mechanism covers every
"the world moved under the plan" case at every start, not only resume
(the destination room reached early; movement already ended for a stop
step; a door opened by someone else).

### 3.10 Replanning under execution

Covered by the matrix (D9): the `PlanReplanned` stamp stops interruptible
actions and lets uninterruptible ones finish without advancing. The
**composition rule** this proposal recommends to SIM-028: prefer not to
replan while an action is in flight (the reconsideration policy has the
record at hand); the executor's guard is the safety net, not the policy.

### 3.11 The time model (D11)

Fixed-step consumption, answering plan §7's question 2: the fixed-step
turn (SIM-016) is the timing backbone; timed actions consume elapsed
simulation time (`now − startedAt ≥ duration`, the world's clock) exactly
as movement consumes its per-turn budget; delegated actions inherit
movement's time model wholesale. A step without time advancement completes
nothing with a non-zero duration (movement's precedent verbatim); `kStop`
(duration 0) starts and completes within one update. No new timing
machinery; no event-driven duration resolution; the decision is one
subtraction deep and stays reversible. Plan §7 asked for evidence before
deciding — this ticket is the evidence.

### 3.12 Progress and the done-judgement (D13)

The executor writes the objective's `progress` through the sanctioned
mutable `find` (SIM-018 D8's reserved consumer; the manager adds no
mutator): `consumedSteps / totalSteps`, written when a step is consumed
(completed **or** skipped — the index moved, the pursuit advanced) and
`1.0` on plan completion; an empty plan's engage writes `1.0` (the goal
was already true — done by judgement, nothing pursued). Writes go through
`ObjectiveManager::find`'s mutable form only; id/owner/status/slot/
priority are never touched (the contract, objective_manager.hpp verbatim).

**Reaching 1.0 auto-completes nothing** (SIM-018's rule): the done-
judgement is minted at the plan layer (`advanceStep`/`completePlan` →
`PlanCompleted`), and the objective-layer report (`completeObjective`)
composes one level up (SIM-028 — D13's flagged reading of objectives.md's
*"completeObjective is its explicit report"*).

### 3.13 Events

| Event | Payload | When | Status |
|---|---|---|---|
| `ActionStarted` | `{ActionId action; CharacterId actor;}` — SIM-005's, verbatim | after the record exists (state populated first) | **first publication** |
| `ActionCompleted` | `{ActionId action; CharacterId actor;}` — verbatim | after the record clears; **before** any `PlanCompleted` from the advance | **first publication** |
| `ActionInterrupted` | `{ActionId action; CharacterId actor; ActionInterruptReason reason;}` | after the record clears | **new** |
| `ActionFailed` | `{ActionId action; CharacterId actor; ActionFailureReason reason;}` | after the record clears; **before** `failPlan`'s `PlanFailed` | **new** |

The reason enums live in **`action.hpp`** — the vocabulary home, appended
to only (the `MovementInterruptReason`-in-`movement.hpp` precedent;
`events.hpp` includes vocabulary, never the reverse):

- `ActionInterruptReason { kExplicit, kPlanInterrupted, kPlanReplaced,
  kCancelled, kObjectiveEnded }` — who ended the pursuit of the action.
- `ActionFailureReason { kPreconditionFailed, kNoRoute,
  kDoorTransitionRejected, kMovementInterrupted }` — why the action could
  not run or did not succeed. (`kMovementInterrupted` covers both
  give-up reasons — `kNoRoute`/`kPathInvalid` — the movement event carries
  the sub-reason; SIM-029 reads both, no string parsing, ever.)

Both new events follow the three-place rule: payload struct +
`kIsAnyEventAlternative` specialisation + `AnyEvent` variant (catalog
**24 → 26**; the size pins update in the same change). `EventRecorder`
picks the new types up automatically (the fold over the variant).

### 3.14 Determinism

- Ascending token order for per-character processing (explicit sort — the
  SIM-012 rule, never entt's create/destroy-dependent iteration).
- Fixed check orders everywhere (start pipeline, matrix, `interruptAction`)
  — first failure wins; the same bad input always reports the same value.
- Ordered `std::map` storage (records by `CharacterId`); no unordered
  containers in any decision path.
- No RNG; no clock reads beyond the world's simulation time (`startedAt`
  is a `SimTimePoint`; duration comparisons are exact).
- Handler stamps are order-independent (one record per character; the
  movement events' own order is `updateMovement`'s token order).
- The one-turn visibility lag is uniform and deterministic: the same
  setup plus the same operation journal yields identical state and an
  identical event stream.
- No new float arithmetic (route costs are read-only inputs; durations are
  `SimDuration`).

### 3.15 Guarantees

- **Single slot** — at most one in-flight action per character,
  structural (the record is the slot).
- **Rejections change nothing and publish nothing** — `interruptAction`'s
  `kUnknownCharacter`/`kNoAction`/`kWrongPolicy`; a failed start leaves no
  record.
- **Validate-once** — no mid-flight re-validation; the movement system's
  reactive re-plan is the only in-flight correction.
- **Uninterruptible actions always run to completion** — the policy is
  structural (no code path stops a begun door op, plan interruption or
  not).
- **Dead-owner invisibility** — records for dead characters clear through
  the reasoned path (`kObjectiveEnded`), never silently.
- **Reasoned removal** — every record ending publishes a lifecycle event;
  there is no reason-less cleanup (the plan manager's rule, extended).
- **The executor never transitions objective status** — only the
  sanctioned `progress` writes (D13); objective endings are the caller's
  composition (the failure bridge's abandon runs inside `failPlan`,
  SIM-026 D9's).
- **The executor never self-invokes policy** — no auto-replan, no
  auto-suspend, no auto-restart of non-primary pursuits; `interruptAction`
  is caller-driven.
- **Publish order is fixed** — lifecycle event before the plan-layer call
  (cause before effect); `ActionStarted` after the record exists.

### 3.16 Extensibility: the recipes this design leaves open

- **A new `ActionKind`**: `action.hpp`'s completeness asserts already
  fail the build at the add site; the executor's dispatch grows as a
  per-kind table checked by a generative fold over `kAllActionKinds` (a
  kind without a handler does not compile — the triangle pattern applied
  to dispatch).
- **`ActionInstanceId`**: the append-only `ids.hpp` recipe (SIM-024 D1),
  when multi-action characters ever arrive.
- **Movement ownership**: an additive `MovementState` field or an
  instance-id binding, if gameplay review wants interruption to physically
  stop delegated movement (D9's flagged alternative).
- **Threat execution** (SIM-039/043): character-scoped today (movement's
  scope rule); the machinery generalises by keying on `EntityId` —
  movement.hpp's note that the legs/crossings machinery carries no
  character-specific data applies to the executor's dispatch too.
- **Resource actions** (SIM-032/051/052/055/056): resource predicates slot
  into D6's evaluation surface and the declaration tables with no executor
  change (SIM-024 D7's folding, inherited).
- **New failure/interruption reasons**: the enums are append-only; the
  three-place rule governs any new event.
- **Finer time model** (plan §7's other option): durations are consumed
  by one subtraction; an event-driven resolution would replace the
  consumption check, not the record.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/action_executor.hpp` | **new** — `ActionInstance`, `ActionInterruptResult`, `class ActionExecutor`, `updateActions`, `installActionExecutor`; full doxygen in the house shape |
| `src/world/action_executor.cpp` | **new** — dispatch, the start pipeline, the matrix, event publication, the bus handlers |
| `include/barricade/world/predicate_eval.hpp` / `src/world/predicate_eval.cpp` | **new** (name flagged, D6) — `groundPredicate`, `holdsPredicate`, `isDoorOfRoom`; `goap_planner.cpp` adopts `groundPredicate` (drops its private copy — behaviour-preserving) |
| `include/barricade/world/action.hpp` | append `ActionInterruptReason`, `ActionFailureReason` (vocabulary; append-only) |
| `include/barricade/world/events.hpp` | `ActionInterrupted`, `ActionFailed` payloads + the two trait specialisations + the `AnyEvent` variants (24 → 26) |
| `include/barricade/world/world_state.hpp` / `src/world/world_state.cpp` | `ActionExecutor` value member + `executions()` accessor pair (name flagged, D1) |
| `include/barricade/world/simulation.hpp` / `src/world/simulation.cpp` | `updateActions` registered second in phase 4; the file's order/fairness docs updated |
| `tests/test_action_execution.cpp` + root `CMakeLists.txt` + `tests/CMakeLists.txt` | **new** suite (§6) |
| `tests/test_objective_selection.cpp` | the catalog-size pin 24 → 26 |
| `tests/test_event_bus.cpp` / `test_movement.cpp` / `test_orders.cpp` / `test_simulation.cpp` | checked: the `"Other"` fallbacks absorb the new catalog alternatives; no change expected (verified at implementation time) |
| `docs/systems/action-execution.md` | **new** — the system doc (the lifecycle table, the matrix, the per-kind contract) |
| `docs/systems/actions.md` | the "deliberately absent" section's executor clause discharged; cross-references to the new doc |
| `docs/systems/event-system.md` | the catalog list + the `ActionStarted`/`ActionCompleted` consumer notes (declared-but-unpublished → published) |
| `docs/systems/planning.md` | the executor-responsibility notes (lines naming SIM-027) brought current |
| `docs/systems/turn-resolution.md` | the canonical order gains `updateActions`; the fairness argument extended |
| `CONTEXT.md` | the two term entries (§4.1) |

### 4.1 `CONTEXT.md`

Two entries under **Actions** (the section's existing deferrals name this
ticket's vocabulary):

- **Action execution**: the running of a planned action over simulation
  time — the executor (SIM-027) validates preconditions against
  authoritative state at step start, runs the kind's mapped operation,
  tracks progress and duration, and applies effects at the recorded
  resolution points. Distinct from plan management (SIM-026 guards the
  sequence) and from the movement system (which runs routes): execution is
  the layer that turns plan steps into world operations, one action at a
  time per character.
- **Action instance**: one action being run by one character — the
  executor's in-flight record (action, objective, step index, start time,
  duration or delegation). One instance per character at a time; it ends
  through completion, interruption or failure, and every ending is a
  published lifecycle event carrying a closed reason (reasoned removal —
  no silent cleanup).

### 4.2 New API surface at a glance

```cpp
// action.hpp (appended)
enum class ActionInterruptReason { kExplicit, kPlanInterrupted,
                                   kPlanReplaced, kCancelled,
                                   kObjectiveEnded };
enum class ActionFailureReason { kPreconditionFailed, kNoRoute,
                                 kDoorTransitionRejected,
                                 kMovementInterrupted };

// predicate_eval.hpp (new — D6)
std::optional<Predicate> groundPredicate(PredicateKind, const ActionParameter &);
bool holdsPredicate(const WorldState &, CharacterId, const Predicate &);
bool isDoorOfRoom(const WorldState &, RoomId, const DoorRef &);

// action_executor.hpp (new)
struct ActionInstance { /* aggregate — §3.1 */ };
enum class ActionInterruptResult { kInterrupted, kUnknownCharacter,
                                   kNoAction, kWrongPolicy };
class ActionExecutor {
  const ActionInstance *find(const WorldState &, CharacterId) const noexcept;
  ActionInterruptResult interruptAction(WorldState &, CharacterId);
  // + the handler-facing stamp entry points (internal)
};
void updateActions(WorldState &world);            // the ActionSystem (SimTask)
void installActionExecutor(WorldState &world);    // once per world, before first resolve

// events.hpp (new payloads)
struct ActionInterrupted { ActionId action; CharacterId actor;
                           ActionInterruptReason reason; };
struct ActionFailed      { ActionId action; CharacterId actor;
                           ActionFailureReason reason; };

// world_state.hpp
ActionExecutor &executions() noexcept;            // name flagged (D1)
const ActionExecutor &executions() const noexcept;
```

## 5. Resolved questions

- **Why a manager and not an entt component?** The ticket names
  `ActionExecutor`; the manager is the house shape for named owners
  (`ObjectiveManager`, `PlanManager`), gives dispatch and validation one
  home beside the registry, and avoids an always-attached/never-detached
  component for state that only exists while a plan is pursued. The
  component alternative is recorded in D1.
- **Why no `ActionInstanceId`?** One slot per character (D2) makes
  `(ActionId, CharacterId)` unambiguous — SIM-005's declared payload needs
  no adjustment. SIM-024 D1's "if it is ever needed" is answered: not
  needed; the recipe stays open (§3.16).
- **Why fail the plan on start-validation failure instead of retrying or
  waiting?** The world changed under the plan and the sequence broke —
  that is the honest signal (SIM-025 §5.1: *"validate and reject at start
  if the world changed under the plan"*). Retries would hide the break;
  the reconsideration policy (replan/abandon) is SIM-028's, and it needs
  the failure signal to act on — `failPlan(kExecutionFailed)` is exactly
  the signal SIM-026 reserved.
- **Why share the planner's grounding/lens rules instead of re-deriving?**
  Two sources of truth for the `kAtDoor` wall-in-ring rule or the grounding
  binding mean plans that systematically pass planning and fail at start.
  SIM-025 §3.2 reserved the first-consumer exposure for precisely this
  consumer; D6 spends it (the `groundPredicate` move is behaviour-
  preserving — the `[planner]` suite is the gate).
- **Why bus subscription for movement outcomes (vs polling or an ownership
  field)?** The plan bridge depends on the *reason* (give-up → failure;
  external takeover → interruption); polling is reason-blind and forces
  either silent restart or fail-everything. The `installKnowledge`
  precedent makes the subscription shape house-standard; the one-turn lag
  is deterministic and documented. The ownership-field alternative mutates
  a shipped entt component through the `startMovement` path both channels
  share — rejected.
- **Why doesn't interruption cancel delegated movement?** Cancellation
  would need a movement-ownership token (nothing on `MovementState` says
  which action started it; order-driven movement must not be collateral).
  The satisfaction skip already handles "arrived while interrupted"; the
  ownership-token recipe is recorded (D9, §3.16) and the choice flagged
  for gameplay review.
- **Why satisfaction-skip before preconditions?** The step's *goal state*
  is what the plan cares about; if it already holds, the step is done —
  running it again would either fail pointlessly (preconditions changed)
  or duplicate work. It also makes resume reconciliation (§3.9) fall out
  of the normal start path instead of needing special logic. `kWait` never
  skips (its content is its duration — an empty effect set is vacuously
  satisfied, which is exactly why the check is per-kind, not generic).
- **Why answer plan §7's question 2 now?** SIM-024 left the resolution
  model to this ticket; the fixed-step turn is the shipped timing backbone,
  and duration consumption by subtraction is the only model consistent
  with it. The answer is flagged (D11) and cheaply reversible.
- **Why is follow minimal?** SIM-024 called it provisional and dated
  re-plan-on-target-movement to "SIM-027/028"; the tracking policy's owner
  is SIM-028's decision loop (*"define when agents reconsider decisions"*),
  which does not exist yet. D12 records the deferral — the ticket's ACs
  are all satisfied by minimal follow.
- **Why doesn't the executor call `completeObjective`?** SIM-026's
  composition posture (*"the manager reports plan facts, never objective
  facts"*) extends to the executor; SIM-028's ACs own the ending. D13
  flags the divergence from objectives.md's literal reading for explicit
  review rather than applying it silently.
- **Why primary-only execution?** The slot semantics are the ruling:
  `kPrimary` is *"the committed objective the agent pursues"*; executing a
  secondary would bypass SIM-023's selection decision (D3).
- **Does this ticket amend the ticket text?** No — the shipped scope
  tracks the ticket text exactly. Two interpretive notes: *"Implement
  `ActionExecutor` and `ActionSystem`"* lands as the manager + the
  `updateActions` `SimTask` (movement.hpp's precedent for naming a
  system); *"Apply effects at the defined resolution point"* is discharged
  through the mapped operations at the recorded instants (there is no
  predicate store to write to — SIM-024's rule).

### 5.1 Notes for downstream tickets

- **SIM-028 (integration):** the composition is engage (SIM-026) →
  execution runs from here (the executor finds the work; no hand-off call
  is needed). When to reconsider decisions is your policy: the executor
  reports (`ActionFailed` → `PlanFailed` → the differential) and never
  self-triggers. Prefer not to replan while an action is in flight; the
  executor's `kPlanReplaced` guard is the safety net, not the policy.
  Compose `completeObjective` from the done-judgement (D13) and
  `discardPlan` on objective termination (SIM-026 D8). The order
  interpreter's rewiring (*"creates or modifies intentions rather than
  prescribing low-level actions"*) retires the external-takeover edge
  (§3.8). The decision phase's placement relative to `updateActions` is
  yours to settle (D4's revisit point).
- **SIM-029 (decision diagnostics):** every lifecycle fact is a published
  event with closed structured keys — `ActionStarted`/`Completed`/
  `Interrupted`/`Failed`; the reason enums are append-only, no string
  parsing, ever. "Why did the action fail" reads the `ActionFailed` reason
  plus the movement event's sub-reason; "why did the objective die" reads
  `ActionFailed` → `PlanFailed` → (`ObjectiveAbandoned{kPlanFailed}`,
  transient only). `ActionInstance.startedAt` and the progress field are
  record material.
- **SIM-032/051/052/053/055/056 (resources, items, interactions):** new
  action kinds slot into the dispatch table with the generative fold as
  the build gate; resource predicates slot into D6's evaluation surface
  and the declaration tables with no executor change (SIM-024 D7's
  folding).
- **SIM-039/043 (threats):** the executor is character-scoped today
  (movement's scope rule); the dispatch machinery generalises by keying on
  `EntityId` — no design change expected.
- **SIM-066 (replay):** action events are deterministic (same setup +
  journal → same stream); `ActionInstance.startedAt` is simulation time;
  the one-turn outcome lag is uniform, so a replayed journal reproduces it.
- **SIM-068 (simulation invariant checks):** the assumptions recorded
  here are its territory — one in-flight action per character (structural,
  but the record is the only witness), one engaged plan per agent (caller
  discipline — D3), the progress-write contract (mutable `find`, consumer-
  owned field only), and the out-of-contract cases §3.8's matrix excludes.
- **The blueprint editor:** a Decision-view "Run" stage can read the
  lifecycle events and the `ActionInstance` record for execution
  readouts — but acting on a committed decision was the editor's recorded
  non-goal until SIM-028; this ticket mints the facts, SIM-028 mints the
  loop.

## 6. Verification

Gates (the house suite): `clang++-19`, Makefiles; new headers strict-clean
under `-std=c++20 -Wall -Wextra -Werror`; the full suite green; the
`[planner]` suite passing **unchanged** (the `groundPredicate` move is
behaviour-preserving); `[action]`, `[plan-manager]`, `[movement]`
regressions green; ctest 1/1; the ASan/UBSan preset clean on the full
suite.

`tests/test_action_execution.cpp`, tagged `[action-execution]`,
`TEST_CASE`s prefixed `"ActionExecution: …"`, system-tier (real
`WorldState`s with compiled blueprints, real `KnowledgeBase`s where the
lens is consulted, `EventRecorder` capture, manual scheduler steps — the
`test_plan_manager.cpp` style). The cases, each pinning a matrix row or a
contract:

1. **Lifecycle order (timed kinds)** — `kWait`/`kOpenDoor`: `ActionStarted`
   at commit; nothing completes before elapsed ≥ duration; `ActionCompleted`
   at the resolution instant; payloads correct; the door state flips only
   at completion (resolution points).
2. **Preconditions at start** — `kCloseDoor` on a locked door (precondition
   `kDoorPassable` fails): `ActionFailed{kPreconditionFailed}` +
   `PlanFailed(kExecutionFailed)`; no state change from the action itself.
3. **Satisfaction skip** — `kOpenDoor` on an already-passable door,
   `kStop` while not moving, `kMove` to the room the agent already occupies:
   the step is consumed by `advanceStep` with **no** action events; the
   plan proceeds.
4. **The broken-door edge** — `kCloseDoor` on a broken door: preconditions
   hold at start (passable), the validated transition rejects at completion
   → `ActionFailed{kDoorTransitionRejected}` + plan failure (SIM-024 §3.3
   recorded and enforced).
5. **`kMove` end-to-end** — route selection under live door state;
   `MovementState` `kMoving` at start (`+kMoving` resolution point);
   arrival → `ActionCompleted` → `advanceStep` → plan `kCompleted`;
   `+kInRoom` at arrival (the room flip); the `ActionCompleted`-before-
   `PlanCompleted` order.
6. **Multi-step through a closed door** — a two-step plan (open-door +
   move): the door opens at its completion, the move crosses untouched
   (the movement system's door rule), the plan completes — the executor-
   level version of SIM-028's AC scenario.
7. **`kStop`** — instantaneous start+complete; the event trio in queue
   order (`ActionStarted` → `MovementInterrupted{kCancelled}` →
   `ActionCompleted`); the plan advances.
8. **`kFollow`** — routes to the target's known room and moves; unknown
   target → `ActionFailed{kPreconditionFailed}` (`kKnowsAgent` fails).
9. **The interruption matrix** — plan interrupted mid-`kWait`:
   `ActionInterrupted{kPlanInterrupted}`; uninterruptible door op under an
   interrupted plan runs to completion (`ActionCompleted`, index unchanged);
   resume → satisfaction skip → the plan proceeds to completion (D10).
10. **The failure bridge** — transient objective: `ActionFailed` →
    `PlanFailed` → `ObjectiveAbandoned{kPlanFailed}` in that order (the
    differential, SIM-026 D9); persistent objective: survives `kFailed`,
    plan reconsiderable by replan.
11. **External takeover** — an order's `startMovement` supersedes a
    running `kMove` → `ActionInterrupted{kCancelled}`, plan untouched; the
    restart behaviour is deterministic (§3.8's recorded edge).
12. **Objective ends mid-execution** — abandon the objective while a
    `kWait` runs → record cleared, `ActionInterrupted{kObjectiveEnded}`;
    no plan-layer event (discard is the caller's).
13. **Replan under execution** — `replan` mid-`kMove` →
    `ActionInterrupted{kPlanReplaced}`; the uninterruptible variant: the
    door op completes, the record clears without advancing.
14. **Progress writes (D13)** — `progress` advances with consumed steps
    (completed or skipped); `1.0` on completion; reaching 1.0 auto-
    completes nothing (the objective's status is untouched).
15. **Determinism** — identical setup + operation journal → identical
    state and identical event stream (the house pin).

Plus the catalog pin: `tests/test_objective_selection.cpp`'s
`AnyEvent`-size assert 24 → 26 (the three-place rule's bookkeeping).

## 7. Implementation record

Shipped as designed: the manager and the in-flight record (D1, D2), the
primary-slot-only pursuit (D3), the turn placement and the one-transition
shape (D4), the start pipeline's fixed check order (D5), the shared
validation surface (D6), the per-kind contract wired from SIM-024 §3.7
(D7), the movement-outcome stamps (D8), the interruption / cancellation /
failure matrix (D9), the satisfaction-skip resume reconciliation (D10), the
time model (D11), minimal follow (D12) and the sanctioned progress writes
(D13) are all §3's. The `groundPredicate` move is behaviour-preserving (the
`[planner]` suite passes unchanged — the gate D6 set). Two recorded test
adaptations in §7.2 — each forced by the proposal's own text meeting the
satisfaction table. Review round dispositioned in §7.3.

### 7.1 Files

- `include/barricade/world/action_executor.hpp` — new: `ActionInstance`
  (aggregate, `is_aggregate` / `is_trivially_copyable` asserted),
  `ActionInterruptResult`, `class ActionExecutor` (four special members
  deleted, default ctor restored; `find` + `interruptAction` public; the
  stamp entry points and the transition machinery private), `updateActions`,
  `installActionExecutor`. `WorldState` forward-declared; includes no
  `events.hpp`, no planner, no `world_state.hpp`.
- `src/world/action_executor.cpp` — new: the dispatch, the start pipeline,
  the per-kind completion/failure logic, the event publication, the three
  bus handlers (`installActionExecutor`), and the anonymous-namespace
  read-side helpers (`liveCharacters`, `isDelegatedKind`, `policyOf`,
  `resolveCurrentStep`, `isSatisfied`, `computeRoute`,
  `writeProgressFromPlan`).
- `include/barricade/world/predicate_eval.hpp` / `src/world/predicate_eval.cpp`
  — new (D6, name flagged): `groundPredicate`, `holdsPredicate`,
  `isDoorOfRoom`. The planner's grounding rule made the single source; the
  authoritative evaluator (live state) and the structural door-in-room rule
  shared with the planner's lens.
- `src/world/goap_planner.cpp` — amended: adopts `groundPredicate` (the
  private detail-namespace copy is gone) and `isDoorOfRoom` (the planner's
  private `atDoor` rule). Behaviour-preserving — the `[planner]` suite
  passes unchanged.
- `include/barricade/world/action.hpp` — appended `ActionInterruptReason`
  and `ActionFailureReason` (the closed keys on `ActionInterrupted` /
  `ActionFailed`; the vocabulary home keeps the event catalog's include
  graph one-way); the `ActionStarted` / `ActionCompleted` doxygen note
  updated (declared-but-unpublished → published by SIM-027).
- `include/barricade/world/events.hpp` — `ActionInterrupted`, `ActionFailed`
  payloads + the two `kIsAnyEventAlternative` specialisations + the
  `AnyEvent` arms (the three-place change; catalog 24 → 26); includes
  `action.hpp` (the reason enums' home).
- `include/barricade/world/world_state.hpp` + `src/world/world_state.cpp`
  — `ActionExecutor executions_` value member (after `plans_`) +
  `executions()` accessor pair (const + non-const) + the ownership-doc
  bullet.
- `include/barricade/world/simulation.hpp` + `src/world/simulation.cpp` —
  `updateActions` registered second in phase 4 (after `updateMovement`,
  before `updatePerception`); the canonical-order and fairness docs updated
  (the file's order comment and `simulation.hpp`'s header doc).
- `CMakeLists.txt` (root) — two lines: `src/world/action_executor.cpp` and
  `src/world/predicate_eval.cpp` in the explicit source list.
- `tests/test_action_execution.cpp` — new: the `[action-execution]` suite
  (the §6 areas plus the §7.3 review-round pins, `TEST_CASE`s prefixed
  `"ActionExecution: …"`).
- `tests/CMakeLists.txt` — one line (the suite source).
- `tests/test_objective_selection.cpp` — the catalog-count `static_assert`
  bumped 24 → 26 (mechanically forced by the three-place change).
- `docs/systems/action-execution.md` — new: the system doc (the idea, the
  executor and the record, the system, the start pipeline, the per-kind
  contract, movement-outcome detection, the matrix, resume reconciliation,
  progress, the events, the validation surface, determinism, the absent
  list).
- `docs/systems/actions.md` — the "deliberately absent" executor clause
  discharged; the `ActionStarted` / `ActionCompleted` "declared-but-
  unpublished" note closed; cross-references to the new doc.
- `docs/systems/event-system.md` — the action lifecycle payloads join the
  catalog listing; the `ActionStarted` / `ActionCompleted` consumer note
  records the publication.
- `docs/systems/planning.md` — the executor-responsibility notes (the
  `PlanManager` "storage and rules only" line, the "no execution" absence
  note) brought current with cross-references.
- `docs/systems/turn-resolution.md` — the canonical order gains
  `updateActions` (five systems); the fairness argument extended (point 6);
  the boundaries note records the landing.
- `CONTEXT.md` — the **Action execution** and **Action instance** entries
  (§4.1's drafts).
- Proposal — this document + §7.

No other shipped header is amended. `movement.hpp`, `environment.hpp`,
`objective_manager.hpp`, `plan.hpp`, `plan_manager.hpp` are consumed as
shipped; the `action.hpp`, `events.hpp`, `goap_planner.cpp`,
`simulation.hpp`, `world_state.hpp` amendments are additive or
behaviour-preserving (the `goap_planner.cpp` change pinned by the
`[planner]` suite passing unchanged).

### 7.2 Deviations from the proposal text

1. **§6 test 2 (preconditions at start) adapted to a genuine failure.** The
   proposal's example — "`kCloseDoor` on a locked door (precondition
   `kDoorPassable` fails)" — meets D7's satisfaction table, which skips
   `kCloseDoor` when the door is *already blocked* (a locked door is
   blocked), so the step would be consumed by `advanceStep` and the
   precondition never reached. (A locked door is unreachable in M2 anyway —
   no lock operation exists.) The door-state precondition is guarded by the
   satisfaction skip for both door kinds, so the precondition that genuinely
   fails at start is `kAtDoor` (the agent is not at the door). The test now
   drives `kOpenDoor` on a door in another room (`kAtDoor` fails) →
   `ActionFailed{kPreconditionFailed}` + `PlanFailed`, the contract the
   clause is about. The implementation follows D7's table (the authoritative
   per-kind contract); the test example was the inconsistency.
2. **§6 test 10 (the failure bridge) uses the same genuine failure.** The
   failing step is `kOpenDoor` on a far door (`kAtDoor` fails) for both the
   transient and the persistent case; `kCloseDoor` on a closed door would be
   satisfaction-skipped, not failed. The persistence differential (the
   clause's actual subject) is unchanged: transient → abandoned via
   `kPlanFailed`, persistent → survives `kFailed`.
3. **The broken-door test seam is a documented `const_cast`.** M2 has no
   break-door operation and `Environment` exposes no public mutable door
   accessor (the runtime status is mutated only by the open/close
   transitions), so `tests/test_action_execution.cpp`'s `setDoorStatus`
   helper sets the live status through the read-only view (the `DoorRuntime`
   objects are non-const underneath, so the cast is sound; every reader
   observes the new status). The broken-door edge — a contract the executor
   must enforce (SIM-024 §3.3) — is otherwise untestable until lock/break
   mechanics arrive.
4. **D5's start-pipeline gate order: the registry lookup runs first.** The
   proposal's D5 enumerated the start pipeline's gates (satisfaction skip,
   preconditions, route, start) without fixing where the action-kind registry
   lookup sits. Satisfaction is not evaluable without the registry — the step's
   goal predicate comes from the kind's definition — so the implementable order
   resolves the registry first, then satisfaction, preconditions and route.
   `startNext` ships in that order; the code records why (the D5 numbering
   deviation).
5. **D8/D9's movement-outcome stamps refined to first-stamp-wins.** The
   proposal's stamps (D8) did not address two terminals landing on one record
   in the same resolve window. The review round found the collision — a
   supersede plus a same-window arrival could otherwise complete the step on a
   false fact — and the shipped stamps are now mutually exclusive, first stamp
   winning (§7.3; `action-execution.md`).
6. **D9's no-ownership ruling carries a recorded limitation.** A movement stamp
   is not tied to the movement that produced it (D9; §3.16's ownership token
   deferred), so a restarted delegated action's own `startMovement` supersedes
   the prior movement and the `kSuperseded` stamp lands on the record the same
   start created — churning the action until arrival. Self-limiting (the
   satisfaction skip completes the step; §7.3's restart test pins the outcome);
   recorded in `action-execution.md`, the ownership token is the deferred clean
   fix.

### 7.3 Review round

Two independent passes over the shipped code — a line-by-line code review and
an adversarial bug hunt, run as sub-agents and reconciled — dispositioned as
follows. Their findings overlap heavily; the two "stamp collision" reports are
two faces of D9's no-ownership ruling.

**Fixed — the stamp collision (the one behavioural defect).** A record carries
at most one movement outcome, but `stampArrived` and `stampMovementEnded` each
wrote unconditionally: when an external supersede and the replacement
movement's terminal land in the same resolve window, the later
`MovementCompleted` could overwrite the `kSuperseded` ending and complete the
step on a false fact — the arrival belonged to a different movement. Fix:
first-stamp-wins mutual exclusion — `stampArrived` refuses once `ended`,
`stampMovementEnded` refuses once `arrived` or `ended`. The movement system
publishes the old movement's terminal before the new plan's events
(movement.hpp R6), so the ending wins, as it must. Pinned by the collision
test; the stamp doxygen and `action-execution.md` record the guard.

**Fixed — doc and wiring staleness.** `simulation.hpp`'s setup recipe omitted
`installActionExecutor` and still said "all four systems"; the
`installSimulationSystems` doc listed the pre-SIM-027 four; the phase-5
description named only `installKnowledge`. All corrected — five systems, the
recipe installs both world-level subscribers, the executor's stamping handlers
named as phase-5 deliveries. The editor's `sim_session.cpp`, which mirrors the
recipe, now installs the executor too (the tools-debug build needs glfw/gtk,
absent here, so the change is verified by standalone syntax-check).
`action-execution.md`'s kStop parenthetical (claimed a record cleared "in the
same turn's phase 4"; kStop never creates one) corrected, and the collision
guard and the restart churn are now documented. Three stale "Other"-fallback
comments in `test_movement` / `test_orders` / `test_simulation`
de-enumerated.

**Tested — coverage gaps closed (test_action_execution.cpp section 16, seven
new cases; the suite is now 26).** The caller-facing `interruptAction` row of
the matrix — all four results: `kInterrupted` with the D9 movement intact and
the plan untouched, `kNoAction`, `kUnknownCharacter`, and `kWrongPolicy` on a
committed door op; the dead-owner sweep (`kObjectiveEnded`, reasoned, never
silent); the mid-flight movement give-up (`kNoRoute` →
`ActionFailed{kMovementInterrupted}` + the `PlanFailed` bridge); the
supersede / arrival collision above; the §3.8 restart edge (after a takeover
the action restarts and the agent still arrives — the pursuit wins); and the
empty-plan progress write (an empty plan completes at engage and carries 1.0).

**Recorded — limitations and deferred items (no code change this ticket).**

- **Self-supersede churn (§3.8 restart).** The restarted action's own
  `startMovement` supersedes the prior movement; the resulting `kSuperseded`
  stamps the record the same start created, cancelling and restarting it (about
  one churn per two turns) until arrival. Self-limiting — the satisfaction skip
  completes the step and the restart test pins the outcome — but the event
  stream is noisy. The clean fix is D9's deferred movement-ownership token
  (§3.16); a same-turn `startedAt` discriminator was analysed and rejected as
  unsound (a genuine external takeover resolved between steps at the same sim
  time is indistinguishable from a self-supersede).
- **Suspend-while-running.** Suspending an objective whose plan is engaged
  while its action runs: the spec is silent; the caller composes the suspend
  with a plan interrupt, and SIM-028 owns the composition. No executor change.
- **Demotion composition.** A `kSelectionSwitch` demotion replaces the plan
  rather than interrupting the running action; the executor does not wire it.
  SIM-028 composes it.
- **Garbage action kind.** A plan step carrying an `ActionKind` outside the
  built-in range is not rejected by the registry lookup, leaving an
  out-of-bounds index downstream; this is a registry-validation gap the planner
  shares (a malformed plan can carry any kind) and is out of scope for the
  executor. Recorded.
- **Out-of-contract plan states.** A completed/failed plan found mid-execution
  reuses `kPlanInterrupted` as the interrupt reason on the fallback path; a
  distinct reason would need a catalog change.
- **Malformed `kMove` parameter.** A `kMove` step with an un-groundable room
  parameter surfaces as `kNoRoute` (the route query fails) rather than a
  distinct reason. Accepted.
- **`predicate_eval` door-passability duplication.** `holdsPredicate`'s
  door-passable check overlaps the planner's lens; kept for D6's single-source
  grounding.
- **The `delegated` field is write-only** in M2 (set at start, read by the
  stamp handlers' kind check); kept as D3's snapshot.
- **Empty-plan progress is written one turn late** (at the first executor tick
  after engage, not at engage); pinned by the empty-plan test.

### 7.4 Verification

- Full suite: **367 test cases, 259,830 assertions, all passing** (the
  `[action-execution]` suite contributes 26 cases / 690 assertions — the 19
  from §6 plus the 7 review-round pins of §7.3; the `[planner]`, `[action]`,
  `[plan-manager]`, `[movement]` suites pass unchanged / green).
- ASan/UBSan preset (`-fsanitize=address,undefined
  -fno-sanitize-recover=all`): full suite clean, no sanitizer report
  (re-run after the review-round code change).
- Strict-header gate: `action_executor.hpp`, `world_state.hpp`,
  `simulation.hpp` each self-contained and warning-free under
  `-std=c++20 -Wall -Wextra -Werror`.
- ctest: 1/1.