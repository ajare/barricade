# Action execution

SIM-027 (M2 — Objectives and decision-making) is the decision chain's last
mile: where a plan step stops being a ledger entry and becomes a **world
operation**. SIM-025 turns a committed objective into a `Plan`
([planning.md](planning.md)); SIM-026 gives the plan a lifecycle
(`ManagedPlan`, [planning.md](planning.md)); this ticket runs each step —
validating it against authoritative state, applying the kind's mapped
operation, tracking progress and duration, and reporting every lifecycle
fact as an event (see [CONTEXT.md](../../CONTEXT.md) for the Action
execution and Action instance terms). Navigation answers *which rooms can
be reached* ([navigation.md](navigation.md)); movement answers *how an
agent gets there* ([movement.md](movement.md)); actions answer *what an
agent can do* ([actions.md](actions.md)); execution is the layer that
**moves**.

## The idea

The plan's principle 6 completes here: the objective is the durable *why*
(SIM-018/019), the plan the proposed sequence (SIM-025/026), the action the
concrete operation — and the action is what moves. Between a selected
objective and the world there was, until now, nothing: `PlanManager` is
"storage and rules", and the action vocabulary ships with "no executor, no
effect application, no new events" (actions.md). This ticket spends both
deferrals.

What ships is a **manager** (the `ObjectiveManager`/`PlanManager` house
shape) and one **system** (the free-function `SimTask` that is the ticket's
"ActionSystem", movement.hpp's `updateMovement` precedent verbatim). The
executor owns the in-flight records — one slot per character — and turns
each character's committed pursuit into world operations, **one action at a
time per character**.

The codebase anticipated the ticket in three places before it landed:
`events.hpp` pre-declared `ActionStarted` / `ActionCompleted` from SIM-005
— declared-but-unpublished, waiting on the executor; `action.hpp`'s
interruption policies and duration estimates were placeholders "pending
review and tuning", which is this ticket; and SIM-025 §3.2 reserved the
first-consumer exposure of the grounding/lens rules, which this ticket
spends (D6).

## The executor and the in-flight record

`include/barricade/world/action_executor.hpp`, with the logic in
`src/world/action_executor.cpp`.

`ActionExecutor` is held **by value** inside `WorldState` (one owner per
state category — the SIM-019 pattern), reached through
`WorldState::executions()`. It is non-copyable and non-movable (a copied
executor would duplicate the record authority), issues no ids (the
character token is the key), and exposes:

- `find(world, character)` — the character's in-flight record, or `nullptr`
  (null when no action is in flight **or** the character is dead — the
  dead-owner invisibility every id-addressed query inherits). Pointer-stable
  until the record clears; **no mutable form** (the record is the
  executor's own state, never consumer-written).
- `interruptAction(world, character)` — the one caller-facing control
  (below).

The record is `ActionInstance`, a plain aggregate (the `ManagedPlan`
precedent — `is_aggregate` / `is_trivially_copyable` asserted): the action
id, objective id and step index being run, the kind (dispatch-key snapshot),
the grounded parameter (copy), `startedAt` (the world's clock — the duration
baseline), the duration, the delegation marker, and the **movement-outcome
stamp** for delegated kinds. The agent is the storage key
(`std::map<AgentId, ActionInstance>` — widened `CharacterId`→`AgentId` in
SIM-043), so the record carries no actor field — one slot per agent (D2),
and `(ActionId, AgentId)` is unambiguous (no `ActionInstanceId` — D2's
ruling). `CharacterId` and `ThreatId` upcast to the key implicitly (SIM-001).

The stamp fields are written only by `installActionExecutor`'s subscriptions
and consumed only by `updateActions`; all judgement stays in `updateActions`
(D8).

## The system

`updateActions(WorldState&)` is the per-step system, registered **second in
phase 4**, directly after `updateMovement` (simulation.cpp /
[scheduler.md](scheduler.md)). The placement is the ruling: execution
consumes **finalized** movement facts (movement runs first, so an arrival
landed this turn is visible to execution), and the executor's own world
writes cannot leak into the turn's perception sampling (perception runs
after). The canonical order is documented in
[turn-resolution.md](turn-resolution.md).

Per run, every live character is processed in **ascending token order**
(explicit sort — the SIM-012 rule), at most **one transition per character
per turn** (start **or** consume **or** clear — never two). A character with
an in-flight record consumes it; a character without one runs the start
pipeline on its current step.

### Which plan runs (D3)

Per turn, per character: the **primary** slot of the objective holding → the
objective is `kActive` → its managed plan is `kEngaged` with steps remaining.
That plan's step at `currentStep` is the character's current step.
Secondaries **never execute** (the slot semantics are the ruling — commitment
is the permission to pursue); the executor does not even read them. No
primary / suspended / no plan / interrupted / failed / completed → the
character does nothing this turn.

## The start pipeline (D5)

For the current step of the current plan, every turn in which the character
has no in-flight action, a fixed check order (first failure wins; the same
bad input always reports the same reason):

1. **Satisfaction check** (per-kind, the table below): does the step's goal
   state already hold authoritatively? If so → `advanceStep` (skip; no
   action runs, no action events — the ledger is the record).
2. **Registry**: the step's `ActionId` resolves (fail-closed re-check —
   engage verified identity, "never assume preconditions hold").
