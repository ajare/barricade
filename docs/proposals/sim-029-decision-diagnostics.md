# Implementation Proposal — SIM-029: Implement decision diagnostics

| | |
|---|---|
| **Ticket** | [#29 — SIM-029](https://github.com/ajare/barricade/issues/29) |
| **Milestone** | M2 — Objectives and decision-making |
| **Status** | Proposed |
| **Depends on** | SIM-022 (#22, utility evaluation) ✅, SIM-023 (#23, decision selection) ✅, SIM-025 (#25, GOAP planner) ✅, SIM-027 (#27, action execution) ✅ — the ticket's whole blocked-by list, all satisfied; SIM-026 (#26) and SIM-028 (#28) are load-bearing context (the plan layer and the loop whose turns get recorded) and both are done |
| **Blocks** | SIM-038 (#38, character differentiation test scenarios) lists SIM-029 as a dependency — its scenarios will assert on the diagnostic records this ticket defines. The M2 exit line *"Decisions and failures are diagnosable"* is discharged here — it is the last of the seven M2 exit criteria still open. The plan's dependency line `SIM-028 -> SIM-029` places this ticket at the head of the M3 decision-consumer chain (SIM-036/037 read decisions; they will read *explained* decisions) |

## 1. Scope

The ticket's purpose: *make character behaviour understandable and debugging
practical*. Its five implementation bullets — record candidate objectives and
utility scores; record the selected objective and rejected alternatives;
record planning failures and relevant constraints; record action interruption
and failure reasons; provide structured diagnostic data rather than relying
only on free-form strings — plus four acceptance criteria.

The M2 pipeline already produces **structured data at every layer** — closed
enums and value types, no free-form strings anywhere:

| Stage | Structured vocabulary (shipped) | Where it lives today |
|---|---|---|
| Collection (SIM-021) | `ObjectiveCandidateSet` — eligible, world-valid holdings + premise-holding pooled candidates | returned value |
| Scoring (SIM-022) | `UtilityScore` — per-factor raw × weight × contribution, summing bit-exactly to the total | returned value only (*"stored nowhere"* — SIM-022's ruling) |
| Selection (SIM-023) | `SelectionDecision` — winner, incumbent, both totals, applied margin, `SelectionReason` | returned value + `ObjectiveSelected` event |
| Planning (SIM-025/026) | `NoPlanReason`, `InvalidContextReason`, `PlanFailureReason`, `PlanValidityCheck` with assumption detail | `PlanFailed` event + return values |
| Execution (SIM-027) | `ActionInterruptReason`, `ActionFailureReason` | `ActionInterrupted` / `ActionFailed` events |

The gap is not vocabulary — it is **persistence, correlation and
completeness**:

1. **Intermediates are transient.** `runDecisionLoop` is `void`, and the
   loop discards the chain's return: `(void)runDecisionSelection(world,
   agent)`. The scored set, the rejected alternatives and the decision itself
   evaporate at the end of every turn. SIM-022 and SIM-023 each ruled their
   outputs *"stored nowhere"* — a returned value and an event payload. SIM-029
   is the ticket that amends that ruling, **for diagnostics only**.
2. **The filtered-out universe is invisible.** Collection applies three
   filters (eligibility, world-validity, premise); exclusions leave no record.
   Selection's same-type suppression declines challengers with no record. The
   pre-collection sweep ends invalid holdings before collection ever sees
   them. "Why wasn't X considered?" has no answer anywhere.
3. **Losers are invisible.** `SelectionDecision` keeps the winner, the best
   challenger and the incumbent; the rest of the scored set — every score and
   every breakdown — is dropped.
4. **Nothing correlates across stages and time.** The event bus keeps no
   history (SIM-005; replay is SIM-065's). Reconstructing "agent 3, turn 7:
   candidates A(0.41)/B(0.62) → B selected → plan failed kNoRoute" means
   stitching four event types — and the scores appear in none of them.

SIM-029 closes the gap with one new layer: a **bounded, append-only, per-agent
diagnostic timeline owned by `WorldState`**, fed by the decision loop (phase
4) and by subscriptions on the outcome events (phase 5), queryable by tests
today and by the editor later.

### 1.1 Terminology used in this proposal

- **Record** — one `DiagnosticRecord`: one agent, one turn, one thing that
  happened (a selection decision, a hold, a reconciliation row, a plan
  failure, an action interruption, an action failure). Kind-tagged, value
  type.
- **The store** — `DiagnosticsStore`, the `WorldState`-owned per-agent
  timeline of records. *The* SIM-029 mechanism.
- **Pipeline record** — the `kSelection` record: collection + scoring +
  selection in one value (the ticket's "candidate generation, evaluation and
  selection" trace).
- **Outcome records** — the `kPlanFailure`, `kActionInterrupted` and
  `kActionFailed` records, event-derived (the ticket's "planning failures"
  and "interruption and failure reasons" bullets).
- **Phase 4 / phase 5** — `simulation.cpp`'s canonical turn: the six systems
  (movement → actions → perception → knowledge → generation → decision loop)
  publish; the bus delivers everything in phase 5. The loop's own records are
  appended in phase 4; outcome records arrive in phase 5 (§3.5, D6).
- **Why-log vs decision log** — the division of labour ruling (D9): the event
  stream remains the decision log (what happened, no history); the store is
  the why-log (why it happened, bounded history).

### 1.2 Requirement mapping

| Ticket requirement | Design section | Test pin |
|---|---|---|
| Record candidate objectives and utility scores | D3/D4 — pipeline record: evaluated entries + index-aligned `UtilityScore`s with breakdowns | T2, T12 |
| Record the selected objective and rejected alternatives | D3 — `SelectionDecision` copy + full scored set + same-type suppression list | T1, T6 |
| Record planning failures and relevant constraints | D5/D6 — reconciliation outcome + validity verdict + `kPlanFailure` with `NoPlanReason`/`InvalidContextReason`; D4's `kTargetInvalid` carries the `ObjectiveValidity` | T7, T8, T4 |
| Record action interruption and failure reasons | D6 — `kActionInterrupted`/`kActionFailed` records with the closed reason enums | T10 |
| Structured diagnostic data, not free-form strings | D2 — every payload is a value type over the shipped closed enums; no string fields anywhere in the layer | T2 (arithmetic assertions) |
| AC1: an unexpected decision traces through generation, evaluation, selection | D3/D4 — one pipeline record per agent per loop run answers all three stages; sweep record covers the pre-collection universe | T1 |
| AC2: planning failures identify missing conditions/constraints | D6 + D4 — failure class (`NoPlanReason`), invalidity class (`ObjectiveValidity`), staleness assumption (`PlanValidityCheck`) | T4, T7, T8 |
| AC3: action interruption reasons recorded | D6 | T10 |
| AC4: diagnostics assertable in automated tests | D2/D10 — value types, bit-exact comparison, `latest`/`history` query surface | whole file |

### 1.3 Decisions on record (inherited rulings that bind this design)

- **SIM-019 D3 / SIM-022 §5.1**: a score is never written back as a priority;
  scoring and selection vocabularies never mix. Diagnostics records scores —
  and nothing in the simulation may read them back (D7 makes this structural
  *and* tested).
- **SIM-021 §5.1 / SIM-022 §3.6 / SIM-023**: the pure layers are
  omniscience-free *by signature* — no `WorldState` in the scorer/selector/
  collection signatures. SIM-029 adds no parameter to any of them; the new
  recording entry points sit at the world level (`runDecisionSelectionTraced`,
  `collectObjectiveCandidatesDetailed`), exactly where `runDecisionSelection`
  and `collectObjectiveCandidates` already sit.
- **SIM-023's record philosophy**: *"why did it switch?" answers as
  arithmetic, not narrative* — the comparison re-derives the reason. SIM-029
  inherits this wholesale: the pipeline record carries the numbers
  (scores, totals, margin); no narrative field exists to drift from them.
- **SIM-005**: the bus has no history and no replay (SIM-065 owns replay).
  SIM-029 does not add event history; it adds a separate bounded store (§3.8).
- **SIM-012 determinism**: every observable walk sorts ascending; the store's
  appends follow the loop's ascending-agent order and the bus's delivery
  order — both deterministic. Records are a pure function of world state,
  terms and delivery order.
- **SIM-028 D3/D9**: the loop's per-agent unit of work is selection →
  reconciliation, and the hold guard skips both during a suspended primary.
  SIM-029 records both facts — including the hold — and changes neither
  behaviour (D5).
- **SIM-026 D8**: *"every discard is a decision, and decisions are recorded."*
  The sweep record (D4) extends the same discipline to the pre-collection
  endings the loop already performs.
- **`tests/support/append_log.hpp`'s own billing**: AppendLog is *"the
  documented pattern for the decision/plan recorders later tickets add
  (SIM-023+, SIM-026+, SIM-027+)"* — test-only infrastructure. SIM-029 is
  that ticket, and it places the recorder in **production** (D1): the purpose
  is practical debugging, and the editor is a real consumer, not just tests.

### 1.4 Decisions proposed (flagged for review)

- **D1 — Production layer, `WorldState`-owned.** The store is a `WorldState`
  member with a `diagnostics()` accessor, following the `plans()`/`executions()`
  pattern — not test support.
- **D2 — One bounded, append-only, per-agent record timeline.** Flat,
  kind-tagged `DiagnosticRecord`s; typed appenders are the only mutators; a
  per-agent ring caps history at `kDefaultDiagnosticRecordCap` (64) records,
  oldest evicted.
- **D3 — The pipeline record carries the whole decision in one value.**
  Evaluated entries (with identity), the full scored set with breakdowns
  (index-aligned), the same-type suppression list, and the `SelectionDecision`
  — exposed through a new `runDecisionSelectionTraced`; `runDecisionSelection`
  delegates to it and its behaviour is unchanged.
- **D4 — Collection exclusions and the sweep become first-class.**
  `collectObjectiveCandidatesDetailed` returns `{set, excluded}`; the existing
  entry delegates. New closed enum `CollectionFilterReason`; the traced chain
  additionally records the ids the pre-collection sweep ended (snapshot diff —
  no sweep API change).
- **D5 — The loop records holds and reconciliation rows.** `kHold` (with the
  suspended primary's id) when the guard skips; `kPlanReconciliation` with a
  total `ReconciliationOutcome` enum over the matrix rows, the validity
  verdict when the engaged row ran it, and the `PlanReplanResult` when a row
  called `replan`. `reconcilePrimary` returns the record data; the loop is the
  single append site.
- **D6 — Outcome records are event-derived.** `installDecisionLoop` gains
  subscriptions: `PlanFailed` → `kPlanFailure`, `ActionInterrupted` →
  `kActionInterrupted`, `ActionFailed` → `kActionFailed`. No
  `PlanManager`/executor API change — the events already carry the complete
  structured payloads; the subscriptions give them history. Phase-5 delivery
  ordering is recorded, not hidden.
- **D7 — Write-only with respect to the simulation.** The store amends
  SIM-022/023's "stored nowhere" ruling *for diagnostics only*: no decision
  function reads the store — structural (signatures unchanged) and pinned by a
  clear-then-rerun test. Scores still never become priorities.
- **D8 — Bounded and deterministic by construction.** Fixed cap, no clock
  beyond the existing deterministic world clock, no randomness, no hidden
  state; floats compared bit-exactly in tests.
- **D9 — The event stream stays the decision log; no new event types.**
  Candidate-level events would spam the stream; the store is the queryable
  why-log beside it.
- **D10 — Query surface: `latest` / `history` / `clear`.** Tests first; the
  editor inspector and SIM-065 replay are noted consumers, out of scope here.

### 1.5 Out of scope

- **Generation-internal exclusions** — which rule did not fire, and why, stays
  inside SIM-020. The evaluation set *is* generation's output; the pipeline
  record traces from that boundary. Deep generator introspection is a
  follow-up note (§5.1).
- **Event-bus history / replay** — SIM-065's, via state snapshots (SIM-005's
  billing). The store is not a snapshot mechanism and is not positioned as
  one.
- **Editor inspector UI** — `sim_session.cpp` needs no change (the store rides
  along with the world; the loop is already installed). Surfacing records in
  the editor is a follow-up; the query surface is ready for it.
- **`MovementInterrupted` recording** — the ticket's wording is *action*
  interruption and failure; movement-level interruptions keep their own event
  channel (orders.md). Extend the store to them only if a consumer asks.
- **Order-path diagnostics** — order rejections already publish
  `OrderRejected` with structured reasons (SIM-028's rewire); the store does
  not duplicate them. Same follow-up path as above.
- **Per-world cap configuration / a diagnostics toggle** — fixed constant,
  always-on (D8, §5 Q3).
- **Purging records for dead agents** — bounded by the cap; SIM-068's
  lifecycle territory (same disposition as SIM-028 §7.2 D6's Finding 4).
- **Planner-internal constraint detail** — *which* door was closed, *which*
  premise atom failed: the planner does not expose per-constraint detail
  today, and adding it is a planner API change beyond a medium ticket. The
  record carries the failure *classes* (`NoPlanReason`, `ObjectiveValidity`,
  assumption detail), which is what AC2 asks it to identify.

## 2. Ground rules inherited

The house rules SIM-029 upholds without re-litigating them (full list:
SIM-028 §2):

1. **Determinism** — same seed, same world, same inputs ⇒ bit-identical
   outputs, including every recorded float (SIM-012; the scorer is already
   pure, so the records inherit its purity).
2. **No hidden state** — the store is an explicit `WorldState` member; every
   mutation goes through a named appender; nothing caches a verdict.
3. **Pure layers stay pure** — scoring, selection and collection signatures
   are untouched; the new recording entry points are world-level compositions
   (the omniscience-by-signature posture, SIM-021 §5.1 / SIM-022 §3.6).
4. **Closed vocabularies, appended to only** — every new enum is closed and
   total over its domain; fail-closed where a value cannot be answered.
5. **No exceptions** — the whole codebase posture; the store never throws
   (appends allocate; the cap bounds them).
6. **Explicit source lists** — new `.cpp` files join `CMakeLists.txt` and
   `tests/CMakeLists.txt` by hand (no globbing).
7. **Value types over handles** — records copy payloads by value
   (`ObjectiveEntry`, `ObjectiveCandidate`, `UtilityScore`,
   `SelectionDecision` are all trivially copyable aggregates by contract); a
   record outlives the set and the pool moving on — SIM-023's record
   philosophy, applied to the whole pipeline.
8. **Install-once preconditions are documented, not enforced twice** —
   `installDecisionLoop`'s new subscriptions inherit its existing
   "once per world, before the first resolve" precondition (the bus has no
   unsubscribe).

## 3. Design

### 3.1 The store and its placement (D1, D2)

`DiagnosticsStore` lives in `WorldState` beside the managers:

```cpp
// world_state.hpp — member + accessor, the plans()/executions() pattern
DiagnosticsStore diagnostics_;

DiagnosticsStore &diagnostics() noexcept;
const DiagnosticsStore &diagnostics() const noexcept;
```

Production placement (D1): the ticket's purpose is *debugging practicality*,
and the real consumers are tests today and the editor tomorrow — both link
`barricade_core`. Test-support placement (the `AppendLog` pattern) would
leave the editor blind and would put simulation-adjacent state outside the
world that owns it. The AppendLog precedent is honoured in shape — append-only,
ordered, assertable — and elevated in placement, with the deviation recorded
here.

**The record** — one flat, kind-tagged value per thing that happened:

```cpp
enum class DiagnosticKind {
  kSelection,           // the pipeline record (D3)
  kHold,                // the loop skipped selection during a hold (D5)
  kPlanReconciliation,  // a reconciliation row executed (D5)
  kPlanFailure,         // PlanFailed delivered (D6)
  kActionInterrupted,   // ActionInterrupted delivered (D6)
  kActionFailed,        // ActionFailed delivered (D6)
};

struct DiagnosticRecord {
  CharacterId agent;          // whose decision/turn this is
  SimTimePoint time;          // world clock at append time
  DiagnosticKind kind;
  // Exactly one payload optional is engaged, matching `kind` — the store's
  // typed appenders are the only way in, so the invariant holds by
  // construction (documented, asserted in tests, not runtime-enforced).
  std::optional<SelectionDiagnostics> selection;
  std::optional<HoldRecord> hold;
  std::optional<PlanReconciliationRecord> plan;
  std::optional<PlanFailureRecord> planFailure;
  std::optional<ActionInterruptRecord> actionInterrupted;
  std::optional<ActionFailedRecord> actionFailed;
};
```

**The store** — per-agent ring:

```cpp
class DiagnosticsStore {
public:
  // Typed appenders — the only mutators. Each stamps (agent, world.now())
  // and evicts the oldest record when the cap is exceeded.
  void appendSelection(CharacterId agent, SimTimePoint time,
                       SelectionDiagnostics record);
  void appendHold(CharacterId agent, SimTimePoint time, HoldRecord record);
  void appendPlanReconciliation(CharacterId agent, SimTimePoint time,
                                PlanReconciliationRecord record);
  void appendPlanFailure(CharacterId agent, SimTimePoint time,
                         PlanFailureRecord record);
  void appendActionInterrupted(CharacterId agent, SimTimePoint time,
                               ActionInterruptRecord record);
  void appendActionFailed(CharacterId agent, SimTimePoint time,
                          ActionFailedRecord record);

  // Queries (const, non-throwing).
  const DiagnosticRecord *latest(CharacterId agent) const noexcept;
  // Append order, oldest first; the agent's current ring contents.
  std::vector<std::reference_wrapper<const DiagnosticRecord>>
  history(CharacterId agent) const;
  void clear(CharacterId agent);   // for the write-only pin (D7) and tests
  void clear();                    // whole world
  static constexpr std::size_t kDefaultRecordCap = 64;
  std::size_t recordCap() const noexcept;

private:
  std::unordered_map<CharacterId, std::deque<DiagnosticRecord>> byAgent_;
};
```

Design notes:

- **Why per-agent rings, not one world timeline.** Queries are per-agent
  ("what happened to agent 3?"); isolation is structural (one agent's appends
  cannot evict another's history); the cap is per-agent, so a busy agent
  cannot crowd out a quiet one. The SIM-012 ordering rule is preserved inside
  each ring (append order = the loop's ascending-agent order in phase 4, the
  bus's delivery order in phase 5).
- **Why a ring, not unbounded history.** Memory must be bounded without a
  purge mechanism (SIM-068's territory, §1.5); 64 records ≈ 16–32 turns of
  full decision history per agent at M2's record cadence (2–4 records per
  agent per turn) — ample for debugging, trivially bounded. Full history is
  replay's job (SIM-065), not the store's.
- **Why flat records with kind-tagged optionals, not `std::variant`.** The
  query surface (`record.selection->scores`) is friendlier for tests and the
  future editor than a visitor; the exactly-one-engaged invariant is enforced
  by the typed appenders (no public raw-record constructor path). The
  variant alternative was considered and rejected on query ergonomics; the
  `AnyEvent` precedent solves a different problem (a closed *dispatch* union).
- **`unordered_map` iteration never escapes** — `history()` and `latest()`
  are per-key; no walk of the map itself is observable, so the SIM-012 sort
  rule has nothing to sort. (Recorded, so a future whole-world walk sorts.)

### 3.2 The pipeline record — the whole decision in one value (D3)

The ticket's AC1 — *"an unexpected decision can be traced through candidate
generation, evaluation and selection"* — is one value:

```cpp
struct SelectionDiagnostics {
  CollectionRecord collection;          // what was considered (D4)
  std::vector<UtilityScore> scores;     // index-aligned with collection.evaluated
  std::vector<SuppressedCandidate> suppressed; // same-type declines (§3.3)
  SelectionDecision decision;           // the decision itself, by value
};
```

- **`scores` mirrors `collection.evaluated` index-for-index** — the same
  mirror contract SIM-022's `ObjectiveScoreSet` uses (set order preserved
  verbatim: held in slot order, then generated in production order). Every
  `UtilityScore` carries its full breakdown: per-factor raw, weight and
  contribution, summing bit-exactly to `total`. *"Why did this score 0.62?"*
  answers as arithmetic inside the record itself (SIM-022's ruling, inherited
  whole).
- **Rejected alternatives are all here.** The set is complete (every evaluated
  entry), the scores are complete (every breakdown), and the `SelectionDecision`
  carries the comparison arithmetic (incumbent total, challenger total, margin
  applied). "Why did B lose to A?" = B's score (in `scores`) versus the
  decision's totals and margin — no recomputation needed, no narrative to
  drift from the numbers.
- **Identity comes with the entries** (`EvaluatedEntry`, §3.3): held entries
  by `ObjectiveId` + slot, generated by candidate value — because after the
  turn, holdings may have moved (a commit issued new ids) and the pool has
  moved on. SIM-023's record philosophy: *a record must outlive the set*.

**The traced entry point** — additive, in `objective_selection.hpp`:

```cpp
SelectionDiagnostics runDecisionSelectionTraced(
    WorldState &world, CharacterId agent,
    const EvaluationTerms &evalTerms = kDefaultEvaluationTerms,
    const SelectionTerms &selTerms = kDefaultSelectionTerms);
```

It runs the **same chain, in the same fixed order** — sweep → collect →
score → select → commit (SIM-023 §3.7) — and assembles the record from the
intermediates it already holds. `runDecisionSelection` becomes a thin
delegation:

```cpp
SelectionDecision runDecisionSelection(WorldState &world, CharacterId agent,
                                       const EvaluationTerms &evalTerms,
                                       const SelectionTerms &selTerms) {
  return runDecisionSelectionTraced(world, agent, evalTerms, selTerms).decision;
}
```

Behaviour of the existing entry point is bit-identical (the chain is
unchanged; only the assembly of the record is new), so every shipped test of
`runDecisionSelection` passes untouched. The pure layers —
`collectObjectiveCandidates`, `scoreObjectiveSet`, `selectObjective`,
`commitSelection` — are **not instrumented**: their signatures, their
omniscience-free contracts and their determinism tests are untouched.

The loop calls the traced form (§3.4); direct callers (tests, the editor's
manual decision step) may call either — only the loop appends, and any caller
that wants the record can have it without one (D9).

### 3.3 Collection: evaluated entries, exclusions, the sweep (D4)

The pipeline record's `CollectionRecord` answers *"what was considered — and
what wasn't, and why not"*:

```cpp
enum class CollectionFilterReason {
  kSuspended,      // held: set aside (SIM-019 D9) — not eligible
  kTargetInvalid,  // held: checkObjectiveValidity != kValid
  kPremiseFails,   // generated: rulePremiseHolds false
};

struct EvaluatedEntry {
  bool generated;                       // origin half
  std::optional<ObjectiveId> heldId;    // engaged iff held
  std::optional<ObjectiveSlot> slot;    // engaged iff held
  ObjectiveCandidate candidate;         // engaged iff generated — by value
};

struct ExcludedHeld {
  ObjectiveEntry entry;                 // the holding, by value
  CollectionFilterReason reason;        // kSuspended | kTargetInvalid
  std::optional<ObjectiveValidity> validity; // engaged iff kTargetInvalid —
                                             // the per-kind verdict
};

struct ExcludedGenerated {
  ObjectiveCandidate candidate;         // the pooled candidate, by value
  CollectionFilterReason reason;        // always kPremiseFails — kept as a
                                        // field for uniformity
};

struct CollectionRecord {
  std::vector<ObjectiveId> sweptInvalid; // ended by the pre-collection sweep
  std::vector<EvaluatedEntry> evaluated; // what entered scoring, set order
  std::vector<ExcludedHeld> excludedHeld;
  std::vector<ExcludedGenerated> excludedGenerated;
};
```

Three coverage notes, each a "why wasn't X considered?" answer:

1. **The sweep.** `runDecisionSelection`'s chain starts with
   `sweepInvalidObjectives` — holdings whose targets went invalid are *ended*
   before collection ever sees them, so they can never appear in an exclusion
   list. The traced chain snapshots the agent's holding ids before the sweep
   and diffs after it: `sweptInvalid` is exactly the set the sweep ended.
   Read-only diff — no sweep API change, no behaviour change. The *reason*
   rides the existing record channel: each sweep ending publishes
   `ObjectiveAbandoned{kTargetInvalid}` (SIM-026's differential); the record
   correlates by objective id. (SIM-026 D8's discipline — every discard is a
   decision — extended to the loop's own pre-collection step.)
2. **The filters.** A new detailed collection entry in
   `objective_candidates.hpp`:

   ```cpp
   struct CollectionResult {
     ObjectiveCandidateSet set;
     std::vector<ExcludedHeld> excludedHeld;
     std::vector<ExcludedGenerated> excludedGenerated;
   };

   CollectionResult collectObjectiveCandidatesDetailed(const WorldState &world,
                                                       CharacterId agent);
   ```

   It is the existing filter walk, also recording what it filtered: the
   eligibility check (suspended), the validity check (`checkObjectiveValidity`,
   verdict carried), the premise check (`rulePremiseHolds`). The existing
   `collectObjectiveCandidates` delegates to it and returns `.set` —
   bit-identical behaviour, pinned by the shipped collection tests untouched.
   Same const-pure contract: no mutation, no publication, invalid/dead/foreign
   agent → empty set with empty exclusion lists (fail-safe posture inherited).
   From the loop's path, `kTargetInvalid` exclusions are *defensive totality*
   (the sweep ran first); they are reachable and tested at the direct-call
   tier, and the loop-tier sweep path is recorded via `sweptInvalid`.
3. **Same-type suppression.** Selection declines generated challengers whose
   type matches an eligible held entry (SIM-023 §3.6) — declines that today
   leave no trace. The traced function derives the suppression list from the
   set it already holds: for each generated candidate, the eligible held
   entry whose `definition.type` matches (the selector's own policy
   predicate, re-applied at the composition tier — the pure selector is not
   instrumented). Divergence risk (a future policy change forgetting the
   record) is mitigated by a pin test asserting the suppressed candidate did
   not win and the decision arithmetic holds (T6).

```cpp
struct SuppressedCandidate {
  ObjectiveCandidate candidate; // the declined generated candidate, by value
  ObjectiveId matchedHeld;      // the eligible held entry whose type matched
};
```

### 3.4 What the loop records — holds and reconciliation (D5)

`runDecisionLoop`'s per-agent unit of work gains recording and nothing else.
The hold guard's semantics are **unchanged** (SIM-028 D9's fix stands: no
selection, no reconciliation during a suspended primary) — the guard now
records *why* the turn was a no-op:

```cpp
struct HoldRecord {
  ObjectiveId suspendedPrimary; // the holding whose suspension holds the agent
};
```

`kHold` records carry the suspended primary's id, so a trace explains a
silent agent without consulting the manager. The guard appends
`appendHold(agent, world.now(), {primaryId})` before its `continue`.

Reconciliation records the matrix row the agent's primary took. `reconcilePrimary`
(a local function) changes from `void` to returning the record data; the loop
is the single append site, after `reconcilePrimary` returns:

```cpp
enum class ReconciliationOutcome {
  kNoHoldings,        // no holding set, or no primary — nothing to reconcile
  kSuspendedPrimary,  // defensive totality: the hold guard precedes this row
                      //   in the loop, so it is unreachable from the loop
                      //   (the kInterruptedReplan precedent, SIM-028 D7)
  kInitialPlan,       // no plan + no in-flight record -> replan attempted
  kInFlightSkip,      // in-flight record at hand -> nothing done
                      //   (SIM-027 §3.10's preference, no-plan or engaged row)
  kEngagedValid,      // engaged plan, validity check answered kValid -> nothing
  kStaleReplan,       // engaged + kStaleAssumption -> replan
  kInterruptedReplan, // defensive totality row (unreachable from the loop)
  kFailedRetry,       // kFailed plan + no in-flight record -> replan retry
  kCompleted,         // kCompleted -> completeObjective composition (SIM-027 D13)
};

struct PlanReconciliationRecord {
  std::optional<ObjectiveId> primary;          // engaged iff a primary existed
  ReconciliationOutcome outcome;
  std::optional<PlanValidityCheck> validity;   // engaged iff the engaged row
                                               //   ran checkPlanValidity —
                                               //   carries the kStaleAssumption
                                               //   assumption detail (AC2)
  std::optional<PlanReplanResult> replan;      // engaged iff the row called
                                               //   replan — the result class
};
```

The enum is total over the matrix (decision_loop.cpp's rows, one value each,
including the two defensive-totality rows that are unreachable from the
automatic loop — recorded, not hidden, per SIM-028 D7's precedent). The
validity verdict and the replan result are captured from the calls the loop
already makes — `(void)replan(...)` becomes `const PlanReplanResult r =
world.plans().replan(...)` recorded into the row; no plan-manager API change.

**Per-turn record shape from the loop** (phase 4, ascending agent order):

| Agent state | Records appended |
|---|---|
| Suspended primary (hold guard) | `kHold` |
| Normal | `kSelection` (pipeline record), then `kPlanReconciliation` |
| Normal, reconciliation replan fails | …plus a `kPlanFailure` delivered in phase 5 (D6) — see ordering note |

**Ordering note (recorded, not hidden):** within one turn, the loop's records
are appended in phase 4; `PlanFailed`/`ActionInterrupted`/`ActionFailed`
records are appended when the bus delivers in phase 5 — *after* every agent's
loop records. A per-agent trace therefore reads: selection → reconciliation →
(any outcome records for this turn), with `time` stamps identical within the
turn (the clock advances per resolve step) and append order as the tie-break.
Causality that the store does not carry (which interruption preceded which
decision — actions run before the decision loop in the turn) is the same
property the event stream has; the store does not claim to improve it. The
correlation keys are `(agent, objective id)` for plan records and `(agent,
action id)` for action records.

### 3.5 Outcome records — event-derived (D6)

The ticket's remaining bullets — planning failures with their constraints,
action interruption and failure reasons — are recorded where their payloads
already exist: the events. `installDecisionLoop` gains three subscriptions
beside its two existing discard handlers:

```cpp
world.events().subscribe<PlanFailed>(
    [](const PlanFailed &e, WorldState &w) {
      w.diagnostics().appendPlanFailure(e.agent, w.now(),
                                        {e.objective, e.reason, e.noPlan,
                                         e.invalidContext});
    });
world.events().subscribe<ActionInterrupted>(/* -> appendActionInterrupted */);
world.events().subscribe<ActionFailed>(/* -> appendActionFailed */);
```

with record types mirroring the event payloads by value (the store does not
alias the event catalog — `decision_diagnostics.hpp` does not include
`events.hpp`; the handlers in `decision_loop.cpp`, which already includes it,
do the field-by-field copy):

```cpp
struct PlanFailureRecord {
  ObjectiveId objective;
  PlanFailureReason reason;         // the removal's closed key (plan.hpp)
  NoPlanReason noPlan;              // meaningful iff kPlannerNoPlan (AC2)
  InvalidContextReason invalidContext; // meaningful iff kPlannerInvalidContext
};
struct ActionInterruptRecord { ActionId action; ActionInterruptReason reason; };
struct ActionFailedRecord { ActionId action; ActionFailureReason reason; };
```

Why subscriptions instead of direct capture at the call sites:

- **The detail lives on the event.** `PlanReplanResult` carries the failure
  *class* (`kPlannerNoPlan`) but not the `NoPlanReason`; the reason is on the
  published event. Enriching `replan`'s return to carry it would be a
  SIM-026 API change made for a diagnostics consumer — the dependency runs
  the wrong way. The subscription reads what the pipeline already publishes.
- **Zero executor/plan-manager change.** `ActionInterrupted`/`ActionFailed`
  are published by the executor at the exact points the record needs; the
  subscription captures actor, action and reason with no instrumentation.
- **Precedent.** `installDecisionLoop` already subscribes
  (`ObjectiveCompleted`/`ObjectiveAbandoned` → `discardPlan`); the bus has no
  unsubscribe, and the install-once precondition is inherited unchanged
  (double-install duplicates records — documented, same as today's handlers).

`MovementInterrupted` is deliberately not subscribed (§1.5). `ActionStarted`/
`ActionCompleted` are not subscribed either: the ticket asks for *interruption
and failure* reasons; start/progress remain event-only (extending the store to
them is a one-subscription change if a consumer asks — noted, not done).

### 3.6 Write-only with respect to the simulation (D7)

SIM-022 ruled scores *"stored nowhere"*; SIM-023 ruled its decision record
*"stored nowhere else"*. SIM-029 amends both rulings **for diagnostics
only**, and the amendment's boundary is the ticket's safety line:

- **No decision function reads the store.** Structural, not conventional:
  the scorer, selector and collection signatures are unchanged and take no
  `DiagnosticsStore&`; the only readers are `DiagnosticsStore`'s own query
  API (tests, future editor). The store's appends happen *after* the state
  change they describe (the traced chain commits, then the loop appends) —
  a record can never influence the turn that produced it.
- **Scores still never become priorities** (SIM-019 D3): nothing in the
  record is fed to `insertObjective`/`replaceObjective`/`promoteObjective`.
- **Pinned by test** (T11): run a turn, `clear()` the store, re-run the same
  turn from the same state — the decision, the event stream and the resulting
  world state are identical. Diagnostics observe; they never steer.

The amendment is recorded here so the SIM-022/023 headers' "stored nowhere"
prose is amended by reference in their docs (§4.3), not silently contradicted.

### 3.7 Bounds and determinism (D8)

- **Memory**: `O(agents × 64 × record size)`; a pipeline record's dominant
  cost is the evaluated/scored vectors — M2's sets are a handful of entries.
  Bounded without any purge mechanism; dead agents' records age out with the
  ring (SIM-068 may add proactive purge — noted, §5.1).
- **Determinism**: every recorded value is a pure function of (world state,
  terms, delivery order) — the scorer is already pure (bit-identical repeats
  pinned), the sweep diff and suppression derivation are set functions, the
  event payloads are shipped values, and `world.now()` is the deterministic
  world clock. No randomness, no iteration-order dependence (the only map is
  keyed per-agent and never walked), no hidden state. Pinned bit-exactly
  (T12): two identically-seeded worlds produce identical record histories,
  floats included.
- **Cost**: one holding-id snapshot + diff, one set copy into the record, and
  the appends per agent per turn — the same order as the selection chain
  itself. Negligible at M2 scale; the cap makes worst-case bounded. Recorded
  rather than measured (no benchmarking harness exists; a follow-up note).

### 3.8 Division of labour with the event stream (D9)

| | Event stream (SIM-005) | Diagnostics store (SIM-029) |
|---|---|---|
| Records | Decisions and their outcomes | Decisions *and their why* |
| History | None (replay is SIM-065's) | Bounded ring per agent |
| Scores / breakdowns | Not carried | Carried in full |
| Rejected alternatives | Not carried | Carried (full scored set) |
| Filter exclusions | Not carried | Carried with reasons |
| Query | Subscribe at delivery time | `latest`/`history`, any time |
| Mutates simulation | Handlers may | **Never** (D7) |

No new event types: a per-candidate event would multiply the stream by the
candidate count every turn (the SIM-023 header already notes a retain
publishes one event per agent per run — candidate-level events would break
that budget), and the stream's role (live delivery) is not history's. The
store and the stream are complementary: the stream says *what is happening
now*; the store says *why it happened, as far back as the ring reaches*.

### 3.9 The query surface and consumers (D10)

- `latest(agent)` — the most recent record; the editor's future inspector
  entry point and the one-call test assertion.
- `history(agent)` — the agent's ring, append order, oldest first; the
  multi-turn trace (AC1's "unexpected decision" is often a *sequence*).
- `clear(agent)` / `clear()` — test isolation and the D7 pin.
- Consumers today: the test suite (T1–T15). Consumers noted for later: the
  blueprint editor (inspector panel over `history`), SIM-065 (replay may read
  the store as a decision journal beside state snapshots), SIM-036/037
  (psychological modifiers will want score provenance — the per-factor
  breakdown is already the hook; M3 turns authored priors into measurements
  and the records will show it), SIM-038 (differentiation scenarios assert on
  records — the ticket's listed dependency).

### 3.10 What diagnostics deliberately does not do

- **Not a ranking policy** — it records the selector's output; ordering,
  hysteresis and margins stay SIM-023's.
- **Not a second source of truth** — holdings, plans and scores are not
  cached; a record is a past-tense snapshot, and queries that need live
  state still read the managers.
- **Not an event substitute** — the pipeline still publishes exactly the
  events it publishes today (D9); removing any shipped event would be a
  separate, breaking ticket.
- **Not configurable per agent or per world** — fixed cap, always-on; the
  terms aggregates (`EvaluationTerms`/`SelectionTerms`) remain the only
  tuning points, and a record explains itself under the terms it was made
  with (SIM-023's self-containment ruling, inherited: the record carries the
  decision's own `margin`).
- **Not thread-safe** — single-threaded like the rest of the library; no
  locking, documented.

### 3.11 Guarantees

1. **Completeness of the decision trace**: every agent the loop visits in a
   turn has exactly one `kSelection` or `kHold` record for that turn
   (ascending-agent order), and every reconciliation row produces exactly one
   `kPlanReconciliation` record.
2. **Write-only**: no simulation state depends on the store; clearing it
   changes no future behaviour (pinned, T11).
3. **Determinism**: identical worlds produce bit-identical histories
   (pinned, T12).
4. **Bounds**: no agent's history exceeds `kDefaultRecordCap` records; memory
   is bounded without purge.
5. **Vocabulary fidelity**: every reason carried by a record is one of the
   shipped closed enums — no new failure vocabularies are invented, and none
   of the shipped ones is widened.
6. **Additivity**: every shipped signature keeps its behaviour; the only
   changes are additive functions, one local-function return type
   (`reconcilePrimary`), and new subscriptions.

## 4. Files

### 4.1 Files

| File | Change |
|---|---|
| `include/barricade/world/decision_diagnostics.hpp` | **New.** The layer: kinds, filter/reconciliation enums, record structs, `DiagnosticsStore`, the cap constant. Full Doxygen `\par` blocks per house style (what/why/bounds/write-only ruling/division of labour). |
| `src/world/decision_diagnostics.cpp` | **New.** Store implementation: typed appenders (stamp + evict), queries, clears. |
| `include/barricade/world/world_state.hpp`, `src/world/world_state.cpp` | Member `diagnostics_` + `diagnostics()` accessors (const and non-const), the `plans()` pattern. |
| `include/barricade/world/objective_candidates.hpp`, `src/world/objective_candidates.cpp` | `CollectionResult` + `collectObjectiveCandidatesDetailed`; `collectObjectiveCandidates` delegates. Exclusion types live here (the collection layer owns its filter vocabulary) — `decision_diagnostics.hpp` re-uses them, it does not redefine them. |
| `include/barricade/world/objective_selection.hpp`, `src/world/objective_selection.cpp` | `runDecisionSelectionTraced` (+ its doc: same chain, record assembly, delegation note); `runDecisionSelection` delegates. |
| `src/world/decision_loop.cpp` | The loop appends `kSelection`/`kHold`/`kPlanReconciliation`; `reconcilePrimary` returns record data; three new subscriptions in `installDecisionLoop` (D6). `decision_loop.hpp` doc gains the recording step (the unit-of-work list) — header-only doc change. |
| `CMakeLists.txt` | `src/world/decision_diagnostics.cpp` joins the explicit core source list. |
| `tests/test_decision_diagnostics.cpp` | **New.** Tag `[diagnostics]`; T1–T15 (§6.1). |
| `tests/CMakeLists.txt` | New test file joins the explicit list. |
| `docs/systems/decision-diagnostics.md` | **New.** The concept doc: the store, the record kinds, the why-log/decision-log division, the write-only ruling, the query surface. |
| `docs/systems/decision-loop.md` | The unit of work gains its recording steps; the hold row notes its record. |
| `docs/systems/event-system.md` | The division-of-labour table (§3.8): stream = decision log, store = why-log; no new events. |
| `docs/systems/world-state.md` | The new accessor, the `plans()` pattern. |
| `docs/systems/objectives.md`, `docs/systems/planning.md`, `docs/systems/action-execution.md` | One pointer sentence each where their "recorded" prose now has a second home (events + store). |
| `CONTEXT.md` | Glossary entry: *Decision diagnostics*. |
| `docs/proposals/sim-022-objective-utility-evaluation.md`, `docs/proposals/sim-023-decision-selection.md` | One-line amendment notes at the "stored nowhere" rulings: amended for diagnostics by SIM-029 (the store is write-only; the rulings stand for the simulation). |

Unchanged: the pure layers' headers (scoring, generation, planner),
`plan_manager`, `action_executor`, `orders`, `movement`, `simulation.cpp`
(the loop's registration is untouched), everything under `tools/`.

### 4.2 New API surface at a glance

```cpp
// decision_diagnostics.hpp (new)
enum class DiagnosticKind { kSelection, kHold, kPlanReconciliation,
                            kPlanFailure, kActionInterrupted, kActionFailed };
enum class ReconciliationOutcome { kNoHoldings, kSuspendedPrimary, kInitialPlan,
                                   kInFlightSkip, kEngagedValid, kStaleReplan,
                                   kInterruptedReplan, kFailedRetry, kCompleted };
struct EvaluatedEntry; struct ExcludedHeld; struct ExcludedGenerated;
struct CollectionRecord; struct SuppressedCandidate; struct SelectionDiagnostics;
struct HoldRecord; struct PlanReconciliationRecord; struct PlanFailureRecord;
struct ActionInterruptRecord; struct ActionFailedRecord; struct DiagnosticRecord;
class DiagnosticsStore;  // typed appenders; latest/history/clear; cap
inline constexpr std::size_t kDefaultDiagnosticRecordCap = 64;

// objective_candidates.hpp (additive)
enum class CollectionFilterReason { kSuspended, kTargetInvalid, kPremiseFails };
struct CollectionResult { ObjectiveCandidateSet set;
                          std::vector<ExcludedHeld> excludedHeld;
                          std::vector<ExcludedGenerated> excludedGenerated; };
CollectionResult collectObjectiveCandidatesDetailed(const WorldState &, CharacterId);

// objective_selection.hpp (additive)
SelectionDiagnostics runDecisionSelectionTraced(WorldState &, CharacterId,
    const EvaluationTerms & = kDefaultEvaluationTerms,
    const SelectionTerms & = kDefaultSelectionTerms);

// world_state.hpp (additive)
DiagnosticsStore &diagnostics() noexcept;
const DiagnosticsStore &diagnostics() const noexcept;
```

Include hygiene (the SIM-028 m1 gate): `decision_diagnostics.hpp` includes
`objective_manager.hpp` (`ObjectiveEntry`), `objective_generation.hpp`
(`ObjectiveCandidate`), `objective_scoring.hpp` (`UtilityScore`),
`objective_selection.hpp` (`SelectionDecision`), `plan.hpp` /
`plan_manager.hpp` (the reason enums, `PlanValidityCheck`,
`PlanReplanResult`), `action.hpp` (the action reason enums), `core/time.hpp`,
`core/ids.hpp` — and **not** `events.hpp` (the store does not alias the event
catalog; D6's copy happens in `decision_loop.cpp`). The strict-header gate
runs on all six touched headers.

### 4.3 `CONTEXT.md`

One glossary entry, concise per the existing convention (policy detail owned
by the systems docs):

> **Decision diagnostics** — the `WorldState`-owned, bounded per-agent record
> timeline (SIM-029): what a decision *was*, with its candidates, scores and
> reasons, queryable after the turn. The event stream stays the decision log;
> diagnostics are the why-log. Write-only with respect to the simulation.

## 5. Resolved questions

**Q1 — Why production placement instead of the `AppendLog` test pattern?**
The ticket's purpose is debugging *practicality* and its consumers include
the editor (a `barricade_core` linker), not only tests. The AppendLog shape
(append-only, ordered, assertable) is honoured; the placement is elevated,
and the elevation is recorded (D1) rather than silent.

**Q2 — Why not enrich the events (add scores to `ObjectiveSelected`, say)?**
The stream's budget is one record per decision per turn (SIM-023's cadence
note); candidate-level payloads would multiply it by the set size every turn,
and events have no history anyway — the queryability AC needs storage, not
fatter payloads. The store beside the stream gives history without touching
the stream's contract (D9).

**Q3 — Always-on, or an opt-in toggle?**
Always-on. The cost is bounded (D8) and the same order as the selection chain;
a toggle adds a branch at every append and a "why is my trace empty?" trap in
exactly the debugging scenario the ticket exists for. The cap, not a switch,
is the bound. Recorded as a decision, revisit if profiling disagrees.

**Q4 — Why event-derived outcome records instead of capturing at call sites?**
The `NoPlanReason`/`InvalidContextReason` detail lives on the published
event; enriching `replan`'s return would be a SIM-026 API change made for a
diagnostics consumer — the dependency runs the wrong way (D6). The
subscriptions add zero instrumented code to the executor/plan manager.

**Q5 — Per-agent rings or one world timeline?**
Per-agent: queries are per-agent, isolation is structural, and the cap is
per-agent (a busy agent cannot evict a quiet one's history). A whole-world
walk, if ever needed, sorts by `(time, agent)` explicitly — recorded so the
SIM-012 rule is not re-litigated later.

**Q6 — What happens to records when an agent dies?**
They age out with the ring (bounded leak; SIM-028 §7.2 D6's Finding 4
disposition applies — `purgeAgent` is unwired, SIM-068's lifecycle territory).
The store deliberately does not add a purge path of its own.

### 5.1 Notes for downstream tickets

- **SIM-030/031 (attributes, psychology)**: the per-factor breakdown is the
  hook — when M3 replaces authored priors with measurements, the records show
  the change per candidate, per turn, with no diagnostic-side work.
- **SIM-036/037 (decision modifiers)**: consume the pipeline record to see
  *why* a modifier moved a decision; the margin arithmetic re-derives the
  switch (SIM-023's philosophy holds for modified scores too).
- **SIM-038 (differentiation scenarios)**: assert on records — the scenario
  suite gets machine-checkable "character X chose differently because its
  scores differed" evidence.
- **SIM-065 (replay)**: the store is a decision journal beside state
  snapshots, not a snapshot mechanism; replay reads worlds, not records.
- **SIM-068 (lifecycle)**: dead agents' records are bounded by the cap; a
  proactive purge (and SIM-028's Finding 3/4 dispositions) lands there.
- **Editor follow-up**: an inspector panel over `history(agent)` needs no
  core change — the query surface is the contract.
- **M3 combat prerequisite (SIM-028 §7.2 D6 Finding 3)**: when character
  destruction arrives, the sweep record (`sweptInvalid`) plus the
  `ObjectiveAbandoned` stream make sweep-orphaned movements *visible* — the
  diagnostic for the fix that ticket will need.

## 6. Verification

### 6.1 New tests — `tests/test_decision_diagnostics.cpp`, tag `[diagnostics]`

Fixture: a local `DiagnosticWorld` mirroring `test_decision_loop.cpp`'s
`DecisionWorld` pattern — rooms A—B—C chain plus isolated D, doors closed,
the full canonical recipe (`installKnowledge` → `installActionExecutor` →
`installDecisionLoop` → `installSimulationSystems`), one agent at A.
`tests/support/event_recorder.hpp` joins where event assertions help (the
existing pattern). ~15 cases:

| # | Case | Pins |
|---|---|---|
| T1 | **The unexpected switch, traced.** Agent holds kStay primary; a kFollow challenger beats it by the margin → one turn yields: `kSelection` record with both entries evaluated, both scored (breakdowns), the decision (reason, totals, margin); `kPlanReconciliation` row for the new primary. The full AC1 trace from one query. | AC1, D3 |
| T2 | **Breakdown arithmetic.** For every recorded score: each factor's raw × weight equals its contribution, and the contributions sum bit-exactly to `total`. | AC4, D8 |
| T3 | **Suspended exclusion.** Suspend a secondary → next turn's record lists it under `excludedHeld` with `kSuspended`. | D4 |
| T4 | **Invalid-target exclusion (direct tier).** `collectObjectiveCandidatesDetailed` on a holding whose follow target was destroyed → `excludedHeld` with `kTargetInvalid` + `ObjectiveValidity::kEntityDestroyed`. Loop tier: the same setup shows `sweptInvalid` + the `ObjectiveAbandoned{kTargetInvalid}` event. | AC2, D4 |
| T5 | **Premise exclusion.** A pooled generated candidate whose rule premise does not hold (belief absent) → `excludedGenerated` with `kPremiseFails`. | D4 |
| T6 | **Same-type suppression visible.** Held kFollow + pooled generated kFollow → the challenger appears in `suppressed` with `matchedHeld`, did not win, and the decision arithmetic holds. | D3, D4 |
| T7 | **Planning failure traced.** Primary targets the isolated room D (unreachable) → reconciliation row `kInitialPlan`/`kFailedRetry` with `PlanReplanResult::kPlannerNoPlan`, plus the phase-5 `kPlanFailure` record with `NoPlanReason::kNoRoute`. | AC2, D6 |
| T8 | **Stale assumption traced.** Follow target's believed room goes stale → engaged row records the `PlanValidityCheck` (`kStaleAssumption` + assumption detail) and `kStaleReplan` with the replan result. | AC2, D5 |
| T9 | **Hold record.** Suspended primary → `kHold` with the objective id; no `kSelection`/`kPlanReconciliation` that turn; the agent holds position (the SIM-028 guard still works — regression pin). | D5 |
| T10 | **Action outcome records.** An interrupted action (order cancel → `ActionInterrupted{kCancelled}`) and a failed action (precondition) → `kActionInterrupted`/`kActionFailed` records with the closed reasons. | AC3, D6 |
| T11 | **Write-only pin.** Run a turn; `clear()`; re-run the same turn from the same state → identical decision, identical event stream, identical resulting state. | D7 |
| T12 | **Determinism pin.** Two identically-seeded worlds, N turns each → bit-identical record histories (floats included), agent isolation intact (A's history never contains B's records). | D8 |
| T13 | **Ring cap.** Run more turns than the cap → oldest evicted, newest intact, `history().size() == kDefaultRecordCap`. | D2, D8 |
| T14 | **Empty honesty.** An agent with nothing to offer records `kSelection` with empty sets and `SelectionReason::kNoCandidates` — "nothing was decidable" is recorded, not silent. | AC1 |
| T15 | **Cadence.** One `kSelection` record per agent per loop run, ascending-agent order; retains publish a record exactly as `ObjectiveSelected` publishes an event (the record-channel parity). | D3, D9 |

### 6.2 Regression

- Full suite green before and after (the SIM-028 final state: 387 cases /
  260,379 assertions; the new file adds ~15).
- `runDecisionSelection` and `collectObjectiveCandidates` delegation: their
  shipped tests (`test_objective_selection.cpp`, `test_objective_candidates.cpp`)
  pass untouched — the bit-identical-behaviour claim is tested by them, not
  asserted.
- `test_decision_loop.cpp` (20 tests) and `test_orders.cpp` (9 tests) green —
  the loop's recording additions change no decision behaviour.

### 6.3 Commands

```bash
cd build && cmake --build . --target barricade_tests -j"$(nproc)"
./tests/barricade_tests "[diagnostics]"          # the new file
./tests/barricade_tests                           # full suite
ctest --test-dir build --output-on-failure
cmake --preset asan && cmake --build build/asan --target barricade_tests -j"$(nproc)"
./build/asan/tests/barricade_tests                # sanitizer sweep
```

Plus the strict-header gate on the six touched headers
(`decision_diagnostics.hpp`, `world_state.hpp`, `objective_candidates.hpp`,
`objective_selection.hpp`, `decision_loop.hpp`, and the test file's includes).

## 7. Implementation record

### 7.1 Files

**New:**

- `include/barricade/world/decision_diagnostics.hpp` +
  `src/world/decision_diagnostics.cpp` — the layer: `DiagnosticKind`
  (six kinds), the record payloads (`EvaluatedEntry`, `CollectionRecord`,
  `SuppressedCandidate`, `SelectionDiagnostics`, `HoldRecord`,
  `ReconciliationOutcome`, `PlanReconciliationRecord`, `PlanFailureRecord`,
  `ActionInterruptRecord`, `ActionFailedRecord`, `DiagnosticRecord` —
  aggregate + copy-constructible asserted), `kDefaultDiagnosticRecordCap`
  (64), and `DiagnosticsStore` (typed appenders, `latest`/`history`/
  `clear`/`recordCap`, per-agent `std::deque` rings with oldest-eviction).
  The exclusion vocabulary stays in the collection layer — the store
  records its verdicts, it does not redefine them.
- `tests/test_decision_diagnostics.cpp` — 18 tests (tag
  `[diagnostics]`): §6.1's T1–T15, with T7 delivered as two cases
  (§7.2 D2), T10's failure half pinned in T7's case 2 (§7.2 D3), and the
  review-round additions 8b (the planner's reason-detail pin — §7.3 R1 F4)
  and 6b (the rejected-commit pin — §7.3 R2 F1).
- `docs/systems/decision-diagnostics.md` — the system doc.
- `docs/proposals/sim-029-decision-diagnostics.md` — this proposal.

**Modified:**

- `include/barricade/world/objective_candidates.hpp` +
  `src/world/objective_candidates.cpp` — `CollectionFilterReason`,
  `ExcludedHeld`, `ExcludedGenerated`, `CollectionResult` and
  `collectObjectiveCandidatesDetailed` (the same filters, the same
  order, plus the exclusion lists); `collectObjectiveCandidates`
  delegates and returns the set — bit-identical by construction.
- `include/barricade/world/objective_selection.hpp` +
  `src/world/objective_selection.cpp` — `runDecisionSelectionTraced`
  (before/after holding-id snapshot → sweep diff → detailed collection →
  scoring → the suppression derivation re-applied at the composition
  tier → selection → commit → assembly); `runDecisionSelection`
  delegates and returns `.decision`.
- `include/barricade/world/world_state.hpp` +
  `src/world/world_state.cpp` — the `diagnostics_` member (after
  `executions_`) and the `diagnostics()` accessors; the ownership doc
  bullet.
- `include/barricade/world/decision_loop.hpp` +
  `src/world/decision_loop.cpp` — `reconcilePrimary` now returns a
  `PlanReconciliationRecord` (every matrix row records its outcome, the
  validity verdict when the engaged row ran the check, the replan result
  when it replanned); the hold guard appends `kHold` before the skip;
  step 1 runs the traced chain and appends `kSelection`;
  `installDecisionLoop` subscribes the three outcome-record handlers
  (`PlanFailed` → `kPlanFailure`, `ActionInterrupted` →
  `kActionInterrupted`, `ActionFailed` → `kActionFailed`).
- `CMakeLists.txt` + `tests/CMakeLists.txt` — the new sources.
- `CONTEXT.md` — the *Decision diagnostics* entry (§4.3, as proposed).
- `docs/systems/decision-loop.md` — the unit of work updated (the hold
  record, the traced chain, the reconciliation row), the new *Outcome
  records (SIM-029)* section, the references.
- `docs/systems/event-system.md` — the boundary bullet: the why-log
  beside the stream; event-derived outcome records, no new event types.
- `docs/systems/world-state.md` — the ownership table row.
- `docs/systems/objectives.md` — the candidates section: the detailed
  variant and the exclusion vocabulary.
- `docs/systems/planning.md` — the *No diagnostic records* bullet
  updated to the shipped state (the layers stay uninstrumented).
- `docs/systems/action-execution.md` — the events section's amendment
  note (the executor stays uninstrumented; the store reads the events).
- `docs/proposals/sim-022-objective-utility-evaluation.md` +
  `docs/proposals/sim-023-decision-selection.md` — the amendment notes
  at the *stored nowhere* rulings (the guarantees stand for the layers;
  the recording is the loop tier's).

### 7.2 Deviations from the proposal text

- **D1 — `EvaluatedEntry::candidate` is `std::optional<ObjectiveCandidate>`.**
  The §3.3 sketch carried a bare `ObjectiveCandidate` ("engaged iff
  generated — by value"); the implementation makes the engagement
  structural, matching the record's one-payload-optional idiom. Held
  entries carry no candidate; generated entries carry none of the held
  identity.
- **D2 — T7 delivered as two cases.** The §6.1 T7 row expected a
  `kPlanFailure` record alongside the planner-no-plan path; the shipped
  contract (SIM-026's silent retry) contradicts it: a replan over a
  nonexistent plan stores nothing and publishes nothing, so there is
  nothing to record. Case 1 pins the true shape — the reconcile row
  carries `kInitialPlan`/`kPlannerNoPlan` and the store stays honest
  (no `kPlanFailure` record; the retry stays event-quiet). Case 2 pins
  the `kPlanFailure` record on the path that actually publishes it: a
  failed step (`ActionFailed` → the `PlanFailed{kExecutionFailed}`
  bridge → the record) and the next reconcile's `kFailedRetry` row.
- **D3 — T10 pins `kExplicit`, not `kCancelled`.** The record kind and
  the closed reason channel are the pin; `kExplicit` (the caller-driven
  `interruptAction`) is the deterministic construction, where `kCancelled`
  needs an external-movement-takeover scene. The failure half of T10
  (`kPreconditionFailed`) is pinned in T7's case 2.
- **D4 — `recordCap()` exposed as proposed** (§4.2); no other surface
  deviation.
- **D5 — `SelectionDiagnostics` gains a `commit` field** (§7.3 R2-F1,
  bug hunt round 2): the bug hunt proved the record could claim a commit
  the manager rejected (the direct tier's full-set `kSlotsFull` — the loop
  tier unreachable). The field (`SelectionCommitResult`, populated from
  the traced chain's previously-discarded return) is additive to §4.2's
  surface; the delegation is unaffected (`runDecisionSelection` returns
  `.decision` — bit-identical).

### 7.3 Review rounds

**Round 1 — reviewer29 (approve; no blockers, no majors).** Dispositions:

- **F1 (minor) — the fail-closed fallback's row shape.** The
  unreachable-after-switch fallback returned `{primaryId, kNoHoldings,
  …}` — a pairing the record's own docs declare impossible. **Accepted as
  a canary, documented**: the engaged primary stays (the honest value at
  the call site), and the comment now states the contradiction is
  deliberate — a data-level flag ("the enum grew, a row is missing")
  rather than a silently consistent-looking no-op (the SIM-028 D7
  precedent: a defensive row is recorded, not hidden). The reviewer
  offered the consistent-row alternative; the canary was chosen because
  `-Wswitch` already fails the build on enum growth, so the fallback's
  remaining job is forensics, not compatibility.
- **F2 (minor) — missing house `static_assert`s.** **Fixed**:
  `is_trivially_copyable_v` + `is_aggregate_v` on the seven payload
  structs (`EvaluatedEntry`, `SuppressedCandidate`, `HoldRecord`,
  `PlanReconciliationRecord`, `PlanFailureRecord`, `ActionInterruptRecord`,
  `ActionFailedRecord`); `is_aggregate_v` on the two containers
  (`CollectionRecord`, `SelectionDiagnostics` — vectors own memory, so
  no trivial-copy claim); the `SelectionDiagnostics` doc's untrue "asserted
  in their own headers" corrected. `DiagnosticRecord` deliberately keeps
  aggregate + copy-constructible (it contains `optional<SelectionDiagnostics>`
  — not trivially copyable).
- **F3 (minor) — stale `decision_loop.hpp` paragraphs.** **Fixed**: the
  file-level *What this is* (traced selection; five handlers) and *The
  integration composes* (SIM-028's no-members claim scoped to SIM-028,
  SIM-029's store noted), the `runDecisionLoop` function doc (the record
  appends, the write-only posture), and the `installDecisionLoop` doc
  (five handlers; the double-install consequence for records).
- **F4 (minor) — three missing pins.** **Fixed**: `latest()`'s non-null
  path (pointer-equality with `history().back()`, T13); the whole-world
  `clear()`'s effect (both rings empty, T15); the `PlanFailureRecord`
  field copy (new case 8b: a stale replan whose grounding fails records
  `noPlan == kNoRoute` with `invalidContext` at its default — the
  subscription's copy is field-faithful).
- **F5 (nit) — T11's vacuity hole.** **Fixed**: `REQUIRE_FALSE(withStore.empty())`
  before the stream comparison.
- **F6 (nit) — asymmetric lifetime docs.** **Fixed**: `latest()` gained
  the read-window note; `history()`'s window extended to cover `clear()`.
- **F7 (dispositions)** — `EvaluatedEntry::candidate` optional: **accept**
  (§7.2 D1, recorded). Cap-constant naming: **no action** (§4.2 followed;
  the proposal's §3.1 sketch inconsistency noted). Include hygiene:
  **no action** (the strict-header gate passes on all five touched
  headers). The "pair-plus-one" phrase in `decision-loop.md`: **fixed**
  ("three further thin handlers").

Reviewer verification, re-confirmed after the fixes: scratch build
clang++-19 `-Wall -Wextra` zero warnings in the SIM-029 files; the five
touched headers self-contained; no `.clang-format`/`.clang-tidy` in the
repo to run.

**Round 2 — bughunter29 (no blocker/major; 17 throwaway probes under
plain + ASan/UBSan, all green).** Dispositions:

- **R2-F1 (minor, proven) — the commit-rejection blind spot.** The traced
  chain discarded `commitSelection`'s result: at the direct tier a full
  set answers `kSlotsFull`, the commit is rejected (no state change, no
  event), yet the record claimed `kCommitNew` with the challenger engaged
  (probe P17, proven end-to-end; the loop tier proven unreachable — the
  hold guard skips a suspended primary, so the primary slot is always
  free when `kCommitNew` fires). **Fixed**: `SelectionDiagnostics` gains
  the `commit` field (`SelectionCommitResult`, populated from the
  previously-discarded return — an additive deviation from §4.2's surface,
  recorded as D5 below); the happy path is pinned in T1 (`kCommitted`),
  T2 (`kRetained`) and T14 (`kNoCandidates`), and the rejection shape in
  new case 6b (port of P17: decision `kCommitNew` + `commit == kFailed` +
  the set unchanged + nothing published).
- **R2-F2 (minor, proven, documented) — double `installDecisionLoop`
  doubles every outcome record.** Contract-conformant (the bus has no
  unsubscribe; no installer guards — ground rule 8's "documented, not
  enforced"; the header doc and §3.5 both carry the warning, F3's pass
  extended it to the records). **No code change** — an `installed_` flag
  or a debug assert is recorded as follow-up territory if this ever
  bites; the residual risk (silent why-log duplication vs the old
  idempotent no-op) is noted here so it is on the record.
- **R2-F3 (process) — the tree-vs-record discrepancy as delivered.** The
  hunter measured 16/572 + 403/260,951 against §7's then-claimed
  17/600 + 404/260,979 mid-session; the gap was the F4 fix landing
  during their run. **Resolved and re-verified by the hunter on the
  current tree** (17/600 + 404/260,979 green, normal + ASan); the final
  numbers (§7.4) are the ones measured on the final tree.
- **R2-F4 (nit) — the engaged row mislabelled a `kObjectiveInvalid`
  verdict.** Unreachable via the loop (the sweep ended invalid holdings
  first), but the record would have lied if the invariant ever broke.
  **Fixed**: `ReconciliationOutcome::kObjectiveInvalid` — a defensive
  totality row (the SIM-028 D7 precedent), recorded with the check and no
  replan; the stale-branch comment updated to match.
- **R2-F5 (nit) — `kInFlightSkip`'s doc omitted the failed row.**
  **Fixed** in the header ("the no-plan, engaged or failed row"). The
  proposal's §3.4 matrix text carries the same omission; per the house
  pattern the contract text stands and the fix is recorded here.
- **R2-F6 (nit) — the hold-guard/reconcile status-predicate asymmetry
  (`== kSuspended` vs `!= kActive`).** Unreachable under the holding
  invariant. **Fixed by comment** at the guard (the honest fix —
  unifying would make the guard hold terminal states it was never scoped
  to; a terminal holding is the manager's to reclaim).
- **R2-F7 (nit, informational) — phase-5-published events would stamp the
  next turn.** Consistent with the bus's next-step rule; no shipped
  producer publishes during delivery. **Fixed by doc caveat** in
  `decision-diagnostics.md` (the "one stamp per turn" claim scoped to
  the shipped producers).

Hunter categories that yielded nothing (with evidence): lifetime/
reference stability (deque + rehash churn under ASan), ordering (phase 4
before phase 5, structurally and empirically), the full reconciliation
matrix row-by-row, the sweep diff (cascade-immune, P7), the suppression
derivation (term-by-term identical to the pure selector, P11), the
delegations (diff-verified faithful), the subscriptions, determinism
(no unordered walk exists; T12 bit-identical), edge cases (cap exactly
64/65, unknown/dead agents, zero-agent world — P1/P8/P10/P13), and the
kHold path (both hold shapes record; P9).

### 7.4 Verification

- `barricade_core` + `barricade_tests` build green (clang++-19; no new
  compiler warnings in the SIM-029 files — reviewer's scratch build with
  `-Wall -Wextra` confirms).
- `[diagnostics]`: **18 cases / 626 assertions** green.
- Full suite: **405 cases / 261,005 assertions** green — the prior
  387/260,379 all stay green (the delegations pin the plain paths'
  bit-identity; the SIM-028 hold guard and the 20 `[decision-loop]` +
  9 `[orders]` tests untouched). Arithmetic: 387 + 18 = 405; 260,379 +
  626 = 261,005.
- ASan/UBSan preset (`build/asan`): full suite green (re-run after every
  round's fixes).
- `ctest --test-dir build`: green.
- Strict-header gate (include-TU syntax-only): the five touched headers
  (`decision_diagnostics`, `world_state`, `objective_candidates`,
  `objective_selection`, `decision_loop`) self-contained.
- Bug-hunt probes (17, throwaway, `/tmp`): green under plain + ASan/UBSan
  on the final tree (the hunter's re-verification).