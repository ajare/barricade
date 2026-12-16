# Implementation Proposal — SIM-021: Implement objective candidate generation

| | |
|---|---|
| **Ticket** | [#21 — SIM-021](https://github.com/ajare/barricade/issues/21) |
| **Milestone** | M2 — Objectives and decision-making |
| **Difficulty** | medium |
| **Priority** | high |
| **Status** | Proposed |
| **Depends on** | SIM-019 (#19, objective manager) ✅; SIM-020 (#20, personal objective generation) ✅ — per the tracker; transitively SIM-017 (#17, objective definitions), SIM-018 (#18, objective instances), SIM-014 (#14, character knowledge), SIM-010 (#10, character runtime state), SIM-003 (#3, world state), SIM-005 (#5, event system), SIM-016 (#16, turn/time resolution) — all ✅ |
| **Blocks** | SIM-022 (#22, utility evaluation) — per the tracker; transitively the SIM-023→028→029 pipeline |

## 1. Scope

Ticket purpose, verbatim:

> Build the set of objectives eligible for evaluation.

Ticket implementation details, verbatim:

> - Implement `ObjectiveCandidateGenerator`.
> - Collect active objectives and newly generated candidates.
> - Identify objectives whose targets or assumptions have become invalid.
> - Filter candidates that cannot currently be pursued.
> - Keep candidate generation separate from utility scoring.

Acceptance criteria, verbatim:

> - Candidate generation and scoring are separate responsibilities.
> - Candidates are based on agent knowledge and state.
> - Invalid candidates are excluded or explicitly marked.
> - Candidate generation can be tested independently.

**The gap this fills.** SIM-020 landed the pipeline's first producer —
characters can now *want* things — but nothing yet assembles what those
wants mean for evaluation. The manager holds accepted objectives; the pool
holds unaccepted candidates; the two are kept deliberately apart (SIM-019
§3.10, SIM-020 D8) so scoring can weigh candidates the agent does not
hold. This ticket is the meeting point: it assembles the two sources into
one evaluation set, applies the validity and premise filters the earlier
tickets reserved for it, and ends invalid holdings through the composition
path SIM-018/SIM-019 planned. It is the decision pipeline's second stage —

```
generate (SIM-020) → collect (SIM-021) → score (SIM-022) → select (SIM-023)
                                            → plan (SIM-025) → execute (SIM-027)
```

— and the first ticket that can *end* an objective for invalidity: no code
in the simulation calls `abandonObjective(kTargetInvalid)` today (the
wrappers exist and are tested; nothing drives them). After it, an evaluation
set exists for any agent — eligible holdings plus live proposals, dead
targets swept, stale premises filtered — ready for SIM-022 to score.

**The scope this ticket inherits.** Unlike SIM-020, almost nothing here is
open design: the three tickets before it built the pieces *and* reserved
this ticket's exact role in their notes-for-downstream sections (SIM-019
§5.1, SIM-020 §5.1, `objective_instance.hpp`'s validity docs,
`objectives.md`'s validity section). §1.2 collects the reservations; the
design (§3) honours them. What genuinely remains open is small and listed
as proposed decisions in §1.5: wiring timing (D1), sweep scope (D2),
exclude-vs-mark (D3), premise-query placement (D4), naming (D5), set shape
(D6).

**The shape of the deliverable.** One new header (`objective_candidates.hpp`)
plus its implementation TU and one new test suite; one **appended export**
to the generation layer (`rulePremiseHolds` — SIM-021 is its first
consumer, the first-consumer rule's own discipline); doc updates. **No new
event payloads** (the sweep's endings ride the instance layer's existing
`ObjectiveAbandoned`; the posture is SIM-020 D6's). **No changes to any
existing API** — `objective.hpp`, `objective_instance.*`,
`objective_manager.*`, `knowledge.*`, `character.*` and `events.hpp` do not
move; `objective_generation.*` gains one function and changes nothing
existing. Under the recommended wiring ruling (D1, option A) there is **no
new turn system** — the canonical phase-4 order ("four systems") is
untouched until SIM-023 wires the decision chain.

### 1.1 Terminology used in this proposal

- **The candidate set** — the `ObjectiveCandidateSet` value this ticket
  adds: one agent's eligible holdings plus live generated proposals, the
  set "eligible for evaluation" in the ticket's words. (Near-collision
  noted: `ObjectiveSet` is the manager's *holdings storage*;
  `ObjectiveCandidateSet` is this ticket's *evaluation snapshot*. The
  parallel with `ObjectiveCandidatePool` is deliberate: the pool is what
  generation did not take; the set is what collection presents.)
- **Collection** — `collectObjectiveCandidates`, the const half: reads the
  two sources, applies the filters, returns the set. Never mutates.
- **The sweep** — `sweepInvalidObjectives`, the mutating half: ends
  invalid holdings through the manager's wrappers. The ticket's only
  state-changing function.
- **Eligibility** — held ∧ `kActive` (SIM-019 D9), unchanged: a status
  filter only, saying nothing about validity.
- **Validity** — `checkObjectiveValidity`'s world-side verdict (SIM-018),
  unchanged: the target's rules against the live world.
- **Premise** — this proposal's term for the ticket's "assumptions": the
  knowledge/world support a *generated* candidate was produced from. A
  premise **holds** while the rule's trigger facts still stand in the
  agent's knowledge and the target is still live in the world
  (`rulePremiseHolds`, §3.5). Held objectives have no premise filter —
  §3.4 records why that asymmetry is the design, not an oversight.
- **Holder-side composition** — SIM-018's pattern: validity is a query,
  ending is a transition, and the *holder* composes them
  (`checkObjectiveValidity` → `abandonObjective(kTargetInvalid)`); nothing
  auto-terminates. The sweep is that composition for the simulation.
- **The pair** — SIM-019 §5.1's naming for this ticket's two input
  sources: `findSet` (held) + `findGeneratedCandidates` (unaccepted).

### 1.2 The reserved scope — what the earlier tickets already decided

The design space for this ticket was largely pre-committed by the tickets
before it. The reservations, verbatim where it matters:

- **SIM-019 §5.1 (the SIM-021 note)**: *"the collection half is `findSet`
  + eligibility (`status == kActive`); the sweep half composes
  `checkObjectiveValidity` per held instance → `abandonObjective(id,
  kTargetInvalid)` through the manager's wrappers (erase + cascade come
  free). 'Invalid candidates are excluded or explicitly marked': the
  validity enum marks, the manager's wrappers exclude."*
- **SIM-020 §5.1 (the SIM-021 note)**: *"the two sources are exactly
  `findSet` (held, eligibility-filtered) + `findGeneratedCandidates`
  (unaccepted) — SIM-019 §5.1's pair, now both real. … Candidates in the
  pool are this-turn handoffs: a run that rebuilds the pool each turn
  means SIM-021's input is always one generation run old at most — read it
  after generation, before the next run."*
- **`objective_instance.hpp` (SIM-018)**: *"It reads the **world**, not
  knowledge: an objective cannot be invalidated by what the agent merely
  stopped believing — belief staleness is candidate filtering (SIM-021),
  which consumes this query as its world-side half."* And the resume
  policy: *"resume does **not** re-check target validity and never
  auto-terminates an objective whose target died during suspension — the
  holder composes `checkObjectiveValidity` → `abandonObjective(
  kTargetInvalid)` around its own resume policy."*
- **`objective_manager.hpp` / `objectives.md`**: the manager's queries
  *"never consult target validity (an objective can be eligible and
  invalid; the sweep, SIM-021, ends it through the wrappers)"*;
  `ObjectiveSet::eligibleCount`: *"eligibility says nothing about
  validity — an eligible objective can have a dead target until the sweep
  ends it"*; SIM-018 D4's division of labour: the manager never rewrites
  holdings when a target dies — *"the sweep is SIM-021's job"*.
- **The pool's contract** (SIM-020 D3/D8 + `findGeneratedCandidates`'s
  own `\warning`): the pool is cleared at every run start, its pointers are
  valid only "after a run, before the next", dead owners are invisible,
  and the read window is explicit at the point of use.

So the two halves are assigned, the sources are named, the composition
path is prescribed, and the pointer discipline is documented. What the
ticket adds is the assembly layer itself — the set, the filters, the
premise query — plus the wiring-timing and scope decisions in §1.5.

### 1.3 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `ObjectiveCandidateGenerator` | §3.1–3.3 (the collection layer; the issue's nominal type becomes free functions — D5, §3.1) |
| Collect active objectives and newly generated candidates | §3.2–3.3 (the pair: `findSet`'s eligible half + `findGeneratedCandidates` → one set) |
| Identify objectives whose targets or assumptions have become invalid | §3.5–3.6 (world-side: validity query + sweep; knowledge-side: the premise query) |
| Filter candidates that cannot currently be pursued | §3.3 (three filters: eligibility, validity, premise) |
| Keep candidate generation separate from utility scoring | §3.7 (structural: no score field, no scoring type nameable, no utility computed) |
| AC1: generation and scoring separate responsibilities | §3.7 + §6 case 10 (structural pin) |
| AC2: candidates based on agent knowledge and state | §3.8 (the read set) + §6 cases 6, 7 (non-omniscience pins) |
| AC3: invalid candidates excluded or explicitly marked | §3.3/§3.6 (excluded at collection, ended at the sweep — D3) |
| AC4: candidate generation can be tested independently | §6 (fixture-driven throughout; under D1 option A no turn wiring is needed for any case) |

### 1.4 Decisions on record (inherited)

- **SIM-019 §5.1 (SIM-021 note)**: the collection/sweep composition above,
  quoted in §1.2 — honoured by D2/D3/D4 and §3.3/§3.5/§3.6.
- **SIM-020 §5.1 (SIM-021 note)**: the pair as the two sources; the pool
  as a one-run-old hand-off — honoured by §3.2 (the set copies within the
  window; never holds a pool pointer).
- **SIM-018 D4 / `objective_manager.hpp`**: the manager never rewrites
  holdings when a target dies; the sweep is SIM-021's job — §3.6 *is* that
  job.
- **SIM-018's validity doctrine**: the query reads the world, never
  knowledge; belief staleness never invalidates a held objective;
  invalidity is identified by query and ended separately, by the holder's
  composition — §3.4/§3.6 apply it verbatim.
- **SIM-019 D9**: eligibility = held ∧ `kActive`, a status filter only —
  §3.3's held filter *is* that one comparison (SIM-019's own note: "a
  named predicate would hide it").
- **SIM-019 D8b**: auto-promotion is a structural postcondition of removals
  — the sweep's endings trigger it through the wrappers; the sweep never
  re-implements, anticipates or works around it (§3.6's collect-then-end
  exists precisely to be cascade-immune).
- **SIM-020 D2**: same-type suppression is *generation's* contract at its
  commit path — collection does not re-apply it (§5 records why, and the
  collision window for SIM-023).
- **SIM-020 D3/D8**: the pool is rebuilt each run; dead-owner invisibility;
  the read window — §3.2/§3.3 inherit all three.
- **SIM-017's first-consumer rule**: no derived tables or exports without a
  consumer — `rulePremiseHolds` is exported *because* SIM-021 is its first
  consumer; nothing else is added to the generation layer.
- **SIM-020 §5.1 (SIM-023 note)**: *"generation never replaces — the
  selector is the sole switching authority"* — collection and sweep never
  commit, replace, suspend or select; the only state change this ticket
  performs is ending invalid holdings through the wrappers (guarantee 10).
- **SIM-019 §5.1 (SIM-028 note)**: player objectives enter through
  `insertObjective(..., kPlayer, <explicit priority>)`, and the
  `kSlotsFull`→`OrderResult` mapping is SIM-028's call — untouched here
  (§1.6); the pool stays closed to player orders (it carries rule
  provenance and is cleared every run — §5).
- **Fail-safe posture** (SIM-018/019/020): invalid, dead or foreign tokens
  contribute nothing and change nothing; queries answer null/false and
  never throw — both new public functions inherit it.
- **Determinism discipline** (SIM-003/012): slot order, production order,
  no RNG, no hidden mutable state, two-world pinning — §3.9.
- **Event catalog discipline** (SIM-005/SIM-018 §3.7): this ticket adds no
  payload and appends no enum value; the sweep's endings ride the
  instance layer's `ObjectiveAbandoned{kTargetInvalid}`.

### 1.5 Decisions proposed (flagged for review)

The detail sections carry the rationale; each item here names the decision
and points at its section. **None is inherited — each is open, and each
has a characterised alternative.**

- **D1 — Turn wiring: library now, decision chain at SIM-023 (§3.10).**
  Implement and test the collection and sweep now; no new phase-4 system.
  The sweep → collect → score → select chain wires as one decision system
  when SIM-023 lands (its first consumer). Alternatives: wire the sweep
  now as phase-4 #5 (option B) or #4-before-generation (option C, which
  renumbers SIM-020's just-committed references).
- **D2 — Sweep scope: all non-terminal statuses (§3.6).** The sweep ends
  invalid holdings of *any* non-terminal status (`kActive` and
  `kSuspended`), not active-only. Alternative: active-only, leaving
  suspended invalid holdings to a resume-time composition nothing
  performs today.
- **D3 — Invalid handling: exclude, not mark (§3.3/§5).** Collection
  excludes invalid/unpremised entries from the set; the sweep ends invalid
  holdings; no marking field is added to the set. The record channel is
  the sweep's events. Alternative: an explicit invalidity mark per entry
  (richer set shape, no consumer).
- **D4 — Premise query placement: exported from the generation layer
  (§3.5).** `rulePremiseHolds` lives in `objective_generation.hpp`, a
  per-rule switch with a fail-closed default; the candidate layer composes
  it and never re-derives rule internals. Alternatives (generic
  validity-based premise, function-pointer premise rows, stamped
  premise-expiry fields) are recorded and rejected there.
- **D5 — Naming: free functions, the issue's name as concept (§3.1).**
  `collectObjectiveCandidates` + `sweepInvalidObjectives` follow the
  stateless-layer house pattern (`generatePersonalObjectives`,
  `checkObjectiveValidity`, `startObjective` are all free functions; the
  manager is a class only because it holds issuance state). The issue's
  `ObjectiveCandidateGenerator` is kept as the documented concept name.
  Alternative: a stateless `ObjectiveCandidateGenerator` class — no state
  to hold, and no precedent for a class wrapper here.
- **D6 — Set shape: two typed vectors, value snapshot (§3.2).**
  `ObjectiveCandidateSet { std::vector<ObjectiveEntry> held;
  std::vector<ObjectiveCandidate> generated; }` — reusing the two existing
  payload types, zero new data shapes, no not-applicable fields.
  Alternative: a unified candidate struct with an origin discriminator
  (one vector, but every field not-applicable for one origin).

### 1.6 Out of scope

- **Scoring and selection** — SIM-022/023. The set carries no score; the
  header cannot name a scoring type (SIM-019's pattern for scores); no
  utility number is computed anywhere in this ticket.
- **Turn wiring under D1 option A** — no new phase-4 system; the decision
  chain (sweep → collect → score → select → commit/replace) lands at
  SIM-023. If the owner rules B or C instead, §3.10 characterises the
  delta (and `turn-resolution.md` joins the touched-files list).
- **The world-wide sweep walk** — the `void(WorldState&)` system shape
  (sorted live-agent walk) lands with the wiring, not now (first-consumer
  rule). This ticket ships the per-agent entry point.
- **Premise logic for the four deferred rules** — safe location, avoid
  danger, investigate disturbance, personal need. Each rule's premise case
  lands with the rule itself (the append recipe's step six, §5.1); several
  will need new knowledge fact kinds first (SIM-041/perception territory,
  as SIM-020 §5.1 already recorded for disturbance beliefs).
- **Player-order integration** — SIM-028. Orders still commit movement
  plans directly; `interpretOrder` is untouched; the `kSlotsFull`→
  `OrderResult` mapping stays SIM-028's recorded decision.
- **Plan-level assumptions** — SIM-026's territory ("track validity and
  assumptions" of *plans*); this ticket's premise filter is about
  unaccepted *candidates* only.
- **New events** — none; premise exclusions are silent by design (the pool
  is a per-turn hand-off — §5), sweep endings ride `ObjectiveAbandoned`.
- **Editor exposure** — the set is callable for a future inspector; no
  subscription or turn-log work (§5.1).
- **Changes to existing layers** — `objective.hpp`, `objective_instance.*`,
  `objective_manager.*`, `knowledge.*`, `character.*`, `events.hpp`,
  `orders.*`, `simulation.*` do not move. `objective_generation.*` gains
  exactly one appended function (D4). Definition-field validation stays
  SIM-022's (the first-consumer note `objective.hpp` already carries).

## 2. Ground rules inherited

The layers below this one are finished; this ticket consumes their
contracts verbatim.

1. **The manager's rules are not this ticket's to adjust.** Capacity
   three, eligibility-as-status-filter, the wrappers, erase-on-empty, the
   auto-promotion postcondition, the holding invariant (terminal instances
   are never held) — all inherited untouched. The sweep works *within*
   them: it composes the wrappers and never reimplements, anticipates or
   works around them.
2. **The validity query is the world-side authority** (SIM-018). It reads
   the world, never knowledge; belief staleness never invalidates a held
   objective. The sweep consumes it; the premise query consumes the same
   liveness authorities for candidate targets; neither extends it.
3. **The pool is a hand-off, not storage** (SIM-020 D3). The set copies
   candidate values within the documented read window; it never holds a
   pool pointer, and a set outlives the next generation run unchanged.
4. **Belief, not truth — with the sanctioned world-side exception**
   (SIM-014/SIM-018). The premise's knowledge half reads the agent's own
   `KnowledgeBase` through the generation layer; the validity half reads
   the world for *targets* (an objective's target validity is a world
   fact — "it dies only when the world stopped having it"). What is never
   read is another agent's knowledge, and the agent's beliefs never
   invalidate what it holds.
5. **Determinism discipline** (SIM-003/012): slot order for held entries,
   production order for generated ones, collect-then-end in slot order, no
   RNG, no allocation-order dependence. Same world + same operation
   sequence → bit-identical sets and sweep effects.
6. **Fail-safe queries** (the `findKnowledge`/`findSet` posture): invalid,
   dead or foreign agent tokens answer with the empty set / no-op, never
   throw.
7. **Event catalog discipline** (SIM-005/SIM-018 §3.7): no new payloads,
   no appended enum values; the sweep's endings are the instance layer's
   `ObjectiveAbandoned`, nothing else.
8. **The turn is the unit** (SIM-016): under D1 option A the ticket adds
   no system and changes nothing about the canonical order — the
   phase-4 "four systems" sentence in `turn-resolution.md` stays true
   until SIM-023.
9. **The selector is the sole switching authority** (SIM-020 §5.1):
   nothing in this ticket commits, replaces, suspends or promotes by
   choice. The only state change the ticket performs is ending invalid
   holdings through the wrappers — and the cascade that follows is the
   manager's postcondition, not this ticket's decision.

## 3. Design

### 3.1 Files and layering

New: `include/barricade/world/objective_candidates.hpp`,
`src/world/objective_candidates.cpp`, `tests/test_objective_candidates.cpp`.
Appended to: `include/barricade/world/objective_generation.hpp` +
`src/world/objective_generation.cpp` (one function, `rulePremiseHolds` —
D4; no existing signature changes). Build: both CMake lists.

The layering continues the objective stack's one-directional chain:

```
objective.hpp            vocabulary (types, targets, definitions)
objective_instance.hpp   lifecycle (instances, validity query)
objective_manager.hpp    holdings (sets, slots, wrappers, cascade)
objective_generation.hpp proposals (rules, candidates, pool)
objective_candidates.hpp THE EVALUATION SET (this ticket)
        ↓
SIM-022 scoring / SIM-023 selection   (future — nothing here names them)
```

The candidate layer reads: the manager (`findSet`), the pool query
(`findGeneratedCandidates`), the validity query (`checkObjectiveValidity`),
the premise export (`rulePremiseHolds`) and — through the premise export —
the agent's own knowledge. It writes: only through the manager's wrappers
(the sweep). It never reads another agent's knowledge, and the header's
include list keeps every scoring type unnameable (SIM-019's pattern).

**Naming (D5).** The issue names a type (`ObjectiveCandidateGenerator`);
the house pattern for stateless layers is free functions —
`generatePersonalObjectives`, `checkObjectiveValidity`, `startObjective`
are all free functions, and the one class in the stack (`ObjectiveManager`)
is a class because it holds an issuance counter. This ticket's two entry
points hold no state, so they ship as free functions
(`collectObjectiveCandidates`, `sweepInvalidObjectives`); the issue's name
is kept as the documented concept ("the candidate generator's
responsibilities") in the headers and docs. A stateless class wrapper was
considered and rejected: no state to hold, no precedent, one more name for
the same two functions.

### 3.2 The candidate set (D6)

```cpp
struct ObjectiveCandidateSet {
  std::vector<ObjectiveEntry>    held;      ///< Eligible ∧ world-valid, slot order.
  std::vector<ObjectiveCandidate> generated; ///< Premise holds, production order.
};
```

- **Two typed vectors, existing payload types.** Held entries are
  `ObjectiveEntry` copies — instance (id, owner, definition, target,
  status, progress, source, startedAt) plus the manager's priority and
  slot: everything SIM-022's "existing commitment" factor could want.
  Generated entries are `ObjectiveCandidate` copies — definition, target,
  table priority, rule provenance. Zero new data shapes; zero
  not-applicable fields (a unified struct would carry `rule` for held
  entries and `id`/`slot` for generated ones — D6's rejected alternative).
- **A value snapshot, self-contained.** Copies are taken inside the pool's
  documented read window; the set outlives the next generation run
  unchanged (guarantee 3, §6 case 9). It never holds a pool pointer.
- **Ordering is fixed and documented.** Held: primary, then
  `secondaries[0..1]` — the manager's slot order, secondaries in insertion
  order (a documented determinism fact, SIM-019). Generated: the pool's
  production order (for one agent: the run's table order). No re-sorting
  at collection — the set reports, it never ranks (ranking is SIM-022's).
- **Empty is a normal state.** The set is a value, not a pointer or
  `optional`: "no candidates" is one of its states, not an absence-of-entry
  fact (unlike `findSet`'s null-means-holds-nothing contract). An invalid,
  dead or foreign agent token collects to the empty set.
- **Pure aggregate.** The house structural asserts continue:
  `is_aggregate_v` asserted. Not `trivially_copyable` — the vectors own
  memory; the payload types inside are (already asserted in their own
  headers), and the set copies them by value.
- **No owner field, no timestamp.** The caller knows the agent; the set
  answers "at this instant", and the re-collection cadence is the caller's
  (SIM-022/023's decision — a timestamp would be a cache the determinism
  discipline avoids).

### 3.3 Collection — the const half, three filters

```cpp
ObjectiveCandidateSet collectObjectiveCandidates(const WorldState &world,
                                                 CharacterId agent);
```

- **Const, pure, no events, never throws.** The read set is exactly: the
  agent's own holding (via `findSet`, owner-liveness-filtered), the
  agent's own pool entry (via `findGeneratedCandidates`,
  liveness-filtered), `checkObjectiveValidity` per held entry, and
  `rulePremiseHolds` per generated candidate. Nothing else is read
  (§3.8).
- **The held filter is two comparisons.** Eligibility —
  `status == kActive` (SIM-019 D9; suspended holdings are set aside, not
  candidates; terminal instances cannot be held at all — the holding
  invariant) — and validity — `checkObjectiveValidity(...) == kValid`
  (invalid entries are *excluded here* and *ended by the sweep*, §3.6;
  D3's exclude-not-mark). No premise filter on held entries — §3.4.
- **The generated filter is one query.** `rulePremiseHolds(world, agent,
  candidate)` (§3.5); false excludes.
- **No re-dedup.** SIM-020 D2 (same-type suppression) is generation's
  contract at its commit path; re-applying it here would create a second
  source of the same policy (§5 records the collision window for SIM-023).
- **Fail-safe.** Invalid, dead or foreign agent → both source queries
  answer null → the empty set. An agent with holdings but no pool (or the
  reverse) collects what exists. Never throws; publishes nothing; mutates
  nothing — holdings, pool and world are byte-identical afterwards
  (guarantee 1, §6 case 3).

### 3.4 The held/generated asymmetry

Held entries are filtered by **status + world validity**; generated
entries by **premise**. The asymmetry is deliberate, and it is SIM-018's
doctrine applied consistently:

- **A committed want outlives its triggering belief.** SIM-018: *"an
  objective cannot be invalidated by what the agent merely stopped
  believing; it dies only when the world stopped having it."* A held
  `kFollow` whose belief about the target went stale is still a valid
  objective (the target is still live) — and whether the agent can
  *plan* the pursuit without fresh knowledge is SIM-025's no-plan
  territory, not the candidate layer's exclusion. The set reports it.
- **An unaccepted want is a proposal, and proposals die with their
  premise.** A pooled candidate exists only because a rule's trigger
  fired; when the trigger's facts evaporate (belief stale, target dead),
  the proposal is moot — and the pool is rebuilt every turn anyway, so
  the next generation run will not re-propose it while the trigger is
  gone. The premise filter (§3.5) is the knowledge-side half of
  "targets **or** assumptions have become invalid" (the ticket's words),
  composing the world-side half (`checkObjectiveValidity`) that SIM-018
  already shipped.

§6 case 6 pins both directions: a committed `kFollow` with a stale belief
stays in the set; the equivalent pooled candidate is excluded.

### 3.5 The premise query (D4)

Appended to the generation layer — the rule layer owns its rules' trigger
knowledge, and the candidate layer composes it, never re-derives it (the
same discipline as the sweep composing `checkObjectiveValidity`):

```cpp
// objective_generation.hpp (the one appended export):
bool rulePremiseHolds(const WorldState &world, CharacterId agent,
                      const ObjectiveCandidate &candidate) noexcept;
```

- **Per-rule switch, fail-closed.** Dispatch on `candidate.rule`;
  `kCount` answers false (the `staleDurationFor` posture — unreachable
  for produced candidates; the pool never holds a `kCount`-rule entry).
- **The `kRemainWithGroup` case.** The candidate's target must be an
  `EntityTarget` (a hand-mismatched candidate fails closed); the target
  resolves via `findAgent` as a live agent (the validity authority for
  `kFollow` — SIM-017 D4's delegation, the same one
  `checkObjectiveValidity` uses); and the agent's `KnowledgeBase` holds a
  belief record for the target that is **fresh** (`factIsStale` against
  the record — M2's uniform staleness window makes the fact choice moot;
  checked against `kRoom`, the trigger fact the rule gated on; a future
  per-fact window divergence is a revisit point, first-consumer note).
- **The same-room condition is deliberately *not* part of the premise.**
  It was the trigger's *selection* condition, not a pursuability
  condition: a followed entity that moved away is still pursuable (SIM-018:
  target movement never invalidates; where it is now is knowledge, not
  identity), and a fresher belief may place it elsewhere. The premise
  asks only: is the target still live, and does the agent still have a
  fresh handle on it?
- **Rejected alternatives** (recorded so they stay decisions):
  - *A generic target-validity-based premise* (reuse
    `checkObjectiveValidity`'s per-kind rules over any candidate): would
    either duplicate those rules in the candidate layer or bend their
    const-query contract with a hand-constructed instance; and the
    rule-specific premise residue (which facts a rule's trigger rested
    on) lands with each rule anyway — the deferred four will need
    premise checks no generic rule provides.
  - *A function-pointer premise on each rule row* (structurally
    exhaustive): changes SIM-020's just-committed `GenerationRule` struct
    and introduces a function-pointer table with no house precedent;
    revisit if per-rule premises multiply (first-consumer rule).
  - *A premise-expiry timestamp stamped at generation*: bakes one fact
    model into the candidate shape; the stamp would age exactly like the
    belief it came from (the pool is a per-turn hand-off, so such a field
    is born fresh) — the KB check answers the same question at the same
    instant, without new candidate state.
- **The silent-exclude risk, owned.** A future rule that forgets its
  premise case has its candidates silently excluded (the fail-closed
  default). C++20 cannot exhaustiveness-check a switch over an enum
  without the table-of-function-pointers above; the mitigation is the
  append recipe's step six (§5.1) and review, recorded here so the risk
  is known, not discovered.

### 3.6 The sweep — the mutating half (D2)

```cpp
void sweepInvalidObjectives(WorldState &world, CharacterId agent);
```

The ticket's only mutator. It composes SIM-018's query with SIM-019's
wrappers exactly as SIM-019 §5.1 planned:

- **Collect-then-end, two passes.** Pass 1: walk the agent's non-terminal
  holdings in slot order (primary, `secondaries[0..1]`), query
  `checkObjectiveValidity` per entry, collect the invalid ids. Pass 2: end
  each collected id through `ObjectiveManager::abandonObjective(world, id,
  ObjectiveAbandonReason::kTargetInvalid)` — the instance transition, the
  `ObjectiveAbandoned` event, erase-on-empty and the auto-promotion
  cascade all come from the wrappers. **Why not one live pass:** the
  cascade re-slots entries when a primary empties, so a walk that mutates
  as it goes could skip or re-process entries; collecting ids first makes
  the pass cascade-immune and deterministic (slot order, fixed).
- **Scope: all non-terminal statuses (D2).** `kActive` and `kSuspended`
  are both swept. Rationale: `abandonObjective` is defined from both
  non-terminals (SIM-018); SIM-018's resume policy makes the sweep the
  holder-side composition around resume (*"the holder composes
  checkObjectiveValidity → abandonObjective(kTargetInvalid) around its
  own resume policy"* — the sweep **is** that policy for the simulation);
  and active-only would leave dead suspended holdings in place until a
  resume that nothing performs today. The alternative (active-only,
  suspended invalidity handled lazily at resume) is recorded in §5.
- **Events: exactly one `ObjectiveAbandoned{kTargetInvalid}` per ended
  holding** — the instance layer's existing payload; no new events
  (guarantee 4).
- **Idempotent.** A second sweep over a clean set does nothing — no
  events, no state change (§6 case 4 pins it; this is also the property
  that makes the sweep safe to call from any wiring later).
- **Fail-safe.** Invalid, dead or foreign agent → `findSet` answers null →
  no-op. Never throws.
- **Per-agent entry only.** The world-wide sorted walk (the
  `void(WorldState&)` system shape) lands with the wiring (first-consumer
  rule — §1.6); when it does, it is the SIM-012-rule walk over live
  characters calling this function per agent.
- **The invariants after the sweep are the manager's, structurally.** The
  holding invariant holds because the sweep only calls the wrappers
  (terminal instances are never held); the cascade postcondition holds
  because the wrappers own it. The sweep never violates either — it has
  no other tools.

### 3.7 Separation from scoring (AC1)

Structural, not conventional — SIM-019's pattern for scores, one layer up:

- The set carries **no score field**; `objective_candidates.hpp` cannot
  name a scoring type (none exists; when one does, the include-list
  discipline and review carry the separation — the manager header's
  "cannot name a scoring type" precedent).
- Collection **computes no utility**: it copies priorities that already
  exist — the committed priority for held entries, the rule table's for
  generated ones — and never derives, weights or ranks.
- The visibility SIM-022 was billed against is exactly what the set
  provides: both priority kinds inspectable side by side, and the
  definition's `priorityDefault`/`urgencyDefault` seeds riding along
  inside every `ObjectiveDefinition` (SIM-017's first-consumer note —
  whether the evaluator reads them is SIM-022's call).
- Pinned: the `is_aggregate` assert + §6 case 10 (no score reachable;
  collection never mutates — scoring can neither feed back into nor leak
  from the set).

### 3.8 Non-omniscience (AC2)

- **The read set is exactly** (§3.3): the agent's own holding
  (liveness-filtered), the agent's own pool entry (liveness-filtered), the
  agent's own `KnowledgeBase` (inside `rulePremiseHolds`), and world-side
  validity of *targets* (`checkObjectiveValidity` and the premise's
  `findAgent` — targets, never minds).
- **Never another agent's `KnowledgeBase`** — pinned by construction in
  §6 case 7 (the SIM-020 case-3 pattern: a world where belief and truth
  disagree, and the other agent's knowledge is constructed to be
  misleading — the set is unaffected).
- **The sanctioned world reads are targets, not knowledge.** An
  objective's target validity is a world fact (SIM-018); the premise's
  liveness half uses the same authority `checkObjectiveValidity` uses.
  What the candidate layer never does is read *what an agent believes
  about something other than through its own premise query*, or act on
  another agent's state.
- **The agent's own state** beyond the holding: nothing. `findSet`'s
  liveness filter covers dead owners; no filter needs the agent's room or
  position (the rules used those at *generation* time; the filters ask
  different questions).

### 3.9 Determinism

Slot order (held) and production order (generated) are fixed;
collect-then-end walks slot order; the premise and validity queries are
pure functions of (world, values); no RNG; no allocation-order dependence
(`push_back` in fixed order, no sorting). Two identical worlds →
bit-identical sets, field by field, and identical sweep effects (events +
final holdings) — the SIM-019/020 two-world pattern, §6 case 8.

### 3.10 Turn wiring (D1)

The one genuinely open integration question. Three options:

- **Option A — library now, decision chain at SIM-023 (recommended).**
  Implement and test the collection and sweep now; ship no new phase-4
  system. The chain (sweep → collect → score → select → commit/replace)
  wires as one decision system when SIM-023 lands — the candidate set's
  first consumer. Rationale:
  - The ticket's own AC says *"candidate generation can be tested
    independently"* — the ticket is scoped to library + tests, unlike
    SIM-020, whose AC required real-run observability (that was D7's
    deciding argument there).
  - **The sweep is provably a no-op in every current run**: no system
    destroys characters (verified: no destruction path exists in `src/`;
    `purgeAgent` has no in-sim caller; rooms are never destroyed —
    blueprints only grow; points and areas are values), so no runtime
    invalidation source exists today. Tests construct invalidity directly
    (`world.entities().destroy(...)` — the pattern SIM-020 case 7 already
    uses, with a comment naming SIM-021's sweep as its successor).
  - Wiring a no-op system costs a phase-4 slot, the "four systems →
    five" doc churn across three files, and test surface for "nothing
    happens" — for zero observable effect.
  - SIM-019 §5.1's "as planned" work — the composition path — **is
    delivered now** (the function, tested, through the wrappers); what
    D1 defers is only its per-tick *execution*, which is an integration
    act belonging to the ticket that first consumes the set.
- **Option B — wire the sweep now as phase-4 system #5** (after
  generation). Pipeline presence now; small wart: generation's same-type
  dedup checks holdings *including invalid ones*, so a candidate
  suppressed against a just-swept holding self-heals a turn late.
- **Option C — wire now as phase-4 #4** (before generation; generation
  renumbered to #5). Cleanest semantics — generation dedups against swept
  reality, same turn — but renumbers references SIM-020 just committed
  across `turn-resolution.md`, `objectives.md` and `simulation.hpp`.

**Under option A**, `turn-resolution.md` is untouched, the canonical
phase-4 order stays "four systems", and the sweep's no-op-in-runs status
is a *pinned property* (§6 case 4: a valid world sweeps to nothing) —
not dormant machinery. The distinction from SIM-020's scope ruling (no
dormant enum values/stubs for unimplemented features): the sweep is a
fully implemented feature whose consumer is a later ticket in the same
milestone, shipped callable and tested — the repo's standard
first-consumer sequencing, not a placeholder.

### 3.11 Guarantees (checkable invariants)

1. **Collection never mutates**: holdings, pool and world byte-identical
   before/after; zero events published.
2. **The set contains only what it claims**: held entries are eligible
   (`kActive`) ∧ world-valid; generated entries hold their premise.
3. **The set is a snapshot**: unchanged by any later generation run
   (copy semantics; no pool aliasing).
4. **The sweep ends exactly the invalid non-terminal holdings** — no
   more, no less; each ending publishes exactly one
   `ObjectiveAbandoned{kTargetInvalid}`; the holding invariant and the
   cascade postcondition hold after every ending.
5. **The sweep is idempotent** (a second sweep: no events, no change).
6. **Fail-safe tokens** (invalid/dead/foreign agent) → empty set / no-op;
   neither function ever throws.
7. **Determinism**: same world state → bit-identical sets and identical
   sweep effects.
8. **No scoring**: no score field exists; collection computes no utility
   number of its own.
9. **Non-omniscience**: no read of any agent's knowledge except the
   queried agent's own.
10. **No decisions**: the candidate layer never commits, replaces,
    suspends or selects; the only state change it performs is ending
    invalid holdings through the wrappers.

## 4. Files

### 4.1 New API surface at a glance

| Surface | What it is |
|---|---|
| `objective_candidates.hpp` — `ObjectiveCandidateSet` | The evaluation set (D6): two typed vectors, value snapshot, `is_aggregate` asserted |
| `objective_candidates.hpp` — `collectObjectiveCandidates(world, agent)` | The const half: three filters, empty-set fail-safe, no events |
| `objective_candidates.hpp` — `sweepInvalidObjectives(world, agent)` | The mutating half: collect-then-end, all non-terminals, through the wrappers |
| `objective_generation.hpp` — `rulePremiseHolds(world, agent, candidate)` | The appended export (D4): per-rule premise switch, fail-closed on `kCount` |
| `tests/test_objective_candidates.cpp` | The suite (§6), tag `[candidates]` |
| `CMakeLists.txt`, `tests/CMakeLists.txt` | Build registration |
| `docs/systems/objectives.md`, `CONTEXT.md` | Doc updates (§4.2) |

Untouched: `objective.hpp`, `objective_instance.hpp/.cpp`,
`objective_manager.hpp/.cpp`, `knowledge.hpp`, `character.hpp`,
`events.hpp`, `orders.hpp`, `simulation.hpp/.cpp` (no new system under
D1-A), `turn-resolution.md` (under D1-A), and SIM-020's
`objective_generation.*` except the one appended function.

### 4.2 `docs/systems/objectives.md` extension (outline)

- **New section** after "Generation: where self-wants come from":
  *"Candidates: the evaluation set"* — the pair meeting (SIM-019 §5.1's
  two sources, now assembled); the three filters; the held/generated
  asymmetry (§3.4's doctrine); the sweep as the sanctioned ending
  composition; separation from scoring; wiring status under D1-A ("not
  yet a turn system — the decision chain wires at SIM-023").
- **"What is deliberately absent" updated precisely**: the sweep line
  ("no per-tick update or validity **sweep** (SIM-021)") becomes — the
  sweep exists as a callable composition path (SIM-021); its per-tick run
  lands with the decision chain (SIM-023). "No scoring (SIM-022)" and the
  rest stand.
- **Boundaries**: two new bullets — *candidates vs scoring* (the set is
  data; scores are the evaluator's, and the set stores none) and
  *collection vs sweep* (the const assembly reports; the sweep is the
  ticket's only mutator, ending through the wrappers).
- **Determinism** extended with a candidates paragraph (slot/production
  order, collect-then-end, two-world pin).
- **References** extended: SIM-021 proposal, ticket #21,
  `objective_candidates.hpp`, the test suite.
- **`CONTEXT.md`**: the Objective term gains one clause (the evaluation
  set: eligible holdings + live proposals, filters applied, SIM-021).
- **Consistency fix carried along**: the generation section's
  "four-step recipe … documented in the proposal" pointer — the
  proposal's recipe is canonical and grows to six steps in this ticket
  (§5.1); the pointer is aligned at implementation.
- `turn-resolution.md`: untouched under D1-A; updated if the owner rules
  B or C (§3.10).

## 5. Resolved questions

- **Why a value set, not a pointer/optional?** "No candidates" is a
  normal state, not an absence-of-entry fact; a value is simpler than
  `findSet`'s null contract, and the snapshot semantics want copies
  anyway (the pool window).
- **Why no re-dedup at collection?** SIM-020 D2 is generation's contract
  at its commit path; re-applying it here would create a second source of
  the same policy. The collision window is real but small: a same-type
  commit *between* generation runs (e.g. a player `kFollow` order landing
  after the pool was filled) leaves a pooled candidate whose type matches
  a holding until the next run clears it. `insertObjective` does not
  dedup by type, so **SIM-023's same-type-at-commit policy is its call** —
  recorded in §5.1 so it is a decision, not a discovery.
- **Why exclude rather than mark (D3)?** SIM-019 §5.1 already split the
  roles: *"the validity enum marks, the manager's wrappers exclude"* —
  the marking exists at the validity-query layer (`ObjectiveValidity`'s
  closed enum names the invalidity class); the candidate layer excludes,
  and the sweep's `ObjectiveAbandoned` events are the record channel. A
  marking field in the set would be a richer shape with no consumer.
- **Why no premise filter on held objectives?** §3.4 — SIM-018's
  doctrine: belief staleness never invalidates what is held; a committed
  want outlives its triggering belief; planning failure without fresh
  knowledge is SIM-025's no-plan, not the candidate layer's exclusion.
- **Why does the sweep end suspended invalid holdings (D2)?** Abandon is
  defined from both non-terminals; SIM-018's resume policy makes the
  sweep the holder-side composition; active-only would leave dead
  suspended holdings until a resume nothing performs today. The
  alternative (active-only; suspended invalidity handled lazily at
  resume) is viable but defers a dead-weight state to a consumer that
  does not exist yet.
- **Why collect-then-end (§3.6)?** The cascade re-slots entries when a
  primary empties; a live mutating walk could skip or re-process. Two
  passes make the sweep cascade-immune and deterministic.
- **Why per-agent sweep only, no world walk?** First-consumer rule: the
  system-shape walk has no caller until the wiring (SIM-023 under D1-A).
- **Why does the premise query live in the generation layer (D4)?** Rule
  internals (which facts a trigger rested on) are the rule layer's
  knowledge; the candidate layer composes, never re-derives. The rejected
  alternatives are recorded in §3.5.
- **Why no events for premise exclusions?** The pool is a per-turn
  hand-off — an excluded candidate is invisible next turn anyway; SIM-029
  reads queries + events, and an exclusion-reason record would be new
  machinery without a consumer. ("Why is it not on the list" is answered
  by the queries; "why did it leave" by the sweep's events.)
- **Why no timestamp/cadence on the set?** The set answers "at this
  instant"; the re-collection cadence is the caller's (SIM-022/023); a
  timestamp would be a cache the determinism discipline avoids.
- **Why not a unified candidate struct (D6)?** Every field not-applicable
  for one origin (`rule` for held, `id`/`slot` for generated) — the two
  typed vectors reuse the payload types that already exist and say what
  each entry is by its type.

### 5.1 Notes for downstream tickets

- **SIM-022 (utility)**: the set is the input — two vectors,
  self-contained (no re-querying needed to score); both priority kinds
  visible (committed for held, table for generated); the definition's
  `priorityDefault`/`urgencyDefault` seeds ride along (SIM-017's
  first-consumer note — reading them is your call). Score nothing into
  the set: the manager's "storage separate from scoring" posture extends
  — the set stores no scores either, and the evaluator's factor
  breakdowns stay in the evaluator.
- **SIM-023 (selection)**: the sole switching authority (SIM-020 §5.1
  stands) — the set presents held + generated; committing a generated
  winner goes through `insertObjective` (source stays `kInternal`);
  replacing a holding goes through `replaceObjective` (make-before-break,
  SIM-019 D6). **The same-type-at-commit question is yours**: a pooled
  candidate's type may match a held type in the window between a same-type
  commit and the next generation run (§5) — decide the policy (suppress,
  replace, or allow) when you land. The decision-chain wiring (sweep →
  collect → score → select → commit/replace) lands here as phase-4
  systems — including the world-wide sweep walk and the resolution of
  D1's ruling; the sweep function and the set are already shipped and
  tested for it.
- **SIM-026/027 (plan management/execution)**: the sweep is the sanctioned
  composition path for validity-ending; interruption suspends held
  objectives through the wrappers (slot-retaining; suspend never
  cascades), and resume never re-checks validity — under D1-A the sweep
  is wired by SIM-023, before these tickets; if that order ever changes,
  the resume policy must compose validity itself (recorded here so it is
  a decision, not a discovery). Plan-failure endings for `kTransient`
  objectives remain SIM-026/027's appended-reason business.
- **SIM-028 (integration)**: player objectives enter through
  `insertObjective(..., kPlayer, <explicit priority>)` — **holdings,
  never the pool** (pool entries carry rule provenance a player order
  does not have, and the pool is cleared every run); the `kSlotsFull` →
  `OrderResult` mapping is SIM-028's recorded decision (SIM-019 §5.1).
  A player order that commits a same-type objective interacts with the
  pool exactly as §5 describes — SIM-023's policy governs.
- **SIM-029 (diagnostics)**: the set is a queryable snapshot
  (`collectObjectiveCandidates` is callable on demand); "why is this on
  the list" — held: `findSet` + the event stream; generated: rule
  provenance + the premise filter (stale-premise exclusions are silent by
  design — §5); "why did it leave" — the sweep's `ObjectiveAbandoned`
  events. No new events were added; the established diff-queries/events
  posture holds.
- **SIM-030/032/033/039/041 (the deferred four's inputs)**: the append
  recipe gains **step six** — one `rulePremiseHolds` case per rule (§3.5;
  the fail-closed default makes a missed case a silent exclude, so the
  recipe step is load-bearing). Full recipe after this ticket: one
  `GenerationRuleId` value (before `kCount`), one `kAllGenerationRules`
  entry, one `kGenerationRules` row (definition + explicit priority), one
  rule body in the TU, **one `rulePremiseHolds` case**, and the count pin
  in `tests/test_objective_generation.cpp` updated. Their premise needs
  may require new knowledge fact kinds first (SIM-041/perception
  territory — SIM-020 §5.1's disturbance-belief note applies).
- **Editor**: the set is inspectable via a direct
  `collectObjectiveCandidates` call for a future inspector; no events
  added; `TurnEventCollector` unchanged (SIM-019 §1.5's scope ruling
  stands).

## 6. Verification

Test suite `tests/test_objective_candidates.cpp`, tag `[candidates]`, on
SimHarness + EventRecorder (recorder reads delivered events — `resolveAll()`
before reading), reusing the SIM-020 fixture pattern (`GenerationWorld`:
two rooms + door, alpha/beta/gamma positioned, **no systems registered** —
manual control of perception, generation and time; the `perceiveAndResolve`/
`generateAndResolve`/`walkTo`/`advanceSteps` helpers carry over). Invalidity
is constructed the established way: `world.entities().destroy(...)` (the
pattern SIM-020 case 7 uses). Cases:

1. **Collection mechanics** — held active objectives + pooled candidates
   → the set's contents exact (held in slot order, generated in
   production order); a suspended holding excluded; an agent with nothing
   → the empty set; an empty world → the empty set.
2. **Eligibility precision** — primary active + secondary suspended →
   only the active one in `held`; an all-suspended set → `held` empty,
   `generated` unaffected (the status filter touches holdings only).
3. **Validity exclusion** — a held `kFollow` whose target is destroyed →
   excluded from `held`; holdings byte-identical afterwards; zero events
   published (collection never mutates — guarantee 1).
4. **The sweep** — an invalid holding ended through the wrapper: exactly
   one `ObjectiveAbandoned{kTargetInvalid}`; the slot erased; the cascade
   promotes an eligible secondary (a tie constructed → lowest id wins,
   SIM-019's total order); valid holdings untouched; a **suspended**
   invalid holding also ended (D2 pin); a second sweep is a no-op (no
   events, no change — idempotence); a fully valid world sweeps to
   nothing (the no-op pin, §3.10's "pinned property, not dormant
   machinery").
5. **The premise filter** — a pooled candidate: fresh belief → kept;
   belief aged past the staleness window (harness steps, **no**
   regeneration — the pool is not cleared) → excluded; target destroyed
   with the belief still fresh → excluded (the world half of the premise);
   no belief record at all → excluded.
6. **The held/generated asymmetry** — a committed `kFollow` whose belief
   went stale **stays** in `held` (world-valid; SIM-018's doctrine); the
   equivalent pooled candidate is **excluded** (§3.4's both-directions
   pin).
7. **Non-omniscience** — another agent's knowledge never affects the set
   (a belief-vs-truth disagreement world constructed, SIM-020 case 3's
   pattern); the queried agent's own belief loss about a live target:
   held stays, pooled drops (the same construction as case 6, read as the
   AC2 pin).
8. **Determinism** — two worlds, same seed, same setup, same operation
   sequence → bit-identical sets (both vectors, field by field) and
   identical sweep effects (events + final holdings) — the SIM-019/020
   two-world pattern.
9. **Snapshot semantics** — take a set, run another generation round
   (pool cleared/refilled), the first set unchanged; the set copies pool
   values (no aliasing — the pointer-window discipline honoured).
10. **Separation + fail-safes** — invalid, dead and foreign agent tokens
    → the empty set / no-op, never throws; the `is_aggregate` assert; no
    score field exists (structural — review checklist against §3.7);
    collection publishes nothing (EventRecorder: zero events across every
    case above is itself part of the pin).
11. **The stage end-to-end** — perception installs beliefs → generation
    commits/pools → collection presents exactly what generation produced,
    filtered; then a target is destroyed → the sweep ends it → collection
    excludes it. The full stage-2 loop on the manual harness, no
    turn-system wiring required (AC4 made literal under D1 option A).

## 7. Implementation record

Shipped as designed (§1–§6), with implementation-level deviations
recorded in §7.2 and review-round outcomes in §7.3.

**Scope-ruling carry-forward (for the issue annotation)**: the evaluation
set is assembled but **not wired** — under D1 option A no phase-4 system
exists for it; the decision chain (collect → score → select) wires at
SIM-023, the set's first consumer. The sweep's no-op-in-runs status is a
pinned property (case 4's valid-world section), not dormant machinery.
Exactly **one premise case is live** — `kRemainWithGroup`; the four
deferred rules gain their premise cases via the append recipe's step six
(§5.1), and the fail-closed default makes a missed case a silent exclude.

### 7.1 Files

- `include/barricade/world/objective_candidates.hpp` — new; the file-level
  Doxygen (the layer, its pipeline position, the two entry points, the
  three filters, the held/generated asymmetry, separation from scoring,
  non-omniscience, the fail-safe posture), `ObjectiveCandidateSet` (the
  two typed vectors + the `is_aggregate` static_assert — no score field),
  `collectObjectiveCandidates` and `sweepInvalidObjectives` (§4.1's table,
  verbatim signatures).
- `src/world/objective_candidates.cpp` — new; the per-slot helpers
  (`considerHeldSlot`: eligibility ∧ validity; `considerSweepSlot`:
  non-terminal ∧ validity), `collectObjectiveCandidates` (the `findSet`
  slot walk + the premise-filtered pool copy — copies taken inside the
  documented read window), `sweepInvalidObjectives` (the collect-then-end
  two passes, wrapper-only endings, the cascade-immunity and
  unreachability comments at the pass-2 loop).
- `include/barricade/world/objective_generation.hpp` +
  `src/world/objective_generation.cpp` — the one appended function
  `rulePremiseHolds` (D4's export): the per-rule switch, the
  `kRemainWithGroup` case (kind check → self-target check → `findAgent`
  liveness → KB-record freshness via `factIsStale(…, kRoom, …)`), the
  fail-closed `kCount` default, the `<variant>` include (the TU's first
  variant use). The same-room condition is deliberately absent from the
  premise (documented in the header: trigger selection ≠ pursuability).
- `tests/test_objective_candidates.cpp` — new; 11 `TEST_CASE`s tagged
  `"[candidates]"` covering §6's plan one-to-one (case 5's four
  premise scenarios and case 4's six sweep scenarios are `SECTION`s),
  the SIM-020 fixture pattern carried over (named seed `0xCA1DA7E5`,
  programmatic rooms + door, alpha/beta/gamma, no systems registered —
  manual perception/generation/time), the structural `static_assert`s
  (aggregate + trivially-copyable payloads), `SlotSnap`/footprint
  extraction for the determinism case, and the self-record injection via
  the entt registry (the knowledge tests' access pattern — there is no
  public mutable `findKnowledge`).
- `CMakeLists.txt` / `tests/CMakeLists.txt` — one line each, in layering
  order (after `objective_generation.cpp` / `test_objective_generation.cpp`).
- `docs/systems/objectives.md` — §4.2's outline shipped: the new
  "Candidates: the evaluation set" section (the pair meeting, the three
  filters, the asymmetry, the sweep as the sanctioned ending composition,
  what the set is not, the D1-A wiring status); "What is deliberately
  absent" updated precisely (the sweep exists as a callable composition
  path; its per-tick run lands with SIM-023); the Determinism paragraph
  extended; two new Boundaries bullets (candidates-vs-scoring,
  collection-vs-sweep) and the world-vs-knowledge bullet updated;
  References extended (proposal, ticket #21, header, test); the
  generation section's recipe pointer aligned to the six-step canonical
  recipe (§5.1) and its intro updated (stage 1 runs in a turn; stage 2
  ships as a library).
- `CONTEXT.md` — the Objective term gains one clause (the evaluation set:
  eligible holdings + live proposals, assembled by collection, carries no
  scores and decides nothing).
- Untouched, as planned: `objective.hpp`, `objective_instance.hpp/.cpp`,
  `objective_manager.hpp/.cpp`, `knowledge.hpp`, `character.hpp`,
  `events.hpp`, `orders.hpp`, `simulation.hpp/.cpp` (no new system under
  D1-A — confirmed structurally by the review round's caller grep),
  `turn-resolution.md` (under D1-A).

### 7.2 Deviations from the proposal text

1. **The premise rejects self-targets (hardening beyond the proposal
   text)**: the bug-hunt round (N1) noted that the rule body skips self
   ("the rule never follows itself") while the proposal's premise
   contract ("live target + fresh handle") technically admits a
   self-target candidate. Fixed with a fail-closed self-check
   (`entity->entity == EntityId(agent)` → false): "follow self" is
   semantically degenerate per the rule's own identity, so such a
   candidate is malformed, not merely stale — the kind-check's same
   posture. Unreachable for produced candidates (the rule body's
   self-skip); the test pin injects a self-record through the entt
   registry (perception never produces one), so the pin is unique rather
   than vacuous. Recorded here so the asymmetry with the same-room
   carve-out is a decision, not a discovery.
2. **The premise checks the target *kind*, not `definition.type`
   consistency (documented boundary)**: the bug-hunt round (N2) showed a
   hand-built candidate pairing the rule with a mismatched definition
   type passes the premise. Left as-is, and documented in the header: the
   premise answers the trigger-support question (the kind is what it must
   read to answer), while candidate integrity is the producer's contract
   (generation always pairs the rule's definition with the rule's target
   kind). Adding the check would conflate the premise's role with
   candidate validation.
3. **The sweep ignores `abandonObjective`'s return value (documented
   unreachable)**: the bug-hunt round (N3) flagged the silent-skip shape.
   Left as-is: the rejections are unreachable (ids read from the set
   moments ago, single-threaded, nothing mutates between passes, the
   cascade only re-slots), and the house style carries zero runtime
   asserts (verified: no non-`static_assert` `assert(` anywhere in
   `src/`+`include/`) — the fail-safe posture ("unreachable = fail-safe,
   not policy", SIM-020's drop line) holds. The pass-2 comment names the
   invariant.
4. **Review-round test fixes** (details in §7.3): case 5's world-half
   section now destroys **without resolving** (the unique-pin fix for the
   review's MAJOR finding); case 2's all-suspended section pools a
   candidate first (the "generated unaffected" pin is now biting); case 4
   gains a non-primary-invalid section and a cascade-interaction section
   (the latter pins the two-pass design's central claim — §3.11 guarantee
   4 — which the bug-hunt round verified by probe but which had no
   permanent pin); comment corrections.

### 7.3 Review and bug-hunt rounds

Two independent sub-agent rounds, per the SIM-020 pattern.

**Code review** (reviewer-021; read-only; rebuilt, reran both gates,
verified the include hygiene, grepped TODO/FIXME and the callers of both
entry points — D1-A confirmed structurally): verdict *approve-with-
minor-fixes* — all twelve confirmation items verified item-by-item (API
conformance to §4.1's table, D1–D6, §3.11's ten guarantees, the
cascade-immunity argument, the prior contracts — SIM-014/018/019/020,
test-suite conventions, house style, issue #21's acceptance criteria).
Findings: **0 BLOCKER, 1 MAJOR, 6 NIT**; all landed or dispositioned:

- MAJOR 1 — case 5's "world half" section was overdetermined: the
  `settle()` after the destroy delivered the queued `EntityDestroyed`,
  and the knowledge subscriber's handler erases beta's belief record from
  alpha's KB (SIM-014's established destroy-invalidation), so the
  exclusion passed via the absent-record path even if the `findAgent`
  liveness check were deleted. **Fixed**: the section now destroys
  *without* resolving (registry destroy is synchronous — `findAgent`
  fails at once; the record stays until the event resolves), with the
  comment rewritten; the pin is now unique to the world half.
- NIT 2 — the `collect()` test helper's doc claimed a REQUIRE it never
  performs. **Fixed** (reworded).
- NIT 3 — `RunFootprint`'s doc said "Defined after the fixture" (the
  struct precedes it; the extractor follows). **Fixed**.
- NIT 4 — case 2's "generated unaffected" sub-pin was vacuous (the
  setup produced no generated candidate). **Fixed**: the section now
  pools a candidate first (fill + generate), suspends all three
  holdings, and REQUIREs the candidate still present.
- NIT 5 — sweep of a non-primary invalid holding was never exercised.
  **Fixed**: new case 4 section (kStay primary + hand-inserted
  kFollow secondary — `insertObjective` does not dedup by type — target
  destroyed, sweep ends the secondary, the valid primary stands, no
  cascade).
- NIT 6 — case 7's before/after comparison had a hidden time coupling
  (the walk must complete inside the belief window). **Fixed**: comment
  added (~10 m ≈ 10 steps vs the 30-unit window).
- NIT 7 — `rulePremiseHolds` hand-rolls `findKnowledge` + `kb->known.find`
  where `findKnownEntity` exists. **No change** (the review agreed: the
  direct member access matches the rule-body precedent in the same TU).

**Bug hunt** (bugger-021; three probe rounds — 109 checks — compiled
against the built library, plus a line-by-line audit of both entry
points, the premise query and the supporting contracts): verdict *no
real bugs in live-reachable behavior* — the two-pass sweep is genuinely
cascade-immune, the premise/validity filters fail closed on every corner
constructed, liveness is registry-immediate, and the set is a true value
snapshot. Findings: **0 BLOCKER, 0 MAJOR, 0 MINOR; 2 hardening + 1
fragility**:

- N1 (self-target premise) — **Fixed** (§7.2.1: the fail-closed
  self-check + the injected-record test pin).
- N2 (`definition.type` consistency) — **declined with documentation**
  (§7.2.2).
- N3 (the sweep's ignored return value) — **declined with
  documentation** (§7.2.3).

Coverage worth recording: cascade interactions (both-invalid primary +
secondary, the cascade promoting an *invalid* secondary mid-pass-2 —
both cascade-priority branches resolve correctly; valid-primary +
invalid-secondary; all-three-invalid → full erase-on-empty; suspended
invalid primary + suspended valid secondary; double-sweep after the
cascade dance), id lifetime (ids monotonic, never reused; every collected
id still held when pass 2 reaches it), liveness/id domains (dead owner
with holdings + pool → no-op; generational tokens prevent resurrection —
destroy + respawn replacement leaves the old follow invalid), the
premise query (staleness boundary: age == window fresh, age > window
stale — matching `factIsStale`'s documented `>` semantics; garbage record
fields; future-dated belief stays fresh; empty `known`; sentinel rule;
non-agent entity target → `findAgent` null), snapshot/aliasing (the set
survives a pool-clearing run unchanged; `rulePremiseHolds` never touches
the pool, so the `findGeneratedCandidates` pointer window is never
invalidated mid-collect), validity asymmetry (`checkObjectiveValidity` is
status-blind — a suspended invalid instance is still invalid and still
swept), event correctness (exactly one `ObjectiveAbandoned` per ending,
owner = the *holder*, the bus defers delivery so there is no handler
re-entrancy during the sweep), and determinism (the premise does a
single map `find` — no iteration; staleness compares integer
`chrono::seconds`; held/generated orders fixed). The probe-verified
cascade-interaction scenario (A2) now has a permanent test pin
(§7.2.4); the remaining probe-only scenarios are recorded here as
verified-clean-by-probe.