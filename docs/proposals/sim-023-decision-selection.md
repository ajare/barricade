# Implementation Proposal — SIM-023: Implement decision selection

| | |
|---|---|
| **Ticket** | [#23 — SIM-023](https://github.com/ajare/barricade/issues/23) |
| **Milestone** | M2 — Objectives and decision-making |
| **Difficulty** | medium |
| **Priority** | high |
| **Status** | Proposed |
| **Depends on** | SIM-022 (#22, utility evaluation) ✅; SIM-019 (#19, objective manager) ✅ — per the tracker; transitively SIM-021 (#21, objective candidate generation) ✅, SIM-020 (#20, personal objective generation) ✅, SIM-018 (#18, objective instances) ✅, SIM-017 (#17, objective definitions) ✅, SIM-014 (#14, character knowledge) ✅, SIM-010 (#10, character runtime state) ✅, SIM-003 (#3, world state) ✅, SIM-005 (#5, event system) ✅ — all ✅ |
| **Blocks** | SIM-028 (#28, integration), SIM-029 (#29, decision diagnostics), SIM-037 (#37, psychological decision modifiers), SIM-066 (#66, decision explanation model) — per the tracker; transitively the M2 exit ("objective selection is utility-based and stable") and the M3 decision consumers |

## 1. Scope

Ticket purpose, verbatim:

> Select which objective the agent should pursue.

Ticket implementation details, verbatim:

> - Implement `DecisionSelector`.
> - Compare candidate scores and select the best eligible objective.
> - Add commitment/hysteresis so similarly attractive objectives do not cause constant switching.
> - Define thresholds for replacing an existing primary objective.
> - Record the selected objective and the reason for switching or remaining committed.

Acceptance criteria, verbatim:

> - Agents do not oscillate between similarly scored objectives.
> - A sufficiently important new objective can replace an existing one.
> - Objective switching is explainable.
> - Selection is deterministic for the same decision context.

**The gap this fills.** SIM-022 turned the evaluation set into scores
with breakdowns and shipped them deliberately unordered: the scored set
mirrors the input index-for-index, and ranking, tie-breaks and hysteresis
were reserved for this ticket (SIM-022 D3). This ticket is the pipeline's
fourth stage and its first *decision*:

```
generate (SIM-020) → collect (SIM-021) → score (SIM-022) → select (SIM-023) → plan (SIM-025) → execute (SIM-027)
```

It compares the scores, applies a switching policy with hysteresis, and
— uniquely among the pipeline stages — it is the first stage that is
*allowed to change what an agent holds*. Every predecessor reserved exactly
this role (§1.2 collects the reservations, with sources); this proposal's
design honours them and spends them.

**Owner rulings.** Three forks in this ticket's design space were ruled by
the issue owner before the proposal was written, and the rulings shape D1,
D2 and D6:

1. **Commit scope**: select **and** commit composition — the ticket ships
   the pure selector, a commit function that applies the decision through
   the manager, and the chain composition that ties the stages together.
   Library-only: no turn wiring (SIM-028 keeps the reconsider cadence).
2. **Hysteresis mechanism**: a **stateless margin threshold** — no new
   per-agent storage, no clock.
3. **Record channel**: a **new `ObjectiveSelected` event** — the decision
   is recorded in the event stream, retains included (the ticket's "the
   reason for switching *or remaining committed*").

### 1.1 Terminology used in this proposal

- **Set / scored set** — `ObjectiveCandidateSet` (SIM-021) and
  `ObjectiveScoreSet` (SIM-022), index-aligned with each other. The
  selector's decision context is the pair, zipped; nothing else is read
  for the *decision* (SIM-022 §5.1: "the chain holds set + scored set and
  zips").
- **Incumbent** — the eligible entry sitting in the agent's **primary
  slot**, if any. Identified by the entry's `slot` field, never by
  position in the set's `held` vector (§3.3 — the suspended-primary case
  makes position unreliable).
- **Challenger** — the best-scoring candidate that is not the incumbent:
  a held secondary or a generated candidate, after same-type suppression
  (§3.6).
- **Margin** — `SelectionTerms::switchMargin`: the strict advantage a
  challenger must hold over the incumbent's total to switch. The
  hysteresis mechanism (D2).
- **Decision** — `SelectionDecision`: the selector's returned value —
  reason, winner (id and/or payload), and the arithmetic that produced
  the reason. A returned value and the event stream's record; stored
  nowhere else (guarantee 6).
  - *SIM-029 amendment:* the guarantee stands for the selector — it
    returns the value and stores nothing, and stays uninstrumented. The
    loop tier records the decision (and the chain's intermediates) into
    the diagnostics store; the same-type suppression the record shows is
    re-applied at the composition tier, not instrumented into the
    selector (see `docs/systems/decision-diagnostics.md`).
- **Commit** — applying a decision through the manager: insert, replace
  or promote, with `ObjectiveSelected` published on success (§3.7).
- **Selection layer** — this ticket's home: `objective_selection.hpp/.cpp`,
  above scoring in the pipeline's order; plus one new method on the
  manager (`promoteObjective`, §3.9) and one new event (§3.8).

### 1.2 The reserved scope — what the earlier tickets already decided

The predecessors reserved this ticket's exact role, in their
notes-for-downstream sections. The reservations, with their sources:

- **SIM-019 §5.1 (the SIM-023 note)**: *"switching = `replaceObjective`
  (make-before-break; the displaced's `kSuperseded` event is the switch's
  record). 'Sufficiently important new objective can replace an existing
  one' maps 1:1. Hysteresis is selector-side state, not manager state.
  **The deferred promote/demote question lands here**: if selecting an
  already-held secondary needs a slot move without abandoning the current
  primary, SIM-023 is the first consumer — decide the operation's shape
  then (§1.5). Auto-promotion (D8b) means the selector rarely faces an
  empty primary; it can always replace an auto-promoted entry."*
- **SIM-019 (scope boundaries)**: *"no promote/demote API (no consumer
  exists yet; SIM-023 owns every *switching* decision)"* — the reservation
  §3.9 spends (promote) and the first-consumer rule declines to spend
  further (no demote).
- **SIM-020 §5.1 (the SIM-023 note)**: *"generation never replaces — the
  selector is the sole switching authority, and the pool is where generated
  wants finally compete with holdings on one score sheet. A generated
  objective that survives selection commits through the same
  `insertObjective` path (source stays `kInternal`); replacement of a
  holding goes through `replaceObjective` (make-before-break) as SIM-019
  D6 fixed."*
- **SIM-021 §5.1 (the collision window)**: *"a same-type commit *between*
  generation runs … leaves a pooled candidate whose type matches a holding
  until the next run clears it. `insertObjective` does not dedup by type,
  so **SIM-023's same-type-at-commit policy is its call**"* — §3.6 makes
  the call.
- **SIM-022 §5.1 (the SIM-023 note)**: *"the scores are your input —
  `ObjectiveScoreSet` mirrors the set index-for-index, so the chain holds
  set + scored set and zips. **Ordering, tie-breaks and hysteresis are
  yours** (D3): no rank ships, and the commitment factor is a *scoring-side
  bias* (standing, §3.2), not your switching threshold — do not conflate
  them. Converting a decision into an explicit priority at insertion is
  yours (SIM-019 D3 …), and the same-type-at-commit policy is yours
  (SIM-021 §5.1). The decision-chain wiring (sweep → collect → score →
  select → commit/replace, including the world-wide sweep walk and the D1-A
  resolution) lands here; the scorers and the set are shipped and tested
  for it."*
- **SIM-019 D3 (the conversion billing)**: *"if SIM-023 commits a
  candidate, it converts the decision into an explicit priority at
  insertion. Neither reads the other's numbers."* — §3.7 converts using
  the candidate's own explicit (rule-table) priority; no score is ever
  written back as a priority.
- **`objectives.md` (wiring status)**: *"the decision chain — sweep →
  collect → score → select → commit/replace — lands at SIM-023, the
  chain's first consumer"* — §3.7's chain composition is that landing;
  the *world-wide* sweep walk stays SIM-028's (SIM-021's billing).
- **`objectives.md` / SIM-019 (slot-movement policy)**: *"Slot movement —
  insertion placement, replacement swap, auto-promotion — is *not* a
  lifecycle transition: it is queryable state … the manager publishes
  nothing itself"* — promotion (§3.9) publishes nothing; the decision
  record is the `ObjectiveSelected` event (§3.8), published by the commit
  composition, not by the manager.
- **The event catalog's three-place discipline** (SIM-005,
  `events.hpp`'s own header text): a new event is a deliberate three-place
  change — payload struct, `AnyEvent` variant, `kIsAnyEventAlternative`
  specialisation. §3.8 performs it in full.

### 1.3 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `DecisionSelector` | §3.1–3.5 (the selection layer; the issue's nominal type becomes the documented concept name, as SIM-021 did with `ObjectiveCandidateGenerator` and SIM-022 with `UtilityEvaluator` — free functions over value types plus a terms aggregate, D1) |
| Compare candidate scores and select the best eligible objective | §3.3 (incumbent-vs-challenger policy; eligibility was applied at collection — the set is trusted input, ground rule 1) |
| Add commitment/hysteresis so similarly attractive objectives do not cause constant switching | §3.4 (the margin threshold, D2 — stateless; the primary slot *is* the commitment memory) |
| Define thresholds for replacing an existing primary objective | §3.4 (`switchMargin`) + §3.7 (the `replaceObjective` path — SIM-019's make-before-break, AC2's mechanism) |
| Record the selected objective and the reason for switching or remaining committed | §3.5 (the `SelectionDecision` value) + §3.8 (the `ObjectiveSelected` event — owner ruling; retains published too) |
| AC1: agents do not oscillate between similarly scored objectives | §3.4 (strict `>` over incumbent + margin; ties and within-margin flips retain) + §6 case 9 (the iteration scenario) |
| AC2: a sufficiently important new objective can replace an existing one | §3.7 (the replace path) + §6 cases 8/11 (end-to-end through the manager, event-order pins) |
| AC3: objective switching is explainable | §3.5 (the decision carries the arithmetic: totals, margin, threshold — "why" answers as numbers, the SIM-022 breakdown posture) + §6 case 10 |
| AC4: selection is deterministic for the same decision context | §3.10 (pure function of value inputs; fixed scan order; no RNG, no clock) + §6 case 7 |

### 1.4 Decisions on record (inherited)

- **SIM-019 §5.1 (SIM-023 note)**: switching goes through
  `replaceObjective` (make-before-break); hysteresis is selector-side,
  not manager state; the promote/demote shape is this ticket's decision —
  honoured by D2 (stateless: the selector reads commitment from the
  primary slot, the manager stores no hysteresis state) and D5/§3.9
  (promote: fill-or-swap, no event, no cascade; demote: not exported —
  first-consumer rule).
- **SIM-019 D3 (priority is committed importance, not a score)**: the
  committed candidate gets the candidate's own explicit priority at
  insertion (§3.7); no score, total or utility is ever written back as a
  priority — the two vocabularies stay apart (guarantee 7).
- **SIM-020 §5.1 (SIM-023 note)**: generated commits go through
  `insertObjective` with source `kInternal` and the candidate's
  rule-table priority (§3.7); replacement goes through `replaceObjective`
  (make-before-break) — both honoured by the commit table.
- **SIM-021 §5.1 (the collision window)**: the same-type-at-commit
  policy is this ticket's call — §3.6 calls it (suppress generated
  candidates whose type matches an eligible held entry; the residual
  suspended-holding gap is recorded, not overlooked).
- **SIM-022 §5.1 (SIM-023 note)**: ordering/tie-breaks/hysteresis are
  this ticket's; the commitment *factor* is a scoring-side bias, not the
  switching threshold — §3.4 keeps the two mechanisms distinct and
  documented as such (bias vs. stickiness); the chain zips set + scored
  set (§3.3).
- **SIM-019 (slot-movement policy) / `objectives.md`**: slot movement is
  queryable state, the manager publishes nothing — promotion publishes no
  event (§3.9); the decision event belongs to the commit composition
  (§3.8), which is above the manager, exactly as the sweep composition
  sits above the wrappers.
- **SIM-020 D2 (one held objective per type)**: generation's dedup is
  generation's contract at its commit path; §3.6 extends the *policy*
  (not the machinery) to selection's commit window — selection does not
  re-implement dedup, it declines to pick a same-type challenger.
- **Event catalog discipline** (SIM-005): the three-place change is
  performed in full (§3.8); the catalog grows 17 → 18; no existing event
  is touched.
- **Determinism discipline** (SIM-003/012): pure selection over value
  inputs, fixed scan order, bit-identical repeats (§3.10); commit's
  effects are the manager's deterministic operations in a fixed order.
- **Fail-closed posture** (the `findSet`/`rulePremiseHolds` precedent):
  garbage or stale input rejects at the manager boundary (`kUnknownObjective`,
  `kWrongStatus`) and the commit reports failure without publishing (§3.11).
- **Zero runtime asserts in `src/`/`include/`**: guards are `static_assert`
  over the terms table and fail-closed result values, nothing else (house
  style, unchanged).

### 1.5 Decisions proposed (flagged for review)

The detail sections carry the rationale; each item here names the decision
and points at its section. D1, D2 and D6 carry owner rulings; the rest
are open, each with a characterised alternative.

- **D1 — Shape and scope: pure select + commit composition + chain
  composition; library-only (§3.1, §3.7).** `selectObjective` (pure,
  `noexcept`) returns a `SelectionDecision`; `commitSelection` applies it
  through the manager and publishes `ObjectiveSelected`;
  `runDecisionSelection` composes sweep → collect → score → select →
  commit per agent. No turn wiring — the reconsider cadence is SIM-028's
  ("Define when agents reconsider decisions", issue #28). **Owner
  ruling.** Alternative: pure select only (leaves the manager's promote
  gap open and AC2 untestable end-to-end — rejected by the ruling); turn
  wiring now (produces a decision loop with no cadence policy behind it —
  SIM-028's explicit job).
- **D2 — Hysteresis: the stateless margin threshold (§3.4).** A
  challenger switches only if `challenger.total > incumbent.total +
  switchMargin` (strict `>`); ties and within-margin flips retain. The
  primary slot *is* the commitment memory; no selector-side or
  manager-side state, no clock. **Owner ruling.** Consequence recorded,
  not overlooked: score oscillation with amplitude *above* the margin
  still switches (that is the threshold working as designed — the margin
  answers AC1's "similarly scored", not every oscillation); temporal
  hysteresis (switch counters, time-since-switch) would need storage and
  a clock the stateless layer deliberately lacks — a future ticket's
  design if a real consumer demands it. Alternative: persistent per-agent
  hysteresis state — rejected by the ruling and by SIM-019's "hysteresis
  is selector-side state, not manager state" reading (state the selector
  *derives*, rather than state anyone stores).
- **D3 — Ranking: single-pass strict-`>` scan in set order (§3.3).**
  Held entries first (slot order), then generated (production order);
  strict `>` keeps the first maximum — exactly equivalent to (total desc,
  set index asc), a total order with no sort and no comparator, and ties
  falling to the earliest entry — which is the incumbent, doubling as
  stickiness. Alternative: an explicit sort with a comparator — the same
  result with more machinery and a second place for the tie rule to drift.
- **D4 — Same-type suppression at selection (§3.6).** Generated
  candidates whose `definition.type` matches an *eligible held* entry's
  type are excluded from the challenger pool before ranking — SIM-021's
  deferred policy, scoped to the decision context (what the set shows).
  The residual gap — a *suspended* same-type holding is invisible to the
  set, so it does not block, and a subsequent commit can leave a
  same-type pair that coexists on resume — is recorded as accepted in M2
  (SIM-021 recorded the same window's existence; the manager has never
  deduped by type, and generation's dedup is generation's contract).
  Alternative: suppress against *all* holdings (needs a world read in the
  pure selector — breaks the decision-context purity); allow same-type
  commits (breaks SIM-020 D2's one-per-type policy at the one commit
  window generation cannot cover).
- **D5 — `promoteObjective`: fill-or-swap, no event, no cascade (§3.9).**
  SIM-019's deferred promote/demote question, decided: locate (dead-owner
  filtering inherited) → `kActive` guard → fill the empty primary slot or
  swap with the occupant (positions exchange; every field of both entries
  survives; `slot` fields update). Already-primary → `kApplied` no-op.
  Publishes nothing (the slot-movement policy); the cascade never fires
  (the primary is filled, never emptied). **No demote API is exported** —
  the swap covers the only shape selection needs, and the first-consumer
  rule says nothing is exported without a consumer. Alternative: promote
  via abandon+insert (destroys the held entry's identity and progress —
  wrong); a demote method (no consumer; SIM-019's own reservation text
  anticipated promote alone).
- **D6 — The record: `ObjectiveSelected`, published per decision,
  retains included (§3.8).** `struct ObjectiveSelected { ObjectiveId
  objective; SelectionReason reason; }` — the catalog's three-place
  change; published by `commitSelection` exactly once per decision that
  selects an objective (retain included — the ticket's "the reason for
  switching **or remaining committed**"), after the state change
  succeeds; no event on `kNoCandidates` or on a failed commit (the
  manager's rejections publish nothing — the consistency SIM-019
  established). The payload id for a generated commit is the **newly
  issued** id (issuance happens inside insert/replace, before the
  publish). The include edge `events.hpp → objective_selection.hpp` is
  the price of the reason enum living with its concept; recorded (§3.8).
  **Owner ruling.** Note on an inherited wording: SIM-019 §5.1 framed the
  displaced's `kSuperseded` event as "the switch's record" — that stays
  true as the *lifecycle* record; `ObjectiveSelected` adds the
  *decision-level* record the ticket asks for. Addition, not amendment of
  behaviour. Alternative: no event, the decision value as the record
  only — overruled by the ruling; the decision value still ships (D8),
  because SIM-029 consumes values and the event stream consumes events.
- **D7 — Configuration: `SelectionTerms { switchMargin }`, one default
  table (§3.4).** The margin is the selector's single authored number:
  finite, within [0, 1], compile-guarded on `kDefaultSelectionTerms`
  (the SIM-022 guard pattern). Default 0.05f — a placeholder in the same
  spirit as SIM-020's rule-table priorities and SIM-022's per-type
  priors, flagged for tuning. The tie policy stays structural (strict
  `>`), not a tunable — it is a determinism fact, not a preference.
  Alternative: a bare constant (not tunable per caller — against the
  terms billing both predecessors established).
- **D8 — The decision record is self-contained (§3.5).** For held
  winners the record carries the `ObjectiveId`; for generated winners it
  carries the `ObjectiveCandidate` **by value** (definition, target,
  priority, rule provenance). This contrasts deliberately with SIM-021
  D6's mirror-no-payloads rationale for the *scored set* (anti-drift
  between scored and stored) — the decision is not a mirror, it is a
  **record**: a durable value whose commit needs nothing but (world,
  agent, decision), and whose winner cannot drift when the set or pool
  moves on. Aggregate + trivially copyable (every field is).
  Alternative: winner as indices into the set (couples commit to snapshot
  freshness — the set outlives the next generation run, so an index could
  address a different candidate after a re-collect; the record would need
  the set threaded through commit).

### 1.6 Out of scope

- **Turn wiring and the reconsider cadence** — SIM-028's explicit job
  ("Define when agents reconsider decisions"). The chain composition
  (§3.7) is callable on demand; nothing runs per tick.
- **The world-wide sweep walk** — SIM-028's (SIM-021's billing); the
  chain composition sweeps the one agent it decides for.
- **Temporal hysteresis** (switch counters, time-since-switch, cooldowns)
  — D2's recorded consequence; needs per-agent storage and/or a clock the
  stateless layer lacks. A future ticket's design if a consumer demands
  it.
- **Diagnostics surfaces** — SIM-029's territory: it *consumes* the
  decision record, the `ObjectiveSelected` event and the score
  breakdowns; no diagnostic API ships here.
- **Demote API** — D5's first-consumer decline.
- **Attribute/personality modifiers to the margin or the terms** —
  SIM-030/031 (and SIM-037, which depends on this ticket): the terms
  aggregates are the per-character seam (§5.1); M2 builds no plumbing.
- **Decision explanation models / natural-language reasons** — SIM-066;
  §3.5's arithmetic is the foundation it builds on, not a substitute.
- **Score storage of any kind** — SIM-022's posture extends: the decision
  carries totals as explanation numbers, never stored in the set, the
  manager or the world; no score ever becomes a priority (SIM-019 D3).
- **Changes to scoring, collection or the manager's existing rules** —
  this ticket adds `promoteObjective` and nothing else to the manager;
  the scorers, the set and the existing wrappers are consumed verbatim.
- **Cross-agent or group considerations** — selection is per-agent over
  one agent's set; group importance is SIM-034/049 territory (the
  manager's "never compared across agents" posture extends).
- **Editor UI** — no editor surface; the blueprint editor's objective
  exposure is its own ticket's shape.

## 2. Ground rules inherited

The layers below this one are finished; this ticket consumes their
contracts verbatim.

1. **The set is the decision boundary** (SIM-021). Collection already
   applied the three filters (eligibility, world validity, premise);
   selection neither re-filters nor re-queries — the set is trusted
   input, exactly as scoring trusted it (SIM-022 ground rule 1). A held
   entry in the set is `kActive` and world-valid; a generated one has a
   live target and a holding premise.
2. **The manager's numbers are the manager's** (SIM-019 D3). The
   committed priority is an *input* to scoring (SIM-022) and the
   *conversion target* at commit (SIM-019's billing): a committed
   generated candidate gets the candidate's own explicit priority; no
   score is ever written back as a priority, in either direction.
3. **The manager owns state transitions** (SIM-019). Every change an
   agent's holdings suffer goes through the manager's rules — insert,
   replace (make-before-break), suspend, resume, complete, abandon — and
   every event they cause is published by the instance layer in the
   documented orders. Selection decides; the manager executes. The one
   new operation (`promoteObjective`) is a slot movement under the
   manager's own policy: no event, no cascade.
4. **Definitions are immutable values** (SIM-017 D2). Held by value in
   both payload types; selection reads `definition.type` (the
   suppression key) and copies definitions by value; nothing mutates a
   definition.
5. **Closed value enums, append-only** (the `ObjectiveAbandonReason`
   shape): `SelectionReason` is a value enum with no `kCount` — it is
   never an array index or a policy key (unlike `UtilityFactor`/
   `ObjectiveType`); values are appended, never renumbered or removed.
6. **Determinism discipline** (SIM-003/012): the selector is a pure
   function of value inputs — no RNG, no clock, no iteration-order
   dependence; the scan order is the set's own (slot order, production
   order); same inputs → bit-identical decisions. Commit's effects are
   the manager's deterministic operations in a fixed order.
7. **Event catalog discipline** (SIM-005): one new payload, appended to
   the `AnyEvent` variant **and** given its `kIsAnyEventAlternative`
   specialisation — the three-place change in full, fail-closed.
8. **The turn is the unit** (SIM-016): this ticket adds no phase-4 system
   and changes nothing about the canonical order — the chain composition
   is callable, its cadence is SIM-028's; the phase-4 sentence in
   `turn-resolution.md` stays true until SIM-028.
9. **The selector is the sole switching authority** (SIM-020 §5.1):
   generation proposes, collection filters, scoring weighs — and only
   this ticket decides. Every switching decision in the codebase will
   pass through §3.3's policy; nothing else may move a primary slot
   except the manager's own structural rules (insertion placement, the
   auto-promotion cascade, resume's cascade postcondition) and
   `promoteObjective` on this ticket's behalf.
10. **First-consumer rule** (SIM-017's discipline): `promoteObjective`
    is exported because a decision shape needs it (§3.9); demote is not
    exported (no consumer); no ranked view, no score persistence, no
    "which candidates share a type" index is derived beyond what §3.6's
    one scan needs.

## 3. Design

### 3.1 Files and layering (D1)

New files, one per layer role:

- `include/barricade/world/objective_selection.hpp` — the vocabulary:
  `SelectionReason`, `SelectionTerms`/`kDefaultSelectionTerms`,
  `SelectionDecision`, `SelectionCommitResult`, and the three entry
  points. Includes `objective_scoring.hpp` (the scores) and
  `objective_manager.hpp` (the ids, entries, candidates and the
  `WorldState` the commit half takes).
- `src/world/objective_selection.cpp` — the selector, the commit
  composition and the chain composition.
- `tests/test_objective_selection.cpp` — the suite (§6).

Changed:

- `include/barricade/world/objective_manager.hpp` +
  `src/world/objective_manager.cpp` — one new method,
  `promoteObjective` (§3.9), plus the comment-level amend of the
  "anticipated first consumer" reservations (§4.4).
- `include/barricade/world/events.hpp` — the `ObjectiveSelected` payload,
  the `AnyEvent` variant entry, the trait specialisation (§3.8).
- `CMakeLists.txt` (+1 source line), `tests/CMakeLists.txt` (+1 test
  line).
- Docs: `docs/systems/objectives.md`, `CONTEXT.md` (§4.2/§4.3).

**Include direction.** `objective_selection.hpp` sits above scoring and
the manager: it can name every type below it, and nothing below can name
a selection type (the one-directional posture SIM-021/022 established —
guarantee 9). The one new edge runs *upward from the catalog*:
`events.hpp` includes `objective_selection.hpp` so the `ObjectiveSelected`
payload can carry `SelectionReason` (the `ObjectiveAbandoned`/
`ObjectiveAbandonReason` precedent: the reason lives with its concept,
and the catalog names it). The chain
`events.hpp → objective_selection.hpp → {objective_scoring.hpp,
objective_manager.hpp} → {objective_candidates.hpp,
objective_generation.hpp} → objective_instance.hpp` is acyclic — nothing
below the selection header includes `events.hpp` (the instance layer
publishes through `WorldState`, in its `.cpp`) — but the edge does make
the catalog header heavier: every TU that includes `events.hpp` now sees
the objective stack transitively. Accepted, and recorded: the alternative
(that `SelectionReason` lives in `objective.hpp`, already in the chain)
would scatter selection vocabulary into the SIM-017 definitions header,
which is definition vocabulary — the reason enum belongs with the
selector, and the catalog's job is to name reasons.

**The concept name.** The issue's `DecisionSelector` is kept as the
documented concept name — the `ObjectiveCandidateGenerator` (SIM-021) and
`UtilityEvaluator` (SIM-022) precedent: the ticket names the concept, the
house shape is free functions over value types configured by a terms
aggregate. No class wrapper ships: there is no state to hold (D2 made the
hysteresis stateless — the selector holds *nothing*), and no precedent
exists for a class in this layer.

### 3.2 The decision space and the record (D8)

Five reasons, one per shape of decision (the `ObjectiveAbandonReason`
shape — a closed value enum, no `kCount`):

```cpp
enum class SelectionReason {
  kNoCandidates,   // The set is empty — nothing to decide.
  kRetainPrimary,  // The incumbent stays: no challenger, or the best
                   //   challenger did not beat incumbent + margin.
  kCommitNew,      // A generated challenger wins and there is no eligible
                   //   incumbent — it commits through insertObjective.
  kReplacePrimary, // A generated challenger beats the incumbent by the
                   //   margin — replaceObjective supersedes it.
  kPromoteHeld,    // A held challenger wins (with or without an
                   //   incumbent) — promoteObjective moves it up.
};
```

The reason is total over the decision space: every outcome of §3.3's
policy maps to exactly one value, and every value maps to exactly one
commit path (§3.7). `kRetainPrimary` always carries an incumbent (no
incumbent + no challenger is `kNoCandidates`; no incumbent + a
challenger is an unconditional win — §3.3).

`SelectionDecision` — the record, self-contained (D8):

```cpp
struct SelectionDecision {
  SelectionReason reason;
  std::optional<ObjectiveId> winner;           // Held winners' ids:
                                               //   engaged for kRetainPrimary
                                               //   (the incumbent) and
                                               //   kPromoteHeld. Empty for
                                               //   generated reasons (no id
                                               //   exists until issuance) and
                                               //   kNoCandidates.
  std::optional<ObjectiveCandidate> challenger; // The winning generated
                                               //   candidate, by value —
                                               //   engaged for kCommitNew /
                                               //   kReplacePrimary.
  std::optional<ObjectiveId> incumbent;        // Engaged iff an eligible
                                               //   incumbent existed.
  float incumbentTotal;                        // Its score total; 0.0f when
                                               //   disengaged.
  float challengerTotal;                       // The best challenger's total;
                                               //   0.0f when no challenger
                                               //   existed (retain-by-absence).
  float margin;                                // The switchMargin that was
                                               //   applied — the threshold the
                                               //   comparison used.
};
```

The record answers "what was selected, and why" with no re-querying: the
winner (by id or by payload), the incumbent (by id), and the three numbers
the policy compared. Aggregate and trivially copyable — every field is
data (`std::optional` of a trivially-copyable type is trivially
copyable), asserted as such. The `margin` field is the decision's own
record of the terms it was made under — a decision made with custom terms
carries them, and the explanation never lies about the threshold.

### 3.3 The selection policy (D3)

`selectObjective(set, scored, terms)` — pure, `noexcept`, `no WorldState`
in the signature (AC4 structural, the SIM-022 §3.6 posture extended):

1. **Incumbent**: the held entry with `slot == ObjectiveSlot::kPrimary`,
   found by scanning `set.held` — **never** by assuming `held[0]`. The
   suspended-primary case makes position unreliable: a suspended primary
   occupant is filtered out of the set by collection (eligibility), so
   `held[0]` can be a *secondary* while the primary slot holds the
   suspended entry. The `slot` field rides the copied entry (SIM-021:
   "id, instance, priority, slot — everything SIM-022's … factor could
   want"), so the keying is available and exact. Fail-closed: no
   `kPrimary`-slot entry → no incumbent. (Two `kPrimary` entries are
   structurally impossible through the manager; the scan takes the first
   if one ever appeared — unreachable, stated.)
2. **Challenger pool**: every held entry **except** the incumbent, plus
   every generated candidate surviving same-type suppression (§3.6).
3. **Best challenger**: one pass in scan order — held (slot order, minus
   the incumbent) then generated (production order) — keeping the first
   strict maximum (`>`). Equivalent to (total desc, set index asc): a
   total order, no sort, ties to the earliest entry. Since the incumbent
   is held and scanned first among held, a tie between the incumbent and
   an equal-scoring challenger falls to the incumbent — stickiness
   structural, not a special case.
4. **The comparison** (§3.4): with an incumbent, the challenger wins iff
   `challengerTotal > incumbentTotal + margin`; without one, the best
   challenger wins unconditionally (there is nothing to be sticky
   *about*). No challenger → `kRetainPrimary`.
5. **The reason**: winner's origin × incumbent presence maps through
   §3.2's table.

The set's filters are not re-litigated (ground rule 1): selection never
reads validity, status, premise or liveness — collection's output is
trusted input, exactly as scoring's was. What selection reads from a held
entry is `slot` (incumbent keying), `instance.definition.type`
(suppression key) and `instance.id` (the record); from a generated
candidate, `definition.type` (suppression), `definition`/`target`/
`priority` (the commit payload) and `rule` (provenance rides the record —
SIM-029's "why did this candidate exist" handle).

### 3.4 Hysteresis: the margin threshold (D2)

The ticket's third detail — *"commitment/hysteresis so similarly
attractive objectives do not cause constant switching"* — lands as one
number and one comparison:

```
switch iff  challenger.total > incumbent.total + switchMargin   (strict)
```

- **Strict `>`**: a bit-equal challenger never switches (ties are the
  incumbent's by D3 anyway); a challenger at *exactly* the margin does
  not switch. The boundary is pinned to the bit (§6 case 4).
- **The margin is additive on the [0, 1] score scale**: 0.05f means "five
  points of utility" — with SIM-022's default weights, a type change
  alone (e.g. benefit 0.7 vs 0.5 × weight 0.20 = 0.04 of total) does not
  clear it; the priority channel (weight 0.30) can. That calibration is
  the placeholder's whole job (§4.2 bills tuning to the table edit).
- **Why stateless suffices for AC1**: "similarly scored" *is* the
  within-margin case, and within-margin is exactly what the threshold
  refuses. After a switch, the new incumbent inherits the margin
  protection — switching *back* requires the old challenger to beat the
  new incumbent by the full margin, so a fixed score pair can never
  oscillate (A > B + m and B > A + m are contradictory). The recorded
  consequence (D2): oscillating *inputs* with amplitude above the margin
  still switch — that is the threshold working, not failing.
- **The two commitment mechanisms stay distinct** (SIM-022 §5.1's
  warning): SIM-022's `kCommitment` *factor* is a scoring-side bias (a
  held primary's raw is 1.0 vs an unheld 0.0, weighted 0.10 — up to 0.10
  of total swing) that makes sticking *cheaper*; this margin is the
  selector-side *stickiness* that makes switching *harder*. The bias
  moves totals before the comparison; the margin gates the comparison.
  Neither may be tuned through the other's table.
- **No incumbent, no margin**: with nothing committed there is nothing
  to be sticky about — the best challenger wins unconditionally
  (`kCommitNew`/`kPromoteHeld`). SIM-019's auto-promotion means this case
  is rare in practice ("the selector rarely faces an empty primary" —
  §1.2); the suspended-primary occupant is the live path that reaches it.

`SelectionTerms` carries the single number, with the SIM-022 guard
pattern:

```cpp
struct SelectionTerms {
  float switchMargin; ///< Strict advantage a challenger needs over the
                      ///< incumbent's total; finite, within [0, 1].
};

inline constexpr SelectionTerms kDefaultSelectionTerms = {0.05f};
```

`constexpr kSelectionTermsValid` folds the guard (the range check
subsumes finiteness — NaN fails `v >= 0.0f`), `static_assert`ed on the
default. A single-field aggregate has no omission gap for the SIM-022
review's MAJOR-1 class to recur through. `margin == 0.0f` is a legal,
meaningful table edit — pure strict-`>` selection, ties still to the
incumbent; `margin == 1.0f` locks commitment absolutely (the max
reachable total is 0.830000103 under SIM-022's default terms — no
challenger clears 1.0). Runtime-supplied terms bypass the compile guard
by their nature; the margin is a comparison operand, not an input to
float accumulation, so there is no fail-closed normalisation analogue to
SIM-022's `kUnitClamp` — a non-finite margin makes every comparison
false-or-true consistently, and the terms are the caller's responsibility
(the same billing SIM-022 gave `EvaluationTerms`).

### 3.5 Explainability (AC3)

The decision record *is* the explanation, in the breakdown's spirit
(SIM-022 §3.4): *"Why did it switch?"* answers as arithmetic —

- `kReplacePrimary`/`kPromoteHeld`: `challengerTotal > incumbentTotal +
  margin` — the numbers in the record show the comparison that passed;
- `kRetainPrimary`: either `challengerTotal == 0.0f` (no challenger
  existed) or `challengerTotal <= incumbentTotal + margin` (the
  comparison that failed);
- `kCommitNew`/`kPromoteHeld` with `incumbent` disengaged: nothing to
  compare — the win was unconditional;
- `kNoCandidates`: the set was empty.

The winner's *score* explanation lives one layer down, unchanged: the
`UtilityScore` breakdown (SIM-022) accounts for `challengerTotal` and
`incumbentTotal` per factor. The decision adds only the policy step on
top — which is exactly the split SIM-022 drew ("scoring weighs, selection
decides"). The margin rides the record (D8), so a decision made under
custom terms explains itself under those terms, forever.

### 3.6 Same-type suppression at selection (D4)

SIM-021 left the commit-window collision to this ticket (§1.2). The
policy: **a generated candidate whose `definition.type` matches the type
of any eligible held entry in the set is excluded from the challenger
pool before ranking** — it never wins, however high it scores. Rationale:
SIM-020 D2's "one held objective per type per agent" is the layer's
policy; selection is the one commit window generation cannot cover (the
collision window SIM-021 recorded: a same-type commit *between*
generation runs), so the policy extends here — as a *decline to pick*,
not as dedup machinery (the manager still does not dedup; `insertObjective`
is unchanged; ground rule 10).

Scope and the recorded gap:

- Suppression reads the set only — eligible held entries are exactly what
  the decision context shows. A **suspended** same-type holding is
  invisible to the set, so it does **not** block: a generated candidate
  can commit against a suspended same-type holding, and on resume the
  pair coexists (one suspended, one active). Accepted in M2: SIM-021
  recorded the window's existence, the manager has never deduped by type,
  and closing the gap fully would need a world read in the pure selector
  (breaking §3.3's decision-context boundary) or a commit-side world re-check
  (a second source of the policy — SIM-021's own argument against
  re-dedup at collection). Recorded, not overlooked; SIM-028 can revisit
  with the cadence in hand.
- Held entries are **not** type-filtered against each other: the set's
  held vector can only contain same-type entries if the manager accepted
  them (editor insertion, the suspended window above) — selection neither
  creates nor repairs that; it picks from what is held.
- Suppression is applied **before** ranking, so a suppressed top-scorer
  yields to the next-best *unsuppressed* challenger — the pool shrinks,
  the comparison is unchanged.

### 3.7 Commit: applying a decision (D1)

`commitSelection(world, agent, decision)` — the mutating half. It takes
**no set**: the decision is self-contained (D8), so the commit cannot
drift from the snapshot the decision was made on. Paths, fixed by reason:

| Reason | Manager call | On success | On failure |
|---|---|---|---|
| `kNoCandidates` | — | return `kNoCandidates`; **no event, no state change** | — |
| `kRetainPrimary` | — | publish `ObjectiveSelected{incumbent, kRetainPrimary}`; return `kRetained` | — |
| `kCommitNew` | `insertObjective(world, agent, challenger->definition, challenger->target, kInternal, challenger->priority, out)` | publish `ObjectiveSelected{out, kCommitNew}`; return `kCommitted` | return `kFailed`; **no event** |
| `kReplacePrimary` | `replaceObjective(world, *incumbent, challenger->definition, challenger->target, kInternal, challenger->priority, out)` | publish `ObjectiveSelected{out, kReplacePrimary}`; return `kCommitted` | return `kFailed`; **no event** |
| `kPromoteHeld` | `promoteObjective(world, *winner)` | publish `ObjectiveSelected{winner, kPromoteHeld}`; return `kCommitted` | return `kFailed`; **no event** |

The properties that matter, each inherited rather than invented:

- **The conversion** (SIM-019 D3, SIM-020 §5.1): the committed generated
  candidate carries **its own explicit (rule-table) priority** — the
  candidate's `priority` field *is* the conversion; no score touches it,
  no new number is authored. Source stays `kInternal` (SIM-020's
  billing). SIM-028's player objectives keep their own explicit-priority
  path (`interpretOrder`) — untouched here.
- **Make-before-break** (SIM-019 D6): the replace path creates, validates
  and publishes the new instance *before* ending the displaced — a failed
  replacement changes nothing, exactly as the manager guarantees.
- **Fail-closed, honest pass-through**: every failure mode is a manager
  rejection — `kSlotsFull` (a full set with a suspended primary occupant
  and a `kCommitNew` decision — the §3.4 suspended-primary case), dead or
  foreign `agent` (`kInvalidOwner`/the dead-owner filtering), a stale
  decision whose ids no longer resolve (`kUnknownObjective`), a promoted
  entry that left `kActive` between select and commit (`kWrongStatus`).
  All map to `kFailed` with **no event published** — the manager's
  rejections publish nothing, and a decision that did not happen is not
  recorded as having happened. `SelectionCommitResult { kCommitted,
  kRetained, kNoCandidates, kFailed }` is deliberately coarse: the
  specific rejection is inspectable through the state (unchanged) and the
  absent event, and SIM-028 — which maps commit outcomes to order results
  — can call the manager directly when it needs finer granularity.
- **Agent liveness is the manager's check, not re-run here**: commit
  does not validate `agent` separately — insert validates the owner,
  replace/promote inherit the dead-owner filtering. One check, in the
  place that owns it.

`runDecisionSelection(world, agent, evalTerms, selTerms)` — the chain
composition, the billing `objectives.md` placed here (§1.2): per agent,
in fixed order — `sweepInvalidObjectives` (end invalid holdings through
the wrappers; the events they cause are the sweep's own) →
`collectObjectiveCandidates` → `scoreObjectiveSet` → `selectObjective` →
`commitSelection` — and it **returns the `SelectionDecision`** (a value;
SIM-029's trace handle, and the caller's answer to "what did the chain
decide"). The world-wide sweep walk is *not* here (SIM-028's billing,
§1.6); the composition is per-agent by design. The decision returned is
the one committed (or the `kNoCandidates`/`kRetained` one) — the chain's
observable output is the state change, the event stream, and this value.

### 3.8 The `ObjectiveSelected` event (D6)

```cpp
/// \brief An objective was selected — the decision's record.
struct ObjectiveSelected {
  ObjectiveId objective; ///< The selected objective: the incumbent's id
                         ///< (retain), the promoted winner's id, or — for
                         ///< a generated commit — the **newly issued** id
                         ///< (issuance happens inside insert/replace,
                         ///< before this publishes).
  SelectionReason reason; ///< Why: the decision's reason
                          ///< (objective_selection.hpp).
};
```

The catalog's three-place change in full: the payload struct; the
`AnyEvent` variant entry (appended after `ObjectiveAbandoned` — the
objective family stays contiguous); the `kIsAnyEventAlternative`
specialisation. Catalog 17 → 18; no existing event touched; no
variant-size pin exists to update (the suite's only variant-size pin is
`ObjectiveTarget`'s, SIM-017's).

Publishing discipline — the contract `commitSelection` upholds:

- **Exactly one `ObjectiveSelected` per decision that selects an
  objective** — retains included (the ticket's "the reason for switching
  *or remaining committed*"; the owner ruling made this explicit).
- **After the state change succeeds** — the event records what happened,
  never what was merely decided: `kNoCandidates` and every `kFailed`
  publish nothing (the manager's rejections publish nothing — SIM-019's
  consistency; a failed commit changes no state, so there is nothing for
  the stream to record).
- **Order in the replace path**: `ObjectiveStarted` (new) →
  `ObjectiveAbandoned{displaced, kSuperseded}` (old — SIM-019's fixed
  order) → `ObjectiveSelected{newId, kReplacePrimary}`. The decision
  record lands last because its id does not exist until issuance
  completes; the lifecycle records first, the decision record crowns
  them. Insert path: `ObjectiveStarted` → `ObjectiveSelected`. Promote
  and retain paths: `ObjectiveSelected` alone (promotion publishes
  nothing of its own — §3.9).
- **The payload id is data** (the catalog's own payload-semantics text):
  for a displaced incumbent the `ObjectiveAbandoned` event already
  carries the same id — the two events are different records (lifecycle
  vs. decision) of one moment, and SIM-019 §5.1's "the displaced's
  `kSuperseded` event is the switch's record" stays true as the lifecycle
  record; `ObjectiveSelected` adds the decision-level record (D6).

**Cadence consequence, recorded** (D2/D6's joint cost): a retain
publishes, so if SIM-028 runs selection per turn per agent, the stream
carries one `ObjectiveSelected{kRetainPrimary}` per agent per turn — the
event log becomes the decision log, which is precisely what the owner
ruling bought (and what SIM-029 will trace). Whether that is the right
stream volume is a cadence question — SIM-028's, with the wiring in hand.

The include edge (`events.hpp → objective_selection.hpp`) is D6's
recorded price (§3.1): the reason enum lives with its concept, the
catalog names it, acyclically.

### 3.9 `promoteObjective` — the manager's new method (D5)

SIM-019's deferred question, decided (§1.2's reservation text):

```cpp
ObjectiveHoldResult ObjectiveManager::promoteObjective(WorldState &world,
                                                       ObjectiveId id);
```

- **Check order** (the manager's fixed-order discipline): locate →
  status. Locate inherits the dead-owner filtering (a dead owner's
  holding is invisible → `kUnknownObjective`, as every id-addressed
  operation). Status: **`kActive` only** → `kWrongStatus` otherwise — a
  suspended entry is not eligible (SIM-019 D9), and promoting it would
  commit a goal the agent is not pursuing; the selector never offers one
  (§3.3 reads the set), so this guard is the API's fail-closed net for
  direct callers.
- **Already primary → `kApplied`, no-op**: the transition "become
  primary" from primary is satisfied; nothing changes, nothing publishes
  (idempotent, and the reason value is not a status error).
- **Mechanics — fill or swap**: if the primary slot is empty, the entry
  moves into it (`slot` → `kPrimary`; its vacated secondary slot stays
  empty — the cascade's no-shuffling rule, unchanged). If the primary
  slot is occupied — by an eligible secondary or by a **suspended
  occupant** (the live case) — the two entries **exchange positions**:
  the winner takes the primary slot, the occupant takes the winner's old
  slot; both `slot` fields update; **every other field of both entries
  survives** (id, owner, status, progress, priority, definition, target,
  startedAt, source). The occupant is *not* ended, suspended further or
  re-ordered: promotion demotes nothing that abandonment would, and the
  swap is the demote-free shape SIM-019's reservation anticipated.
- **No event** (the slot-movement policy — §1.2): promotion is queryable
  state change, like insertion placement and auto-promotion; the
  decision's record is the `ObjectiveSelected` event (§3.8), published by
  the commit composition above the manager, not by the manager.
- **No cascade**: the primary slot is filled or exchanged, never emptied
  — the cascade postcondition's antecedent ("the primary slot is empty")
  is unreachable through this method, so `runCascade` does not run. The
  invariant "a set with eligible holdings and an empty primary slot does
  not exist" is preserved.
- **Result mapping**: reuses `ObjectiveHoldResult` — `kApplied` (moved or
  no-op), `kWrongStatus` (suspended), `kUnknownObjective` (not held, or
  a dead owner's). No new result enum: the operation's outcome vocabulary
  is the wrappers' vocabulary, and the mapping is total.
- **No demote method is exported** (D5): the swap is the only demote
  shape selection needs; a standalone demote has no consumer (the
  first-consumer rule — ground rule 10). If a future ticket needs one,
  it lands with its consumer.

### 3.10 Determinism and purity (AC4)

`selectObjective` is a pure function of value inputs: the set, the scored
set, the terms. No `WorldState`, no agent id, no clock, no RNG in the
signature — the non-omniscience posture SIM-021/022 established extends
structurally (AC4: *"the evaluator does not inspect information outside
the decision context"* reads for selection identically, and the
signature is the proof). The scan order is the set's own order (slot
order, then production order — SIM-021's documented determinism facts);
the comparison is a single float `>` per candidate; the same inputs
produce a bit-identical `SelectionDecision`, always — pinned by the
repeat-scoring and world-mutation tests (§6 case 7).

Commit's determinism is the manager's: the operations are deterministic
(SIM-019's determinism section), the event order is fixed (§3.8), and
the commit is a function of (world state at call time, decision) — same
inputs, same state change, same event stream. The chain composition adds
only the sweep and collect stages, themselves deterministic (SIM-021).

One subtlety, pinned: the decision **copies** its generated winner's
payload (D8), so a decision outlives the set and the pool — mutating the
set or re-running generation underneath a held decision changes nothing
the decision carries (the value-snapshot rationale, SIM-021 D6's, applied
to the record side).

### 3.11 Fail-safe posture

- **The selector cannot fail**: its inputs are values; the empty set is
  `kNoCandidates` — a decision, not an absence (§3.2). No throwing, no
  allocation in `selectObjective` (`noexcept`; the decision's optionals
  are stack values).
- **Commit fails closed into result values**: every bad path is a manager
  rejection mapped to `kFailed` with no event and no state change (§3.7).
  A hand-constructed or stale decision (mismatched reason/optional
  engagement, ids that no longer resolve) cannot corrupt anything: the
  manager's guards are the net, and the commit publishes only on
  success.
- **Garbage enums**: `SelectionReason` is produced only by `selectObjective`;
  a caller feeding a garbage reason to commit falls through the path
  table to… nothing — the commit's path switch has no default that acts
  (fail-closed: unknown reason → `kFailed`, no event; the closed enum
  makes the case unreachable from `selectObjective`, and the guard costs
  one branch).
- **Non-finite margins** make comparisons consistently false (a NaN
  margin retains everything — fail-closed toward commitment, the
  same direction SIM-022's normaliser fails); recorded in §3.4's billing:
  runtime terms are the caller's responsibility.

### 3.12 Guarantees (checkable invariants)

1. **No within-margin oscillation** (AC1): a challenger whose total does
   not exceed `incumbent.total + margin` never produces a switching
   reason — pinned at the bit boundary (§6 case 4) and under iteration
   (§6 case 9).
2. **Replacement is reachable** (AC2): a challenger above the margin
   produces `kReplacePrimary`, and the commit supersedes the incumbent
   through `replaceObjective` — make-before-break, `kSuperseded` on the
   displaced (§6 cases 8/11).
3. **Explainability** (AC3): the record's numbers re-derive the reason —
   the comparison in §3.5 holds for every decision the selector produces
   (§6 case 10, per-reason hand arithmetic).
4. **Purity and determinism** (AC4): same set + scored set + terms →
   bit-identical decision; no world read in any selection signature
   (§6 case 7).
5. **One record per decision**: exactly one `ObjectiveSelected` per
   committed or retained decision; none on `kNoCandidates` or failure
   (§6 cases 6/8); the retain-inclusive contract is the owner ruling's.
6. **Nothing stores scores or decisions**: the decision is a returned
   value and an event payload; no score field in the set, the manager or
   the world; no decision is persisted (structural + the suite's
   no-event pins where a fixture runs).
7. **The vocabularies stay apart** (SIM-019 D3): the committed candidate
   carries its own explicit priority; no score, total or utility is ever
   written back as a priority (§6 case 8 pins the inserted priority
   bit-exactly).
8. **Promotion is a pure slot movement** (D5): fields of both entries
   survive the swap; no event; the cascade never fires; suspended and
   non-held ids reject (§6 case 8 + the manager-suite pins).
9. **The set's filters are not re-litigated**: selection never reads
   validity, status, premise or liveness — trusted input (ground rule
   1); structural (no such input exists in the signature).
10. **The separation survives**: the candidates/manager/scoring/generation
    headers still cannot name a selection type (one-directional include,
    §3.1); the one upward edge (`events.hpp → objective_selection.hpp`)
    is the catalog naming a reason — recorded, acyclic.

## 4. Files

### 4.1 New API surface at a glance

`include/barricade/world/objective_selection.hpp`:

- `enum class SelectionReason { kNoCandidates, kRetainPrimary,
  kCommitNew, kReplacePrimary, kPromoteHeld }` — value enum, no
  `kCount` (the `ObjectiveAbandonReason` shape).
- `struct SelectionTerms { float switchMargin; }` +
  `inline constexpr kDefaultSelectionTerms = {0.05f}` +
  `constexpr kSelectionTermsValid` + static_assert on the default.
- `struct SelectionDecision { reason, winner (optional id), challenger
  (optional candidate), incumbent (optional id), incumbentTotal,
  challengerTotal, margin; }` — aggregate, trivially copyable.
- `enum class SelectionCommitResult { kCommitted, kRetained,
  kNoCandidates, kFailed }`.
- `selectObjective(const ObjectiveCandidateSet&, const ObjectiveScoreSet&,
  const SelectionTerms& = kDefaultSelectionTerms)` — `noexcept`.
- `commitSelection(WorldState&, CharacterId, const SelectionDecision&)`.
- `runDecisionSelection(WorldState&, CharacterId,
  const EvaluationTerms& = kDefaultEvaluationTerms,
  const SelectionTerms& = kDefaultSelectionTerms)` — returns the
  `SelectionDecision`.

`include/barricade/world/objective_manager.hpp`:

- `ObjectiveHoldResult promoteObjective(WorldState&, ObjectiveId)` (§3.9).

`include/barricade/world/events.hpp`:

- `struct ObjectiveSelected { ObjectiveId objective; SelectionReason
  reason; }`; `AnyEvent` variant entry; `kIsAnyEventAlternative`
  specialisation; the `objective_selection.hpp` include.

Static asserts: aggregate + trivially-copyable for `SelectionTerms` and
`SelectionDecision`; the terms range/finiteness fold on the default.

Changed: `CMakeLists.txt` (+1 source line), `tests/CMakeLists.txt`
(+1 test line), `objective_manager.hpp/.cpp` (+`promoteObjective`,
comment amends §4.4), `events.hpp` (§3.8).

### 4.2 `docs/systems/objectives.md` extension (outline)

- **New section "Selection: the decision"** after *"Scoring: the utility
  evaluation"*: the decision space (five reasons, the record); the
  incumbent-vs-challenger policy and the slot-keyed incumbent (the
  suspended-primary case); the margin threshold as the hysteresis
  mechanism (strict `>`, the boundary, the stateless posture and its
  recorded consequence); the two commitment mechanisms kept distinct
  (SIM-022's bias vs. this ticket's stickiness); same-type suppression
  at selection and the recorded suspended-holding gap; the commit table
  (the conversion billing answered — the candidate's own priority, source
  `kInternal`); `promoteObjective` (fill-or-swap, no event, no cascade;
  no demote); the `ObjectiveSelected` event and its cadence consequence;
  the chain composition and what remains SIM-028's (cadence, the
  world-wide walk).
- **"What is deliberately absent"** — update: selection now exists;
  still absent: the per-tick decision chain (SIM-028 wires the cadence),
  the world-wide sweep walk, temporal hysteresis, demote API, attribute
  modifiers (SIM-030/031/037), threat-aware risk (SIM-040/041), distance-
  based effort, progress-aware scoring, plan/action types (SIM-024
  onward).
- **Determinism** paragraph — extend: selection is a pure function of
  the set pair and the terms; the scan order is the set's own; same
  inputs → bit-identical decisions; commit's event order is fixed.
- **Boundaries** — new bullets: *Selection vs scoring* (scores weigh,
  decisions choose — the margin gates what the bias nudged; SIM-022
  D3's split now with both sides real) and *Selection vs the manager*
  (the selector decides, the manager executes — every state change goes
  through the manager's rules, the one new one being `promoteObjective`);
  update the *Candidates vs scoring* / *Scoring vs selection* bullets'
  forward references.
- **References** — the SIM-023 proposal, #23, the header, the test.
- The *"scoring weights (SIM-022)"* policy-key billing and the
  manager's "priority orders decisions" text stay true; the
  *"SIM-023 is the anticipated first consumer"* reservations get the
  comment-level amend (§4.4).

### 4.3 `CONTEXT.md`

Extend the **Objective** term's scoring clause with the selection half —
eligible candidates are *decided over*: one wins under a margin-threshold
switching policy, and the decision is recorded (value + event) — and/or
add a short **Selection decision** term under Objectives with its own
*Avoid* list (*ranking* — the set's order is not a decision; *score* — a
score weighs, a decision chooses; *hysteresis state* — the margin is
derived, never stored). The term lands whichever form keeps the Objective
clause readable; the proposal leaves the choice to implementation review
(SIM-022 §4.3's posture).

### 4.4 The wording amends (comment-only)

- `objective_manager.hpp`: the scope-boundaries sentence *"no
  promote/demote API (no consumer exists yet; SIM-023 owns every
  switching decision)"* and the header's reservation text — amend to
  record that `promoteObjective` landed with SIM-023 (promote now exists;
  demote still does not, first-consumer rule). The "SIM-023 owns every
  switching decision" claim stays true verbatim.
- `objective_candidates.hpp`: *"the policy at commit is SIM-023's
  (proposal §5)"* — amend to point at the shipped policy (§3.6: suppress
  same-type generated challengers against eligible held entries).
- `objective_scoring.hpp` / `objective_generation.hpp`: their "SIM-023's"
  forward references (ranking is yours, the selector is the sole
  switching authority) stay true verbatim — no amend needed.
- `objectives.md`'s parallel passages are updated under §4.2. The
  historical proposals' text (SIM-019's "the deferred promote/demote
  question lands here", SIM-021's "SIM-023's same-type-at-commit policy
  is its call", SIM-022's §5.1 note) is left as written — this proposal
  answers them explicitly, the way SIM-022 answered SIM-021's.

## 5. Resolved questions

- **Why a stateless margin, not persistent hysteresis (D2)?** Owner
  ruling, and the design agrees: AC1's failure mode is *"similarly
  scored"* objectives ping-ponging, which the margin refuses exactly —
  within-margin flips retain, bit-equal ties retain, and after a switch
  the new incumbent inherits the protection (switching back needs the
  full margin again, so a fixed score pair can never oscillate).
  Temporal hysteresis (counters, time-since-switch) would need per-agent
  storage and/or a clock — the stateless layer has neither by design, and
  SIM-019's "hysteresis is selector-side state, not manager state" reads
  naturally as *state the selector derives* (the primary slot) rather
  than state anyone stores. The recorded consequence: above-margin score
  oscillation still switches — the threshold working as designed.
- **Why is the margin measured against the incumbent, not the best held
  objective?** The ticket's own framing: *"thresholds for replacing an
  existing primary objective"*. The decision the margin gates is
  superseding the commitment; held secondaries compete *as* challengers
  (a held secondary that clears the margin promotes — §3.7), so the
  policy stays total with one comparison. A "beat the best held" rule
  would add a second threshold and a second failure mode with no ticket
  text behind it.
- **Why does a retain publish an event (D6)?** Owner ruling, grounded in
  the ticket's wording: *"record … the reason for switching **or
  remaining committed**"* — a retain is a decision with a reason, and the
  event stream is the record channel the ruling chose. The cadence
  consequence (one retain event per agent per run, once SIM-028 wires a
  cadence) is recorded in §3.8 as SIM-028's to weigh — the ruling bought
  a decision log; its stream volume is the wiring's problem.
- **Why does the decision carry payload copies while SIM-021's scored set
  mirrors indices (D8)?** Different jobs. The scored set is a *mirror*:
  index-alignment is its anti-drift guarantee (SIM-021 D6) — scores must
  never disagree with what was scored. The decision is a *record*: a
  durable value that must survive the set and pool moving on (the next
  generation run clears the pool), and whose commit must need nothing but
  (world, agent, decision). An index-addressed record would have to
  thread the set through commit and could address a different candidate
  after a re-collect. The payload copy is small (definition, target,
  priority, rule), trivially copyable, and pinned independent (§3.10).
- **Why does the incumbent key on the `slot` field rather than
  `held[0]`?** The suspended-primary case (§3.3): collection filters the
  suspended occupant out of the set, so `held[0]` can be a secondary
  while the primary slot holds the suspended entry. Position is
  unreliable; the `slot` field rides the copied entry and is exact. The
  no-incumbent outcome (promote/commit paths, no margin) is then correct
  by construction — there *is* no eligible incumbent to be sticky about.
- **Why `kWrongStatus` for promoting a suspended entry (D5)?** Eligibility
  is a status filter (SIM-019 D9), and the set never contains suspended
  entries — the guard is the API's fail-closed net for direct callers,
  and it keeps the manager's invariant "the primary slot holds what the
  agent pursues" true against hand-built calls. The selector never
  exercises it (§3.3); the manager-suite pins it anyway.
- **Why not export a demote API (D5)?** The first-consumer rule (ground
  rule 10): the swap covers the only shape selection needs — the displaced
  primary *is* the demotion, in place, fields intact. A standalone demote
  has no consumer in this ticket's decisions, and SIM-019's reservation
  text anticipated promote alone.
- **Why does the committed candidate carry its rule-table priority
  unchanged (§3.7)?** SIM-019 D3's conversion billing — *"if SIM-023
  commits a candidate, it converts the decision into an explicit priority
  at insertion"* — and the candidate's `priority` field is already
  exactly that (the rule row's explicit priority, SIM-020's D11 scale).
  Inventing a converted number (from the score, from the margin, from
  anything) would author a second priority vocabulary and violate the
  "neither reads the other's numbers" posture. Source stays `kInternal`
  (SIM-020's billing); SIM-028's player orders keep their own
  explicit-priority path.
- **Why is `SelectionCommitResult` coarse (D1)?** The specific rejection
  is inspectable — the state is unchanged and no event published — and
  the consumers with a use for finer granularity (SIM-028's order-result
  mapping) can call the manager directly. A fine-grained pass-through
  enum would duplicate three manager result enums for one caller's
  hypothetical need — the first-consumer rule again.
- **Why does the chain composition sweep first (§3.7)?** `objectives.md`
  bills the chain as *"sweep → collect → score → select → commit/replace"*
  landing here, and the order matters: the sweep ends invalid holdings
  (with their events) *before* collection snapshots what remains — the
  same collect-then-end discipline SIM-021's sweep composes, one step
  earlier in the chain. The world-wide walk stays SIM-028's (SIM-021's
  billing); the composition is per-agent.

### 5.1 Notes for downstream tickets

- **SIM-028 (integration)**: the reconsider cadence is yours — and with
  it the `ObjectiveSelected` retain-event volume (§3.8's recorded
  consequence: one retain per agent per run). The world-wide sweep walk
  is yours (SIM-021's billing); `runDecisionSelection` composes per
  agent. The `kSlotsFull`→`OrderResult` mapping for player orders is
  still yours (SIM-019 §5.1) — and `commitSelection`'s coarse `kFailed`
  is not the order path: player objectives commit through
  `interpretOrder`'s own insert call, untouched by this ticket. Player
  priorities author into the [0, 1] scale SIM-022 established (its §5.1
  billing stands). The starvation interaction (SIM-020 §3.7) is still
  yours to manage. One atomicity note (recorded at review): inside
  `runDecisionSelection` select and commit are one call, so decision
  ids are always fresh — but if you split them across phases, a stale
  **retain** still commits and publishes (the retain path consults no
  manager; the record names ids as data), and a stale **promote of an
  already-primary entry** commits as a satisfied no-op, while stale
  insert/replace paths fail honestly with `kFailed`. Re-validate before
  committing a decision you did not just make.
- **SIM-029 (diagnostics)**: the trace is complete — candidate set +
  score breakdowns (SIM-022) + the `SelectionDecision` (reason, winner,
  the compared numbers, the margin) + the `ObjectiveSelected` event.
  "Rejected alternatives" is the set minus the winner, zippable by
  index; the decision's `challenger`/`winner` payload is self-contained
  (D8), so a decision recorded at turn N explains itself at turn N+50
  regardless of pool churn. The decision's `margin` field carries the
  terms it was made under — per-character terms experiments stay
  explainable.
- **SIM-025/026 (planning, plan management)**: the selected objective is
  what plans attach to; interruption cycles (suspend-all → primary ends →
  resume-all) land on consistent sets through the manager's existing
  rules — this ticket adds no interruption machinery, and `promoteObjective`
  is slot-only (it never ends, suspends or resumes).
- **SIM-030/031/037 (attributes, personality, psychological modifiers)**:
  the seams are the two terms aggregates — per-character `EvaluationTerms`
  (SIM-022's billing) and per-character `SelectionTerms` (this ticket's:
  a risk-averse personality could carry a larger `switchMargin`). Both
  are passed per call; nothing here stores terms per agent, so the
  personality plumbing lands without touching the manager or the set.
- **SIM-066 (decision explanation model)**: builds on §3.5's arithmetic —
  the decision's numbers + the winner's score breakdown are the
  explanation's substrate; the reason enum is the policy-step vocabulary
  it narrates.
- **API note**: `ObjectiveManager::promoteObjective` is now public API —
  `ObjectiveHoldResult`'s mapping is the wrappers' mapping (§3.9); no
  event accompanies it (the slot-movement policy); the decision's record
  is the commit composition's `ObjectiveSelected`.

## 6. Verification

`tests/test_objective_selection.cpp` — the `[selection]` tag; the
`ScoringWorld`-style fixture (rooms/door/characters from SIM-022's suite
ported; `installKnowledge`, `resolveAll`, `settle`,
`generateAndResolve` helpers reused in shape) plus the manager-level
pins. Cases, mapped to the ACs:

1. **Terms golden pins** — `kDefaultSelectionTerms.switchMargin` pinned
   bit-exactly; `kSelectionTermsValid` folds (range, NaN-fails,
   ±inf-fail); the default passes the guard; the zero-margin and
   one-margin edge meanings pinned (pure strict-`>`; absolute lock).
2. **Ranking and tie-breaks (D3)** — the best total wins; bit-equal
   totals fall to the earliest set entry (held-before-generated on a
   tie; earlier-generated beats later-generated); the single-pass scan
   pinned equivalent to the (total desc, index asc) order on a
   hand-built set with deliberate ties.
3. **Incumbent identification (§3.3)** — the primary-slot entry is the
   incumbent via `slot`; the **suspended-primary case** (primary slot
   holds a suspended entry, `held[0]` is a secondary) → no incumbent,
   the challenger wins unconditionally; the no-holdings case.
4. **Margin arithmetic (AC1, D2)** — challenger below the margin
   retains; **exactly at the margin retains** (strict `>`); next-after
   the margin switches (bit-exact boundary pins); no challenger →
   retain; no incumbent → unconditional win; custom terms' margin
   rides the record.
5. **Same-type suppression (D4)** — a generated candidate whose type
   matches an eligible held entry is skipped **even when top-scoring**
   (the next-best unsuppressed challenger wins); no match → no
   suppression; the suspended-same-type gap pinned as accepted
   behaviour (the candidate commits; the pair coexists).
6. **`kNoCandidates`** — the empty set decides `kNoCandidates`; commit
   returns `kNoCandidates` with zero events and zero state change;
   the chain on an agent with nothing returns the decision and changes
   nothing.
7. **Purity and determinism (AC4)** — repeat selection is bit-identical;
   world mutation under a frozen set changes nothing; the decision's
   payload is independent of later set/pool mutation (D8's pin); no
   signature names a world type (structural, noted).
8. **Commit paths (AC2, D5–D8)** — insert path (free slot: `kInserted`,
   `ObjectiveStarted` → `ObjectiveSelected{kCommitNew, newId}`, source
   `kInternal`, priority bit-equal to the rule-table value); replace path
   (full set, above-margin generated challenger: event order
   `Started → Abandoned{kSuperseded} → Selected`, the new entry takes
   the incumbent's slot, the displaced is gone, make-before-break on a
   forced failure — unknown incumbent id → `kFailed`, no events);
   promote path (above-margin held secondary: `Selected` alone, no
   lifecycle events, both entries' fields survive the swap, the old
   primary relocates with fields intact); the `kSlotsFull` honesty case
   (full set, suspended primary occupant, `kCommitNew` → `kFailed`, no
   events); stale decision (unresolvable id → `kFailed`).
9. **Oscillation scenario (AC1)** — iterate select+commit over sets
   whose scores flip within the margin band: zero switches pinned
   across the whole run; then large-amplitude flips: switches happen,
   and switching *back* requires beating the new incumbent by the full
   margin (the no-immediate-revert pin); fixed score pairs never
   oscillate (the §3.4 contradiction argument, run).
10. **Explainability matrix (AC3)** — per reason, the record's numbers
    re-derive the decision by hand arithmetic (the §3.5 table):
    `challengerTotal` vs `incumbentTotal + margin` pinned against the
    reason for every path; the margin field matches the terms used.
11. **Chain integration** — `runDecisionSelection` end-to-end on a
    fixture world: generate (SIM-020's path) → the chain runs →
    holdings, slots, events and the returned decision all pinned; the
    sweep's contribution (an invalid holding ended before collection);
    the full M2 chain (sweep → collect → score → select → commit) on
    one fixture, mirroring SIM-022's case 10.

Manager-suite additions (`tests/test_objective_manager.cpp`, the
`[objective]` tag — the suite's actual convention): `promoteObjective`
— `kActive` guard (suspended → `kWrongStatus`, holding stays);
already-primary no-op (`kApplied`, nothing changes); unknown and
dead-owner ids (`kUnknownObjective`); empty-primary fill (DROPPED at
implementation: unreachable through the public API — the cascade
postcondition and insertion's placement fill any empty primary, so
only the swap is pinnable without out-of-contract writes; §7 records
the deviation); swap preserves every field of both entries and
updates both `slot` fields; zero events throughout; the cascade never
fires (an all-suspended set promoted into stays consistent).

**Gates.** Debug and ASan/UBSan builds (`/tmp/barricade-build`,
`/tmp/barricade-asan`), explicit build exit codes, zero warnings under
`-Wall -Wextra`; the full suite green with the new cases added to the
baseline (counts recorded in §7 at implementation, the SIM-021/022
precedent); the event-catalog change verified by the suite's recorder
(`resolveAll` before reading, `settle()` between runs) and by a
compile-fail probe of the three-place discipline (a payload without its
trait specialisation fails at the publish site — SIM-005's fail-closed
design, exercised once here).

---

*Status: Proposed. Supersedes no shipped behaviour; answers the
notes-for-downstream of SIM-019 §5.1, SIM-020 §5.1, SIM-021 §5.1 and
SIM-022 §5.1 explicitly. Owner rulings on record: commit scope (D1),
stateless margin (D2), `ObjectiveSelected` event (D6).*