3. **Door resolution** (door kinds): the `DoorRef` addresses a live door (the
   public `doorStatus` query — `nullopt` is "no door", fail-closed).
4. **Preconditions**: the kind's declared preconditions, grounded with the
   step's parameter (D6's surface), evaluated against **authoritative** state.
5. **Capability** (SIM-032): `actionPossibleNow` — the kind is permitted
   for this body right now (the live condition component through the
   single rule). A refusal fails the step closed through the same bridge
   **and reason** as a precondition failure — the existing
   `kPreconditionFailed` (Q8: a dedicated reason member is append-only and
   arrives only if diagnostics demand it). The condition changed since the
   plan was made — the mid-route bite.
6. **Route** (delegated kinds): a route exists — navigation's query under the
   *live* door state; a missing route is its own failure class.
7. **Commit**: run the kind's mapped start operation, create the record,
   publish `ActionStarted` (after the state is populated — the house publish
   order).

**Any failure at 2–6 → `ActionFailed{reason}` + `failPlan(kExecutionFailed)`.**
No silent retries: the world changed under the plan and the sequence broke —
that is the honest signal, and the persistence differential (SIM-026 D9) plus
SIM-028's reconsideration handle what happens to the objective. The check
order is fixed so the same bad input always reports the same reason. (The
code's comments keep SIM-027's numbering with the SIM-032 check inserted as
**(4b)** — between (4) Preconditions and (5) Route — so the two numbering
schemes refer to the same checks.)

## The per-kind contract (D7)

SIM-024 §3.7's mapping wired as an as-built table — each kind's
**satisfaction check** (the start pipeline's first step; skip =
`advanceStep`, no action runs), **start operation**, **completion
condition**, and **resolution points**:

