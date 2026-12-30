# Decision loop

SIM-028 (M2 — the integration ticket) connects the M2 decision pipeline
into one canonical simulation. Every surface it composes ships and is
tested on its own: generation proposes
([objectives.md](objectives.md)), scoring weighs and selection decides
(SIM-022/023), the planner produces plans as inert data
([planning.md](planning.md)), the plan manager guards the sequence
(SIM-026) and the executor runs steps ([action-execution.md](action-execution.md)).
The loop's own code is **policy** — the placement, the cadence, the
reconciliation matrix and the deferral rules. It adds no new mechanism:
no value types, no result enums, no `WorldState` members and no new event
types (CONTEXT.md, *Decision loop*).

## The idea

Two free functions, no components, no state of their own:

- **`runDecisionLoop(WorldState&)`** — the **tenth canonical system**
  ([turn-resolution.md](turn-resolution.md)'s order): the per-turn walk
  over live **agents** — characters and threats merged into one
  `AgentId` list (SIM-043), in ascending token order (the SIM-012 rule,
  explicit sort), running each agent's unit of work.
- **`installDecisionLoop(WorldState&)`** — the loop's thin bus
  handlers: the orphan reclamation pair (SIM-026), the three diagnostics
  subscriptions (SIM-029, below) and, since SIM-044, the retreat-consumption
  handler (below) — once per world, before
  the first resolve — the `installActionExecutor` precondition verbatim.

## The unit of work

Per agent, in order:

0. **The hold check** — an agent whose primary is suspended (a StayPut
   hold) is skipped entirely while the hold stands. The selector filters
   suspended entries out of its collection, so with no eligible incumbent
   it would promote a held or generated challenger over the hold —
   SIM-023's promote-over-suspended behaviour is unchanged at the API,
   the loop simply does not consult it during a hold. The skip is
   recorded (SIM-029): a `kHold` diagnostic carrying the suspended
   primary is appended before the skip — the hold's *why*, beside the
   guard itself. Exits from the hold all work through the order path (a
   same-type order replaces; a different-type order inserts); the one
   thing a held agent forgoes is the sweep — acceptable for a hold (the
   suspended holding is inert).
1. **Selection** — `runDecisionSelectionTraced(world, agent)` with the
   default terms: the shipped chain (sweep → collect → score → select →
   commit), atomic, with the record assembled from the intermediates
   (SIM-029 — `runDecisionSelection` itself delegates to the traced
   variant and stays bit-identical). The decision is not consumed as a
   value: the events are the decision log (`ObjectiveSelected` and the
   commit's manager events), the traced record is the why-log beside
   them ([decision-diagnostics.md](decision-diagnostics.md)), and the
   loop has no other use for the value (the first-consumer rule).
2. **Reconciliation** — the matrix below, over the agent's **primary**
   objective only. Secondaries never execute (SIM-027 D3's ruling); their
   plans stay inert. Every row is recorded (SIM-029): the outcome, the
   validity verdict when the engaged row ran the check, and the replan
   result when it replanned, as one `kPlanReconciliation` diagnostic.

   > **Recording is character-keyed (SIM-043).** The `kHold`, `kSelection`
   > and `kPlanReconciliation` appends and the diagnostics subscriptions are
   > kind-guarded, so a **threat's** unit of work runs selection +
   > reconciliation **unrecorded** — the diagnostics store stays
   > character-only (SIM-042 D6's first-consumer rule; SIM-066 is the named
   > ticket if a threat why-log demand lands). The selection/reconciliation
   > *behaviour* is identical for both kinds; only the recording is guarded.

## The reconciliation matrix

| Primary objective state | Loop action |
|---|---|
| `kActive`, no plan | `replan` — the initial plan (`replan` composes validity check → context construction → planner → engage in one step) |
| `kActive`, plan `kEngaged`, record in flight | nothing — the record at hand is being consumed; the executor settles it first (SIM-027 §3.10's rule) |
| `kActive`, plan `kEngaged`, `checkPlanValidity` → `kStaleAssumption` | `replan` — staleness is exactly what replanning fixes; this is also full follow-tracking (a follow objective whose target moved goes stale → replan → fresh plan to the new known room) |
| `kActive`, plan `kFailed` | `replan` — the recovery path (the world may have changed — a door opened). Well-typed: held + `kActive` + `kFailed` ⇒ `kPersistent` (the persistence differential ended the transient ones) |
| plan `kCompleted` | `completeObjective` — the done-judgement composition (SIM-027 D13); the discard handler reclaims the plan in phase 5 |
| plan `kInterrupted` | `replan` — defensive totality; unreachable from the automatic loop (nothing auto-interrupts in M2; StayPut suspends *and* interrupts as a pair, and a suspended objective exits above) |
| objective suspended / no primary / dead owner | nothing — and a suspended primary is stronger than "nothing": the hold check (step 0) skips the agent's whole unit of work while the hold stands |

`kObjectiveInvalid` cannot arise in the stale row: the chain's sweep ended
invalid holdings before selection ran. `inFlight` is
`executions().find(world, agent) != nullptr`. The deferral is SIM-027
§3.10's rule made the policy: the replan triggers fire only when the
character has no record at hand. The `kCompleted` row needs no deferral
check: the record clears before `advanceStep` (SIM-027's clear-then-
advance ordering), so a record can never coexist with a completed plan.

### Give-up policy: none — stateless silent retry

A persistently unattainable goal retries every turn; the repeat publishes
**nothing** (`failPlan`'s guard: "a failed plan is already failed", and
the no-plan precondition fails for a planless objective — rejections
publish nothing), so there is no event spam; the cost is one bounded
search per turn (`PlanningBounds` caps it). The system self-heals without
a give-up vocabulary: selection switches away from dead weight when a
better challenger exists (the margin hysteresis keeps the switch sticky,
so the loop does not oscillate between two unattainable goals either).
The silent finding — a persistently unattainable objective's planner
verdict is invisible in the event stream (the result value reports it; the
loop discards it) — is recorded as a limitation; SIM-029 can surface it
from queries.

### Planning through `replan` — the single planning entry

The loop never calls the planner directly. `PlanManager::replan` is the
one-step composition (holding → status → absorb guard → objective
validity → context construction → planner call → result mapping →
engage); every planning need in the matrix — initial plan, stale replan,
failed retry — routes through it, so the check order, the event order and
the differential run identically for all three, and the planner's
determinism is inherited whole.

### The done-judgement

The `kCompleted` row discharges SIM-027 D13's billing: the executor
writes progress `1.0` and mints nothing; the loop composes the
objective-layer report — `completeObjective` (erase + cascade included —
the manager's wrapper; the loop never erases itself). Empty-plan
engagements (the goal was already true at engage time) land in the same
row one turn later: the engage completes the plan, and the following
turn's reconciliation sees `kCompleted` and completes the objective. The
one-turn observation lag is the loop's uniform rule — state changes made
this turn are observed next turn.

## Orphan reclamation

SIM-026 bills the postcondition: *no plan survives its objective's
terminal state*. The loop cannot enumerate plans (the manager exposes no
iteration) and cannot observe every ending site (sweep, replacement and
completion end objectives inside calls the loop does not
intercept). The house-pattern answer: `installDecisionLoop(world)`
subscribes two thin reclamation handlers (SIM-029 adds three more, for
the diagnostics outcome records — below) —

| Event | Handler |
|---|---|
| `ObjectiveCompleted` | `discardPlan(objective)` |
| `ObjectiveAbandoned` | `discardPlan(objective)` |

— delivered in phase 5, the turn the objective ends; the discard publishes
nothing (the terminal event *is* the plan's discard record — SIM-026 D8).
It covers the automatic ending sites uniformly — sweep, replacement,
completion, and the persistence differential (whose internal discard makes
the handler's a no-op erase) — and is safe within the turn: nothing reads
the orphan between phase 4's ending and phase 5's delivery.

**Owner death is not covered**: `purgeAgent` has no shipped caller — the
lifecycle bridge does not yet connect `EntityDestroyed` to holding
reclamation, so a dead character's holdings and plans survive for the
world's lifetime. The leak is invisible (every manager query filters dead
owners; ids are never reused), it pre-dates this ticket, and wiring the
bridge is recorded as a follow-up (SIM-068's lifecycle territory) — the
proposal's D8 originally claimed the discard mechanism covered owner
death "via the lifecycle bridge's path"; no such path exists.

## Outcome records (SIM-029)

`installDecisionLoop` subscribes three further thin handlers — the
diagnostics subscriptions, beside the reclamation table:

| Event | Handler appends |
|---|---|
| `PlanFailed` | `kPlanFailure` — the objective, the failure reason, and the planner's `NoPlanReason`/`InvalidContextReason` detail |
| `ActionInterrupted` | `kActionInterrupted` — the action id and the `ActionInterruptReason` |
| `ActionFailed` | `kActionFailed` — the action id and the `ActionFailureReason` |

Delivered in phase 5 — after the loop's own phase-4 records within the
same turn — so one agent's history within a turn reads loop records
first, outcome records after, all under the turn's `time` stamp. The
executor and the plan manager carry **zero instrumented code**: the
reason detail lives on the published event, and the store reads it from
there (SIM-029 Q4 — enriching the layers' returns for a diagnostics
consumer would run the dependency the wrong way). One honesty note the
record surface makes visible: a replan over a nonexistent plan publishes
nothing (nothing existed to fail), so there is no `kPlanFailure` record
either — the store records what the event stream recorded, no more
(`tests/test_decision_diagnostics.cpp` T7). The full store contract:
[decision-diagnostics.md](decision-diagnostics.md).

## Retreat consumption (SIM-044)

`installDecisionLoop` subscribes one further handler — SIM-044 D7's
pending-withdrawal consumption, beside the diagnostics subscriptions:

| Event | Handler clears |
|---|---|
| `ObjectiveStarted` (owner a threat, objective `kRetreat`) | `ThreatState.retreatFrom` — the pending-withdrawal record, when it still matches the committed objective's target |

The `ObjectiveStarted` subscription is the one hook every commit path
shares: generation-direct commit (a free slot), selection commit and
replacement all route through `startObjective`, which publishes it — the
completion/abandonment subscriptions above fire too late (the debt is
consumed at **commit**, per D7: the record is present at generation and
collection, consumed only at commit). Kind-guarded at every step: the
owner must resolve as a threat (the registry's `try_get<ThreatState>`),
the objective must carry the `kRetreat` type, the target payload must
resolve, and the record clears only when it still matches the committed
objective's target (a record overwritten by a newer attack in between
keeps its debt). Lifetime: **set** at the attack resolution
(`action_executor.cpp`'s resolution block), **cleared** here at the
retreat objective's start — bounded by the commit, or by the threat's
death (the record dies with the entity), or by the next attack
overwriting it; there is **no TTL** (recorded). The record's generation-side
reader is the `kRetreatTarget` rule's premise
([objectives.md](objectives.md), *Threat generation*); the mechanism's
status — SIM-104 retuned the scoring so the retreat commits while the
victim is attackable and the hit-and-run composes (SIM-044's Finding 2,
resolved) — lives in [threats.md](threats.md) *(Attacks)* and
[objectives.md](objectives.md).

## Placement and the turn

The phase is **seventh in phase 4**, after generation
(`updateMovement` → `updateActions` → `updatePerception` →
`resolveObservations` → `updateKnowledge` → `generatePersonalObjectives` →
`runDecisionLoop`).
Three reasons decide it (SIM-028 D1): *freshness* — the phase reads the
turn's **finalized** facts (positions, door states and movement outcomes
after `updateMovement` and `updateActions` have run); *flow* — generation's
output feeds selection the same turn (generate → decide needs no extra
beat); *safety* — the phase writes only decision state (objectives, plans,
enqueued events), never world state that perception samples, so SIM-016's
fairness argument extends unchanged. The cost, and the model's documented
rhythm: a plan engaged this turn starts its first step **next turn** —
one-turn-lagged execution.

The belief lag is **gone**: `resolveObservations` (system 4) installs this
turn's observations as belief before generation and the decision loop run,
so decisions read the turn's own resolution rather than knowledge one turn
old. The one-turn engage→execute lag above (D1) is untouched — it is the
model's documented rhythm, not a staleness artifact.

## The setup recipe

The loop is part of the full canonical recipe — the world-level installs
are one recipe, not three options:

```
WorldState world(seed);
installKnowledge(world);             // once per world, before first resolve
installActionExecutor(world);        // movement-outcome stamps (SIM-027)
installDecisionLoop(world);          // objective-end -> discardPlan (SIM-028)
Scheduler scheduler;
installSimulationSystems(scheduler); // the seven canonical systems
scheduler.step(world);               // the canonical turn
```

Without the executor's stamps a delegated action's movement outcome is
never stamped and its record waits forever — and the reconciliation
defers an objective's completion while a record is in flight, so a
missing stamp install silently freezes objective completion. (This exact
gap was found and fixed in `tests/test_objective_generation.cpp`'s
end-to-end case during SIM-028's implementation.)

## Determinism

Ascending token order everywhere (the SIM-012 rule, explicit sort);
fixed check orders (the matrix's rows are a switch); no RNG; no clock
reads (selection, validity, replan and completion are all clock-free);
ordered `std::map` storage throughout; cross-agent isolation is
structural (no agent's unit of work reads another's decision state).
Identical setups and identical order sequences produce bit-identical
state and event streams — pinned by `tests/test_decision_loop.cpp`.

## Boundaries

- **Agent-scoped since SIM-043** (the walk was character-scoped before):
  the per-turn walk merges the `CharacterState` and `ThreatState` views into
  one token-ordered `AgentId` list, so a threat's unit of work (selection +
  reconciliation) runs through the same context with the threat's own
  knowledge. The **diagnostics store stays character-keyed** (SIM-042 D6's
  first-consumer rule): a threat's unit of work runs **unrecorded** — the
  `appendHold`/`appendSelection`/`appendPlanReconciliation` calls and the
  `PlanFailed`/`ActionInterrupted`/`ActionFailed` subscriptions are
  kind-guarded, and `characterForDiagnostics` narrows an `AgentId` to a
  `CharacterId` (guarded) for the record. SIM-066 is the named ticket if a
  threat why-log demand lands.
- **No give-up vocabulary, no cooldowns, no auto-suspension, no demotion
  API, no follow order kind** (deferred — the fail-closed visit in
  [orders.md](orders.md) is the extensibility guard).
- **No new events, types or constants** — the catalog is complete for
  every moment the loop creates (SIM-044's retreat-consumption handler
  consumes the existing `ObjectiveStarted`; it adds no event). Its one
  registry write is kind-guarded (`try_get<ThreatState>`) and sanctioned
  by SIM-044 D7 — the same drawer-landing shape the diagnostics guards
  use.
- **The loop is policy over shipped surfaces**, never a system above the
  managers: every surface it calls is tested on its own.

## References

- Ticket: SIM-028 (the integration); SIM-043 (the agent-scope walk);
  SIM-044 (the retreat-consumption hook)
- Proposal and decisions: `docs/proposals/sim-028-integration.md`,
  `docs/proposals/sim-043-threat-planning-and-movement.md`,
  `docs/proposals/sim-044-threat-attacks.md`
- Tests: `tests/test_decision_loop.cpp` (tag `[decision-loop]`),
  `tests/test_threat_planning.cpp` (tag `[threat-planning]` — the threat
  side of the walk), `tests/test_threat_attacks.cpp` (tag
  `[threat-attacks]` — the retreat-consumption pins)
- Related: [orders.md](orders.md) (the intentions the loop executes),
  [objectives.md](objectives.md) (the holdings the loop reconciles),
  [planning.md](planning.md) (the plans the loop replans and completes),
  [action-execution.md](action-execution.md) (the executor the loop
  defers to), [turn-resolution.md](turn-resolution.md) (the canonical
  order the loop completes),
  [decision-diagnostics.md](decision-diagnostics.md) (the why-log the
  loop records into), `CONTEXT.md` (Decision loop glossary)