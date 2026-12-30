# Actions

SIM-024 (M2 — Objectives and decision-making) adds the action layer's
type vocabulary and its store: the concrete operations agents perform in
the built environment (see [CONTEXT.md](../../CONTEXT.md) for the Action,
Action definition, Action registry and Predicate terms). Navigation
answers *which rooms can be reached* ([navigation.md](navigation.md));
movement answers *how an agent gets there* ([movement.md](movement.md));
objectives answer *what an agent wants, durably*
([objectives.md](objectives.md)); actions answer *what an agent can do*.

## The idea

The plan's principle 6 states the triad this layer is the third member of:

> an objective describes **what** an agent wants to achieve, a plan
> describes a **proposed sequence**, and actions are **concrete
> operations**.

M2's decision chain now ends at selection: SIM-023's `commitSelection`
changes what an agent *holds*, and between a selected objective and the
world there was nothing. This ticket mints the layer the plan and the
executor build on: what actions exist, what each needs as a ground
parameter, what each establishes and removes, what each costs, how each
may be interrupted — the discoverable capability set the GOAP planner
(SIM-025) searches over and the action executor (SIM-027) dispatches on.

What ships is an immutable, data-driven **vocabulary** plus one **store**:
no behaviour, no planner, no execution, no events. The definition/runtime
discipline applies verbatim: a definition is the reusable *type* of an
operation; running one over simulation time is the executor's business
(SIM-027), and nothing here can even express it.

The codebase anticipated the ticket in three places before it landed:
`movement.hpp` R5 names SIM-024's move action as the future caller
responsible for *initial route selection*; `orders.hpp` R2 deferred
follow to re-enter "as an objective type and an action" (the type half
shipped with SIM-017); `events.hpp` pre-declared `ActionStarted` /
`ActionCompleted` from SIM-005 — SIM-027 publishes them, and adds
`ActionInterrupted` / `ActionFailed` (see
[action-execution.md](action-execution.md)).

## The vocabulary

`include/barricade/world/action.hpp`, header-only.

| Action kind | Parameter | Preconditions | Effects | Policy |
|---|---|---|---|---|
| `kMove` | room | — | `+kMoving`, `+kInRoom(room)` | interruptible |
| `kOpenDoor` | door | `kAtDoor`, `kDoorBlocked` | `+kDoorPassable`, `−kDoorBlocked` | uninterruptible |
| `kCloseDoor` | door | `kAtDoor`, `kDoorPassable` | `+kDoorBlocked`, `−kDoorPassable` | uninterruptible |
| `kWait` | none | — | — | interruptible |
| `kFollow` | entity | `kKnowsAgent` | `+kMoving` | interruptible |
| `kStop` | none | `kMoving` | `−kMoving` | interruptible |
| `kAttack` | entity | `kKnowsAgent`, `kSameRoomAs` | `+kAttacked` | interruptible |
| `kHide` | none | — | `+kHidden` | interruptible |
| `kSearch` | none | — | `+kSearched` | interruptible |