| Kind | Satisfaction (skip if…) | Start operation | Completion | Resolution points | Policy |
|---|---|---|---|---|---|
| `kMove` | agent is already in the destination room | route via navigation → `startMovement` | movement ends in arrival (stamp) | `+kMoving` at movement start; `+kInRoom` at arrival (movement's room-flip already does it) | interruptible |
| `kOpenDoor` | door already passable | record + `ActionStarted`; wait out `estimatedDuration` | elapsed ≥ duration → `Environment::openDoor` — `kClosed → kOpen` | door state flips **at completion** | uninterruptible |
| `kCloseDoor` | door already blocked | record + `ActionStarted`; wait out duration | elapsed ≥ duration → `Environment::closeDoor` — `kOpen → kClosed` | door state flips **at completion** | uninterruptible |
| `kWait` | **never** (no effects to check — the step's content is its duration) | record + `ActionStarted`; wait out duration | elapsed ≥ duration | none — the timing sink | interruptible |
| `kFollow` | agent already in the target's **known** room (the belief at grounding) | route to the known room → `startMovement` (D12: minimal tracking) | movement ends in arrival (stamp) | `+kMoving` at start | interruptible |
| `kStop` | agent not moving (`−kMoving` already true) | `cancelMovement` — start and complete within one update (duration 0) | immediate | `−kMoving` at cancellation | interruptible |
| `kAttack` | **never** — the goal is achieved by *resolution* (the completion's damage), not by a state predicate already holding; a repeated swing is a fresh attack, not a skip (SIM-044) | record + `ActionStarted`; wait out duration (not delegated — no route) | elapsed ≥ duration → the resolution block (below) | health moves **at completion** (the target's `kHealth` delta); the attacker's `+3` fatigue via the effect table; `ThreatState.retreatFrom` set | interruptible |
| `kHide` | the agent's `ConcealmentState` **already says hidden** — the already-hidden skip: the step's goal is true, `startNext` advances with **no action events** (nothing ran) (SIM-045) | record + `ActionStarted`; wait out duration (not delegated) | elapsed ≥ duration → the state write: `ConcealmentState.hidden = true` | concealment moves **at completion** (no domain event — the state's writes publish nothing, the `Senses`-family precedent); the actor's `+1` fatigue via the effect table. A missing component reads NOT hidden (the action runs; the write degrades fail-safe) | interruptible |
| `kSearch` | **never** — the goal is achieved by *resolution* (the seeded contest), not by a state predicate already holding; a repeated search is a fresh contest, not a skip (the `kAttack` precedent) (SIM-045) | record + `ActionStarted`; wait out duration (not delegated) | elapsed ≥ duration → the resolution block (`resolveSearch` — below) | the contender's concealment clears **at completion** on a success (cover blown) + the graded-confidence `ObservationMade` rides beside the resolution; the searcher's `+2` fatigue via the effect table | interruptible |

Notes that ride with the table:

- **Door addressing**: the step's `DoorRef` carries `(room, edgeIndex, t)` —
  exactly the coordinate-addressed form of `Environment::openDoor` /
  `closeDoor` / `doorStatus`. No private access is needed; SIM-024/025's
  "resolve via `Environment::findDoor`" is honoured through the public
  coordinate API.
- **The broken-door edge lands here** (SIM-024 §3.3, actions.md): a broken
  door is passable, so `kCloseDoor`'s preconditions hold at start — but
  `closeDoor`'s validate-once transition (`kOpen → kClosed` only) rejects it:
  the action fails at its resolution point with `kDoorTransitionRejected`.
  Planner-coarse, executor-precise, recorded and accepted.
- **`kStop`'s event trio**: `ActionStarted` → `MovementInterrupted
  {kCancelled}` (from `cancelMovement` itself) → `ActionCompleted`, in queue
  order — the movement event records the mechanism, the action events record
  the pursuit.
- **Route selection is caller-side** (movement.hpp R5): the executor runs
  navigation's query at execution under the live door state; the route's
  validity is `startMovement`'s documented validation — not redefined.
- **Effects are never written to a store**: every resolution point above is a
  mapped operation (`startMovement`, a door transition, `cancelMovement`) or
  an existing system's own work (movement's room flip). The executor keeps
  derived truth in sync and adds no predicate state (D7's structural ruling).

### The attack resolution (SIM-044)

`kAttack` is the one kind whose completion **applies domain content** — the
resolution block in `action_executor.cpp`'s anonymous namespace, and the
executor's **only kind-aware site the ticket adds** (its pre-existing
kind-aware sites — satisfaction, door completion, delegated routing — are
untouched). It is also the only site reading kind-specific **threat
content**: the config read (`findThreatDefinition`) and the record write
(`ThreatState.retreatFrom`). SIM-043's purity is preserved everywhere
outside the resolution. The start pipeline is the shipped one verbatim —
never satisfied; the grounded preconditions (`kKnowsAgent`, `kSameRoomAs`)
against authoritative state; the condition gate (`actionPossibleNow` —
`kAttack` is gated, [physical-condition.md](physical-condition.md)); not
delegated (no route); commit + `ActionStarted`.

At completion (`elapsed ≥ duration`), the block runs in a **fixed order**
(sim-044 proposal D2):

1. **Re-check (authoritative)**: the target resolves as a live agent
   (`findAgent`) **with a `PhysicalCondition`** (`findPhysicalCondition` —
   belt-and-braces; every spawned kind carries one since SIM-043 Q1-A) and
   shares the attacker's room. Divergence → `finishFailed` with
   `kTargetUnavailable` — the world moved under the swing (the target left
   the room, died, or was never condition-resolvable).
2. **Config**: `findThreatDefinition(attacker)` →
   `ThreatProperties.attack` (`ThreatAttackProperties`: damage, accuracy —
   [threats.md](threats.md)). Unresolvable — a non-threat attacker (a
   character holds no attack objective and no order produces the type;
   hand-built only) → `finishFailed` with `kPreconditionFailed`
   (fail-closed).
3. **Hit check**: `world.random().stream(kAttackStreamKey).chance(accuracy)`
   — **the codebase's first production RNG draw** (the SIM-006 convention:
   the `inline constexpr` stream key adjacent to the system that draws; the
   stream-independence property — the attack's draws never affect any other
   stream). `chance()` degrades out-of-range values naturally: accuracy 0 or
   non-finite → miss (the fail-closed direction); ≥ 1 → always hit.
4. **Damage (hit only)**: `applyConditionDelta(world, target, kHealth,
   −damage)` — the single write path ([physical-condition.md](physical-condition.md)):
   clamped [0, 100], event-only-on-change. The damage is clamped ≥ 0 at the
   arithmetic site — **an attack never heals** (the signed channel stays
   SIM-051's reserved recovery channel). A hit on an incapacitated target at
   health 0 lands at the floor: silent (no death — the clamp is the
   semantics, SIM-032's boundary).
5. **Producers** (Q2-A; the character target only): `accumulateFear` with
   the damage-derived signal (bravery-modulated; a miss → signal 0 → the
   channel's silent no-op) plus the hostility/trust placeholder deltas —
   which **fire** (SIM-103 widened `applyRelationshipDelta`'s target
   guard to any live agent, so a threat attacker lands; Finding 1
   resolved — see [relationships.md](relationships.md) and
   [psychology.md](psychology.md)).
6. **Retreat record** (Q1-A): `ThreatState.retreatFrom` is set to the
   target — the pending-withdrawal record (overwritten per resolution;
   consumed when a `kRetreat` objective commits, via the decision loop's
   `ObjectiveStarted` subscription —
   [decision-loop.md](decision-loop.md)).
7. **`AttackResolved`** publishes — after the resolution's writes, before
   `finishComplete` (the door precedent: the world change precedes the
   lifecycle event). **Misses publish too** (`hit` = false, damage 0 — the
   attack resolved).
8. **`finishComplete`**: `ActionCompleted` → the effect table
   (`applyActionConditionEffects[kAttack]` — the attacker's +3 fatigue) →
   the plan bridge.

The failure surface separates the completion-time rejection from body
refusal: `kTargetUnavailable` ("the world moved under the swing") vs
`kPreconditionFailed` (stale belief, gate refusal, unresolvable config) —
the `kDoorTransitionRejected` precedent for a kind's completion-rejection
(SIM-044 D8).

### The search resolution (SIM-045)

`kSearch` is the resolution block's second instantiation — `resolveSearch`
(action_executor.cpp:473), the `resolveAttack` template's sibling. Like
its sibling it applies **resolution-time truth, not AI detection**: the
contest reads authoritative state (the searcher's room, the contenders'
rooms and concealment — `findAgent`/`findConcealment` re-checks) and the
AI-side belief lives in the generation trigger (`kSearchHidden` —
[objectives.md](objectives.md), *Threat generation*). Two differences
from the attack shape, both deliberate: the contest is **kind-neutral**
(no threat content is read — any agent may search; the contender is picked
at execution, not frozen in the plan), and there is **no executor-precise
failure shape** — an unresolvable searcher and a room with no concealed
contender both resolve `kNoConcealed`; the record always completes.

At completion (`elapsed ≥ duration`), the block runs in a **fixed order**
(sim-045 proposal D5), the arithmetic at action_executor.cpp:523-558:

1. **The searcher's room**: `findAgent` on the searcher (own state — the
   agent-scoped resolver). Unresolvable (the world moved under the step):
   nothing can share "the searcher's room" → `kNoConcealed`.
2. **Contender selection**: the observables seam (`findObservables` —
   ascending token order by construction), filtered to the entities that
   are not the searcher, share the searcher's room (the authoritative
   re-check), and are **concealed** (`findConcealment` → hidden; a missing
   component answers NOT hidden — the gate's posture). **ONE contender per
   resolution — the first (lowest token)**: a success reveals it, dropping
   it out of the concealed set, so later searches contest the next
   concealed agent in token order; a miss leaves the contender hidden (the
   contest may repeat against the same agent).
3. **No concealed contender** → the `kNoConcealed` outcome:
   `SearchResolved{searcher, invalid, false, kNoConcealed}` and **NO
   draw** — a stream's draws depend on the draw count (SIM-006), so
   drawing for an empty room would shift every later draw of the stream;
   the contest draws only when there is someone to contest (determinism
   holds — the draw script is a function of the world, not of the walk's
   length).
4. **The contest chance** — the detection family's centred-multiplier
   shape (`effectiveRangeFrom`'s pattern), three terms, fixed arithmetic
   order:

   ```verbatim
   chance = kSearchBaseChance                        // 0.5 — neutral/neutral/neutral is × 1.0f on every term
            × (1 + (awareness − 0.5) × 2 × 0.3)     // the SEARCHER's awareness (kSearchAwarenessWeight)
            × (1 − (stealth  − 0.5) × 2 × 0.3)      // the CONTENDER's stealth   (kSearchStealthWeight)
            × (1 − (agility  − 0.5) × 2 × 0.3)      // the CONTENDER's agility   (kSearchAgilityWeight)
   ```

   Every fraction resolves through `attributeFractionsOf` (own definitions
   — the cross-kind resolver) and `attributeFractionNormalised`
   (non-finite → neutral 0.5 — the fail-closed normaliser; an unresolvable
   definition is average, never extreme). The product is then **clamped
   [0, 1]** (action_executor.cpp:549-558) before it is consumed: the
   clamped value is what the seeded roll consumes AND what the
   observation's confidence records — an out-of-range probability must not
   ride out as a confidence (the weights are placeholders: extreme
   attribute extremes could push the raw product past a bound until SIM-063
   tunes). All four constants live in the
   executor's `.cpp` (action_executor.cpp:93-117) — isolated
   placeholders, flagged for **SIM-063's** archetypes (the
   `kAttackStreamKey` posture). The searcher's awareness raises the
   chance; the contender's stealth and agility lower it (Q4-A: agility
   joins the contest as the defender's term — NOT the range arithmetic,
   `effectiveRangeFrom` keeps its two-input shape, and NOT a dodge roll;
   [attribute-modifiers.md](attribute-modifiers.md)).
5. **The seeded draw** — **one** roll:
   `world.random().stream(kSearchStreamKey).chance(chance)`
   (action_executor.cpp:564) — the codebase's **second production RNG
   consumer** (the `kAttackStreamKey` precedent; SIM-006's
   stream-independence property — the search's draws never affect the
   attack's stream or any other). The draw is made **only when a
   concealed contender exists** (step 3's no-draw rule).
6. **Success** — reveal the contender (`ConcealmentState.hidden = false`
   — action_executor.cpp:567-578: the contest is concealment's third
   reveal path), **then** publish the discovery observation: an
   `ObservationMade` for the found target, reason `kSameRoom`,
   **confidence = the clamped contest chance** — `Observation.confidence`'s
   **first grader** (the field was flat `1.0f` since SIM-013; the vision
   path keeps stamping `kDefaultObservationConfidence`). The observation
   carries the contender's **actual current position** (`findAgent` —
   resolution-time truth) and rides the **one channel**: the same
   `ObservationMade` →
   `installKnowledge` path installs it into the searcher's belief
   ([knowledge.md](knowledge.md) — the subscriber is unchanged; the
   channel is the channel). Then `SearchResolved{searcher, target, true,
   kFound}` — the resolution's writes precede `ActionCompleted` (the
   `AttackResolved` precedent). **No `ThreatDetected` rides out**:
   recognition stays perception's (SIM-040 D8 — the recognition event is
   perception's; a search discovery is the executor's record); the
   fear-wiring seam ("someone is looking for me") is recorded for SIM-046,
   not shipped.
7. **Miss** — concealment intact (the contest was lost; the contender
   stays hidden) and `SearchResolved{searcher, target, false, kMissed}` —
   the miss **explains itself**: every outcome is a published record with
   a closed reason key (`SearchOutcomeReason` — `kFound`/`kNoConcealed`/
   `kMissed`; the closed-key channel rule — the reason rides the event and
   is stored nowhere else).

The kind-aware block sits in the completion handler beside `kAttack`'s
(action_executor.cpp:884-905); the caller always completes the record
afterwards (the resolution's writes precede `ActionCompleted`). The
interruption posture: `kSearch` is interruptible like `kAttack` — an
interrupted contest is a fresh contest next turn (no partial state);
`kHide`'s interrupted concealment is *nothing* (no state was written —
the completion's write is the only one).

## Movement-outcome detection (D8)

Delegated kinds (`kMove`, `kFollow`) hand their duration to the movement
system, and the **plan bridge depends on the ending reason**: give-up
(`kNoRoute`/`kPathInvalid`) routes to plan failure; external takeover
(`kCancelled`/`kSuperseded`) routes to interruption with the plan untouched.

`installActionExecutor(world)` subscribes three events; the handlers are thin
— they find the character's record (by character token for the movement
events, by objective token for `PlanReplanned`) and stamp it; all judgement
stays in `updateActions`:

- `MovementCompleted{character}` → stamp **arrived** (delegated records only;
  a non-delegated record's movement events, or no record, are ignored — e.g.
  an order-driven movement's arrival while a `kWait` runs).
- `MovementInterrupted{character, reason}` → stamp the **reason** (delegated
  records only). `kStop`'s own `cancelMovement` event finds no record — kStop
  never creates one — correctly ignored.
- `PlanReplanned{objective, …}` → stamp **plan-replaced** on the record whose
  objective matches (the old plan is gone; `engage`-over-existing publishes
  the same event — SIM-026 D8's "every replacement is recorded, whoever
  initiated it").

`updateActions` consumes the stamps on the next turn. The one-turn visibility
lag is deterministic (same setup + operation journal → same stream) and
documented; the polling-arrival hybrid is flagged in D8.

**First stamp wins (the collision guard).** A record carries at most one
movement outcome. When an external supersede and the replacement movement's own
terminal land in the same resolve window, the movement system publishes the old
movement's terminal first (movement.hpp R6), so the supersede stamps first and
the later stamp — an arrival or a second ending belonging to a *different*
movement — is refused. Without the guard, a same-window arrival from a
different movement could win and complete the step on a false fact.

## The interruption / cancellation / failure matrix (D9)

Every row is a test (test_action_execution.cpp):

| Circumstance | Action ending | Plan effect |
|---|---|---|
| Plan interrupted; action **interruptible** (wait, move, follow, stop, attack — SIM-044; hide, search — SIM-045) | stops at the next update → `ActionInterrupted{kPlanInterrupted}`; record cleared; delegated movement **not cancelled** (runs to its natural end — its arrival stamp finds no record and is ignored) | stays `kInterrupted`, index preserved |
| Plan interrupted; action **uninterruptible** (door op) | **runs to completion** → `ActionCompleted`; record cleared; index **not** advanced (`advanceStep` guards to `kEngaged`) | unchanged until resume — the reconciliation below handles it |
| Caller calls `interruptAction(world, character)` | honours `ActionInterruptionPolicy`: `kUninterruptible` → `kWrongPolicy`, nothing happens; else → `ActionInterrupted{kExplicit}`, record cleared; delegated movement not cancelled | caller's composition (SIM-028) — the executor makes no plan call |
| Delegated movement ends: stamp `kNoRoute` / `kPathInvalid` | `ActionFailed{kMovementInterrupted}` + `failPlan(kExecutionFailed)` — the character gave up; the sequence is broken | the differential runs (SIM-026 D9): transient ends via `kPlanFailed`, persistent survives |
| Delegated movement ends: stamp `kCancelled` / `kSuperseded` (external takeover) | `ActionInterrupted{kCancelled}`; record cleared | **untouched** — the plan is not at fault; the superseding caller composes the objective-level response (SIM-028) |
| Plan replaced under execution (`PlanReplanned` stamp) | interruptible → `ActionInterrupted{kPlanReplaced}`, record cleared; uninterruptible → runs to completion, then the record clears **without advancing** (the plan the step belonged to is gone) | the new plan is the pursuit from here |
| Objective ended / owner dead while a record exists (holding invisible) | record cleared → `ActionInterrupted{kObjectiveEnded}` — reasoned removal, no silent sweep | the plan's discard is the caller's composition (SIM-028) |

`interruptAction`'s result enum is `ActionInterruptResult`: `kInterrupted` /
`kUnknownCharacter` / `kNoAction` / `kWrongPolicy` — the fixed check order
(character → record → policy), success-first, rejections change nothing and
publish nothing.

**The flagged sub-decision** (D9): interrupting or cancelling a
movement-delegated action does **not** cancel the physical movement.
Cancelling would require knowing the movement belongs to the action — nothing
on `MovementState` says which action started it, and an order-driven movement
must not be collateral damage. The alternative (a movement-ownership token) is
recorded; the satisfaction skip already handles the "arrived while
interrupted" case, so the no-cancel ruling is sound for M2 and flagged for
gameplay review.

**The restart edge and its churn (§3.8).** After an external takeover the plan
stays engaged, so the next turn restarts the delegated action — and that
restart's own `startMovement` supersedes the takeover movement, publishing a
`kSuperseded` that stamps the record the same start created. The action is then
cancelled and restarts again, churning `ActionStarted` /
`ActionInterrupted{kCancelled}` every couple of turns until the agent arrives
and the satisfaction skip completes the step — the pursuit wins (pinned by the
restart test), but the event stream is noisy. This is the stamp-attribution
limitation the no-ownership-token ruling implies; the movement-ownership token
above is the clean fix, recorded and deferred (proposal §7.3).

## Resume reconciliation (D10)

No special resume logic exists — the start pipeline's satisfaction check **is**
the reconciliation. An uninterruptible door op that completed while the plan
was interrupted leaves the door passable; on resume, the current step's check
(`kOpenDoor`: door already passable?) sees the goal state already true → skip
→ `advanceStep` → the plan proceeds from the next step. The pathological
alternative — re-running an open-door whose precondition `kDoorBlocked` now
fails, failing the plan *after achieving its goal* — is structurally excluded.
The same mechanism covers every "the world moved under the plan" case at every
start, not only resume (the destination room reached early; movement already
ended for a stop step; a door opened by someone else).

## Progress (D13)

The executor writes exactly one objective field — the sanctioned `progress`
write — and never an objective status. Progress tracks consumed steps
(`currentStep / steps.size()`), is written when a step is consumed (completion
or satisfaction skip), and reaches `1.0` when the plan is fully consumed — or
when an empty plan's already-satisfied goal is observed done (its `0/0` has no
formula, so the completed-plan housekeeping writes it). Reaching `1.0`
auto-completes nothing (the status transition is the caller's composition).

## The events

The executor publishes four lifecycle events (event catalog — see
[event-system.md](event-system.md)); the reason rides the event and is stored
nowhere else (the closed-key channel rule):

| Event | Payload | Published when |
|---|---|---|
| `ActionStarted` | `action`, `actor` | the record is committed (after state populated) |
| `ActionCompleted` | `action`, `actor` | the record clears on success; the step is consumed |
| `ActionInterrupted` | `action`, `actor`, `ActionInterruptReason` | the pursuit ends before completion |
| `ActionFailed` | `action`, `actor`, `ActionFailureReason` | the action could not run or did not succeed |

The two reason enums are the closed keys, appended to `action.hpp` (the
vocabulary home keeps the event catalog's include graph one-way):

- `ActionInterruptReason` — `kExplicit` (a caller stopped it through
  `interruptAction`), `kPlanInterrupted`, `kPlanReplaced`, `kCancelled`
  (external takeover), `kObjectiveEnded` (the objective ended / the owner
  died). The values name *who ended the pursuit*, not how the action
  physically stopped.
- `ActionFailureReason` — `kPreconditionFailed`, `kNoRoute`,
  `kDoorTransitionRejected`, `kMovementInterrupted`, and (SIM-044)
  `kTargetUnavailable` — a timed kind's completion-time re-check found its
  target gone (left the room, destroyed, or otherwise not resolvable): the
  world moved under the swing. The failure signal that
  bridges to `PlanFailureReason::kExecutionFailed`.

SIM-029 amendment: "stored nowhere else" still holds for the executor —
it stays uninstrumented — but the reasons now have a second home: the
decision loop's diagnostics subscriptions append `kActionInterrupted`
and `kActionFailed` records **from these events**
([decision-diagnostics.md](decision-diagnostics.md)). The event remains
the only channel; the store is a reader of it.

SIM-032 amendment: successful completions also announce the action's
bodily consequence — `finishComplete` applies the per-kind effect table
(`applyActionConditionEffects`) after `ActionCompleted` and before the
plan bridge, so `PhysicalConditionChanged` events follow completions in
the stream (empty table entries — wait, stop — announce nothing; failed
and interrupted steps apply nothing). The event and its rules belong to
the condition module; the executor is its caller
([physical-condition.md](physical-condition.md)).

SIM-044 amendment: the executor publishes a **fifth** event — but not a
lifecycle one. `AttackResolved` (the attack's own domain record: attacker,
target, hit, damage) publishes from the resolution block, after the
resolution's writes and before `ActionCompleted`; misses publish too. The
catalog entry belongs to [event-system.md](event-system.md); the executor
is its publisher. The four lifecycle events above are unchanged.

SIM-045 amendment: the executor publishes a **sixth** event — same shape.
`SearchResolved` (the search's own domain record: searcher, contested
target — invalid when `kNoConcealed`, found, and the closed
`SearchOutcomeReason` key) publishes from the search resolution block on
**every** outcome (found / missed / no concealed contender), after the
resolution's writes and before `ActionCompleted`. A successful search
publishes **two** domain records in order: the graded-confidence
`ObservationMade` (the discovery — the one observation channel) then
`SearchResolved{found}`. The catalog entry belongs to
[event-system.md](event-system.md); the executor is its publisher. The
four lifecycle events above are unchanged.

## The validation surface (D6)

The executor must not re-derive the `kAtDoor` wall-in-ring rule, the door
resolution semantics, or the grounding binding rule — two sources of truth
mean plans that systematically pass planning and fail at start. SIM-025 §3.2
reserved the first-consumer exposure of these rules for precisely this
consumer; this ticket spends it via a new shared surface,
`predicate_eval.hpp` / `predicate_eval.cpp`:

- `groundPredicate` — the planner's grounding rule (a kind's parameter fills
  the payload field of matching type), made the single source;
  `goap_planner.cpp` adopts it and drops its private copy (behaviour-preserving
  — the `[planner]` suite is the gate).
- `holdsPredicate` — the **authoritative** evaluation of a grounded predicate
  (live `CharacterState.room`, `MovementState.status`, live door status via
  `statusAllowsPassage`, the shared structural door-in-room rule, `kKnowsAgent`
  via the acting agent's `KnowledgeBase`, and — SIM-044 — `kSameRoomAs`
  via `findAgent` on both sides, the rooms equal; `kAttacked` answers
  **false, fail-closed**: no strike store exists, predicates are vocabulary
  not truth). SIM-045 extends it with the concealment pair's authoritative
  arms: `kHidden` reads the evaluating agent's **real** `ConcealmentState`
  (`findConcealment` — an honest authoritative answer; concealment is
  state, and state answers state; a missing component reads NOT hidden),
  and `kSearched` answers **false, fail-closed** (the `AttackedPredicate`
  precedent verbatim — no search store exists; the authoritative trace of
  a search is the event stream, `SearchResolved`). It differs from the
  planner's internal `holdsSim` in exactly one way: live state instead of
  `SimState`.
- `isDoorOfRoom` — the structural door-in-room rule (the `atDoor`
  wall-in-ring check), shared by both lenses.

## Determinism

Ascending token order; fixed check orders (first failure wins); ordered
`std::map` storage keyed by `AgentId` (SIM-043 — the merged `liveAgents`
walk); SIM-044 amendment — the `kAttack` resolution adds the codebase's
first production RNG draw (the seeded hit check from the executor's own
stream, `kAttackStreamKey`; the SIM-006 stream-independence property), so
determinism now rides the master seed as well as the operation journal;
SIM-045 amendment — the `kSearch` resolution adds the **second**
production draw (the seeded contest roll from `kSearchStreamKey`, drawn
**only when a concealed contender exists** — the no-draw rule keeps the
draw script a function of the world, not of the walk's length); no clock
reads beyond the
world's simulation time; handler stamps are order-independent; the one-turn
lag is uniform. The same setup plus the same operation journal (and the
same master seed) yields identical
state and an identical event stream (pinned by the `[action-execution]`
suite's twin-world determinism test and the `[threat-attacks]` suite's
twin-world pin).

## What is deliberately absent

- **No objective-status transitions** — the executor writes only the
  sanctioned `progress` field (D13); objective endings are the caller's
  composition, and the failure bridge's abandon runs inside `failPlan`
  (SIM-026 D9).
- **No self-invoked policy** — no auto-replan, no auto-suspend;
  `interruptAction` is caller-driven. The reconsideration policy (replan /
  abandon on failure) is SIM-028's.
- **No `ActionInstanceId`** — one slot per agent (D2) makes
  `(ActionId, AgentId)` unambiguous.
- **No full follow-tracking** — `kFollow` walks to the target's known room at
  step start; full tracking is SIM-028's decision loop (D12).
- **No resource actions** — dated to SIM-052 and friends (§3.16's recipes).
  Threat execution **landed with SIM-043**: the record map is keyed by
  `AgentId`, the walk is the merged `liveAgents` list, and `transitionAgent`
  / `sweepDeadRecords` are agent-scoped — a threat's delegated kinds
  (`kMove`, `kFollow`) execute through this same executor. **SIM-044 landed
  the attack**: `kAttack` executes through this same executor, with the
  resolution block as the ticket's one kind-aware addition (its only reader
  of threat content). **SIM-045 spent the deferral**: the vocabulary now
  extends beyond the strike — `kHide` (the completion's state write) and
  `kSearch` (the second kind-aware resolution block, `resolveSearch` —
  the contest; kind-neutral, no threat content read). What threat-specific
  *content* the executor reads is still exactly one thing: the attack
  config (SIM-044).
- **Order wiring** landed with SIM-028 (no longer absent):
  `interpretOrder` commits intentions (objectives), never routes — the
  route belongs to the move action, and the decision loop executes what
  the order committed. See [orders.md](orders.md) and
  [decision-loop.md](decision-loop.md).