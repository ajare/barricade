# Implementation Proposal — SIM-028: Integrate objective, planning and action systems

| | |
|---|---|
| **Ticket** | [#28 — SIM-028](https://github.com/ajare/barricade/issues/28) |
| **Milestone** | M2 — Objectives and decision-making |
| **Status** | Implemented (§7 records the implementation: files, deviations, review-round dispositions, verification numbers) |
| **Depends on** | SIM-015 (#15, player movement orders) ✅, SIM-023 (#23, decision selection) ✅, SIM-025 (#25, GOAP planner) ✅, SIM-026 (#26, plan management) ✅, SIM-027 (#27, action execution) ✅ — the ticket's whole blocked-by list, all satisfied; the ticket can start now |
| **Blocks** | SIM-029 (#29, decision diagnostics) directly; the M2 exit criteria sit behind this ticket (six of its seven lines are discharged here; the seventh — diagnosability — is SIM-029's, and the event stream it will read is this ticket's); SIM-066/067/068 and the M3 decision consumers list SIM-028 in the plan's dependency lines |

## 1. Scope

Ticket purpose, verbatim:

> Connect the complete agent decision pipeline.

Ticket implementation details, verbatim:

> - Integrate order interpretation, objective management, candidate generation, utility evaluation, selection, planning, plan management and action execution.
> - Ensure the order interpreter creates or modifies intentions rather than prescribing a sequence of low-level actions.
> - Define when agents reconsider decisions.
> - Ensure failed plans return useful information to objective management.
> - Add an end-to-end test for a multi-step order such as moving through a closed door to a destination room.

Acceptance criteria, verbatim:

> - A character receives a high-level order.
> - The character selects an objective.
> - A feasible plan is generated.
> - Actions execute and change the world.
> - The objective completes or is appropriately interrupted.
> - The character can recover from a failed or invalidated plan.

**The gap this fills.** Every stage of the M2 decision chain is built,
tested and wired — except the connections. Generation commits objectives
(it is in the canonical turn order, fifth); selection commits decisions
(`runDecisionSelection`, per agent, library-only); the planner produces
plans (pure, stateless); the plan manager gives plans a lifecycle; the
executor runs engaged plans (it pulls work from the primary→active→engaged
chain — SIM-027 D3). But nothing connects the stages: a committed objective
is **inert** — nothing plans for it, nothing completes it, nothing
reconciles its failures — and a `MoveToRoom` order still bypasses the whole
M2 pipeline by committing movement directly at issue time. The tick chain
ends at generation ([simulation.cpp](../../src/world/simulation.cpp):
movement → actions → perception → knowledge → generation). This ticket is
the integration: the decision phase joins the canonical order (D1),
`interpretOrder` is rewired to create or modify intentions (D4), and a
per-agent loop reconciles the objective↔plan↔action triad every turn (D3,
D7). It adds **no new mechanism** — every call it makes ships and is
tested; its own code is policy only (§2's first ground rule).

The codebase has been reserving this exact ground for eleven tickets, and
this proposal discharges every reservation — each handoff is quoted in
§1.3 and answered by a decision below:

- **SIM-015 §5.1** wrote the fast-path question on file: *"does the M1
  direct-translation fast path stay (move/stay orders skip the objective
  pipeline) or get subsumed by it? The plan's SIM-028 wording … does not
  decide it."* → **subsumed** (D4), with two validation-only fast answers
  kept (`kAlreadyTrue`; reachability — §3.7).
- **SIM-016 §5.1** filed the belief-lag question: *"Options for SIM-028:
  accept the lag … or extend the scheduler with a deliberate mid-step
  resolution point."* → **accepted** (D2); no scheduler change.
- **SIM-017 §5.1 / SIM-018 §5.1** wrote the rewire: *"`interpretOrder`'s
  body switches from movement commit to instance creation; its signature
  survives"*; the 1:1 mappings `MoveToRoom`→`kMoveToLocation`+`RoomTarget`,
  `StayPut`→`kStay`+`StayTarget`. → **D4/D9** (the StayPut half takes a
  recorded departure — §3.8).
- **SIM-019 §5.1** corrected the commit shape: *"the body becomes
  `insertObjective(..., source = kPlayer, priority = <explicit>)`, not a
  bare `startObjective`"*, and billed the rejection mapping: *"`kSlotsFull`
  … and `kIdExhausted` have no existing mapping; a new value or a
  documented collapse is SIM-028's call, recorded here so it is a decision,
  not a discovery."* → **D4/D5**.
- **SIM-020 §5.1** billed the producer and the competition: *"the first
  player producer lands here — `interpretOrder` mints `kPlayer`
  objectives. The starvation interaction (§3.7) is SIM-028's to manage
  (replacement or priority at order commit) … Reconsideration policy
  decides when the generation system's output re-enters decisions."* →
  **D4 (replacement) + D6 (priority) + D3 (cadence)** — both knobs, not
  either/or.
- **SIM-021 §5.1** ruled the entry: *"player objectives enter through
  `insertObjective(..., kPlayer, <explicit priority>)` — holdings, never
  the pool"*, and billed the walk: *"The world-wide sweep walk is yours
  (SIM-021's billing)."* → **D4/D3**.
- **SIM-023 §5.1** billed the cadence with its cost: *"the reconsider
  cadence is yours — and with it the `ObjectiveSelected` retain-event
  volume"*, and warned of the split hazard: *"if you split them across
  phases, a stale …"* → **D3** (one atomic `runDecisionSelection` call per
  agent per turn — the split never happens).
- **SIM-025 §5.1** wrote the composition and the scenario: *"selection
  (SIM-023) → `PlanningContext` from the selected objective →
  `GOAPPlanner::plan` → hand `Plan` to SIM-026. Principle 9's snapshot
  fairness is your invocation point"*, and *"the end-to-end scenario
  ('moving through a closed door to a destination room') is now plannable —
  D6's explicit open-door steps are exactly what SIM-024's note required."*
  → **D7 (replan is the composition) + §6's E2E suite**.
- **SIM-026 §5.1** wrote the policy bill: *"When to reconsider decisions
  is your policy: `checkPlanValidity` → decide → `replan`; the manager
  never self-triggers (D7), and a throttle/cooldown belongs caller-side …
  On objective termination — completed, abandoned, reclaimed — compose
  `discardPlan` … Empty-plan engagements (D10) mean the objective's goal
  was already true: compose the `completeObjective` report."* → **D7/D8**.
- **SIM-027 §5.1** wrote the last mile: *"the composition is engage
  (SIM-026) → execution runs from here (the executor finds the work; no
  hand-off call is needed) … Compose `completeObjective` from the
  done-judgement (D13) and `discardPlan` on objective termination … The
  order interpreter's rewiring … retires the external-takeover edge …
  The decision phase's placement relative to `updateActions` is yours to
  settle (D4's revisit point)"*, with §3.10's rule: *"prefer not to replan
  while an action is in flight."* → **D1/D7/D8**.

The M2 exit criteria frame the ticket's worth: characters interpret
high-level instructions (D4); personal objectives are generated and now
*act on* decisions (SIM-020 + D3); selection is utility-based and stable
(SIM-023 + D3's cadence); GOAP produces feasible sequences and now runs
(D7); actions execute over time (SIM-027, unchanged); objectives persist
through plan interruption (SIM-026 D9's differential + D9's suspend
composition); and the event stream SIM-029 will diagnose is this ticket's
deliverable (§3.10).

### 1.1 Terminology used in this proposal

- **Decision phase** — the sixth system of phase 4, `runDecisionLoop`
  (D1): the per-turn walk over live characters that runs each agent's
  unit of work.
- **The decision loop** — the phase as a whole: the system plus
  `installDecisionLoop`'s discard handlers (D8).
- **Unit of work** — one agent's decision-phase step: selection
  (`runDecisionSelection`, shipped) followed by reconciliation (§3.3).
- **Reconciliation / the reconciliation matrix** — the loop's plan-layer
  work per agent: read the primary objective's plan state, act per the
  matrix (D7, §3.3).
- **In-flight record** — SIM-027's `ActionInstance` (the executor's one
  slot per character); "the record at hand" is SIM-027 §3.10's phrase.
- **Orphan plan** — a `ManagedPlan` whose objective has ended
  (SIM-026 D8's term: *"orphans are inert but illegal; `discardPlan` is
  their exit"*).
- **Done-judgement** — SIM-027 D13's term: the plan-layer completion fact
  (`kCompleted`); the objective-layer report (`completeObjective`) is
  composed one level up — here.
- **Intention** — a held objective (CONTEXT.md's *"three held intentions"*
  register); the issue's *"creates or modifies intentions"* means creates
  or modifies an `ObjectiveManager` holding. The word is deliberately
  absent from CONTEXT.md's type names (the *Plan* entry avoids it) — it is
  the issue's word for the holding layer, and §1.2 maps it.
- **Silent retry** — this ticket's term (D7): a plan attempt whose planner
  verdict publishes nothing (the `failPlan` guard absorbs the repeat) and
  stores nothing; the objective stays held, the next turn tries again.

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Integrate order interpretation, objective management, candidate generation, utility evaluation, selection, planning, plan management and action execution | The decision phase joins the canonical order sixth (D1, §3.1); the unit of work is `runDecisionSelection` (as shipped — sweep→collect→score→select→commit) + reconciliation (D7, §3.3); the order path commits intentions (D4, §3.7); the executor runs engaged plans unchanged — SIM-027's pull model needs no hand-off (§3.1) |
| Ensure the order interpreter creates or modifies intentions rather than prescribing a sequence of low-level actions | D4 (§3.7): validate-first → replace-or-insert; `findPath` is validation-only (no route committed); no `startMovement` from the order path; the replace-path movement cancel (D4's one operational exception) and StayPut's cancel (D9) are the only movement writes the order channel performs |
| Define when agents reconsider decisions | D1 (placement: after generation, on finalized facts) + D3 (cadence: every turn, every live character, ascending token order) + D7 (replan triggers: no plan / stale assumptions / failed-persistent; deferred while a record is in flight) |
| Ensure failed plans return useful information to objective management | D7 (§3.3–3.4): `failPlan`'s persistence differential (SIM-026 D9) runs at every failure signal — persistent objectives survive and are replannable (the recovery path), transient ones end through the appended reason; the planner's sub-reason rides `PlanFailed` (SIM-029's stable key); the loop's verdict handling is silent-retry (no event spam, recorded) |
| AC: a character receives a high-level order | D4/D5 — `interpretOrder`'s signature survives; intention commit with the `kSlotsFull` report; §6 tests 10–14 |
| AC: the character selects an objective | D3 — the cadence runs `runDecisionSelection` per agent per turn; §6 tests 1–2, 7 |
| AC: a feasible plan is generated | D7 — reconciliation plans the primary via `replan` (the planner's open-door steps make the closed-door case plannable — SIM-025 §5.1); §6 tests 3, 7 |
| AC: actions execute and change the world | SIM-027 unchanged — the executor pulls the engaged plan; doors open, positions change through the mapped operations; §6 test 7 is the ticket's named scenario end to end |
| AC: the objective completes or is appropriately interrupted | D7 (`completeObjective` composed from the done-judgement; empty-plan engagements included) + D9 (StayPut's suspend-aside: the reserved `kObjectiveSuspended` composition); §6 tests 4, 8, 9 |
| AC: the character can recover from a failed or invalidated plan | D7 (failed→replan retry — the world may have changed) + the sweep→abandon→cascade→replan-new-primary path (invalidation); §6 tests 8, 9 |

### 1.3 Decisions on record (design discussion)

This proposal inherits shipped commitments that bind its shape — all
quoted in §1 and cited in the sections below:

1. **SIM-027 D3's pull model**: the executor reads the primary→active→
   engaged chain itself; *"the executor finds the work; no hand-off call is
   needed."* The loop engages plans and never touches the executor's
   records — the action layer settles itself (plan-state and
   holding-invisible paths, [action_executor.cpp](../../src/world/action_executor.cpp)'s
   consume matrix, including the `kInterrupted`-plan reconciliation at
   `ActionInterruptReason::kPlanInterrupted` / run-to-completion for the
   uninterruptible kinds).
2. **SIM-027 §3.10's composition rule**: *"prefer not to replan while an
   action is in flight (the reconsideration policy has the record at hand);
   the executor's guard is the safety net, not the policy."* D7 makes it
   the loop's deferral rule (§3.3).
3. **SIM-027 D13's done-judgement split**: completion is minted at the
   plan layer; *"the objective-layer report (`completeObjective`) composes
   one level up (SIM-028)."* D7's `kCompleted` row is that composition.
4. **SIM-026 D8's reasoned removal**: no automatic discard exists;
   *"discardPlan is the bare cleanup primitive … the objective has ended,
   and its terminal event is the plan's discard record."* D8's handlers
   discharge it for every ending site at once (§3.6).
5. **SIM-026 D9's persistence differential**: a failed plan ends a
   `kTransient` objective and is survived by a `kPersistent` one — the
   loop relies on it structurally (a held `kActive` objective with a
   `kFailed` plan is persistent, so the retry row is well-typed — §3.3).
6. **SIM-023's atomicity warning**: inside `runDecisionSelection` select
   and commit are one call; splitting them across phases risks a stale
   decision. D3 never splits them (one call per agent per turn).
7. **SIM-019's insertion rules**: replacement is make-before-break and the
   displaced abandons with `kSuperseded`; a full set is a rejection, never
   an implicit eviction; suspend retains the slot and never cascades. D4's
   replace-or-insert and D9's suspend-aside are built only from these.
8. **SIM-022's scale ruling**: player-order priorities author into the
   [0,1] scale it established; scoring `source` would double-count — the
   priority channel is the intended lever (*"the fix is the priority
   channel or a terms edit"*). D6 authors 1.0f.
9. **SIM-016's fairness model**: movement is final before anything reads
   it as an observation; belief installation is phase-5-deferred (the
   one-turn lag). D1/D2 place the loop inside that model without changing
   it: the phase writes only decision state, so the argument extends
   verbatim (§3.11).
10. **The include discipline** (SIM-019/026's pattern): `decision_loop.hpp`
    forward-declares `WorldState` and includes nothing but the header's
    own guards; the `.cpp` carries the vocabulary and event includes
    (§2, §4.2).

### 1.4 Decisions proposed (flagged for review)

**D1 — Placement: the decision phase is sixth in phase 4, after
generation; engage and execution do not share a turn.** The canonical
order becomes movement → actions → perception → knowledge → generation →
**decision loop** (D12's `runDecisionLoop`). Three reasons decide it.
*Freshness:* the phase reads the turn's **finalized** facts — positions,
door states and movement outcomes after `updateMovement` and
`updateActions` have run — so decisions and planning act on the most
recent authoritative state the turn produces. *Flow:* generation's output
feeds selection the same turn — generate → decide needs no extra beat.
*Safety:* the phase writes only decision state (objectives, plans,
enqueued events), never world state that perception samples, so SIM-016's
fairness argument extends unchanged; agents walk in ascending token order
(the SIM-012 rule, explicit sort — the `liveCharacters` pattern
[action_executor.cpp](../../src/world/action_executor.cpp) uses verbatim)
and every agent's plan sees the same physical snapshot. The cost, and
SIM-027 §3.3's revisit point answered: a plan engaged this turn starts its
first step **next turn** — one-turn-lagged execution, which SIM-027
already pre-blessed (*"consistent with the one-turn belief lag
precedent"*). *Alternative rejected:* placement before `updateMovement`
(same-turn execution) — it would read pre-movement positions and its
selection would miss the current turn's generation output by a full turn;
the freshness loss outweighs the one turn saved. **Flagged:** the
one-turn engage→execute lag is user-visible in the E2E timeline (§6
test 7) — accepted as the model's documented rhythm.

**D2 — The belief lag is accepted; no scheduler change.** Decisions act
on knowledge at most one turn old (phase-5 installation — SIM-016 §5.1's
option A: *"arguably realistic"*). The alternative — a deliberate mid-step
bus resolution — is a scheduler change SIM-016 explicitly reserved for
later tickets; this ticket's placement makes it unnecessary (the lag is
the same one generation already inherits and documents). Recorded as a
limitation (§3.12), not solved.

**D3 — Cadence: every turn, every live character, one atomic unit of
work.** The loop walks live characters in ascending token order and runs
`runDecisionSelection(world, agent)` (the shipped chain — sweep→collect→
score→select→commit, with the default terms) followed by reconciliation
(§3.3). This discharges SIM-021's world-wide sweep walk (the chain sweeps
first, per agent) and SIM-023's cadence billing together. The recorded
cost, accepted: a retain publishes, so the stream carries one
`ObjectiveSelected{kRetainPrimary}` per agent per turn — the event log
becomes the decision log, *"which is precisely what the owner ruling
bought"* (SIM-023 §3.8). *Alternatives rejected:* a gated cadence (run
only when inputs changed) needs stored dirtiness state, against the
stateless-policy precedent (SIM-019/023's hysteresis ruling); an
event-driven reconsideration (handlers triggering decisions) puts decision
composition inside phase-5 resolution, entangling handler order with
fairness — both recorded as future work (§3.13), neither built. Replanning
is trigger-gated (D7), so the per-turn search cost is bounded.

*Amended at implementation (§7.2 D5): "every live character" carries one
exception — an agent whose primary is suspended (a StayPut hold) is
skipped entirely while the hold stands. Without it the selector's
no-eligible-incumbent path (SIM-023's pinned promote-over-suspended
behaviour) inverted the hold within a turn whenever a secondary was held
or generated — contradicting D9's own rationale. The amendment lives in
the loop's own code; no shipped contract changed.*

**D4 — The order commit: validate-first, then replace-or-insert; no
movement commit.** `interpretOrder`'s signature survives verbatim
(SIM-015/017/018's promise); its `MoveToRoom` body becomes:

1. character resolves (else `kInvalidCharacter`, no event — unchanged);
2. the room is a blueprint room (else `kInvalidTarget` + `OrderRejected`
   — unchanged);
3. the current room **is** the target → `kAlreadyTrue`, a no-op with no
   state change and no event (kept — the instant honest answer the M1 path
   gave; the pipeline would reach the same truth via the planner's
   empty-plan case turns later);
4. reachability: `findPath` as a **validation-only** query — the route is
   not committed, nothing is handed to movement (else `kUnreachable` +
   `OrderRejected` — kept; the issue-time report channel SIM-015 built for
   the player survives);
5. **replace-or-insert** (the issue's *"creates or modifies intentions"*):
   if the agent's **primary** holding is a `kMoveToLocation`,
   `replaceObjective` (make-before-break; the displaced abandons with
   `kSuperseded`; the new entry takes its slot — capacity can never block
   it); otherwise `insertObjective(..., ObjectiveSource::kPlayer,
   kPlayerOrderPriority, ...)` (D6). Same-type **secondaries are not
   replaced** — the order speaks to the current pursuit; held alternatives
   survive for selection and validity to govern.
6. on a successful replace: `cancelMovement` — the operational response
   that keeps M1's pinned re-order semantics (*"a newer move order
   supersedes the in-flight movement"*, test_orders)' immediate stop, now
   through the objective pipeline instead of `startMovement`'s supersession
   (the why is §3.7's collision analysis; it also retires the replace-
   driven stamp edges — D10).

The `findPath` in step 4 is the same navigation query the planner's route
steps use, so issue-time validation and planning agree on topology.
`kRouteRejected` **retires from the order path**: no route is committed at
issue time, so a geometry failure cannot occur there; the value stays in
the enum (append-only vocabulary) and the same fact now surfaces at
execution as `ActionFailed`→`PlanFailed`. SIM-015 D5's honesty concern is
honoured in the other direction: topology failures still report as
topology failures (`kUnreachable` at issue time) and never get
mis-classified. *Alternative rejected:* the M1 fast path staying
(SIM-015 §5.1's open question) — move orders would keep bypassing the
pipeline the ticket exists to connect; the issue's wording (*"rather than
prescribing a sequence of low-level actions"*) decides subsumption.

**D5 — `OrderResult::kSlotsFull`: a new appended value; `kIdExhausted`
collapses into it, documented.** The manager's `kSlotsFull` rejection
(a full set is a normal state SIM-019's design creates) has no honest
existing mapping — folding it into another value would lie about the cause
(the `kRouteRejected`-vs-`kUnreachable` precedent: an honest report keeps
facts distinct). One value is appended — `kSlotsFull`, mirroring the
manager rejection 1:1; `OrderRejected` carries it (the payload vocabulary
travels together). `kIdExhausted` (a 2^64-away practical impossibility)
**collapses into `kSlotsFull`** — different cause, identical caller
response (*"this agent cannot take another objective right now"*), and a
second player-facing value for an unreachable case would be vocabulary
bloat; recorded as a deliberate collapse, not an oversight (SIM-019's
framing: *"a decision, not a discovery"*). The remaining insert/replace
rejections (`kInvalidOwner`, `kTargetKindMismatch`, `kTargetInvalid`,
`kUnknownObjective`) are unreachable via the order path — steps 1–2 and
the structural type pairing pre-validate their ground — documented as
SIM-020 §3.7's unreachable-drop pattern. The editor needs no change: no
`OrderResult` rendering exists there (verified), and the closed enum's
append is source-compatible.

**D6 — `kPlayerOrderPriority = 1.0f`, a single authored point.**
`inline constexpr float kPlayerOrderPriority = 1.0f` in `orders.hpp` —
the order path is the author, and the constant is the one place the number
is spelled (SIM-022 left exactly this: *"player orders: SIM-028 authors"*;
*"SIM-028's player-order priorities have a documented range to author
into"*). At the priority weight (0.30), 1.0 versus the rule table's 0.5
gives a +0.15 total advantage over a generated candidate — over SIM-023's
0.05 switch margin — so player intentions win different-type competition
decisively, while same-type suppression already shields them from
generated same-type noise. The principal-agent reading is the point: the
player's order outranks the agent's self-generated wants without any
hidden `source` bias (SIM-022 declined scoring `source` precisely so this
channel carries player intent). *Flagged:* 1.0 means a player objective
always outscores generated ones on the priority channel — deliberate; if
M3 ever wants agent resistance to orders, the fix is this constant or a
terms edit (SIM-022's recorded lever), not machinery.

**D7 — The reconciliation matrix: `replan` for everything unfinished,
`completeObjective` for the done, silent retry for the unattainable.**
After selection, per agent, over the **primary** objective only
(secondaries never execute — SIM-027 D3's ruling; their plans stay inert,
D10):

| Primary objective state | Loop action |
|---|---|
| `kActive`, **no plan** | `replan` — the initial plan (replan composes validity check → context construction → planner → engage in one step, SIM-026 §5.1's *"or let `replan` do context construction + engage in one step"*) |
| `kActive`, plan `kEngaged`, **record in flight** | nothing — SIM-027 §3.10's rule: the record at hand is being consumed; the executor settles it first |
| `kActive`, plan `kEngaged`, `checkPlanValidity` → `kStaleAssumption` | `replan` — staleness is exactly what replanning fixes; this is also **full follow-tracking** (SIM-027 D12's deferral): a follow objective whose target moved goes stale → replan → fresh plan to the new known room |
| `kActive`, plan `kFailed` | `replan` — the recovery path (the world may have changed — a door opened). Well-typed: the transient objectives' plan failures already ended them through the differential (SIM-026 D9), so held + `kActive` + `kFailed` ⇒ `kPersistent` |
| plan `kCompleted` | **`completeObjective`** — the done-judgement composition (SIM-027 D13); the discard handler reclaims the plan in phase 5 (D8) |
| plan `kInterrupted` | `replan` — defensive totality; unreachable from the automatic loop (nothing auto-interrupts in M2; StayPut suspends *and* interrupts as a pair — D9 — and a suspended objective exits above) |
| objective suspended / no primary / dead owner | nothing |

`kObjectiveInvalid` cannot arise in the stale row: the chain's sweep ended
invalid holdings before selection ran. **Give-up policy: none — stateless
silent retry.** A persistently unattainable goal retries every turn; the
repeat publishes *nothing* (`failPlan`'s guard: *"a failed plan is already
failed"*, and the no-plan precondition fails for a planless objective —
rejections publish nothing), so there is no event spam; the cost is one
bounded search per turn (`PlanningBounds` caps it; SIM-067 profiles it).
The system self-heals without it: selection switches away from dead weight
when a better challenger exists (the margin hysteresis keeps the switch
sticky). *Alternatives rejected:* a give-up vocabulary (a new
`ObjectiveAbandonReason` value) — wrong for recoverable no-plan reasons (a
follow target's unknown-ness is a belief fact that can change), and the
self-healing argument above makes it unnecessary; caller-side cooldowns —
stored state, against the stateless precedent (SIM-023's hysteresis
ruling); *"throttle/cooldown belongs caller-side"* (SIM-026 §5.1) is
honoured by not having one. **Flagged:** the silent finding — a
persistently unattainable objective's planner verdict is invisible in the
event stream (the result value reports it; the loop discards it) —
recorded as a limitation (§3.12); SIM-029 can surface it from queries.

**D8 — Orphan reclamation: `installDecisionLoop`'s discard handlers.**
SIM-026 bills the postcondition — *"no plan survives its objective's
terminal state (the SIM-028 composition's postcondition)"* — but the loop
cannot enumerate plans (the manager exposes no iteration) and cannot
observe every ending site (sweep, replacement, purge and completion end
objectives inside calls the loop does not intercept). The house-pattern
answer: `installDecisionLoop(world)` (once per world, before the first
resolve — the `installActionExecutor` precondition verbatim) subscribes
two thin handlers: `ObjectiveCompleted` and `ObjectiveAbandoned` →
`discardPlan(objective)`. Delivered in phase 5, the turn the objective
ends; the discard publishes nothing (the terminal event *is* the plan's
discard record — SIM-026 D8). It covers every ending site uniformly —
including `failPlan`'s differential (which discards internally; the double
discard is a no-op erase) — and is safe within the turn: nothing reads the
orphan between phase 4's ending and phase 5's delivery (the executor's
read paths are verified against it — §3.6). *Alternative rejected:*
loop-side discard (the loop only owns the completion row; the other sites
end inside manager calls it does not see) and an orphan-scan (the manager
has no iteration surface, and adding one for this would violate the
first-consumer rule when handlers already discharge it).

**D9 — StayPut: cancel, suspend, set aside — no `kStay` objective.**
"Hold position" is not naturally an intention: the `kStay` goal (the
current room) is already true at entry, so it plans empty and completes at
once — a formality, not a hold. The body becomes:

1. `cancelMovement` — M1's observable behavior preserved verbatim (in-
   flight movement stops; the successful no-op for an idle character;
   always `kOk` for a resolved character — unchanged from today);
2. if the **primary** holding exists and is `kActive`: `suspendObjective`
   (slot-retaining — **no cascade**: the cascade would promote a secondary
   and resume pursuit, contradicting "hold") and, if a managed plan exists
   and is `kEngaged`, `interruptPlan(PlanInterruptReason::kObjective-
   Suspended)` — the reserved composition point (*"the objective was
   suspended; the plan is set aside with it (the caller composes the
   pair — nothing auto-interrupts)"*), used as designed. Event order:
   `ObjectiveSuspended` then `PlanInterrupted` (cause before effect). The
   executor settles any in-flight record next turn through its existing
   `kInterrupted`-plan path (interruptible → `ActionInterrupted
   {kPlanInterrupted}`; uninterruptible → run to completion, index
   preserved);
3. **no `kStay` objective is created** — the type stays reserved for
   generation (the first-consumer rule); a completes-in-one-cycle
   formality objective would add noise and an event pair, not meaning.

Idempotence is total: a second StayPut finds the primary suspended (skip
both calls) and the movement idle (no-op) — `kOk` again. Secondaries are
untouched (they are held but not pursued — no movement to cancel, nothing
to set aside). Recorded edge: the suspended occupant keeps its slot, so a
*different-type* order onto an otherwise-full set answers the new
`kSlotsFull` (D5); a *same-type* re-order replaces it cleanly
(`replaceObjective` runs over a suspended displaced — make-before-break).

**D10 — Demoted plans stay `kEngaged` (inert); the demote-driven supersede
edge is recorded, not fixed.** When selection promotes a held challenger
(the `kPromoteHeld` swap), the displaced primary keeps its plan `kEngaged`
— the executor reads only the primary's plan (SIM-027 D3), so it is
inert, and on re-promotion pursuit resumes seamlessly with no resume
cycle. `PlanInterruptReason::kSelectionSwitch` (*"this plan waits"*) stays
**reserved** — interrupting would add event volume and a resume dependency
for no behavioural gain (first-consumer rule). Secondary objectives are
never reconciled (the matrix's primary-only scope). The recorded edge,
with its full analysis in §3.9: a demoted objective's **in-flight record
keeps consuming** (the executor reads records unconditionally — SIM-027's
one-transition rule), so if the new primary's first step is a move, its
`startMovement` supersedes the demoted objective's still-running movement,
and the supersede stamp can land on the *new* record (no movement-
ownership token — SIM-027 D9's deferred refinement). The edge **self-
heals deterministically**: the new action interrupts (`kSuperseded`, plan
untouched), the next turn restarts it against the now-quiescent movement,
and it arrives. §6's test pins the self-healing. *Alternative rejected:*
interrupting demoted plans (`kSelectionSwitch`) — it would settle the
record cleanly but reintroduce the resume dependency and the event pair;
the ownership token — the clean fix, deferred since SIM-027 D9 (the
§7.3 record), stays deferred; SIM-068 records the assumption.

**D11 — No follow order kind; no new event types.** The follow *order*
kind (SIM-015 R2's third half, SIM-024's *"remains SIM-028's decision if
players ever issue one"*) is **deferred**: the ticket's E2E example does
not need it, no consumer exists (the first-consumer rule), and adding it
later is one variant alternative plus one translation case (the fail-closed
visit rejects a new kind that ships without one — the guard already
stands). The `kFollow` objective type and action are live for generated
wants, and D7's staleness-driven replanning gives them their tracking
lifecycle. **No new event types**: the catalog is complete for the loop —
every moment it creates already has a record channel (§3.10): the order
path (`ObjectiveStarted`, `ObjectiveAbandoned{kSuperseded}`,
`MovementInterrupted{kCancelled}`, `OrderRejected{kSlotsFull}`), the unit
of work (`ObjectiveSelected` + the selection commit's manager events,
`PlanEngaged`/`PlanReplanned`/`PlanCompleted`/`PlanFailed`,
`ObjectiveCompleted`), StayPut (`ObjectiveSuspended`, `PlanInterrupted`).
The three-place rule is untouched.

**D12 — Shape and naming: `decision_loop.hpp` with two free functions;
no new state; the editor adopts the loop automatically.** New header/
source pair `include/barricade/world/decision_loop.hpp` +
`src/world/decision_loop.cpp` in the house's free-function-over-value-
types shape: `runDecisionLoop(WorldState&)` — the per-turn `SimTask`
(verb-first, the `generatePersonalObjectives` precedent);
`installDecisionLoop(WorldState&)` — D8's handlers (the
`installActionExecutor` naming precedent). The loop takes **no terms**
(`runDecisionSelection`'s defaults — the first-consumer rule: no M2
consumer for per-call terms; SIM-030+'s per-character seam is the
first-consumer change, §5.1). No new value types, no new result enums, no
new `WorldState` members (the loop is policy over shipped managers; the
handlers are bus subscriptions) — `world_state.hpp` is untouched. The
editor needs **no source change**: `SimSession` builds its scheduler via
`installSimulationSystems` ([sim_session.cpp](../../tools/blueprint_editor/src/sim_session.cpp)),
so the editor's manual Step turn becomes a true canonical turn — the loop
joins it automatically, which is exactly what the editor docs anticipated
(*"the decision chain is driven explicitly, stage by stage, never
automatically (integration is SIM-028's)"*). The manual stage buttons stay
(their point is stage-by-stage inspection, and they run the same shipped
compositions). *Flagged:* the editor's turn-log volume grows with decision
events once agents hold objectives — expected, not a defect.

*Amended at implementation (§7.2 D4): "the editor needs no source change"
held for the systems but not for the handlers — `SimSession` also needed
`installDecisionLoop` (the bug hunt's Finding 2: without it the loop's
terminated objectives orphaned their plans for the applied world's
lifetime). The one-line recipe-parity fix landed during the review round.*

### 1.5 Out of scope

- **No threat decisioning** — character-scoped this milestone (the
  movement system's scope rule, verbatim); SIM-039/043 plan through the
  same context with their own `KnowledgeBase` (§3.13's recipe).
- **No attribute or psychology modifiers** (SIM-030/031/037) — the terms
  seam stays at defaults; per-character modifiers are the first-consumer
  change (§5.1).
- **No diagnostic records** (SIM-029) — the event stream with closed
  reason keys is the substrate it will read; the loop adds no records.
- **No order queues, cancellation or re-issue APIs** beyond the existing
  kinds (orders.md's boundary stands).
- **No follow order kind** (D11) — deferred, recorded.
- **No scheduler change** (D2) — no mid-step resolution point, no new
  phases; the M1 turn model stands.
- **No give-up vocabulary or cooldowns** (D7) — silent retry + selection
  self-healing; the recorded limitation stands.
- **No demote API, no auto-suspend policy** — demotion has no consumer
  (objectives.md's first-consumer rule); suspension happens only in
  StayPut's composition (D9).
- **No new event types** (D11) — the catalog is complete.
- **No objective definition catalog or authored goal libraries** (M6 —
  SIM-059–064's tickets).
- **No editor auto-play or new editor surface** (D12) — manual Step stays
  the stepping unit; the stage buttons stay.
- **No movement-ownership token** (SIM-027 D9's deferred refinement) —
  the demote-driven supersede edge stays recorded (D10).
- **No replay/snapshot machinery** (SIM-065) — phase 1 stays reserved.
- **No group semantics, no shared tasks** (SIM-049's concern).

## 2. Ground rules inherited

The house patterns this ticket binds itself to, each with its precedent:

- **The integration ticket composes shipped surfaces — it adds no new
  mechanism.** Every call `runDecisionLoop` makes (`runDecisionSelection`,
  `replan`, `checkPlanValidity`, `completeObjective`, `suspendObjective`,
  `interruptPlan`, `discardPlan`, `insertObjective`, `replaceObjective`,
  `cancelMovement`, the manager queries) ships and is tested; the loop's
  own code is policy, sequencing and the reconciliation matrix. This is
  the ticket's defining rule — the gap is connections, not capability.
- **Events are the reason channel** — every reason rides an event and is
  stored nowhere else (the `ObjectiveAbandonReason` / plan-reason channel
  rule); the loop stores no decision state of its own (the stateless-
  policy precedent, SIM-019/023).
- **Publish after the state is populated; cause before effect** — the
  composition order respects it: StayPut suspends before it interrupts
  (§3.8); the selection commit's event order (`ObjectiveStarted` →
  `ObjectiveAbandoned{kSuperseded}` → `ObjectiveSelected`) is the
  manager/selector's, untouched.
- **Rejections change nothing and publish nothing** — the interpreter's
  validate-first posture survives the rewire verbatim (every failure path
  changes no simulation state; the single deliberate side effect is the
  queued `OrderRejected` — orders.hpp's rule).
- **Determinism** — ascending token order everywhere (the SIM-012 rule,
  explicit sort); fixed check orders; no RNG; no clock reads (the loop
  reads no time — selection, validity, replan and completion are
  clock-free); ordered `std::map` storage throughout; identical setups and
  order sequences yield bit-identical state and event streams.
- **The loop composes one agent at a time** — principle 9's snapshot
  fairness (SIM-026 §5.1: *"one planning call per agent per decision
  phase, one world state per agent per phase"*); cross-agent isolation is
  structural (§3.11).
- **World-owned managers stay world-owned** — the loop holds no state and
  takes no world reference; `WorldState` gains no member (the ownership
  contract, world_state.hpp).
- **Include rules** — `decision_loop.hpp` forward-declares `WorldState`
  and includes nothing but its own guards (no vocabulary is needed — the
  loop introduces no types); the `.cpp` carries the manager, selection,
  planner-via-replan and event includes (the `simulation.cpp` graph).
- **First-consumer rule** — no speculative API: no terms parameter (D12),
  no iteration surface, no give-up values, no follow order kind.
- **No assert/trap idiom** — unreachable cases get a benign fallback and a
  comment (the `direction.hpp:60` precedent); the matrix's defensive rows
  (interrupted-plan replan) are totality, not traps.
- **The three-place event extension and the aggregate asserts are not
  exercised** — no new events (D11), no new value types (D12); noted so
  the absence is a decision, not an omission.

## 3. Design

### 3.1 The decision phase and its turn placement (D1, D2)

The canonical order, after this ticket:

```
phase 4 (system update):
  1. updateMovement             — positions, door crossings, arrivals final
  2. updateActions              — the executor runs engaged plans (SIM-027)
  3. updatePerception           — read-only sampling of the final world
  4. updateKnowledge            — belief prune
  5. generatePersonalObjectives — proposals commit or pool (SIM-020)
  6. runDecisionLoop   NEW     — selection + reconciliation (this ticket)
phase 5 (event resolution):
  knowledge install · the executor's three stamp handlers (SIM-027 D8) ·
  installDecisionLoop's discard handlers (D8) — NEW
```

Why sixth (D1's full argument): the phase reads the turn's **finalized**
facts — after movement and action writes, before the next turn's
perception — so decisions and planning act on the most recent
authoritative state; generation's output feeds selection the same turn;
and the phase writes only decision state, so nothing it does can leak into
the perception sampling that follows (the fairness argument simulation.hpp
makes for `updateActions` extends verbatim — its plan-ledger calls were
already documented as *"the decision chain's, not the world's"*). The
engage→execute lag (a plan engaged this turn starts its first step next
turn) answers SIM-027 §3.3's revisit point: one-turn-lagged execution,
consistent with the one-turn belief lag precedent.

The belief lag (D2): decisions read the `KnowledgeBase` as installed
through the previous turn's phase-5 resolution — the same lag generation
inherits and documents. Accepted; the mid-step-resolution alternative is
a scheduler change SIM-016 reserved for later.

`installSimulationSystems` registers `runDecisionLoop` sixth and nothing
else changes: no new phase, no scheduler edit, no priority mechanism (the
SIM-016 D4 posture — registration order is execution order). The setup
recipe in `simulation.hpp` gains `installDecisionLoop(world);` beside
`installActionExecutor(world);` (both are world-level bus subscriptions
with the once-before-first-resolve precondition).

### 3.2 The per-agent unit of work (D3)

Per live character, ascending token order (the `liveCharacters` pattern —
explicit sort over the `CharacterState` view, replicated in the loop's TU;
the helper is eight lines and stays local rather than shared with
SIM-027's anonymous namespace):

1. **Selection** — `runDecisionSelection(world, agent)` with the default
   terms: sweep (discharging SIM-021's world-wide walk, per agent) →
   collect → score → select → commit, atomic (SIM-023's split hazard never
   arises). The decision it returns is not consumed — the events are the
   record (`ObjectiveSelected`, plus the commit's manager events); the loop
   has no use for the value (first-consumer rule — no terms, no decision
   plumbing).
2. **Reconciliation** — the matrix (§3.3) over the agent's primary
   objective.

The walk is per-agent by design: no agent's unit of work reads another's
holdings, pool entries, plans or knowledge (collection reads the agent's
own set and own pool entries; the planner reads physical world facts and
the agent's own `KnowledgeBase`). Cross-agent isolation is structural —
the same guarantee generation makes, one stage later.

### 3.3 The reconciliation matrix (D7)

The matrix as shipped in D7, restated as the loop's per-agent code path:

```
set = objectives().findSet(world, agent);        // null → nothing
primary = set->primary;                          // null → nothing
if (primary->instance.status != kActive) → nothing
    // suspended: the plan was set aside with it by StayPut's composition
    // (D9); nothing auto-suspends in M2.
plan = plans().find(world, primary->instance.id);
if (!plan)            → inFlight ? nothing        // unreachable in practice:
                          : replan(...)           // a record implies a plan
switch (plan->state):
  kEngaged:
    inFlight(agent)   → nothing                   // SIM-027 §3.10
    checkPlanValidity → kStaleAssumption → replan
                      → kValid          → nothing (the executor runs it)
  kInterrupted:       → replan                    // defensive totality
  kFailed:            → inFlight ? nothing : replan   // the retry row
  kCompleted:         → completeObjective(...)    // the done-judgement
```

`inFlight` is `executions().find(world, agent) != nullptr` — the executor's
const `find`. The deferral is SIM-027 §3.10's rule made the policy: the
replan triggers fire only when the character has no record at hand; the
executor's `kPlanReplaced` stamp remains the safety net, not the policy.
The `kCompleted` row needs no deferral check: the record clears before
`advanceStep` (SIM-027's clear-then-advance ordering), so a record can
never coexist with a completed plan.

**The silent retry, precisely.** `replan`'s result mapping (SIM-026 §3.7):
`kPlannerNoPlan` → `failPlan(kPlannerNoPlan)`. Over a `kFailed` plan,
`failPlan`'s guard answers `kWrongState` (*"a failed plan is already
failed"*) — rejections publish nothing — so a persistently unattainable
goal's retry loop is **event-quiet**: no `PlanFailed` spam, no state
change, one bounded search per turn. Over a planless objective (the
initial-plan row), `failPlan`'s no-plan precondition answers the same
`kWrongState` — the finding is the result value, which the loop discards
(the recorded limitation, §3.12). The self-healing argument: selection
switches the primary away from dead weight when a challenger beats it by
the margin (the hysteresis keeps the switch sticky, so the loop does not
oscillate between two unattainable goals either).

### 3.4 Planning through `replan` — the single planning entry (D7)

The loop never calls `GOAPPlanner::plan` directly. `PlanManager::replan`
is the composition SIM-026 §5.1 recommended (*"or let `replan` do context
construction + engage in one step"*): holding → status → absorb guard →
objective validity → context construction (from `WorldState` alone — the
Environment owns the graph) → planner call → result mapping → `engage`.
Every planning need in the matrix — initial plan, stale replan, failed
retry — routes through it, so the check order, the event order
(`PlanReplanned` before `PlanEngaged` over an existing plan) and the
differential run identically for all three. The planner's determinism
(SIM-025: the same context, byte-identical results) is inherited whole.

The validity pre-check is load-bearing: `replan`'s `kObjectiveInvalid`
row routes an invalid objective to the composed abandon path — but the
chain's sweep already ended invalid holdings before selection ran, so the
row is defensive totality (the same posture as the matrix's interrupted
row), not a live path.

### 3.5 The done-judgement: `completeObjective` composition (D7)

The `kCompleted` row discharges SIM-027 D13's billing: the executor
writes progress `1.0` and mints nothing; the loop composes the
objective-layer report — `completeObjective` (erase + cascade included —
the manager's wrapper; the loop never erases itself). Empty-plan
engagements (D10 — the goal was already true) land in the same row one
turn later: the engage completes the plan, and the following turn's
reconciliation sees `kCompleted` and completes the objective. The
one-turn observation lag is the loop's uniform rule (state changes made
this turn are observed next turn — the same rhythm the executor's
consumption already has) and is recorded as such (§3.12).

The cascade interaction is the manager's, untouched: completion empties
the primary slot → the best eligible secondary promotes → the following
turn's reconciliation plans the new primary. The chain continues without
a special case.

### 3.6 Orphan reclamation: the discard handlers (D8)

`installDecisionLoop` subscribes two thin handlers (the
`installActionExecutor` shape — thin, world-taking, stamped-once-per-world
posture):

```
ObjectiveCompleted → world.plans().discardPlan(e.objective)
ObjectiveAbandoned → world.plans().discardPlan(e.objective)
```

Coverage, site by site: sweep invalidation (`ObjectiveAbandoned
{kTargetInvalid}`), replacement displacement (`{kSuperseded}`),
`purgeAgent` reclamation (`{kExplicit}`), the done-judgement
(`ObjectiveCompleted`), the persistence differential (`{kPlanFailed}` —
`failPlan` discards internally; the handler's discard is a no-op erase),
and owner death (the lifecycle bridge's path). One mechanism, every site;
the discard publishes nothing (the terminal event is the plan's discard
record — SIM-026 D8 verbatim).

Timing is phase 5 — the turn the objective ends — and it is safe within
the turn: the executor's record paths read plans by the record's
objective id, and a record whose objective ended settles through its
holding-invisible / plan-null paths (`ActionInterrupted{kObjectiveEnded}`
or the consume matrix's plan-null row) regardless of whether the plan
entry still exists; the discard only removes the entry, and the next
turn's lookups answer null either way. SIM-068's invariant *(2) — "no plan
survives its objective's terminal state"* — holds at every turn boundary.

### 3.7 The order interpreter, rewired (D4, D5, D6)

`interpretOrder`'s signature survives verbatim; the dispatch stays
fail-closed over the closed sum (the `static_assert` visit guard rejects
any untranslated kind — the extensibility recipe D11 leans on). The new
`MoveToRoom` body is D4's ladder: resolve → blueprint room → `kAlreadyTrue`
→ `findPath` validation → replace-or-insert → (on replace) `cancelMovement`.
The validation steps are unchanged from M1; the commit step is the rewire:

```cpp
// the commit (step 5) — replace-or-insert, source kPlayer:
const ObjectiveDefinition def{ObjectiveType::kMoveToLocation,
                              /*priorityDefault*/ 0.0f,
                              /*urgencyDefault*/ 0.0f,
                              ObjectivePersistence::kPersistent};
const ObjectiveTarget target{RoomTarget{room}};
// primary same-type → replace (make-before-break; the displaced abandons
// with kSuperseded; capacity can never block it); else insert:
... objectives().replaceObjective(world, primaryId, def, target,
                                  ObjectiveSource::kPlayer,
                                  kPlayerOrderPriority, newId)
    → kReplaced ? cancelMovement(world, id), kOk
               : collapse-to-kSlotsFull;
... objectives().insertObjective(world, id, def, target,
                                 ObjectiveSource::kPlayer,
                                 kPlayerOrderPriority, newId)
    → kInserted ? kOk
                : reject(kSlotsFull);   // kSlotsFull ∪ kIdExhausted (D5)
```

`ObjectivePersistence::kPersistent` is authored deliberately: the player's
intention survives plan failure and interruption (the differential's
persistent half — a single plan failure must not end the player's order);
`kTransient` would be wrong for a player command. `priorityDefault` stays
0.0f — scoring reads the explicit channel, never the seed (SIM-022's
ruling); `urgencyDefault` stays 0.0f (the rule table authors zeros too).

The replace-path `cancelMovement` (D4's step 6) is the one operational
exception to "no low-level prescription," and it earns its place twice
over. *Semantics:* M1 pinned that a newer move order supersedes the
in-flight movement immediately (test_orders); cancelling preserves that
observable behaviour through the pipeline — the agent stops its current
walk and the new plan re-routes from the live position. *Hygiene:* it
retires the replace-driven stamp edges before they can occur — the old
movement's terminal (`kCancelled`) lands on the **old** record (still in
flight at issue time; the new record does not exist until the new plan's
step starts, two or more turns later), so the no-ownership-token collision
class (SIM-027 D9's deferred refinement) never fires on this path. The
movement.hpp authorised-callers documentation names the order channel's
cancel (StayPut's, and now the replace path's) — the same authorisation
class, one more caller.

`kRouteRejected` retires from the order path (D4): the value stays in the
enum (append-only), `OrderRejected` can still carry it in principle, but
no order-path producer exists — geometry failures now surface at execution
(`ActionFailed`→`PlanFailed`), and topology failures keep reporting as
topology failures at issue time (`kUnreachable`).

### 3.8 StayPut: cancel, suspend, set aside (D9)

The body (D9's ladder): `cancelMovement` (always — idempotent, the M1
behaviour) → primary lookup → if `kActive`: `suspendObjective`, then if a
managed plan exists and is `kEngaged`: `interruptPlan(id,
kObjectiveSuspended)`. No `kStay` objective is created (the formality
argument, D9). The composition order is cause-before-effect:
`ObjectiveSuspended` precedes `PlanInterrupted`.

The executor's side is shipped and tested (SIM-027's `kInterrupted`-plan
reconciliation): an interruptible in-flight action ends
`ActionInterrupted{kPlanInterrupted}`; an uninterruptible one (the door
ops) runs to completion with its index preserved for a later resume —
the plan-level interruption is unconditional (SIM-026 D6) and the
reconciliation is the executor's, exactly as SIM-026 §5.1 assigned it.
The suspended objective is inert (not eligible, not pursued, slot
retained); nothing in M2 auto-resumes it — a later same-type order
replaces it cleanly (make-before-break over a suspended displaced), a
different-type order onto a full set reports `kSlotsFull` (D5's honest
edge).

### 3.9 What the loop deliberately does not do (D10, D11)

**No interruption of demoted plans.** The `kPromoteHeld` swap leaves the
displaced primary's plan `kEngaged` — inert (the executor reads only the
primary's plan), seamless on re-promotion. The cost, recorded with its
full analysis: the demoted objective's **in-flight record keeps
consuming** (the executor reads records unconditionally — SIM-027's
one-transition rule; the slot check lives in the start path, not the
consume path). So when the new primary's first step is a move, its
`startMovement` supersedes the demoted objective's still-running movement,
and the supersede terminal (`MovementInterrupted{kSuperseded}`, published
phase 4) stamps the character's one record slot — which by then may hold
the **new** action's record (no movement-ownership token: SIM-027 D9's
deferred refinement). The edge self-heals deterministically: the new
action interrupts (`ActionInterrupted{kSuperseded}`, plan untouched), the
following turn restarts it against the now-quiescent movement (the old
movement ended with the supersede; the fresh `startMovement` commits
without a supersede event), and it arrives. The behaviour is pinned by
§6's recorded-edge test. The clean fix — the movement-ownership token —
stays deferred (SIM-027 §7.3's record; SIM-068 records the assumption);
interrupting demoted plans (`kSelectionSwitch`) would settle the record
cleanly but reintroduce a resume dependency and an event pair for no
behavioural gain (first-consumer rule).

The arrival variant of the same class (the demoted objective's movement
arriving naturally while its record is still in flight, after the
objective was abandoned by a replace) publishes an honest
`ActionCompleted` on a dead objective: the movement's work (the arrival)
did happen; the objective's ending is recorded separately. Recorded, not
fixed — the ownership token covers both.

**No auto-suspension, no demotion, no give-up** (D7/D9's scopes) — the
loop suspends only in StayPut's composition, never demotes, never
abandons on its own judgement (the manager's abandonment sites are
shipped rules: sweep, replacement, differential, purge).

**No follow order kind** (D11) — deferred; the fail-closed visit is the
extensibility guard.

### 3.10 Events: the record channel, unchanged (D11)

No new event types — the catalog is complete for the loop. The record
channel, moment by moment:

| Moment | Record |
|---|---|
| Order committed (insert) | `ObjectiveStarted` (manager-published; source `kPlayer`) |
| Order committed (replace) | `ObjectiveStarted` → `ObjectiveAbandoned{kSuperseded}` → `MovementInterrupted{kCancelled}` (the cancel) |
| Order rejected | `OrderRejected` (carries the `OrderResult` value — now including `kSlotsFull`) |
| Decision made (incl. retain) | `ObjectiveSelected` (the selector's record; per agent per turn — D3's accepted volume) |
| Selection committed a switch | the commit's manager events (`ObjectiveStarted`/`ObjectiveAbandoned{kSuperseded}`/promotion — no event for the promotion itself, the shipped rule) |
| Initial plan engaged | `PlanEngaged` |
| Replan (over an existing plan) | `PlanReplanned` → `PlanEngaged` |
| Plan completed | `PlanCompleted` |
| Plan failed | `PlanFailed` (with the planner's sub-reason where applicable — SIM-029's key) |
| Objective completed | `ObjectiveCompleted` |
| Objective abandoned (any site) | `ObjectiveAbandoned` (the reason names the site) |
| StayPut's set-aside | `ObjectiveSuspended` → `PlanInterrupted{kObjectiveSuspended}` |
| Action lifecycle | SIM-027's four events — untouched |

The discard handlers publish nothing (D8 — the terminal event is the
plan's discard record). The silent retry publishes nothing (D7 — recorded).

### 3.11 Determinism

The loop is deterministic by construction, on the house's standing rules:

- **Ascending token order** — the live-character walk sorts explicitly
  (the SIM-012 rule, the `liveCharacters` pattern); every agent's unit of
  work runs in that fixed order.
- **Fixed check orders** — the matrix's rows are a switch (total, one
  verdict per state); the interpreter's validation ladder is ordered
  (first failure wins — the `OrderResult` shape survives); the selection
  chain's order is shipped (sweep→collect→score→select→commit).
- **No RNG, no clock** — the loop reads no randomness and no time
  (selection, validity, replan, completion and the discard handlers are
  all clock-free — SIM-026 D2's *"no clock-derived state"* inherited).
- **Ordered storage throughout** — `std::map` keyed by typed ids at every
  layer the loop touches; no unordered container in any decision path.
- **Cross-agent isolation** — structural (§3.2): no agent's unit of work
  reads another's decision state; everyone plans against the same
  physical snapshot (the phase writes no world state).
- **Handler delivery order** — the discard handlers are thin and
  order-independent (the discard is idempotent; the events it consumes are
  terminal facts); subscription order cannot change the outcome.

Identical setups and identical order sequences produce bit-identical
state and event streams — the standing AC, pinned by §6's determinism
test.

### 3.12 Guarantees

What the ticket's code guarantees, each testable in §6:

1. **The chain runs end to end** — an order's objective is selected,
   planned, executed and completed without caller intervention beyond the
   order itself (§6 test 7 — the ticket's scenario).
2. **No orphan plan survives a terminal objective** — the discard
   handlers, at every ending site, at phase 5 (D8; §6 test 5).
3. **A held `kActive` objective with no plan is never executed** — the
   executor's no-current-step rule (SIM-027 D3) + the loop's initial-plan
   row (D7).
4. **A `kCompleted` plan's objective is completed within one turn** — the
   reconcile cadence (D7; §6 test 4).
5. **The order path never commits movement** — no `startMovement` from
   `interpretOrder`; the only movement writes are the two cancels (D4/D9;
   §6 tests 10–14 pin the interpreter tier).
6. **Replace semantics are M1-faithful** — a same-type order replaces the
   primary, stops the current walk, and the old plan is reclaimed (§6
   test 9).
7. **Silent retry is event-quiet** — a persistently unattainable
   objective's retries publish nothing and store nothing (D7; §6 test 6
   pins the quietness and the bound).
8. **Determinism** — §3.11's rules, pinned end to end (§6 test 14).
9. **The demote-driven supersede edge self-heals deterministically** —
   the recorded edge's pinned behaviour (D10; §6 test 13).

Recorded limitations (the honest list):

- **One-turn belief lag** (D2) — decisions act on knowledge at most one
  turn old; the same lag generation inherits.
- **One-turn engage→execute lag** (D1) — a plan engaged this turn starts
  its first step next turn.
- **One-turn observation lag in reconciliation** — state changes made by
  the loop this turn (an empty-plan engage's completion, a cancel's
  record settling) are observed by the loop next turn; the uniform rhythm,
  not a special case.
- **Silent findings** (D7) — a persistently unattainable objective's
  planner verdict is invisible in the event stream; SIM-029 can surface
  it from queries.
- **The demote-driven supersede edge** (D10) — self-healing, two-turn
  cost; the ownership token is the deferred clean fix.
- **Retain-event volume** (D3) — one `ObjectiveSelected` per agent per
  turn, accepted as the decision log.
- **The StayPut slot edge** (D9) — a different-type order onto a full
  suspended set reports `kSlotsFull`.
- **`kRouteRejected` retired from the order path** (D4) — the value stays;
  no order-path producer exists.

### 3.13 Extensibility: the recipes this design leaves open

- **Gated or event-driven reconsideration** (D3's rejected alternatives) —
  the loop's walk is the single insertion point; a dirtiness flag or a
  trigger subscription replaces the unconditional run without touching
  the unit of work.
- **A give-up policy** (D7) — when diagnostics (SIM-029) show the silent
  retry biting, the appended `ObjectiveAbandonReason` value + a terminal-
  verdict row in the matrix is the local change; the result values already
  carry the planner's `NoPlanReason`.
- **Per-character decision terms** (SIM-030/031/037) — `runDecisionSelection`
  already takes terms; the loop's default-terms call is the seam; attribute
  and psychology modifiers enter through the terms tables, the first-
  consumer change (§5.1).
- **The follow order kind** (D11) — one variant alternative + one
  translation case in the fail-closed visit; the `kFollow` objective type,
  the planner mapping (knowledge-gated) and the action all ship.
- **Threat decisioning** (SIM-039/043) — threats plan through the same
  `PlanningContext` with their own `KnowledgeBase` (SIM-025's lens rules
  are per-planner by construction); the loop is character-scoped, and
  generalising the walk is that ticket's first step.
- **The movement-ownership token** (SIM-027 D9's deferred refinement) —
  the clean fix for both supersede-edge variants (D10); the record-keyed
  stamp entry points are the seam.
- **Mid-step bus resolution** (D2) — SIM-016's reserved scheduler
  extension; the loop's placement makes it unnecessary for M2.
- **Order kinds and queues** — the closed variant + the fail-closed visit
  (orders.hpp's extensibility note, verbatim); SIM-018/019's persistence
  now exists, so an order lifecycle is a manager-level composition, not a
  new layer.

## 4. Files

**New:**

- `include/barricade/world/decision_loop.hpp` — the two free functions
  (`runDecisionLoop`, `installDecisionLoop`) with the file-level design
  documentation; forward-declares `WorldState`; includes nothing else
  (no types are introduced — D12).
- `src/world/decision_loop.cpp` — the loop's implementation: the
  `liveCharacters` walk (the SIM-012 rule, replicated), the unit of work
  (selection + reconciliation matrix), the StayPut-adjacent composition
  helpers if the interpreter needs them (none — the interpreter composes
  directly), the two discard handlers.
- `tests/test_decision_loop.cpp` — the `[decision-loop]` suite (§6).
- `docs/systems/decision-loop.md` — the high-level system doc (the house
  pattern: one doc per system; the proposal's design distilled, with the
  matrix, the record-channel table and the recorded limitations).

**Modified:**

- `include/barricade/world/orders.hpp` — `OrderResult::kSlotsFull`
  (appended; documented), `kPlayerOrderPriority` (the D6 constant), the
  file-level documentation rewired (the M1 direct-translation description
  replaced; the signature-survives promise kept).
- `src/world/orders.cpp` — the `MoveToRoom` body rewired (D4's ladder);
  the `StayPut` body extended (D9's composition); the unreachable-rejection
  documentation (D5).
- `include/barricade/world/simulation.hpp` + `src/world/simulation.cpp` —
  the canonical list grows to six (the decision phase sixth; the doc
  comments extended — the fairness argument, the recipe, the
  world-level-subscription note); *"all five systems"* → six.
- `include/barricade/world/movement.hpp` — the authorised-callers
  documentation: the order channel's `cancelMovement` (StayPut's, and the
  replace path's — D4/D9).
- `CONTEXT.md` — the *Order* definition (§4.1); possibly a *Decision
  loop* vocabulary entry (§4.1).
- `docs/systems/orders.md`, `docs/systems/objectives.md`,
  `docs/systems/planning.md`, `docs/systems/action-execution.md`,
  `docs/systems/turn-resolution.md`, `docs/systems/blueprint-editor.md` —
  the wiring-status sections flip to wired; the belief-lag question
  resolved (accepted); the canonical list updated; the editor's Step turn
  documented as running the full loop.
- `tests/test_orders.cpp` — the migration (§6's migration list).
- `tests/test_simulation.cpp` — the order-in-scheduled-task case inverts;
  the installer case grows to six systems (§6).
- `tests/test_editor_turns.cpp` / `tests/test_sim_session.cpp` — pin
  verification (the turn-log volume; the no-objective no-op) (§6).

**Unchanged, explicitly** (the integration composes, never modifies):

- `include/barricade/world/world_state.hpp` — no new members (D12).
- `include/barricade/world/events.hpp` — no new events (D11).
- `goap_planner.hpp/cpp`, `plan_manager.hpp/cpp`, `objective_manager.hpp/
  cpp`, `objective_selection.hpp/cpp`, `objective_scoring.hpp/cpp`,
  `objective_candidates.hpp/cpp`, `objective_generation.hpp/cpp`,
  `action.hpp/cpp`, `action_executor.hpp/cpp` — zero changes; every
  surface the loop calls ships and is tested (§2's first rule).
- `tools/blueprint_editor/` — no source change (D12: `stepTurn` adopts
  the loop automatically via `installSimulationSystems`); only its tests'
  pins are verified.

### 4.1 `CONTEXT.md`

The *Order* definition's second sentence is the M1 description — it lies
after this ticket (*"An order is translated into movement intentions (an
explicit route for the movement system to execute)"*). It becomes the
pipeline description: an order is translated into an **objective** — the
agent's durable *why* — and never prescribes low-level actions; routing,
planning and execution are the decision pipeline's. The *Avoid* list is
untouched. The *Objective* entry's *"Objectives originate from player
orders or from the agent's own generation"* is already true and stays.

A *Decision loop* vocabulary entry is proposed under *Planning* (the
house's one-concept-one-entry discipline): the per-turn composition that
selects, plans, reconciles and completes — one sentence of what, one of
what it is not (not a system above the managers; policy over shipped
surfaces), the _Avoid_ list (`decision engine` — the ticket's own phrase,
deliberately not the type's name). Flagged: if the entry feels like
over-vocabulary, the *Order* rewrite alone carries the change — the loop
is documented in its system doc either way.

### 4.2 New API surface at a glance

| Name | Kind | Role |
|---|---|---|
| `decision_loop.hpp`: `runDecisionLoop(world)` | free function | The per-turn decision phase — the sixth canonical system: per agent, selection + reconciliation (§3.1–3.3) |
| `decision_loop.hpp`: `installDecisionLoop(world)` | free function | The discard handlers (`ObjectiveCompleted`/`ObjectiveAbandoned` → `discardPlan`); once per world, before first resolve (§3.6) |
| `orders.hpp`: `OrderResult::kSlotsFull` | enum value | The full-set report; `OrderRejected` carries it; `kIdExhausted` collapses into it (D5) |
| `orders.hpp`: `kPlayerOrderPriority` | `inline constexpr float` | 1.0f — the player-priority authoring point; the single place the number is spelled (D6) |

The canonical system list grows from five to six; the setup recipe gains
`installDecisionLoop(world);`. No other surface changes — no new types,
no new events, no new managers, no `WorldState` members.

## 5. Resolved questions

- **Why sixth in phase 4, and not before `updateMovement` for same-turn
  execution?** Freshness and flow decide it (D1): the phase must read the
  turn's finalized facts (positions after movement and action writes) and
  feed on the current turn's generation output; placement before movement
  reads stale positions and misses generation by a full turn. The
  one-turn engage→execute lag is the cost, and SIM-027 §3.3 pre-blessed
  exactly this rhythm.
- **Why every turn, and not gated or event-driven?** The stateless-policy
  precedent (SIM-019/023's hysteresis rulings) forbids the stored
  dirtiness state a gate needs, and event-driven reconsideration puts
  decision composition inside phase-5 resolution, entangling handler
  order with fairness. The unconditional walk is total, deterministic and
  cheap (selection is arithmetic; replanning is trigger-gated); the
  retain-event volume is the accepted price of the decision log (D3).
- **Why `replan` for everything — and not a separate initial-plan path or
  `resumePlan`?** `replan` *is* the composition SIM-026 §5.1 recommended
  (validity → context → planner → engage, one step), and it is total over
  the matrix's states (planless, engaged, failed — all re-plannable; only
  `kCompleted` absorbs). `resumePlan` would preserve an index the
  automatic loop never interrupts (D10 leaves demoted plans `kEngaged`),
  so it has no M2 consumer — first-consumer rule.
- **Why stateless silent retry, and not a give-up vocabulary or a
  cooldown?** The no-plan verdicts are not all terminal (`kGoalUnsatisfiable`
  on a follow target is a belief fact that can change), and the system
  self-heals through selection switching (D7). A give-up value would lie
  about recoverable cases; a cooldown needs stored state. The retry's cost
  is one bounded search per turn, event-quiet (the `failPlan` guard
  absorbs the repeat) — recorded, and SIM-029 can surface the repeats from
  queries when they matter.
- **Why handler-based discard, and not loop-side or an orphan scan?** The
  loop cannot enumerate plans (no iteration surface — adding one would
  violate the first-consumer rule) and cannot observe every ending site
  (sweep, replacement, purge end objectives inside calls it does not
  intercept). The handlers discharge all sites with the house's thin-
  handler pattern, at phase 5, publishing nothing (D8).
- **Why a new `kSlotsFull` value, and not a collapse?** The honest-
  vocabulary precedent (`kRouteRejected` vs `kUnreachable` — SIM-015 D5):
  a full set is a normal, reachable state with a distinct cause and a
  distinct caller response; folding it would mis-report. The *unreachable*
  `kIdExhausted` collapses (documented) — the asymmetry is deliberate:
  reachable cases get honest values, unreachable ones get documented
  collapses.
- **Why priority 1.0?** SIM-022 established the scale and left the
  authoring to this ticket; the principal-agent reading (the player's
  order outranks self-generated wants) wants the top of the scale, and
  +0.15 over the rule table's 0.5 clears the 0.05 switch margin
  decisively. If M3 ever wants agent resistance, the constant is the one
  place to edit (D6).
- **Why does the replace path cancel movement, and not let the new plan's
  move step supersede later?** Two reasons (D4/§3.7): M1 pinned the
  immediate supersession as observable behaviour (test_orders), and the
  early cancel lands the old movement's terminal on the **old** record —
  retiring the no-ownership-token collision class on this path before it
  can fire. The cost (re-routing from the live position instead of
  resuming the old route) is the pipeline's normal behaviour anyway.
- **Why no `kStay` objective for StayPut?** Its goal (the current room)
  is already true at entry — the planner ships the empty-plan case, the
  engage completes it at once, and the "hold" it would record lasts one
  decision cycle. The actual hold is the cancel plus the suspend-aside
  (D9); the `kStay` type stays reserved for generation, where a rule can
  give it a lifecycle to live in.
- **Why do demoted plans stay `kEngaged`?** The executor reads only the
  primary's plan (SIM-027 D3), so a demoted plan is inert; interrupting
  would add an event pair and a resume dependency for no behavioural gain
  (D10). The recorded supersede edge self-heals deterministically, and
  the ownership token remains the deferred clean fix.
- **Why keep `findPath` validation at issue time, and not delegate
  reachability to the planner?** The issue-time report is the player-facing
  channel SIM-015 built (*"report unreachable destinations"*); deferring
  it to planning would delay the report a decision cycle and mis-place a
  topology fact in the decision layer. The validation-only query commits
  no route, so it prescribes nothing (D4).
- **Why no new events?** The catalog is complete for every moment the loop
  creates (§3.10's table) — the order path's records are the manager's
  objective events, the loop's own moments are plan-layer events, and the
  discard handlers publish nothing by design (the terminal event is the
  record). The three-place rule stays unexercised.
- **Why does the loop take no terms?** First-consumer rule: no M2 consumer
  exists for per-call terms (the defaults are the policy); SIM-030+'s
  per-character modifiers are the seam's first consumer (§5.1).

### 5.1 Notes for downstream tickets

- **SIM-029 (decision diagnostics):** the event stream is the record
  channel, and this ticket completes it — every moment of the pipeline now
  publishes (the §3.10 table is SIM-029's index). "Why did it decide"
  reads `ObjectiveSelected` + the commit's events; "why did it replan"
  reads the `PlanReplanned`-centre stream; "why did the objective die"
  reads `PlanFailed` → (`ObjectiveAbandoned{kPlanFailed}`, transient only)
  versus the direct endings' reasons. The **silent findings** (D7's
  recorded limitation) are query-only facts — the held set plus the
  planner's absence of plan is the record; surfacing them is SIM-029's
  call, and the loop's verdict values (`PlanReplanResult`) are the stable
  keys it would read. No new reasons were added; the enums are append-only
  and ready.
- **SIM-065 (replay):** the loop is deterministic (§3.11) — a replayed
  operation sequence reproduces it byte-identically. The journal needs no
  new record types: the loop's calls are manager operations (the existing
  journal vocabulary) and the order issuance is already recorded (orders
  are issued at issue time, SIM-016's note). The handler subscription
  order (install order) is part of the replayed configuration.
- **SIM-066 (decision explanation model):** the decision records are
  events (`ObjectiveSelected` carries the winner, the totals and the
  margin); the reconcile's outcomes are manager events. The loop adds no
  explanation surface of its own — the model reads the stream.
- **SIM-067 (performance profiling):** the per-turn cost centres are (1)
  selection per agent (arithmetic over ≤3 holdings + pool — cheap) and
  (2) the trigger-gated replans (bounded by `PlanningBounds`; the silent
  retry's repeats are the worst case — D7's recorded cost). The loop's
  walk is one sort + a fixed pass.
- **SIM-068 (invariant checks):** the postconditions this composition
  mints: **(1)** no plan survives its objective's terminal state (the
  discard handlers — enforced at phase 5, §3.6); **(2)** a held `kActive`
  objective with no plan is never executed (the executor's rule + the
  initial-plan row); **(3)** a `kCompleted` plan's objective is completed
  within one turn (the reconcile cadence); **(4)** the demote-driven
  supersede edge — recorded self-healing (D10); the ownership token is
  the deferred clean fix, and the invariant's assumption is that a
  supersede stamp may land on a record it does not belong to (self-heals
  in two turns).
- **SIM-030/031/037 (attributes, personality, psychology):** the terms
  seam — `runDecisionSelection` takes `EvaluationTerms`/`SelectionTerms`;
  the loop's default-terms call is the seam, and per-character modifiers
  enter through the terms tables (the first-consumer change; SIM-022's
  recorded lever — *"the priority channel or a terms edit"* — with the
  priority channel now authored at D6's constant).
- **SIM-039/043 (threats):** threats plan through the same
  `PlanningContext` with their own `KnowledgeBase` (SIM-025's per-planner
  lens rules); the loop is character-scoped (the movement system's scope
  rule) — generalising the walk is that ticket's first step (§3.13's
  recipe).
- **The blueprint editor:** `stepTurn` now runs the full loop (D12) — the
  manual Step turn is a true canonical turn; the stage buttons stay
  (inspection); the turn-log volume grows with decision events once
  agents hold objectives (expected — flagged at D12). The manual
  `issueObjective` surface stays documented as the pre-SIM-028 issuance
  path (the order path is the shipped producer of `kPlayer` objectives
  from now on).
- **M6 scenarios (SIM-059–064):** the order kinds and queues recipe
  (§3.13) — the closed variant + the fail-closed visit, with the manager's
  persistence now in place beneath them.

## 6. Verification

`tests/test_decision_loop.cpp` (tagged `"[decision-loop]"`, `TEST_CASE`s
prefixed `"Decision loop: …"`), following the `test_action_execution.cpp`
suite style — system-tier: real `WorldState`s with compiled blueprints
(the programmatic-world pattern), real holdings made through the manager,
real plans through the planner (the chain's own components — no mocks),
`EventRecorder` for the event stream, and the canonical
`installSimulationSystems` + `installDecisionLoop` setup for the turn-
tier tests (the installer composition is the ticket's subject — the tests
run the shipped registration, not a hand-rolled order).

**Unit tier (the composition's rules):**

1. **Cadence and ordering** — the loop runs after generation in the same
   turn: a candidate generation commits is selectable the same turn (the
   `ObjectiveSelected` stream places it after the `ObjectiveStarted`
   generation event); the walk is ascending token order (two agents, a
   deterministic decision pair).
2. **The reconciliation matrix, row by row** — no plan → `PlanEngaged`
   (initial plan); engaged + stale → `PlanReplanned` + `PlanEngaged` (the
   stale belief constructed through the shipped belief path); engaged +
   valid → nothing (the executor's tier, re-verified); failed → retry
   (`kPersistent` held); completed → `ObjectiveCompleted` + the plan
   reclaimed at phase 5; suspended/none/dead → nothing. Each row's
   no-side-effect neighbours are silent (the rejections publish nothing).
3. **The in-flight deferral** — a stale plan with a record in flight does
   not replan this turn (the record at hand); the following turn (record
   settled) it replans. SIM-027 §3.10's rule, pinned.
4. **The done-judgement and the empty plan** — a `kCompleted` plan's
   objective is completed within one turn (the observation lag); an
   empty-plan engagement (the already-satisfied goal) completes the same
   way the turn after; the cascade promotes after completion (the chain
   continues).
5. **Orphan reclamation, site by site** — each ending site (sweep
   invalidation, replacement displacement, `purgeAgent`, completion, the
   differential's discard) leaves no plan behind at phase 5; the discard
   publishes nothing; the double discard (differential + handler) is a
   no-op.
6. **Silent retry** — a persistently unattainable objective (the follow
   target unknown) retries every turn: the stream carries no `PlanFailed`
   after the first, the objective stays held, and selection can still
   switch away from it when a challenger beats it by the margin (the
   self-healing, pinned).
7. **Determinism** — two identical setups and order sequences produce
   bit-identical state and event streams (the standing AC, the
   `test_simulation.cpp` pattern).

**End-to-end tier (the ticket's acceptance criteria):**

8. **The ticket's scenario** — rooms A–B–C, door AB closed, BC open;
   `MoveToRoom(C)` order → the `kPlayer` objective commits (priority
   1.0, `kPersistent`); selection retains/commits (`ObjectiveSelected`);
   the plan engages with the open-door step (the planner's D6 mapping);
   the executor runs it (the action lifecycle events; door AB opens;
   positions change through the mapped operations); the character arrives
   at C; `PlanCompleted` → the loop composes `ObjectiveCompleted`; the
   plan is reclaimed. The AC chain, end to end, in one test.
9. **Recovery from a failed plan** — the plan's move step fails under the
   character (the door on the planned route closed externally before the
   step resolves; validate-once / the movement give-up path) →
   `ActionFailed` → `PlanFailed(kExecutionFailed)` → the differential
   (persistent: held) → the next decision phase replans → the fresh plan
   re-opens the door → the agent recovers and arrives. AC6, pinned.
10. **Replace mid-pursuit** — `MoveToRoom(C)` in pursuit → `MoveToRoom(B)`
    order → `replaceObjective` (`kSuperseded`) → the movement cancels
    (`kCancelled`) → the old plan is reclaimed (phase 5) → the in-flight
    action settles (`kObjectiveEnded` or the cancel path) → the new
    objective is planned → arrival at B. AC1's "modifies intentions",
    pinned with M1's immediate-supersession semantics (D4).
11. **StayPut's set-aside** — in pursuit → StayPut → the movement cancels,
    the objective suspends, the plan interrupts (`kObjectiveSuspended`);
    the agent holds for N turns (no movement, no pursuit); a second
    StayPut is `kOk` (idempotent); a same-type re-order replaces the
    suspended occupant cleanly. AC5's "appropriately interrupted", pinned.
12. **The issue-time reports** — unreachable room → `kUnreachable` +
    `OrderRejected`, no objective created; full set → `kSlotsFull` +
    `OrderRejected{kSlotsFull}`, no objective created; current-room order
    → `kAlreadyTrue`, nothing touched (the M1 pins, re-verified against
    the rewired body); invalid character → `kInvalidCharacter`, silent.
13. **The recorded supersede edge** — the demote-driven self-healing
    (D10): a primary move in flight, a higher-priority different-type
    holding promoted → the new primary's move supersedes the old movement
    → the new action interrupts (`kSuperseded`) → the following turn
    restarts → arrival. The pinned behaviour of the recorded limitation.
14. **Cross-agent isolation** — two agents, one turn: agent A's commit
    (replace or insert) changes nothing of agent B's candidate set,
    decision or plan (the §3.2 structural guarantee, pinned).

**Migration (the M1-behaviour pins change — the largest work item):**

- `tests/test_orders.cpp` — *"a move order results in route selection and
  movement"* → intention-commit assertions (the objective created; no
  movement state change at issue time); *"a newer move order supersedes
  the in-flight movement"* → the replace semantics (test 10's tier);
  *"StayPut cancels in-flight movement and is idempotent"* → extended with
  the suspend-aside composition (test 11's tier); the `kRouteRejected`
  construction retires (no order-path producer — the value stays, the case
  goes); the determinism cases update for the new effects; the
  `kAlreadyTrue` / `kInvalidTarget` / `kInvalidCharacter` pins are
  unchanged (re-verified).
- `tests/test_simulation.cpp` — *"an order issued by a scheduled task is a
  committed plan the same turn"* inverts: the order commits the objective
  the same turn; movement begins through the decision + execution cycle
  (the test's turn count changes); *"the installer's registrations alone
  drive the …"* grows to six systems; the fairness/staleness/determinism
  cases re-verified against the sixth system.
- `tests/test_editor_turns.cpp` / `tests/test_sim_session.cpp` — pin
  verification: the no-objective turn is a no-op for the loop (the
  existing pins pass); the turn-log volume grows only when agents hold
  objectives (no pin breaks).
- `tests/test_action_execution.cpp` — **unchanged**: its *"executor-level
  SIM-028 scenario"* stays the executor-tier version of test 8's story
  (the two tiers coexist by design — the executor tier pins the machinery,
  the loop tier pins the composition).

**Gates (the house's standing verification):** clang++-19 full build;
the full suite green; `[decision-loop]`, `[orders]`, `[simulation]`,
`[editor]` tags re-run; the ASan/UBSan preset clean; the strict-header
gate on `decision_loop.hpp` and `orders.hpp` (the include-TU method);
ctest 1/1.

## 7. Implementation record

### 7.1 Files

**New:**

- `include/barricade/world/decision_loop.hpp` + `src/world/decision_loop.cpp`
  — `runDecisionLoop` (the sixth canonical system: per live character,
  ascending token order, selection + the D7 reconciliation matrix) and
  `installDecisionLoop` (the D8 discard handlers). No new types, events or
  `WorldState` members.
- `tests/test_decision_loop.cpp` — 20 tests (tag `[decision-loop]`):
  the matrix row by row, the deferral rule, orphan reclamation, the
  StayPut-adjacent composition, the recorded supersede edge, cross-agent
  isolation, determinism, the end-to-end timeline, and the review-round
  additions (§7.3): the hold guard, the stale-assumption row, the
  generation→selection cadence, the ascending walk, the cascade through
  the done-judgement, the replace-over-suspended edge, the switch-away,
  and the double-discard edge.
- `docs/systems/decision-loop.md` — the system doc.

**Modified:**

- `include/barricade/world/orders.hpp` + `src/world/orders.cpp` — the
  rewire: `MoveToRoom` commits a `kMoveToLocation` intention
  (replace-or-insert, `kPlayer` source, `kPlayerOrderPriority = 1.0`);
  `findPath` validation-only; `StayPut` = `cancelMovement` + suspend +
  `interruptPlan(kObjectiveSuspended)`; `OrderResult::kSlotsFull` added
  (`kIdExhausted` collapses into it); `kRouteRejected` retired from the
  order path (the value stays — append-only vocabulary).
- `src/world/simulation.cpp` + `include/barricade/world/simulation.hpp` —
  `runDecisionLoop` registered sixth; the recipe docs carry the full
  canonical setup (world-level installs + six systems).
- `include/barricade/world/movement.hpp` — the authorised-callers doc:
  the order channel's `cancelMovement` (StayPut's and the replace path's).
- `include/barricade/world/events.hpp` — the `OrderRejected` payload doc:
  the fire-reason list corrected (`kSlotsFull` in, `kRouteRejected`'s
  retirement noted — the doc had gone stale in both directions; no type
  change).
- `tools/blueprint_editor/include/barricade_editor/sim_session.hpp` +
  `src/sim_session.cpp` — the recipe parity fix (§7.2 D4): `apply` now
  installs `installDecisionLoop` beside `installActionExecutor` (the
  editor's orphaned-plan leak, the bug hunt's Finding 2).
- `CMakeLists.txt` + `tests/CMakeLists.txt` — the new sources.
- `tests/test_orders.cpp` — migrated to intention-commit semantics (the
  §6 migration list, executed as written: the route-selection pin
  inverted, the supersede tiers, the StayPut composition, the
  `kRouteRejected` construction retired, `kSlotsFull` pinned).
- `tests/test_simulation.cpp` — the four restructuring deviations of
  §7.2 D1; the installer case grows to six systems.
- `tests/test_objective_generation.cpp` + `tests/test_objective_candidates.cpp`
  — the `walkTo` helpers commit movement directly (the order path no
  longer starts movement); Case 10's fixture takes the full canonical
  recipe (§7.2 D2) and samples the follow-holding per turn.
- `CONTEXT.md` — the *Order* rewrite (§4.1, as proposed); the *Decision
  loop* entry under *Planning* (as proposed); the *Plan* entry's
  SIM-028 clause and the *Turn* entry's distance-budget sentence updated
  to the pipeline description.
- `docs/systems/orders.md` — rewritten for the intention-commit
  semantics. `docs/systems/turn-resolution.md` — six systems, the
  phase-3 visibility and fairness point 7 (decision phase), the full
  recipe, the belief lag resolved (accepted, D2), the editor bullet.
  `docs/systems/objectives.md`, `docs/systems/planning.md`,
  `docs/systems/action-execution.md`, `docs/systems/actions.md`,
  `docs/systems/blueprint-editor.md` — the wiring-status statements
  flipped to wired.

### 7.2 Deviations from the proposal text

**D1 — The composed pipeline broke four M1-era `[simulation]` tests; the
tests were restructured, not the engine.** The §6 migration list
anticipated the scheduled-task inversion and the installer case, but not
the knock-on effect of generated wants *executing*: under the composed
pipeline a character's `kFollow` secondary (committed while the ordered
move held the primary) is promoted when the move completes, and the
character chases the group — cross-room ping-pong in multi-character
scenes (the shipped composition per D11/D7; the house rule "integration
composes shipped surfaces, adds no new mechanism" forbids engine guards
here). The four tests were restructured around measured timings
(per-turn tracers), keeping each test's original intent:

- *three-characters*: arrival facts pinned at each character's arrival
  turn (snapshot on the first `MovementCompleted`), early exit once both
  captured — belief ages stay far inside the 30 s prune window; c's
  never-moved and the perception assertions unchanged.
- *scheduled-task*: inverted as the proposal foresaw, but pinned as
  intention-commit (the same turn: the `kMoveToLocation` objective with
  `RoomTarget`, its plan laid, movement idle) + eventual self-executed
  arrival (bounded loop) — not a new fixed turn count, which would be
  brittle against the plan's door-step shape.
- *stale-beliefs*: the two-room version is unfixable (a lone leaver's
  chase returns to the watcher's room ~1 step before its belief would
  prune — re-observation always wins, structurally). Restructured as a
  four-character chain in which the two travellers mutually follow each
  other (spawn order pins the lowest-token tie-break) and never return
  to room A; the watcher's belief about the leaver prunes for good while
  the belief about the stay stays fresh.
- *installer 8b*: the bare fixture has no decision pipeline, and orders
  no longer start movement — the walk is seeded directly
  (`findPath` + `startMovement`, the pre-SIM-028 order semantics); the
  registration-order probes are unchanged.

**D2 — `test_objective_generation.cpp` Case 10 carried the fixture
install gap; fixed with the full recipe + per-turn sampling.** The
end-to-end generation case registered the six systems but not the
world-level installs: without `installActionExecutor`'s stamps an
arrival record never drains, and the reconciliation defers
`completeObjective` while a record is in flight — beta's ordered move
objective never completed, so its generated follow settled in a
secondary slot (the old assertion — beta's *primary* is the follow —
failed). Fixed: the fixture takes the full canonical recipe, and the
assertion samples "both hold the generated follow as primary" per turn
(bounded loop) — under the composed pipeline a same-room follow's
already-satisfied empty plan completes and regenerates, so a fixed turn
count would sample the holding at an arbitrary phase of that cycle. This
is the §3.6 precondition ("once per world, before the first resolve")
billed in the proposal, made concrete: the three world-level installs
are one recipe.

**D3 — The `[editor]` gate could not run in this environment.** The
editor tests build only under `BARRICADE_BUILD_TOOLS=ON`, whose configure
requires GLFW 3.3 (`find_package(glfw3 REQUIRED)` gates the whole tools
subtree, `editor_lib` included); GLFW is not installed here. The §6
claim ("the existing pins pass") was verified by code reading instead:
`SimSession` runs the canonical pipeline via `installSimulationSystems`
(the loop is adopted automatically, D12), the no-objective turn is a
no-op for the loop, and objective-end plan discard is inert for the
session (ObjectiveIds are per-world monotonic — no reuse — and the world
is rebuilt per apply). CI with the tools packages enabled is the
definitive check.

**D4 — `SimSession` did not install `installDecisionLoop`; fixed (the bug
hunt's Finding 2).** The editor sessions run the loop (via
`installSimulationSystems`) but originally not its discard handlers:
objectives that complete inside a session left their plans orphaned in
the plan manager for the applied world's lifetime — a leak this ticket's
loop adoption *introduced* (before SIM-028 nothing completed objectives
in the session), so fixing it is in scope, not a follow-up. Fixed:
`SimSession::apply` now installs `installDecisionLoop` beside
`installActionExecutor` (the same once-before-first-resolve recipe), and
`sim_session.hpp` gains the include. Verified by standalone syntax-check
compile (the tools build needs GLFW — §7.2 D3); the editor tests remain
a CI check. D12's claim stands with the amendment: the editor adopts the
loop *and* its handlers.

**D5 — The hold guard: selection is skipped while an agent's primary is
suspended (the bug hunt's Finding 1, probe-verified; an amendment to D3's
"unconditional selection" wording).** The composed pipeline inverted
StayPut's hold: the selector filters suspended entries out of its
collection, so a suspended primary left selection with *no eligible
incumbent* — and the no-incumbent path promotes the best challenger
unconditionally (SIM-023's pinned promote-over-suspended behaviour,
`tests/test_objective_selection.cpp`'s "the suspended-primary case").
With any held or generated secondary in the scene (routine — generation
inserts into free secondary slots), the hold inverted within one turn:
the secondary was promoted, its plan engaged, and the agent walked again
(probe-verified: MOVING two turns after the order). The downstream broke
too: after the swap, a later same-type order took the *insert* branch
(the primary was no longer the move objective), leaving the suspended
original to linger forever — and answering `kSlotsFull` for a same-type
order on a full set. Fixed in the loop's own code (the ticket's new
file): `runDecisionLoop` skips an agent whose primary is suspended — the
hold check. This realises D9's stated rationale ("the cascade would
promote a secondary and resume pursuit, contradicting 'hold'") without
touching any shipped contract: the selector's promote-over-suspended
behaviour is unchanged at the API (SIM-023's pins hold), and the loop
simply does not consult it during a hold. Exits from the hold all work
through the order path (a same-type order replaces; a different-type
order inserts); the one thing a held agent forgoes is the sweep — the
suspended holding is inert, acceptable for a hold. Pinned: test 12 (the
hold stands for eight turns against a held secondary; the later same-type
order replaces cleanly) + test 4 (the lone-agent hold, unchanged).

**D6 — Two recorded limitations from the bug hunt (not fixed; latent and
cross-ticket).**
- *Finding 3 — the sweep can orphan an in-flight movement*: a follow
  abandoned by the sweep for its target's death (`kTargetInvalid`) does
  not cancel the follower's walk — the agent completes an unowned pursuit
  (probe-verified). Unreachable in shipped M2 content (character
  destruction arrives with M3 combat — SIM-039/043), and the precise fix
  (cancel only when the abandoned objective owns the in-flight record) is
  a handler-semantics design call. Recorded in
  `docs/systems/decision-loop.md`; recommended as an M3-combat
  prerequisite.
- *Finding 4 — owner-death reclamation is unwired*: `purgeAgent` has no
  shipped caller (the lifecycle bridge connects `EntityDestroyed` to
  knowledge only), so a dead character's holdings and plans survive for
  the world's lifetime. Pre-dates SIM-028; the leak is invisible (every
  manager query filters dead owners; ids are never reused). The
  proposal's D8 originally claimed the discard mechanism covered owner
  death "via the lifecycle bridge's path" — no such path exists; the
  claim is corrected in `decision_loop.hpp` and `decision-loop.md`.
  Wiring the bridge is SIM-068's lifecycle territory — a follow-up.

**D7 — The recovery test's failure construction differs from §6 test 9's
(recorded substitution).** §6 test 9 specified external invalidation ("the
door on the planned route closed externally before the step resolves");
the shipped test (test 2) drives the failure with a hand-built bad plan
(the wrong-door `kOpenDoor` → `kAtDoor` precondition failure). Both land
on the same `ActionFailed` → `PlanFailed(kExecutionFailed)` → differential
→ replan path, so the matrix row is pinned; only the world-changed-
under-the-plan origin differs (the external-invalidation construction
adds no new code path — the executor's failure signal is identical). The
recovery engage's `PlanReplanned` record is now asserted (the review's
m7).

### 7.3 Review-round dispositions

Two independent rounds ran against the implemented tree (the code review
and the bug hunt, both read-only mandates). Verdicts: the review —
*approve with required records*, no blockers; the hunt — no existing pin
fails, findings outside the test pins. Dispositions:

**Code review (M1–M4 majors, m1–m8 minors, n1–n2 nits):**

- **M1 (StayPut's hold broken by selection; contradicts D9's rationale)**
  — confirmed and *deepened* by the hunt's probe (the agent walks again
  two turns after the order; the post-swap re-order breaks the replace
  branch). Fixed by the hold guard (§7.2 D5) + pinned (test 12). The
  review's minimum (record + pin actual behaviour) is superseded: the
  composed behaviour was a defect against the ticket's own AC5, not an
  intended composition.
- **M2 (the stale-assumption row unpinned)** — pinned: test 13 (the
  belief moves through the shipped path — a fabricated observation —
  `checkPlanValidity` → `kStaleAssumption` verified first, then the
  loop's replan pinned via `PlanReplanned`).
- **M3 (the deferral row unpinned)** — pinned: test 14 (stale plan +
  record in flight → no replan; record cleared → replan). The
  Case-10-style failure mode the review noted is now pinned from both
  sides.
- **M4 (the replace path's `cancelMovement` unpinned)** — pinned: test 3
  extended (run to `kMoving`, the replacing order → `MovementInterrupted`
  `{kCancelled}` + the agent stopped at its last position; the in-flight
  record settles `kObjectiveEnded` via the consume path's plan bridge —
  the review's m6d clauses folded in).
- **m1 (`decision_loop.hpp` included `ids.hpp` against its own include
  discipline)** — fixed: the include dropped (no signature uses an id
  type); the standalone-compile gate re-run clean.
- **m2 (`events.hpp`'s `OrderRejected` doc stale in both directions)** —
  fixed: the fire-reason list corrected (`kSlotsFull` in; `kRouteRejected`'s
  retirement noted).
- **m3 (orphan reclamation pinned at 2 of ~6 sites)** — the
  replacement-displacement site is now pinned (test 3: the displaced
  plan reclaimed the same turn); the differential's internal discard +
  double-discard no-op is pinned (test 20). The `purgeAgent` sites are
  moot — the hunt's Finding 4 established `purgeAgent` has no shipped
  caller (§7.2 D6).
- **m4 (the demote-driven supersede self-healing edge unpinned; D10/§6
  test 13)** — recorded as deferred: the mechanism is covered at the
  manager/executor tier (SIM-026/027's pins + the executor's plan-replaced
  safety net, verified by the hunt's clean-check #1); a system-tier pin
  belongs with SIM-068's invariant work. Not silently dropped — recorded
  here.
- **m5 (the same-turn cadence + ascending walk unpinned)** — pinned:
  test 16 (the generation-committed want is planned the same turn; the
  mutual-belief companion) and test 15 (the lower token's `ObjSelected`
  precedes the higher token's in the stream).
- **m6 (secondary §6 pins)** — (a) the cascade through the done-judgement:
  pinned (test 17 — the scoring keeps the incumbent, so the completion,
  not a switch, vacates the slot); (b) the replace-over-suspended edge:
  pinned (test 18); (c) the switch-away: pinned (test 19 — a held
  challenger strictly beating the incumbent is promoted; the default
  terms' score gap makes it deterministic); (d) test 3's clauses: folded
  into the M4 extension.
- **m7 (the recovery test's construction deviates from §6 test 9)** —
  recorded as a substitution (§7.2 D7) + the recovery engage's
  `PlanReplanned` asserted.
- **m8 (§7 not opened; tests cite it)** — this section; the dangling
  §7.2 citations in `test_simulation.cpp` now resolve.
- **n1 (double blank line)** / **n2 (`OrderResult` doc wording)** —
  fixed.

**Bug hunt (Findings 1–4):**

- **Finding 1 (the hold inversion; probe-verified)** — the review's M1,
  deepened. Fixed by the hold guard (§7.2 D5). The hunt's option (a)
  (skip selection during a hold) was chosen over (b) (change the
  selector — would rewrite SIM-023's pinned behaviour) and (c) (declare
  intended — contradicts D9's own rationale and AC5). The hunt's
  downstream (the post-swap re-order breaking the replace branch) is
  fixed with it (test 12's second half).
- **Finding 2 (the editor's missing `installDecisionLoop`)** — fixed
  (§7.2 D4): the orphaning was introduced by this ticket's loop adoption,
  so the fix is in scope. Syntax-check verified; CI remains the definitive
  editor check (§7.2 D3).
- **Finding 3 (the sweep-orphaned movement; probe-verified)** — recorded
  as a limitation (§7.2 D6): latent until M3 combat (character
  destruction), and the precise fix is a handler-semantics design call
  (cancel only when the abandoned objective owns the in-flight record).
  Recommended as an M3-combat prerequisite.
- **Finding 4 (owner-death reclamation unwired)** — recorded (§7.2 D6):
  pre-dates SIM-028, invisible (query filtering), bounded (world
  lifetime); D8's coverage claim corrected in the header + system doc;
  the lifecycle bridge is SIM-068's territory — a follow-up.
- **The hunt's clean checks** (the matrix's totality, orders' validate-
  first, the fixture-recipe audit, determinism, the migrated tests'
  non-vacuity) — no action; two observations folded in: the kInterrupted
  row's missing record guard (unreachable from the automatic loop — the
  hunt confirmed the executor's safety net covers it) is left as-is
  (defensive totality, documented), and test_simulation's three-character
  `StayPut` on `c` (near-vacuous at issue time — `c` holds nothing) keeps
  its truthful "c never moved" pin (StayPut's hold semantics are pinned
  by tests 4/12 instead).

### 7.4 Verification numbers

All runs on clang++-19, Makefiles generator; full canonical build
(`BARRICADE_BUILD_TOOLS=OFF`), post-review-round (the hold guard, the
editor recipe fix and the review-round test additions included):

- **Full suite (default build):** 387 test cases, 260,379 assertions —
  all green.
- **ASan/UBSan preset (`build/asan`, `-fsanitize=address,undefined
  -fno-sanitize-recover=all`):** 387 test cases, 260,379 assertions —
  all green, exit 0.
- **Tags:** `[decision-loop]` 20 cases / 493 assertions; `[orders]` 9 /
  214; `[simulation]` 8 / 240; `[generation]` 12 / 440; `[candidates]`
  11 / 641 — all green.
- **ctest:** 1/1.
- **Strict-header gate** (include-TU method): `decision_loop.hpp`,
  `orders.hpp`, `events.hpp`, `simulation.hpp`, `movement.hpp`,
  `sim_session.hpp` — each compiles standalone, clean.
- **`[editor]`:** not buildable in this environment (§7.2 D3 — GLFW 3.3
  absent); `sim_session.cpp` and `sim_session.hpp` verified by standalone
  syntax-check compile; CI check recommended.