The first six kinds are SIM-024's list; SIM-044 appended the seventh —
`kAttack` (registry id 7), the codebase's first vocabulary expansion since
SIM-024: a **timed, interruptible** kind (duration estimate 1 — the
SIM-024 D5 placeholder posture; a swing takes a beat; cost 1.0) that
grounds `EntityParameter` verbatim (the struct's doc widens from "the agent
to follow" to "the agent to follow or attack" — the SIM-017 D4 upcast
recipe unchanged). Its precondition pair is explicit redundancy by design:
`kSameRoomAs` subsumes `kKnowsAgent` in the planner's knowledge lens, but
the executor's authoritative lens splits them (belief vs truth) — declaring
both keeps each lens honest. `kAttack` is a goal achieved by **resolution**
(the completion's damage), never by a held state predicate — see
[action-execution.md](action-execution.md)'s per-kind contract.

SIM-045 appended the eighth and ninth — the concealment pair
`kHide`/`kSearch` (registry ids 8/9), the second vocabulary expansion and
SIM-024 §3.9's recipe exercised twice over. Both are **parameterless**
(`kNone` — the `kWait`/`kStop` shape: the hiding agent is its own target;
the searching agent searches its own room, and the contest's contender set
is resolved at execution, not authored at planning), **timed** (duration
estimate 1 each — placeholders, SIM-063 tunes; cost 1.0 each),
**interruptible** (`kHide`'s interrupted concealment is *nothing* — no
state was written; `kSearch`'s interrupted contest is a fresh contest
next turn) and **precondition-free** beyond the shipped start pipeline
(any agent in any room may hide or search; the condition gate applies as
for every exerting kind). Their condition effects: `kHide` fatigue +1,
`kSearch` fatigue +2 (placeholders — settling into cover is mild
exertion, searching harder work;
[physical-condition.md](physical-condition.md)'s table; flagged for
SIM-063). `kHide` is a goal achieved by a **state write** (the completion
sets `ConcealmentState`); `kSearch` is a goal achieved by **resolution**
(the completion runs the seeded detection contest — the `kAttack`
posture; see [action-execution.md](action-execution.md)).

`ActionKind` is a closed, append-only
enum and a **policy key** (the `ObjectiveType` pattern): SIM-025 looks up
parameters, declarations, policies and estimates by kind; SIM-027's
executor dispatches on it. Estimates and policies are placeholders pending
review and tuning (proposal D5/D6; SIM-044's and SIM-045's rows likewise —
flagged for SIM-063) — and the move row carries a recorded
obligation: a nominal move cost makes plan comparisons degenerate, so
SIM-025 must refine it from `NavigationGraph` path cost.

`kWait` is empty by design: the timing sink whose whole planner-visible
content is its duration estimate. `kFollow` is provisional: its room-level
outcome derives from the target's *known* position at grounding; full
tracking semantics are SIM-027/028's.

## Ground parameters: the triangle

Each kind requires exactly one ground parameter — move → room, open/close
door → door, follow/attack → entity, wait/stop/hide/search → none —
checked by the SIM-017 triangle pattern: `kActionParameterKinds` indexed
by kind, fail-closed `ActionParameterTraits` / `ActionParameterOf`,
generative folds that fail the build at the add site of a half-wired kind.
Kind→payload is deliberately **many-to-one** (two door kinds, four
no-parameter kinds — wait/stop/hide/search — and since SIM-044 follow and
attack share `EntityParameter`), so the kind-level bijection check of
objectives does not apply; the parameter-kind↔payload bijection does.

*Grounding* — binding a concrete parameter (an objective target, a
planner choice) to an action kind — is SIM-025's; the payloads
(`RoomParameter`, `DoorParameter`, `EntityParameter`, `NoParameter`) are
pure value data ready for it. The door parameter carries a `DoorRef`
(door.hpp's authoring-coordinate address — doors have no id domain), which
SIM-027 resolves via `Environment::findDoor`.

## Predicates

The one representation goals, preconditions and effects are stated in —
the ticket's "consistent representation" AC:

| Predicate | Payload | Lens (SIM-025 decides) |
|---|---|---|
| `kInRoom` | `InRoomPredicate { RoomId room }` | own state (self) / world (others) |
| `kDoorPassable` | `DoorPassablePredicate { DoorRef door }` | world |
| `kDoorBlocked` | `DoorBlockedPredicate { DoorRef door }` | world |
| `kAtDoor` | `AtDoorPredicate { DoorRef door }` | own state (distance evaluation) |
| `kMoving` | `MovingPredicate {}` | own state |
| `kKnowsAgent` | `KnowsAgentPredicate { EntityId agent }` | knowledge |
| `kSameRoomAs` | `SameRoomAsPredicate { EntityId agent }` | knowledge (planner) / authoritative (executor) |
| `kAttacked` | `AttackedPredicate { EntityId target }` | struck set (planner sim) / none — authoritative fails closed false |
| `kHidden` | `HiddenPredicate {}` | own state — the acting agent's real `ConcealmentState` (planner sim flag initialised from the real state; authoritative reads the state) |
| `kSearched` | `SearchedPredicate { RoomId room }` | searched-room set (planner sim) / none — authoritative fails closed false |

The six original predicates are SIM-024's list; SIM-044 appended the pair
the attack needs — the reserved position-predicate slot spent and one
effect predicate:

- **`kSameRoomAs`** ("the acting agent and an entity share a room") is the
  attack's range. Two lenses, one declaration (the SIM-027 D6 shape): the
  planner's lens is **knowledge** (the entity's *believed* room equals the
  simulated room; unknown entity → false, fail-closed — the information
  boundary is structural: the planner never reads another agent's
  authoritative position); the executor's lens is **authoritative**
  (`findAgent` on both — the rooms equal; either unresolvable → false).
- **`kAttacked`** ("the acting agent has attacked an entity") is `kAttack`'s
  planner-facing **effect** — the goal a search reaches. The authoritative
  lens answers **false, fail-closed**: no strike store exists (*predicates
  are vocabulary, not truth* — this file's own rule), and the authoritative
  trace of an attack is the event stream (`AttackResolved`) plus the
  condition state, not a predicate.

SIM-045 appended the concealment pair — the effects `kHide`/`kSearch`
reach for (the decision side of the ticket; the planner-side lenses live
in [planning.md](planning.md)'s `SimState` and the authoritative lenses in
`holdsPredicate`):

- **`kHidden`** ("the acting agent is concealed") is `kHide`'s effect and
  `kHide` objective's goal — payload-less (`HiddenPredicate{}`, the
  `MovingPredicate` shape): the proposition is about the acting agent's
  own state, so grounding fills no field. The authoritative lens reads the
  agent's **real** `ConcealmentState` (`findConcealment` — an honest
  authoritative answer; concealment is state, and state answers state; the
  `kSameRoomAs` authoritative arm's precedent). A missing component reads
  as NOT hidden (the fail-safe accessor's contract).
- **`kSearched`** ("the acting agent has searched the given room") is
  `kSearch`'s effect — the goal a search plan reaches. The authoritative
  lens answers **false, fail-closed**: no search store exists (the
  `AttackedPredicate` precedent verbatim — predicates are vocabulary, not
  truth); the authoritative trace of a search is the event stream
  (`SearchResolved`), not a predicate. The planner-facing effect is the
  `SimState` searched-room set; `kSearch` is parameterless, so the effect's
  room binds from the simulated state (the agent's own room), not from the
  grounding parameter.

SIM-044's pair grounds from `EntityParameter.entity` by the
type-matching rule; SIM-045's ground from no parameter at all (the
`MovingPredicate` precedent — `kHidden` fills no field; `kSearched`'s room
comes from the simulated state).

Predicates are **vocabulary, not truth**: which lens evaluates one —
authoritative world state, an agent's knowledge, the agent's own state —
is the planner's decision, never encoded here. The name deliberately
avoids *fact*: the knowledge domain owns that term (`KnowledgeFact`,
SIM-014).

Two structural rules carry the declarations:

- **`kInRoom` is functional**: an agent is in exactly one room, so
  `+kInRoom(x)` replaces any other — move's old-room removal needs no
  declaration.
- **The door pair is exclusive per door**: `kDoorPassable` /
  `kDoorBlocked` are **derived from `statusAllowsPassage`** (door.hpp's
  single passability truth), so the planner and the navigation graph agree
  on what "blocked" means. Recorded edge case, accepted for M2: a *broken*
  door is passable, so close-door's precondition holds — but the
  executor's validated transition rejects closing it.

Missing on purpose: resource/item predicates (SIM-052 and friends — the
first resource consumers; requirements are preconditions, consumption and
production are `kRemove`/`kAdd` effects — no parallel resource machinery,
proposal D7), and door-status-precision predicates (the broken-door edge).
The position/visibility reservation this list once carried is **spent**
(SIM-044): `kSameRoomAs` landed as the attack's range and `kAttacked` as
its effect; per-target visibility predicates remain absent (no consumer
yet — SIM-045's `kHidden`/`kSearched` are own-state concealment and
search predicates, not visibility ones).
SIM-032's capability gate shipped **without** extending this vocabulary —
a direct call at the planner's expansion check and the executor's start
pipeline (D12/Q7, recorded deviation; items keep D7's predicate shape).
See [physical-condition.md](physical-condition.md).

## Declarations, grounding and the binding rule

Preconditions and effects ship as **kind-keyed constexpr tables**
(`kActionPreconditions`, `kActionEffects`), not definition fields — the
SIM-017 precedent ("target requirements ship as a table, not a field"):
M2's facts are per-kind constants, and definition-carried lists would be
two sources of truth. `ActionEffect` carries an `EffectPolarity`
(`kAdd`/`kRemove`); polarity is non-speculative — `kStop` removes
`kMoving`, the door actions swap the pair.

Declarations are **ungrounded**. Payloads bind from the kind's single
parameter at grounding time (SIM-025), by the type-matching rule: the
kind's parameter fills the payload field of matching type — move's room
fills `kInRoom`'s `RoomId`, the door parameter fills every `DoorRef`
field, follow's entity fills `kKnowsAgent`'s `EntityId`, attack's entity
fills `kSameRoomAs`'s and `kAttacked`'s (SIM-044). Worked example:
grounding `kMove` with room `R` yields effects `{+kMoving, +kInRoom{R}}`.

The objective-target → goal-predicate mapping (`kMoveToLocation`'s
`RoomTarget{room}` → goal `kInRoom{room}`) is deliberately **not** in the
action vocabulary — it lives planner-side (SIM-025), which may include
both headers. The dependency stays one-directional, mirroring SIM-017's
include-level guarantee ("objectives are represented independently of
actions") from the other side: `action.hpp` cannot even name an
`ObjectiveType`.

## The definition and the registry

`ActionDefinition` is a plain aggregate (the `ObjectiveDefinition`
precedent — `is_aggregate` / `is_trivially_copyable` asserted): kind,
duration/cost estimates, interruption policy. No mutator, no behaviour,
no `WorldState`; runtime drift is impossible.

`ActionRegistry` is the `AgentCatalog` shape at one definition type:
ordered map, monotonic `ActionId` issuance **from 1** (0 is never issued),
exhaustion guard, `add` / `get` / `has` / `definitionCount`, and
`definitions()` — total, id-ordered iteration, the planner's discovery
surface. It is world-owned (`WorldState::actions()`) and **not** an entt
store: action definitions are data, never entities (SIM-002 scope rule).

`installBuiltinActions` registers **every `ActionKind` exactly once, in
declaration order** — the builtin nine today (SIM-044 appended `kAttack`,
SIM-045 appended `kHide`/`kSearch`), ids 1..9; a kind added to the
enum is builtin by being added, and the table completeness asserts
guarantee its declarations exist. `WorldState`'s constructor installs once:
fixed install order → fixed ids across every world, no caller precondition.
Install once per registry: caller discipline, documented, not policed (the
`installSimulationSystems` posture). Registration extends, never renumbers
— `add` after install issues the next id (the M6 scenario-action path).

## What is deliberately absent

- **No planner, no search, no predicate evaluation, no grounding, no
  goal-condition mapping** — SIM-025 (the evaluation lens per predicate
  and the move-cost refinement are its recorded obligations).
- **No plans or plan steps** — SIM-026. A plan step is expected to be
  `(ActionId, parameter binding)`; no action-instance id exists and none
  is needed unless plans require instance identity.
- **No executor, no effect application, no new events** — the vocabulary is
  inert by design; SIM-027 ships the executor that discharges this clause
  ([action-execution.md](action-execution.md)). It dispatches on
  `ActionKind` through the recorded mapping (move → `startMovement` with
  caller-side route selection per movement.hpp R5; door ops →
  `Environment`'s validated transitions; stop → `cancelMovement`), keeps the
  `kMoving` contract and `MovementState` in sync (resolution points:
  `+kMoving` at movement start, `+kInRoom` at arrival, `−kMoving` at cancel
  or arrival), and publishes the lifecycle events. `ActionStarted` /
  `ActionCompleted` (declared here from SIM-005) are now published;
  `ActionInterrupted` / `ActionFailed` were added via SIM-005's three-place
  extension rule.
- **Order wiring** landed with SIM-028 (no longer absent):
  `interpretOrder` commits intentions (objectives), never routes — the
  decision loop executes what the order committed. See
  [orders.md](orders.md) and [decision-loop.md](decision-loop.md).
- **No resource vocabulary** — predicate extensions arrive with SIM-052
  and friends, the first consumers (D7); SIM-032's capability gate
  shipped as a direct call instead (D12/Q7 —
  [physical-condition.md](physical-condition.md)).
- **No authored-action serialisation** — the builtins are engine data; the
  blueprint file format does not grow.

## Determinism

Every table is `inline constexpr`, the registry is an ordered map with
monotonic issuance, and builtin ids are fixed by install order. No
randomness, no world access, no unordered iteration: the vocabulary and
the builtin set are bit-identical across runs and worlds by construction
(pinned by the `[action]` suite and the world-state suite's id-stability
pin). SIM-044's `kAttack` does not touch the vocabulary's determinism —
the kind's only runtime randomness is the resolution's seeded hit check,
the executor's business and the codebase's first production RNG draw (see
[action-execution.md](action-execution.md) and
[randomness.md](randomness.md)). SIM-045's pair is the same shape: the
vocabulary stays inert; `kSearch`'s runtime randomness is the resolution's
single seeded contest roll on `kSearchStreamKey` — the executor's business
and the codebase's **second** production RNG draw, drawn only when a
concealed contender exists.