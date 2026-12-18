# Implementation Proposal — SIM-022: Implement utility evaluation

| | |
|---|---|
| **Ticket** | [#22 — SIM-022](https://github.com/ajare/barricade/issues/22) |
| **Milestone** | M2 — Objectives and decision-making |
| **Difficulty** | hard |
| **Priority** | high |
| **Status** | Proposed |
| **Depends on** | SIM-021 (#21, objective candidate generation) ✅; SIM-017 (#17, objective definitions) ✅ — per the tracker; transitively SIM-018 (#18, objective instances), SIM-019 (#19, objective manager), SIM-020 (#20, personal objective generation), SIM-014 (#14, character knowledge), SIM-010 (#10, character runtime state), SIM-003 (#3, world state) — all ✅ |
| **Blocks** | SIM-023 (#23, decision selection) — per the tracker; transitively the SIM-024→029 planning/execution/diagnostics pipeline |

## 1. Scope

Ticket purpose, verbatim:

> Score objectives using consistent, inspectable factors.

Ticket implementation details, verbatim:

> - Implement `UtilityEvaluator`.
> - Initially evaluate priority, urgency, expected benefit, risk, time/effort and existing commitment.
> - Return both a score and a breakdown of contributing factors.
> - Keep evaluation terms centralised and configurable.
> - Avoid treating attributes as direct success probabilities; later attribute modifiers should influence the relevant factors.

Acceptance criteria, verbatim:

> - Each candidate receives an explainable utility score.
> - Evaluation factors can be tested independently.
> - The same inputs produce the same score.
> - The evaluator does not inspect information outside the decision context.

**The gap this fills.** SIM-021 assembled the evaluation set — eligible
holdings plus live proposals, filters applied — and left it explicitly
unscored: the set carries no score field, its header cannot name a scoring
type, and collection computes no utility of its own. This ticket is the
pipeline's third stage:

```
generate (SIM-020) → collect (SIM-021) → score (SIM-022) → select (SIM-023)
                                               → plan (SIM-025) → execute (SIM-027)
```

It turns that set into **scores with breakdowns**: one number per
candidate, between 0 and 1, plus a per-factor accounting of *why* that
number. It is the first ticket to produce anything a decision could be
*made of* — and it produces nothing a decision could be *driven by*:
ranking, tie-breaks, hysteresis and the switching decision itself stay
SIM-023's sole authority (SIM-020 §5.1, SIM-019 §5.1).

**The scope this ticket inherits.** Like SIM-021, most of the design space
here was pre-shaped by the tickets before it — SIM-017/018/019/020/021
each reserved this ticket's exact role in their notes-for-downstream
sections, and the reservations are unusually specific (the set is the
input, self-contained; both priority kinds visible; the seeds ride along;
breakdowns stay in the evaluator; nothing stores scores). §1.2 collects
them; the design (§3) honours them. What genuinely remains open is the
factor *policy* — what each of the six named factors reads today, when
attributes, threats and actions do not yet exist — and that is §3.2's
subject, flagged for review.

### 1.1 Terminology used in this proposal

- **Candidate set** — `ObjectiveCandidateSet` (SIM-021): the two typed
  vectors, `held` (eligible ∧ world-valid `ObjectiveEntry` copies, slot
  order) and `generated` (premise-holding `ObjectiveCandidate` copies,
  production order). This ticket's only world-facing input.
- **Candidate** — either vector's entry, by its payload type: an
  `ObjectiveEntry` (held) or an `ObjectiveCandidate` (generated). The
  origin is carried by the type, never by a discriminator field (SIM-021
  D6).
- **Factor** — one of the six named considerations the ticket lists
  (priority, urgency, expected benefit, risk, time/effort, existing
  commitment). Each factor produces one normalised raw value in [0, 1].
- **Term** — one authored number in the configuration surface: a factor
  weight, a per-type value, a commitment value. Terms live in
  `EvaluationTerms`; the defaults live in one `inline constexpr` table
  (`kDefaultEvaluationTerms`).
- **Score** — `UtilityScore`: the total plus the per-factor breakdown
  (raw, weight, weighted contribution per factor). A returned value;
  stored nowhere (guarantee 6).
  - *SIM-029 amendment:* the guarantee stands for the scoring layer — it
    returns values and stores nothing. The loop tier records the returned
    scores into the diagnostics store (selection records carry the full
    breakdowns); the layers above this one did not change (see
    `docs/systems/decision-diagnostics.md`).
- **Decision context** — the evaluation set plus the terms the caller
  supplies. Nothing else. AC4 is a statement about this boundary, and
  §3.6 makes it structural.
- **Scoring layer** — this ticket's home: `objective_scoring.hpp/.cpp`,
  above collection and below selection, in the pipeline's order.

### 1.2 The reserved scope — what the earlier tickets already decided

The predecessors did not merely inform this ticket; they reserved its
exact role, in their notes-for-downstream sections. The reservations,
with their sources:

- **SIM-021 §5.1 (the SIM-022 note)**: *"the set is the input — two
  vectors, self-contained (no re-querying needed to score); both priority
  kinds visible (committed for held, table for generated); the definition's
  `priorityDefault`/`urgencyDefault` seeds ride along (SIM-017's
  first-consumer note — reading them is your call). Score nothing into the
  set: the manager's 'storage separate from scoring' posture extends — the
  set stores no scores either, and the evaluator's factor breakdowns stay
  in the evaluator."*
- **SIM-019 §5.1 (the SIM-022 note)**: *"scores candidates; reads
  `priority` only if it wants committed importance as an input — a SIM-022
  decision (the field is inspectable, like SIM-018's `progress` was).
  Factor breakdowns stay in the evaluator; the manager stores no scores
  (§3.10)."*
- **SIM-019 D3 (priority is committed importance, not a score)**: *"the
  manager's `priority` is an explicit number (D3) used by its own rules
  (auto-promotion's total order). SIM-022's scores are per-candidate
  evaluations with factor breakdowns; if SIM-023 commits a candidate, it
  converts the decision into an explicit priority at insertion. Neither
  reads the other's numbers."*
- **SIM-018 §5.1 (the SIM-022 note)**: *"reads `definition.priorityDefault`
  / `urgencyDefault` and `source`; `progress` is **not** an evaluation
  input here — if commitment-to-progress scoring wants it, that is a
  SIM-022 decision (the field exists and is inspectable)."*
- **SIM-020 §5.1 (the SIM-022 note)**: *"committed `priority` is the
  manager's number, not a score — read it only if committed importance
  belongs as an input (SIM-019 §5.1 leaves that open). The definition's
  `priorityDefault` / `urgencyDefault` seeds are zero in the rule table
  today: per-type default *values*, if the evaluator wants them, are
  indexed tables added then (SIM-017's first-consumer note). Factor weights
  are data — the rule table is the precedent for where tuning lives."*
- **SIM-017's first-consumer note (`objective.hpp`)**: *"When SIM-022 first
  scores them, it can demand finite values or introduce validated
  construction — the first-consumer rule."* And the seed billing on the
  definition itself: `priorityDefault` / `urgencyDefault` are *"Seed
  priority/urgency for SIM-022 scoring."*
- **`objectives.md`** — the policy-key billing: `ObjectiveType` is *"what
  to look … scoring weights (SIM-022) … up by"*; and the manager's
  `priorityDefault` *"stays the seed it was billed as, for the first
  scorer, SIM-022"*.
- **SIM-020 D11 (`objective_generation.hpp`)**: the rule table's priorities
  are *"placeholders — the scale is established when SIM-022/028 land, and
  tuning is a table edit."* This ticket is the first half of that
  establishment.
- **SIM-021 §3.2 / `objective_candidates.hpp`**: *"the set reports, it
  never ranks (ranking is SIM-022's)"* — the one wording this proposal
  revises, with reasons and an amend plan recorded in §3.5 and §4.4.

What the reservations do **not** settle — what this ticket decides: the
shape of the evaluator (D1), the exact read-set and its boundaries (D2),
the output shape and the ranking question (D3), each factor's M2 input
policy and the placeholder values (D4), the configuration surface (D5),
the fail-closed policy for non-finite inputs (D6), and the wiring posture
(D7). Each is flagged in §1.5 with a characterised alternative.

### 1.3 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `UtilityEvaluator` | §3.1–3.5 (the scoring layer; the issue's nominal type becomes free functions over a terms aggregate — D1, §3.1) |
| Initially evaluate priority, urgency, expected benefit, risk, time/effort and existing commitment | §3.2 (the six factors, each with its M2 input source and normalisation) |
| Return both a score and a breakdown of contributing factors | §3.4 (`UtilityScore` = total + per-factor raw/weight/weighted) |
| Keep evaluation terms centralised and configurable | §3.3 (one `EvaluationTerms` aggregate; one `inline constexpr` default table; terms passed per call) |
| Avoid treating attributes as direct success probabilities; later attribute modifiers should influence the relevant factors | §3.9 (factors are semantic quantities, not probabilities; the terms seam is where attribute modifiers land — SIM-030/031 territory) |
| AC1: each candidate receives an explainable utility score | §3.4 (the breakdown *is* the explanation) + §6 case 9 (Σ contributions == total, bit-exact) |
| AC2: evaluation factors can be tested independently | §3.2 (each factor is a separately addressable input) + §6 case 2 (six per-factor independence pins) |
| AC3: the same inputs produce the same score | §3.8 (pure float arithmetic over value inputs; no RNG, no clock, no iteration order) + §6 case 8 (repeat + world-mutation pins) |
| AC4: the evaluator does not inspect information outside the decision context | §3.6 (structural: no `WorldState`, no agent, no clock in any signature) + §6 case 8 (dynamic pin) |

### 1.4 Decisions on record (inherited)

- **SIM-021 §5.1 (SIM-022 note)**: the set is the input, self-contained;
  score nothing into it; breakdowns stay in the evaluator — honoured by
  D2/D3 and §3.5/§3.6.
- **SIM-019 D3 / §3.10**: priority is committed importance, not a score;
  neither reads the other's numbers; the manager stores no scores — §3.2
  reads the committed number as *an input* (the option SIM-019 §5.1 left
  open) and §3.7/guarantees keep the two vocabularies apart: no score is
  ever written back as a priority, and no priority is ever called a score.
- **SIM-018 §5.1 (SIM-022 note)**: `progress` and `source` are inspectable
  but not billed inputs — §3.2/§5 record this ticket's decision on each
  (both declined, with reasons; the fields stay inspectable).
- **SIM-017's first-consumer rule**: `priorityDefault`/`urgencyDefault`
  are seeds *for this ticket* — §3.2 exercises the first-consumer option
  (demand finite values at the scoring boundary, D6) and records which
  seed is read (urgency) and which is not (priorityDefault), with reasons.
- **SIM-020 D11**: the scale is established when SIM-022/028 land — §3.2
  establishes the [0, 1] scale this ticket's factors all live on; the
  rule table's 0.5f placeholder sits inside it untouched.
- **`objectives.md`'s policy-key billing**: `ObjectiveType` is the key
  scoring weights are looked up by — §3.3's per-type table is indexed by
  the enum, completeness `static_assert`ed (the `kObjectiveTargetKinds` /
  `kGenerationRules` pattern).
- **SIM-020 §5.1 (the tuning billing)**: *"Factor weights are data — the
  rule table is the precedent for where tuning lives"* — §3.3's
  `kDefaultEvaluationTerms` is exactly that: one `inline constexpr` table
  whose edit *is* the tuning.
- **SIM-020 §5.1 (SIM-023 note) / SIM-019 §5.1**: the selector is the sole
  switching authority; conversion of a decision into an explicit priority
  at insertion is SIM-023's — §3.5 ships scores, not ordering (D3), and
  §1.6 puts selection out of scope.
- **The attribute deferral** (`character.hpp`: `CharacterProperties` is
  empty; attributes are SIM-030) — there is no attribute data to read,
  and AC4 forbids inventing reads: §3.9 treats the ticket's fifth detail
  as a forward contract on the terms seam, not a feature to build now.
- **Determinism discipline** (SIM-003/012): no RNG, no clock, no hidden
  mutable state, bit-identical repeats — §3.8.
- **Event catalog discipline** (SIM-005/SIM-018 §3.7): this ticket adds no
  payload and appends no enum value — scoring publishes nothing because it
  changes nothing (guarantee 8).
- **Fail-closed posture** (the `rulePremiseHolds`/`findSet` precedent):
  garbage in contributes nothing and never throws — §3.7 (D6).
- **Zero runtime asserts in `src/`/`include/`**: guards are `static_assert`
  over authored tables and fail-closed runtime normalisation, nothing else
  (house style, unchanged).

### 1.5 Decisions proposed (flagged for review)

The detail sections carry the rationale; each item here names the decision
and points at its section. **None is inherited — each is open, and each
has a characterised alternative.**

- **D1 — Shape: free functions over a terms aggregate (§3.1).**
  `scoreObjective` (two overloads) + `scoreObjectiveSet` in
  `objective_scoring.hpp`, configured by an `EvaluationTerms` value; the
  issue's `UtilityEvaluator` is kept as the documented concept name, as
  SIM-021 did with `ObjectiveCandidateGenerator`. Alternative: a stateless
  `UtilityEvaluator` class wrapping the terms — no state to hold, and no
  precedent for a class wrapper in a stateless layer.
- **D2 — Read-set: the set and the terms, nothing else (§3.2/§3.6).**
  No `WorldState`, no agent id, no clock in any scoring signature — AC4
  made structural. Consequences recorded: elapsed-time commitment is out
  (the set carries no time by SIM-021 design); distance-based effort is
  out (the agent's position is not in the set); `progress` and `source`
  are declined (SIM-018 left them to this ticket; neither is billed a
  factor). Alternative: a world-aware evaluator taking
  `(world, agent, set)` — breaks purity, needs a clock for time factors,
  and re-opens the non-omniscience question SIM-021 settled.
- **D3 — Output: index-aligned mirrors, no ranking (§3.4/§3.5).**
  `scoreObjectiveSet` returns `ObjectiveScoreSet { held, generated }` —
  parallel vectors of `UtilityScore`, index-aligned with the input set,
  set order preserved. No ranked view ships: total order, tie-breaks and
  hysteresis are SIM-023's selection policy. The three "ranking is
  SIM-022's" wordings get amended (living docs at implementation; this
  proposal records the revision — §4.4). Alternative: ship a ranked view
  with a tie-break rule — pre-empts the selector's recorded responsibilities
  and the first-consumer rule.
- **D4 — Factor policy: what each factor reads today (§3.2).** Priority ←
  the explicit committed/table priority, clamped to [0, 1] (**this ticket
  establishes the scale** the D11 note anticipated); urgency ←
  `definition.urgencyDefault` (zero today — honest until authored);
  benefit/risk/effort ← per-type placeholder tables; commitment ← slot/
  origin standing. `priorityDefault` is declined as an input (the explicit
  priority is the authoritative channel; reading both would double-count)
  — a recorded departure from SIM-018 §5.1's suggestion, with reasons in
  §5. Proposed default values are placeholders, flagged for review like
  SIM-020's rule-table priorities were. Alternative per factor recorded
  in §3.2/§5 (e.g. urgency-from-knowledge, set-relative priority
  normalisation).
- **D5 — Configuration: one terms aggregate, one default table (§3.3).**
  `EvaluationTerms` carries every authored number (weights, per-type
  values, commitment values); `kDefaultEvaluationTerms` is the single
  tuning point; the scorers take terms as a parameter defaulting to it.
  Completeness, range and weight-sum guards are compile-checked.
  Alternative: standalone per-factor tables (the `kGenerationRules`
  shape) — distributed tuning data, and no per-call configurability for
  future personalities.
- **D6 — Fail-closed: non-finite raw inputs contribute zero (§3.7).**
  The first-consumer option exercised as *"demand finite values at the
  scoring boundary"*: a non-finite raw (NaN/±inf seed or priority) zeroes
  that factor's contribution; totals stay finite; nothing throws.
  `ObjectiveDefinition` is **not** touched — validated construction would
  ripple through every by-value holder copy and pre-empt SIM-018's
  instance-creation gate. Alternative: a rejection channel (result enum)
  — new machinery with no consumer; a pure scorer has nothing to reject
  *into*.
- **D7 — Wiring: library now, decision chain at SIM-023 (§3.10).** No new
  phase-4 system, no turn wiring, no events — SIM-021's D1 option A
  posture extends. Alternative: wire scoring into a turn pass now —
  produces a number nothing reads, against the first-consumer rule.

### 1.6 Out of scope

- **Ranking, tie-breaks, hysteresis, switching** — SIM-023's selection
  policy (its ACs: no oscillation between similarly scored objectives;
  explainable switching; deterministic selection). Scoring ships numbers,
  not order (D3).
- **Score storage of any kind** — not in the set (SIM-021 §5.1), not in
  the manager (SIM-019 §3.10), not in the world. A score is a returned
  value; if persistence ever wants one, that is a new ticket's design,
  not a field added here "just in case".
- **Attribute modifiers** (SIM-030/031) — `CharacterProperties` is empty;
  there is nothing to read. The terms seam is documented as the landing
  zone (§3.9), not built.
- **Threat-aware risk** (SIM-040/041) — no danger facts exist in the
  knowledge vocabulary (`kPosition`/`kRoom` only). The risk *factor slot*
  is where threat knowledge later feeds (§5.1); today it is a per-type
  prior.
- **Distance/geometry-based effort** — the agent's position is not in the
  decision context (D2); effort is a per-type prior today. The seam is
  recorded (§5), not built.
- **Progress-aware scoring / commitment-to-progress** — declined for this
  ticket with reasons (§5); `progress` stays consumer-written (SIM-026/027
  are its first writers).
- **Player-source bias** — `source` is not a scored input (§3.2); player
  intent enters through the explicit priority channel SIM-028 already
  controls.
- **Retuning `kGenerationRules` values** — the 0.5f placeholder stays;
  value tuning is a table edit the D11 note assigns to SIM-022/028
  jointly, and SIM-028 lands after this ticket's scale is in use.
- **Events, diagnostics surfaces, editor UI** — SIM-029's territory;
  scoring publishes nothing and the `TurnEventCollector` is unchanged.
- **Turn wiring / phase-4 systems** — D7; the decision chain
  (sweep → collect → score → select → commit/replace) lands at SIM-023.
- **Cross-agent or group considerations** — scores are per-candidate,
  per-agent-set; group importance is SIM-034/049 territory (the manager's
  "never compared across agents" posture extends).

## 2. Ground rules inherited

The layers below this one are finished; this ticket consumes their
contracts verbatim.

1. **The set is the world-facing boundary** (SIM-021). Collection already
   applied the three filters (eligibility, world validity, premise);
   scoring neither re-filters nor re-queries — it reads the snapshot and
   trusts it. A held entry in the set is `kActive` and world-valid; a
   generated one has a live target and a holding premise. Re-deriving any
   of that here would create a second source of the same policy.
2. **The manager's numbers are the manager's** (SIM-019 D3). Committed
   priority is input to scoring, never output of it; nothing in this
   ticket writes back a priority, score, weight or utility concept is
   nameable from the manager's or the set's headers (the one-directional
   include, §3.1, keeps it so).
3. **Definitions are immutable values** (SIM-017 D2/D8). Held by value in
   both payload types; scoring reads `type` and the two seeds and mutates
   nothing; no validation is added to `ObjectiveDefinition` (D6 exercises
   the first-consumer option at the scoring boundary instead).
4. **Enum-as-policy-key tables** (the `kObjectiveTargetKinds` /
   `kFactStaleDurations` / `kGenerationRules` pattern): closed enums with
   a `kCount` sentinel, `kAll…` arrays in declaration order, side tables
   indexed by the enum, completeness/alignment/finiteness folds as
   `static_assert`s. The factor enum (§3.3) and the per-type terms table
   both follow it.
5. **Determinism discipline** (SIM-003/012): pure float arithmetic over
   value inputs; no RNG, no clock, no iteration-order dependence; enum
   order is the summation order (a documented determinism fact, §3.8).
   Same inputs → bit-identical scores.
6. **Fail-closed posture**: non-finite authored or supplied values
   contribute zero at the factor they belong to (D6); an empty set scores
   to an empty scored set; no scoring function throws (the set-level one
   can only `bad_alloc`, as every vector-returning function in the
   codebase).
7. **Event catalog discipline** (SIM-005/SIM-018 §3.7): no new payloads,
   no appended enum values; scoring changes nothing, so it publishes
   nothing.
8. **The turn is the unit** (SIM-016): under D7 the ticket adds no system
   and changes nothing about the canonical order — the phase-4 sentence in
   `turn-resolution.md` stays true until SIM-023.
9. **The selector is the sole switching authority** (SIM-020 §5.1):
   scoring orders nothing by choice; the set's slot/production order is
   preserved through the scored output verbatim (D3).
10. **First-consumer rule** (SIM-017's discipline): nothing is exported
    without a consumer — the scorers exist because the ticket demands
    scores; no ranked view, no score persistence, no per-type index maps
    ("which candidates share a type") is derived, because SIM-023's needs
    are its own call.

## 3. Design

### 3.1 Files and layering (D1)

New files, one per layer role:

- `include/barricade/world/objective_scoring.hpp` — the vocabulary
  (factor enum, terms, score) and the three scoring entry points, with
  full Doxygen.
- `src/world/objective_scoring.cpp` — the implementations.
- `tests/test_objective_scoring.cpp` — the suite, tag `[scoring]` (§6).
- One line each in `CMakeLists.txt` and `tests/CMakeLists.txt` (source
  after `objective_candidates.cpp`, test after `test_objective_candidates.cpp`).

No existing file's API changes. The one exception is a **comment-only**
amend in `objective_candidates.hpp` (§4.4) — the "ranking is SIM-022's"
wording — plus the docs work (§4.2/§4.3).

**Layering is structural, like every separation in this pipeline.**
`objective_scoring.hpp` includes `objective_candidates.hpp` (which
already brings the generation and manager headers); the reverse include
is impossible without a cycle, so *the set's header cannot name a scoring
type* — SIM-021's separation guarantee survives this ticket untouched,
and `objectives.md`'s "the header cannot name a scoring type" sentence
stays true of the candidates header. The include list also makes the
vocabulary boundary visible: scoring imports the candidate payload types
and nothing else from the world layer — no `WorldState`, no knowledge, no
event, no simulation headers. (AC4's structural half, §3.6.)

**Why free functions (D1).** The stateless-layer house pattern:
`generatePersonalObjectives`, `checkObjectiveValidity`,
`startObjective`, `collectObjectiveCandidates`, `sweepInvalidObjectives`
and `rulePremiseHolds` are all free functions; the manager is a class
only because it holds issuance state. Scoring has no state to hold — the
configuration is a value passed per call (D5), which is *more*
configurable than a class member would be (per-character terms without
per-character objects). SIM-021 D5 set the precedent with the issue's
`ObjectiveCandidateGenerator` kept as concept name; the issue's
`UtilityEvaluator` is kept the same way — as the documented concept name
in the header's `\file` block and in §1 of `objectives.md`'s new section.
The rejected alternative (a stateless `UtilityEvaluator` class wrapping
terms) buys nothing a value parameter does not, and would be the codebase's
first class-wrapped free-function layer.

**Naming.** File `objective_scoring` (the pipeline verb — generate →
collect → score); types `UtilityFactor`, `PerTypeTerms`,
`EvaluationTerms`, `FactorTerm`, `UtilityScore`, `ObjectiveScoreSet`;
functions `scoreObjective` (two overloads) and `scoreObjectiveSet`. The
test tag `[scoring]` follows the one-word-per-layer convention
(`[candidates]`, `[generation]`).

### 3.2 The six factors and their M2 inputs (D4)

The ticket names six factors; each gets one raw value in [0, 1] per
candidate. The honest constraint shaping every choice below: **M2 has no
attributes (`CharacterProperties` empty), no threat facts (knowledge is
`kPosition`/`kRoom` only), no actions or plans (SIM-024 onward), and the
decision context is the set alone (D2)** — so the world-dynamic versions
of benefit/risk/effort cannot be computed, and what ships are type-level
priors: authored expectations, centralised in the terms table, replaceable
when the input tickets land. That is the "initially evaluate" the ticket
asks for, taken literally.

| Factor | Raw input (M2) | Source | Today's values |
|---|---|---|---|
| `kPriority` | the candidate's explicit priority, clamped | held: `ObjectiveEntry::priority` (committed); generated: `ObjectiveCandidate::priority` (rule table) | rule table: 0.5f; player orders: SIM-028 authors |
| `kUrgency` | `definition.urgencyDefault`, clamped | the definition seed — both origins | 0.0f everywhere (rule table authors zeros) |
| `kExpectedBenefit` | `terms.byType[type].benefit` | per-type table, keyed by `definition.type` | proposed placeholders (below) |
| `kRisk` | `terms.byType[type].risk` | per-type table | proposed placeholders |
| `kTimeEffort` | `terms.byType[type].effort` | per-type table | proposed placeholders |
| `kCommitment` | standing value | held: `entry.slot` (primary > secondary); generated: unheld | proposed: 1.0 / 0.5 / 0.0 |

Every raw passes the normaliser (§3.7): finite in [0, 1] → itself;
finite outside → clamped to the bound; non-finite → 0.

**Priority — the explicit number, and the scale this ticket establishes.**
Both origins carry an explicit priority already (SIM-019 D3's committed
number for held entries; the rule row's for generated ones — SIM-021 §5.1
billed both as visible, and SIM-020 §5.1 left reading it open; the ticket's
factor list closes it: yes). The clamp to [0, 1] is **the scale
establishment** SIM-020 D11 anticipated ("the scale is established when
SIM-022/028 land"): the rule table's 0.5f sits mid-scale untouched, and
SIM-028's player-order priorities have a documented range to author into.
Clamping means out-of-range magnitudes lose ordering information
(a priority of 5 and 50 both read as 1.0) — accepted and documented: the
manager rejects non-finite priorities but admits any finite one, M2
authors all live in [0, 1], and per-candidate independence (§5) rules out
set-relative normalisation. `priorityDefault` is **not** read — §5 records
the departure from SIM-018 §5.1's suggestion (the explicit channel is
authoritative; reading both double-counts).

**Urgency — the seed, read as billed.** `urgencyDefault` exists precisely
*"for SIM-022 scoring"* (SIM-017's field docs), and urgency has no other
channel: no clock, no staleness read, no need facts (SIM-041 territory).
Today every definition in the rule table seeds it 0.0f, so the factor
contributes zero for every candidate — an honest zero, not a gap: the
factor slot exists so authoring urgency later (a rule-table edit per
`objective.hpp`'s *"per-type default values … are indexed tables added
then"*) changes numbers, not code. The knowledge-based urgency the
ticket's "urgency" might someday mean (a belief about to go stale, a
disturbance belief) belongs to SIM-041's vocabulary and is out of scope
(§1.6); the seed is what the decision context can support.

**Benefit / risk / effort — per-type priors.** The plan's own detail
("expected benefit", "risk", "time/effort") names quantities that differ
by *what kind of goal it is*: following your leader is worth more than
wandering to investigate a noise; holding position is cheaper than either.
`ObjectiveType` is already billed as the policy key for exactly these
weights (`objectives.md`: *"scoring weights (SIM-022)"*), so the shape is
a `PerTypeTerms` row per type — one table, three columns, completeness
and alignment compile-checked. Proposed placeholder values (flagged for
review — the design choice being proposed is the table's *shape*, not the
specific numbers):

| Type | benefit | risk | effort | reasoning sketched |
|---|---|---|---|---|
| `kMoveToLocation` | 0.5 | 0.3 | 0.5 | baseline travel goal |
| `kFollow` | 0.7 | 0.4 | 0.4 | staying with the group is the surviving generation rule's business |
| `kStay` | 0.3 | 0.1 | 0.1 | safe and cheap, low upside |
| `kInvestigate` | 0.6 | 0.6 | 0.7 | walking toward the unknown: valuable, risky, expensive |
| `kAvoidArea` | 0.4 | 0.2 | 0.2 | the goal *is* safety, but proximity to the feared area costs |

These are M2 priors in the same spirit as SIM-020's placeholder rule
priorities: sensible, centralised, one-number-editable, and explicitly
replaceable — risk by SIM-040/041's threat knowledge, benefit/effort by
attributes (SIM-030) and later planning fidelity. What they are **not** is
probabilities (§3.9).

**Commitment — standing, not duration.** The held/generated asymmetry
gives the factor a clean, set-only input: `entry.slot` for held entries
(`kPrimary` > `kSecondary`), unheld for generated ones. Proposed values
1.0 / 0.5 / 0.0 — full, partial, none — so the bias is "what's already in
hand scores higher, all else equal". This is the *scoring-side* commitment
signal the ticket lists; it is deliberately **not** SIM-023's hysteresis
(that is selector-side switching policy — thresholds and stickiness,
SIM-019 §5.1: *"Hysteresis is selector-side state, not manager state"*;
§1.6). Elapsed-time commitment (*"how long held"*) would need a clock the
set deliberately does not carry (SIM-021 §5: the set answers "at this
instant"; a timestamp would be a cache the determinism discipline avoids) —
declined, §5. `progress` is likewise not read here: no factor is billed
for it, SIM-018 left it to this ticket's decision, and its first writer is
the executor (SIM-026/027); a near-completion bias is future tuning
through the same factor machinery, §5.

**`source` is declined** (SIM-018 left it to this ticket): player intent
already has an explicit channel — SIM-028 passes an explicit priority at
order commit (SIM-019 §5.1's note), which the priority factor reads.
Scoring `source` too would double-count player intent and pre-empt
SIM-028's policy of what priorities player orders author. If SIM-028's
integration ever finds committed player wants under-serving against
generated ones, the fix is the priority channel or a terms edit — not a
hidden source bias. §5 records it.

### 3.3 `EvaluationTerms` — the centralised, configurable surface (D5)

One aggregate carries every authored number; one `inline constexpr`
default is the single tuning point:

```cpp
struct PerTypeTerms {
  float benefit;  // expected-benefit raw for the type
  float risk;     // risk raw for the type
  float effort;   // time/effort raw for the type
};

struct EvaluationTerms {
  float weights[kUtilityFactorCount];          // Σ = 1 (tolerance-checked)
  PerTypeTerms byType[kObjectiveTypeCount];    // indexed by ObjectiveType
  float commitmentPrimary;    // standing bias: held, primary slot
  float commitmentSecondary;  // standing bias: held, secondary slot
  float commitmentUnheld;     // standing bias: generated (unaccepted)
};

inline constexpr EvaluationTerms kDefaultEvaluationTerms = { /* §3.2 */ };
```

The enum-indexed arrays are the house pattern throughout — the same shape
as `kObjectiveTargetKinds` and `kGenerationRules`: the enum is the policy
key, the side table is indexed by it, and the lookups are
`terms.weights[static_cast<std::size_t>(factor)]`. Named fields were
weighed and lost: enum-indexed arrays fold cleanly in the guards below
and keep the factor enum as the single source of order.

**Guards, all compile-time** (zero runtime asserts — house style):

- completeness/alignment folds over `kAllUtilityFactors` (the enum's
  `kCount` sentinel pattern, the `kGenerationRules` precedent) — a factor
  added without a weight entry fails the build at the add site;
- every value in every table is finite and within [0, 1] — one fold over
  weights + per-type values + commitment values (the
  `kGenerationPrioritiesFinite` precedent; the range check subsumes it:
  NaN fails `v >= 0.0f && v <= 1.0f`);
- Σ weights == 1.0 within tolerance (`std::fabs(sum - 1.0f) <= 1e-5f`,
  constexpr float arithmetic) — the exact sum of decimal-authored weights
  need not be bit-1.0 (0.3f is not exact in binary); the tolerance is
  documented as the determinism-relevant fact, and the §6 pins assert the
  authored default's actual sum.

**Configurability.** The scorers take `const EvaluationTerms&` with
`kDefaultEvaluationTerms` as the default argument, so: tuning is a table
edit (SIM-020 §5.1's billing); a future caller (SIM-031 personalities, an
editor inspector) can pass custom terms per call without any new machinery.
Runtime-supplied terms bypass the compile-time guards by their nature —
the §3.7 normaliser is their fail-closed net (every raw *and* every
weight passes through it at the arithmetic site — a NaN in a hand-built
terms, raw or weight, zeroes its factor; it never poisons a total).

**Proposed default weights** (flagged for review): priority 0.30,
urgency 0.15, benefit 0.20, risk 0.15, effort 0.10, commitment 0.10.
Rationale: committed importance leads (it is the channel the manager and
SIM-028 already author); benefit and urgency share the middle (what a goal
is worth vs. how pressing it is); risk and effort guard against reckless
or expensive pursuit; commitment is the smallest — a bias, not a veto
(SIM-023's hysteresis is the real stickiness mechanism, §3.2). Σ = 1.00
within tolerance.

### 3.4 `UtilityScore` and the breakdown (AC1)

```cpp
enum class UtilityFactor {
  kPriority, kUrgency, kExpectedBenefit, kRisk, kTimeEffort, kCommitment,
  kCount,
};

struct FactorTerm {
  float raw;      // the factor's normalised input, [0, 1]
  float weight;   // terms.weights[factor]
  float weighted; // raw * weight — the factor's contribution
};

struct UtilityScore {
  float total;                          // Σ weighted, enum order
  FactorTerm factors[kUtilityFactorCount];
};
```

The breakdown **is** the explanation (AC1): for every factor, the raw
value that entered, the weight that scaled it, and the contribution it
made. *"Why did this score 0.62?"* answers as arithmetic, not narrative:
0.62 = Σ of six `weighted` values, each traceable to one input (a
committed priority, a seed, a table row, a slot). The pre-normalisation
values (an unclamped priority of 1.7, a NaN seed) are recoverable from
the candidate plus the terms — the scorer is a pure function of both, so
the breakdown loses nothing the caller cannot recompute.

`total` is the sum of the `weighted` values **in enum order** — a
documented determinism fact (float addition is not associative; fixing
the order fixes the result bit-for-bit), and it makes the explainability
pin exact: Σ `factors[i].weighted` == `total`, bit-identically (§6 case
9). `UtilityScore`, `FactorTerm`, `PerTypeTerms` and `EvaluationTerms`
are all asserted aggregate + trivially copyable (the `ObjectiveEntry` /
`ObjectiveCandidate` posture — scores are plain values, copied and
compared by value, and the determinism tests compare bits).

The enum is closed and append-only with the usual `kCount`/`kAll…`
machinery; adding a factor is a recorded recipe (§5.1) whose omissions
fail the build at the add site — the six-step recipe's scoring-layer
cousin.

### 3.5 The scoring functions and the output set (D3)

```cpp
UtilityScore scoreObjective(const ObjectiveEntry &entry,
                            const EvaluationTerms &terms = kDefaultEvaluationTerms) noexcept;

UtilityScore scoreObjective(const ObjectiveCandidate &candidate,
                            const EvaluationTerms &terms = kDefaultEvaluationTerms) noexcept;

ObjectiveScoreSet scoreObjectiveSet(const ObjectiveCandidateSet &set,
                                    const EvaluationTerms &terms = kDefaultEvaluationTerms);
```

**Two overloads, not one function with a discriminator.** Origin is
carried by the payload type — SIM-021 D6's insight applied to the output
side: each overload sees exactly its origin's fields (a held entry has a
slot and a committed priority; a generated candidate has a rule and a
table priority; neither has the other's), and there is no origin enum to
keep in sync. The overload pair mirrors the set's two typed vectors one
for one. `noexcept` on both: pure float arithmetic, no allocation, cannot
throw.

**`ObjectiveScoreSet` mirrors the input set:**

```cpp
struct ObjectiveScoreSet {
  std::vector<UtilityScore> held;      // index-aligned with set.held
  std::vector<UtilityScore> generated; // index-aligned with set.generated
};
```

The contract: `scored.held[i]` is the score of `set.held[i]`, and
likewise for `generated` — **index-aligned, set order preserved verbatim**
(slot order for held — primary first; production order for generated).
Scores carry no payload copies (no duplication of the candidates) and no
origin field (the vector *is* the origin) — D6's rationale extended:
no not-applicable fields, no second source of truth for what an entry
is. SIM-023 zips set + scored set trivially; if it ever wants a flat
score sheet, that view is its own (and its tie-break policy's) business.
Asserted aggregate, like the set it mirrors.

**No ranking (D3).** The scored output is a mirror, not an ordering: no
sort, no comparison across entries, no tie-break rule. Reasons: (a) the
ticket's ACs ask for scores and breakdowns, not order; (b) total order
for *selection* is SIM-023's recorded responsibility — its ACs ("agents
do not oscillate between similarly scored objectives", "selection is
deterministic for the same decision context") are precisely tie-break and
hysteresis policy, and shipping a ranked view here would bake in a
tie-break the selector has not made; (c) the first-consumer rule — the
ranked view's consumer (the selector) does not exist yet. **The wording
revision this forces** is recorded: SIM-021 §3.2 and
`objective_candidates.hpp` say *"ranking is SIM-022's"*; the amendment
(§4.4) moves ranking to SIM-023's selection output in the living docs
(the header comment, `objectives.md`), and this proposal — the later
record — supersedes the earlier expectation explicitly (§5). The
historical SIM-021 proposal text is left as written, the way its §7
recorded its own implementation deviations.

**The set-level function** loops the two vectors through the matching
overload — nothing else. It allocates (vectors) and is therefore not
`noexcept` (the `collectObjectiveCandidates` posture: vector-returning,
documented, unmarked); an empty set scores to an empty scored set —
"nothing to score" is the mirror of the set's "no candidates" state, a
value, not an absence.

**What the scorers do not do**: re-check validity or status (collection
is the gate, ground rule 1), read `progress`/`source`/`startedAt`
(§3.2), consult the world (§3.6), store anything (guarantee 6), or
compare candidates with each other (D3).

### 3.6 The decision context — non-omniscience by signature (AC4, D2)

AC4: *"The evaluator does not inspect information outside the decision
context."* This proposal makes the decision context **the set plus the
caller-supplied terms** — and the guarantee is structural: **no scoring
signature takes a `WorldState`, a `CharacterId`, a `SimTimePoint`, or any
world-layer handle.** The include list (§3.1) cannot even name them. A
scorer that cannot ask the world anything cannot inspect outside the
context; there is no convention to uphold, only a signature to violate —
and violating it would not compile against the layer's headers.

This is the strongest reading of the AC available at M2, and it is the
one SIM-021's billing points at: the set is *"self-contained (no
re-querying needed to score)"* (SIM-021 §5.1). Every input the six
factors need is already in the snapshot — the explicit priorities, the
definition seeds, the type, the slot. The consequences of holding the
line are recorded as decisions, not oversights:

- **No elapsed-time factors** — the set carries no timestamp by SIM-021
  design (*"the set answers 'at this instant'"*), and a `now` parameter
  would smuggle the clock into a layer whose determinism story is
  "pure function of value inputs". Commitment is standing (§3.2), not
  duration.
- **No distance-based effort** — the agent's position is world state, not
  in the set; effort is a type-level prior until a future decision
  context carries position (the seam is §5.1's note for SIM-025).
- **No knowledge reads** — not even the agent's own: premise filtering
  was SIM-021's filter, and scoring reads its output, not its inputs.
  Urgency-from-belief-staleness and threat-aware risk are vocabulary
  SIM-040/041 must add first (§1.6).
- **No re-filtering** — an entry in the set is eligible, valid and
  premised; scoring does not second-guess the filters (ground rule 1).

The dynamic pin (§6 case 8) tests the consequence: score a collected
set, mutate the world underneath it (destroy targets, advance time,
rewrite knowledge), re-score **the same set value** — bit-identical
scores. The set is a snapshot; the snapshot does not know the world
moved.

### 3.7 Fail-closed posture (D6)

One normaliser serves every raw input (as shipped — and, per the review
rounds, every weight at the arithmetic site; the header is the source of
truth):

```cpp
constexpr float kUnitClamp(float value) noexcept {
  constexpr float kInf = std::numeric_limits<float>::infinity();
  if (value != value) return 0.0f;  // NaN fails closed (D6)
  if (value == kInf) return 0.0f;   // +inf: broken, not "maximal"
  return value < 0.0f ? 0.0f        // -inf included
       : value > 1.0f ? 1.0f
                       : value;
}
```

- **Finite in [0, 1]** → itself. **Finite outside** → clamped to the
  bound (a priority of 1.7 reads as 1.0 — "maximally important" survives;
  the exact magnitude was out-of-scale anyway). **Non-finite** (NaN or
  ±inf) → 0: the NaN self-equality test is the `kGenerationPriorityIsFinite`
  precedent; a non-finite raw contributes nothing to its factor and
  poisons nothing — `total` stays finite because every addend is.
- Where non-finite inputs can come from: `priorityDefault`/`urgencyDefault`
  are unvalidated floats on an aggregate (SIM-017 D8 declined a
  validation factory: *"a type and two floats cannot be invalid in any way
  that matters before a consumer exists"* — and named this ticket as the
  first consumer that can demand finiteness). The manager rejects
  non-finite *committed* priorities at insertion and the rule table is
  compile-checked finite, so the realistic sources are hand-built
  definitions and runtime-supplied custom terms. D6's answer to
  SIM-017's fork: **demand finite values at the scoring boundary**
  (normalise), **do not introduce validated construction** — the latter
  would ripple through every by-value holder copy (`ObjectiveEntry`,
  `ObjectiveCandidate`, `ObjectiveInstance` all hold definitions by
  value) and pre-empt SIM-018's instance-creation gate.
- The defaults are compile-guarded into [0, 1] (§3.3), so the normaliser's
  clamping path is unreachable from authored defaults — defense in depth,
  the same posture as the generation table's compile-checked priorities
  plus the manager's runtime guard.
- **Rejected alternative — a rejection channel** (a result enum carrying
  `kNonFiniteInput`): a pure scorer has nothing to reject *into* (it
  mutates no state, publishes nothing), the ACs ask for a score per
  candidate not a validity verdict, and the closed-enum precedent
  (`OrderResult`, `PathResult`) exists for operations with outcomes —
  scoring has one outcome and six accounted factors.

### 3.8 Determinism (AC3)

The evaluator is a **pure function of value inputs**: `UtilityScore`
bits are a function of (candidate bits, terms bits) alone — no RNG, no
clock, no allocation-order dependence, no iteration order (the loops run
vectors in stored order, and the stored order is the set's documented
slot/production order), no hidden mutable state (there is no state).
Same inputs → bit-identical scores, across runs, across processes.

The two float-arithmetic facts that make this a guarantee rather than a
hope, both documented at their definition sites:

1. **Enum order is the summation order.** `total` is Σ `factors[i].weighted`
   for `i` in enum order — fixed, so the result is bit-reproducible and
   the Σ == total pin is exact (§3.4, §6 case 9).
2. **Every product is a single IEEE-754 multiply** (`raw * weight`) — no
   fused, reassociated or extended-precision forms; the compiler's float
   semantics apply uniformly. (The codebase's existing determinism tests
   already rely on this for the manager's promotion order and the
   generation pipeline.)

The test pins (§6 case 8): repeat-score bit-equality; world-mutation
independence (the §3.6 pin); candidate-order independence (one
candidate's score is the same alone as inside a set — trivially true of
a pure per-candidate function, pinned anyway because SIM-023 will batch).
The house's two-world footprint pattern is available but overkill here:
there is no world to vary — the mutation pin varies it underneath a
frozen snapshot instead.

### 3.9 The attribute posture — the ticket's fifth detail

*"Avoid treating attributes as direct success probabilities; later
attribute modifiers should influence the relevant factors."* Two
commitments, both design-time, neither code-time:

1. **Factors are semantic quantities, not probabilities.** A risk raw of
   0.6 means "pursuing this type is fairly risky" — it is not "60% chance
   of failure", and nothing in the design reads it as one: no expectation
   arithmetic, no probability chain, no `1 - risk` anywhere. The breakdown
   reports contributions to a utility total, which is the unit decisions
   compare — not a likelihood. This keeps the door open for attributes to
   influence factors without ever having to explain a probability
   through them.
2. **The terms seam is the landing zone.** Attributes (SIM-030) and
   personality (SIM-031) do not exist yet (`CharacterProperties` is an
   empty struct — the SIM-010 note already points at SIM-030 for
   attributes). When they land, the recorded path is: attribute/personality
   data influences the *relevant factors'* raws — e.g. a bold character's
   effective risk raw for `kInvestigate` comes in lower — whether by
   passing per-character `EvaluationTerms` (D5's configurability, the
   cheapest path) or by a modifier step inside the scorers when the
   modifier needs more than terms can carry. Either way the factor enum,
   the breakdown and SIM-023's consumption are untouched: the ticket's
   warning is honoured by the shape shipped now, and M2 builds no
   attribute plumbing (there is none to plumb, and AC4 forbids inventing
   reads — §3.6).

### 3.10 Turn wiring (D7)

SIM-021's D1 option A posture extends unchanged: **no new phase-4 system,
no turn wiring, no `SimTask`, nothing in `turn-resolution.md`.** The
scorers ship as a library; their first consumer is SIM-023's decision
chain (sweep → collect → score → select → commit/replace), which wires
here — the first-consumer rule, the same ruling SIM-021 recorded. The
per-candidate entry points exist so the chain (and tests, and a future
editor inspector) can score without a set; the set-level entry point
exists because the chain will hold sets. No events are published — there
is nothing to record: scoring changes no state, so the diagnostics
posture (SIM-029: diff queries/events) has nothing new to diff, and the
breakdown is available on demand from the same inputs that produced it.

### 3.11 Guarantees (checkable invariants)

1. **Score range**: `total` ∈ [0, 1] for the default terms and any
   inputs — every raw is in [0, 1] (normaliser), every weight is in
   [0, 1] (terms guard), Σ weights = 1 (tolerance), so the total is a
   convex combination of [0, 1] values. For runtime-supplied terms the
   range holds when their weights sum to ≤ 1: the scorer normalises
   every weight through the same fail-closed path, so non-finite
   weights contribute nothing and out-of-range weights clamp, but the
   sum is a property of the table, not of the scorer. Pinned per §6
   case 9.
2. **Explainability**: Σ `factors[i].weighted` == `total`, bit-exact, in
   enum order — the breakdown accounts for the score completely. §6 case 9.
3. **Factor independence**: each factor's contribution depends on its own
   input only — varying one input moves exactly one `factors[i]` (and
   `total` by `weight × Δ`). §6 case 2, six pins.
4. **Purity**: scoring reads nothing but the candidate, the terms and the
   set — no signature names a world type (§3.6); the dynamic pin varies
   the world underneath a frozen set and scores move not at all. §6 case 8.
5. **Determinism**: same inputs → bit-identical `UtilityScore`. §6 case 8.
6. **Nothing is stored**: no score field in the set, the manager or the
   world; no new event; the scored set is a returned value. Structural
   (the include direction, §3.1) + the suite's no-event pins where a
   fixture runs.
7. **Order preservation**: `ObjectiveScoreSet` mirrors the input set's
   order verbatim — slot order for held, production order for generated.
   §6 case 8/10.
8. **No throwing** (per-candidate scorers `noexcept`; the set-level one
   `bad_alloc`-only, the codebase-wide vector posture); empty set → empty
   scored set; non-finite inputs normalise, never propagate. §6 case 7.
9. **The separation survives**: the candidates/manager/generation headers
   still cannot name a scoring type (one-directional include); priority
   and score vocabularies never mix (ground rule 2). Structural.
10. **The set's filters are not re-litigated**: scoring never reads
    validity, status, premise or liveness — collection's output is
    trusted input. Structural (no such input exists in the signature).

## 4. Files

### 4.1 New API surface at a glance

`include/barricade/world/objective_scoring.hpp`:

- `enum class UtilityFactor` — six factors + `kCount`; `kAllUtilityFactors`.
- `struct PerTypeTerms { float benefit, risk, effort; }`.
- `struct EvaluationTerms` — weights, per-type table, commitment values;
  `inline constexpr kDefaultEvaluationTerms`.
- `struct FactorTerm { float raw, weight, weighted; }`.
- `struct UtilityScore { float total; FactorTerm factors[kUtilityFactorCount]; }`.
- `struct ObjectiveScoreSet { std::vector<UtilityScore> held, generated; }`.
- `scoreObjective(const ObjectiveEntry&, terms = kDefaultEvaluationTerms)` — `noexcept`.
- `scoreObjective(const ObjectiveCandidate&, terms = kDefaultEvaluationTerms)` — `noexcept`.
- `scoreObjectiveSet(const ObjectiveCandidateSet&, terms = kDefaultEvaluationTerms)`.
- `constexpr kUnitClamp(float)` — the normaliser (exposed: it is the
  documented fail-closed contract and the tests pin it directly).

Static asserts (file or header level): aggregate + trivially-copyable for
`PerTypeTerms`, `EvaluationTerms`, `FactorTerm`, `UtilityScore`,
`ObjectiveScoreSet`; factor-array completeness/alignment folds; terms
range/finiteness fold; weight-sum tolerance fold.

Changed: `CMakeLists.txt` (+1 source line), `tests/CMakeLists.txt`
(+1 test line), `objective_candidates.hpp` (comment-only amend, §4.4).

### 4.2 `docs/systems/objectives.md` extension (outline)

- **New section "Scoring: the utility evaluation"** after *"Candidates:
  the evaluation set"*: the six factors and their M2 inputs (the §3.2
  table); the terms table as the single tuning point (weights, per-type
  priors, commitment values — *"tuning is a table edit"*); the
  [0, 1] scale and its establishment (the D11 billing answered); the
  breakdown as the explanation; the purity/decision-context boundary
  (AC4 structural); the attribute posture (semantic factors, terms seam
  for SIM-030/031); no-ranking (SIM-023 owns order); no storage, no
  events; the factor append recipe (§5.1).
- **"What is deliberately absent"** — update: scoring now exists; still
  absent: ranking/selection/hysteresis (SIM-023), the per-tick decision
  chain (SIM-023 wires it), attribute modifiers (SIM-030/031), threat-
  aware risk (SIM-040/041), distance-based effort, progress-aware
  scoring.
- **Determinism** paragraph — extend: scoring is pure float arithmetic;
  enum order is the summation order; same inputs → bit-identical scores.
- **Boundaries** — new bullets: *Scoring vs selection* (scores and
  breakdowns here; order, tie-breaks, hysteresis and switching are
  SIM-023's) and *Committed priority vs score* (the manager's number is
  input, never output — SIM-019 D3's posture, now with both sides real);
  update the *Candidates vs scoring* bullet's forward references.
- **References** — the SIM-022 proposal, #22, the header, the test.
- The *"scoring weights (SIM-022)"* policy-key billing (line ~66) stays
  true — the per-type table realises it.

### 4.3 `CONTEXT.md`

Extend the **Objective** term's last sentence (the evaluation-set clause)
with the scoring half — eligible candidates are *scored* into explainable
utility values (weights from one central terms table; scores stored
nowhere; nothing decided) — or add a short **Utility score** term under
Objectives with its own *Avoid* list (*rating, value, importance* —
"importance" is committed priority's word, and the two must not blur).
The term lands whichever form keeps the Objective clause readable; the
proposal leaves the choice to implementation review.

### 4.4 The wording amend (comment-only)

`objective_candidates.hpp` lines 105–106 say the set is *"Not a ranking
(order is slot/production order — ranking is SIM-022's)"*. With D3
recorded, ranking is not SIM-022's: amend to attribute ranking with
SIM-023's selection output (*"ranking and selection are SIM-023's"*),
comment-only, no API or behaviour change. `objectives.md`'s parallel
passages are updated under §4.2. The SIM-021 proposal's historical text
(*"the set reports, it never ranks (ranking is SIM-022's)"*, §3.2) is
left as written — this proposal supersedes it explicitly, the way the
SIM-021 proposal superseded earlier expectations and recorded it in §7.

## 5. Resolved questions

- **Why free functions, not a `UtilityEvaluator` class (D1)?** The
  stateless-layer house pattern (§3.1); the configuration is a value
  parameter, which is strictly more flexible than a class member (per-call
  terms) and holds no state to guard. SIM-021 D5 set the precedent with
  the issue's nominal type kept as concept name. The alternative — a
  class wrapping terms — would be the codebase's first class-wrapped
  free-function layer and buys no encapsulation (the terms are public
  data either way).
- **Why pure over the set + terms, with no world access (D2)?** AC4 made
  structural (§3.6) is the strongest guarantee available and the one
  SIM-021's self-contained billing points at. The world-aware alternative
  `(world, agent, set)` would enable distance-based effort and
  elapsed-time factors today — at the cost of a clock parameter (the set
  deliberately carries no time), a re-opened non-omniscience question
  (whose knowledge? the agent's own only — already the collection
  boundary), and determinism tests that vary a world instead of comparing
  value inputs. The deferred inputs are recorded with their seams (§5.1)
  so their arrival is a decision, not a discovery.
- **Why read `urgencyDefault` but not `priorityDefault`?** They are
  different cases. Urgency has **no other channel** — no clock, no
  knowledge facts, no need simulation — so the seed is its only possible
  M2 input, and SIM-017 billed it *"for SIM-022 scoring"* precisely.
  Priority has an **authoritative explicit channel**: the committed number
  (manager-required, SIM-019 D3) and the rule-table number (generation's
  D11) — both already visible in the set, both billed by SIM-021 §5.1.
  Reading the seed *in addition* would double-count every candidate whose
  author ever sets it (today both are 0.0f, so the departure is
  behaviour-neutral — which is exactly when to make structural decisions).
  SIM-018 §5.1 suggested reading both; this proposal declines the
  priorityDefault half, records why here, and the header's seed docs stay
  accurate (*"seed priority for SIM-022 scoring"* remains true as the
  documented-but-unread seed — the first-consumer rule says the consumer
  decides, and this is the decision). If a future ticket needs a type-level
  priority prior *distinct from* the committed number, the per-type terms
  table is where it lands (a `priority` column), not a re-read of the seed.
- **Why clamp to [0, 1] rather than normalise set-relatively or leave
  priorities unbounded?** (a) Per-candidate independence: set-relative
  normalisation would make one candidate's score depend on who else is in
  the set — AC2's "factors can be tested independently" and the
  determinism story both want the candidate to be the whole story. (b)
  Explainability: a [0, 1] total is a convex combination of [0, 1]
  factors (guarantee 1) — "0.62 of a maximum" reads; an unbounded weighted
  sum does not. (c) The scale question is *this ticket's billing*: SIM-020
  D11 said the scale is established when SIM-022/028 land, and the rule
  table's 0.5f placeholder was authored inside [0, 1] in anticipation.
  The accepted loss — out-of-range magnitudes collapse to the bound — is
  documented and unreachable from M2 authors (one rule at 0.5f; player
  priorities are SIM-028's to author into the scale).
- **Why per-type tables instead of one constant per factor?** The
  policy-key billing (`objectives.md`: `ObjectiveType` is what scoring
  weights are looked up by) and the factors' semantics: benefit/risk/
  effort are *about the kind of goal* — one number for "risk" across all
  five types would make the factor a constant, and the breakdown a
  formality. Five types × three columns is small, the completeness
  assert makes drift impossible, and `objective.hpp`'s first-consumer
  note (*"per-type default values … are indexed tables added then"*)
  billed exactly this shape.
- **Why mirror the set's shape in the output, not a flat scored vector
  with an origin tag?** SIM-021 D6's rationale extends: origin by vector
  means no origin enum to keep in sync and no not-applicable fields; no
  payload copies means no duplication of the candidates and no drift
  between what was scored and what the set holds. A flat `ScoredCandidate`
  carrying the candidate by value would either unify the payloads (the
  D6-rejected struct) or carry a variant (same problem, one level down).
  SIM-023's "one score sheet" view is a zip away and its own policy's
  business.
- **Why no ranking (D3)?** §3.5: the ACs ask for scores and breakdowns;
  ordering for *selection* is SIM-023's recorded responsibility (its ACs
  are tie-break and hysteresis policy); the first-consumer rule withholds
  machinery whose consumer does not exist; and a shipped tie-break would
  pre-empt the selector's one genuinely open design question. The
  "ranking is SIM-022's" wordings are amended in the living docs (§4.4)
  — recorded here so the revision is a decision, not a drift.
- **Why are `source` and `progress` not inputs?** `source`: player intent
  has an explicit channel — SIM-028 passes an explicit priority at order
  commit (SIM-019 §5.1), which the priority factor reads; scoring source
  too would double-count and pre-empt SIM-028's priority policy (§3.2).
  `progress`: SIM-018 §5.1 left commitment-to-progress scoring to this
  ticket's decision — the decision is *not now*: no factor is billed for
  it by the ticket's list, its first writer is the executor (SIM-026/027,
  D8), and a near-completion bias is future tuning through the same
  factor machinery (the append recipe, §5.1). Both fields stay
  inspectable, as SIM-018 billed them.
- **Why zero-contribution normalisation instead of a rejection channel
  (D6)?** §3.7: a pure scorer has no outcome to reject *into*; the
  closed-result-enum precedent exists for operations with state effects;
  the ACs ask for a score per candidate; and SIM-017 D8's first-consumer
  fork is exercised at its cheaper branch — demand finiteness at the
  boundary. Validated construction for `ObjectiveDefinition` is declined
  for blast radius (every by-value holder copy) and because SIM-018's
  instance-creation gate is the codebase's established validation point.
- **Why a weighted sum?** The ticket's own frame ("consistent,
  inspectable factors", "breakdown of contributing factors") describes a
  weighted sum; it is explainable arithmetic (the breakdown *is* the
  explanation), deterministic by construction (§3.8), and tunable through
  one table. Alternatives — multiplicative interactions (risk gates
  benefit), utility curves (diminishing returns), learned weights — have
  no consumer at M2 and would make the breakdown a narrative instead of
  an accounting; if SIM-023+ ever needs them, the factor slots and terms
  seam survive the change (the scorers are the replaceable part).
- **Why no events?** Scoring changes nothing (guarantee 6); the
  diagnostics posture (SIM-029: diff queries/events) has nothing new to
  diff, and the breakdown is reproducible on demand from the inputs that
  produced it. An event per score would be a catalog entry for a
  computation — the exact anti-pattern SIM-019 §3.7's "no events for slot
  movement" ruling names.
- **Why is the weight-sum guard a tolerance and not exact equality?**
  Decimal-authored weights (0.30, 0.15, …) are not exact binary floats;
  their constexpr sum need not be bit-1.0. The tolerance (1e-5) is
  documented as the determinism-relevant fact: the *authored default's
  actual sum* is pinned in §6 (whatever it evaluates to, it is pinned),
  and custom terms are the caller's responsibility with the normaliser as
  net. An exact-sum design would force binary-friendly weights (0.25,
  0.125, …) — tuning-hostile for no guarantee gain.

### 5.1 Notes for downstream tickets

- **SIM-023 (selection)**: the scores are your input — `ObjectiveScoreSet`
  mirrors the set index-for-index, so the chain holds set + scored set and
  zips. **Ordering, tie-breaks and hysteresis are yours** (D3): no rank
  ships, and the commitment factor is a *scoring-side bias* (standing,
  §3.2), not your switching threshold — do not conflate them. Converting a
  decision into an explicit priority at insertion is yours (SIM-019 D3:
  *"if SIM-023 commits a candidate, it converts the decision into an
  explicit priority at insertion"*), and the same-type-at-commit policy
  is yours (SIM-021 §5.1). The decision-chain wiring (sweep → collect →
  score → select → commit/replace, including the world-wide sweep walk
  and the D1-A resolution) lands here; the scorers and the set are shipped
  and tested for it. A flat score-sheet view, if you want one, is yours to
  build from the two vectors.
- **SIM-028 (integration)**: player orders pass an explicit priority —
  **the [0, 1] scale this ticket establishes is the scale to author into**
  (clamped beyond the bounds, §3.2); `kGenerationRules`' 0.5f placeholder
  sits inside it. The D11 note's "scale established when SIM-022/028 land"
  is half-answered here; value retuning (rule table and order priorities
  together) is a table edit, jointly billed to this ticket and yours.
  `source` is not scored (§3.2) — if committed player wants under-serve
  against generated ones in integration, the fix is the priority channel
  or a terms edit, not a source bias.
- **SIM-029 (diagnostics)**: `UtilityScore` + `FactorTerm` is the
  explainability record — *"why this score"* is the breakdown plus the
  terms plus the candidate, all values, no hidden state; `scoreObjectiveSet`
  is callable on demand for an inspector. No events were added; the
  diff-queries/events posture holds. If a decision-log ever wants scores
  *persisted*, that is a new surface's design (nothing stores them today,
  by guarantee 6) — the value shape is ready for it.
- **SIM-025/026/027 (plan/execute)**: the effort factor is a type-level
  prior today because the agent's position is not in the decision context
  (D2/§3.6); when planning fidelity or distance matters, the seam is a
  richer decision context (a position-carrying input) or a terms
  refinement — the factor slot (`kTimeEffort`) and the breakdown survive
  it. `progress` stays executor-written; commitment-to-progress scoring,
  if ever wanted, is a new factor via the append recipe.
- **SIM-030/031 (attributes/personality)**: the terms seam is yours —
  attribute modifiers should influence the relevant factors (the ticket's
  fifth detail, honoured as a forward contract, §3.9): per-character
  `EvaluationTerms` is the cheapest path; factors stay semantic, never
  probabilities. The append recipe below is how a new *factor* lands if
  the model ever needs one.
- **SIM-040/041 (threat perception/knowledge)**: `kRisk` is the factor
  slot threat knowledge feeds — the factor interface (a normalised raw in
  [0, 1]) does not change; what feeds it does (threat facts in the
  knowledge vocabulary, then a premise-like or set-enriching read —
  SIM-040/041's design). The per-type risk prior is the fallback for
  agents who know no threats.
- **Editor**: `scoreObjectiveSet` is callable for a future inspector with
  caller-supplied terms (D5's configurability); no events added;
  `TurnEventCollector` unchanged (SIM-019 §1.5's scope ruling stands).
- **The factor append recipe** (the generation recipe's cousin): one
  `UtilityFactor` value (before `kCount`), one `kAllUtilityFactors` entry,
  one weight entry in the terms (Σ stays 1 within tolerance), per-type
  table columns if the new factor is per-type, and the independence +
  explainability test pins updated. The completeness/alignment/range folds
  (§3.3/§3.4) fail the build at the add site for every omission — the
  `kGenerationRules` recipe's guarantee, one layer up.

## 6. Verification

Test suite `tests/test_objective_scoring.cpp`, tag `[scoring]`, registered
in `tests/CMakeLists.txt` after `test_objective_candidates.cpp`. The
suite is **world-free at its core**: the scorers are pure functions over
aggregates (`ObjectiveEntry`, `ObjectiveCandidate`, `ObjectiveCandidateSet`
are all value types with literal-constructible fields), so most cases
construct candidates directly — no fixture, no world, no resolve. One
integration section reuses the SIM-020/021 fixture recipe (two rooms +
door, alpha/beta/gamma, `fillWithPlayerStays` + `generateAndResolve` to
produce held + generated entries through the real pipeline).

File-level `static_assert`s: aggregate + trivially-copyable for every new
value type; the terms guards re-checked against `kDefaultEvaluationTerms`
at test time (the folds live in the header; the suite pins the authored
default's actual values and weight sum).

Planned cases (numbering feeds the §7 record at implementation):

1. **Terms structural** — `kDefaultEvaluationTerms`: array sizes match
   the enums, every value in [0, 1] and finite, the authored weights'
   actual sum (pinned to its evaluated value, per §5's tolerance
   decision), `kAllUtilityFactors` order alignment.
2. **Factor independence (AC2)** — six sections, one per factor: vary
   exactly that factor's input (priority, seed, per-type column, slot)
   and assert the breakdown moves exactly there — the factor's `weighted`
   changes by weight × Δ, the other five `FactorTerm`s are bit-identical,
   `total` moves by exactly the same Δ.
3. **Priority normalisation** — 0.0/0.5/1.0 boundaries pass through;
   negative → 0; > 1 → 1; held reads `entry.priority`, generated reads
   `candidate.priority`; the rule table's 0.5f scores mid-scale.
4. **Urgency seed** — zero seed → zero contribution (today's honest
   state, pinned); non-zero seed → weight × seed; out-of-range seed
   clamped; both origins read `definition.urgencyDefault`.
5. **Per-type tables** — each of the five types' benefit/risk/effort
   comes from its row (a constructed candidate per type); one type's row
   edit (custom terms) moves only that type.
6. **Commitment** — primary > secondary > unheld with the default values;
   a held-primary generated-lookalike scores above an otherwise-identical
   unheld candidate; custom commitment terms reorder as authored.
7. **Fail-closed (D6)** — NaN/±inf priority, seed and per-type values
   (custom terms) → that factor contributes 0, other factors unaffected,
   `total` finite; `kUnitClamp` pinned directly on the boundary set
   (NaN, ±inf, ±0.0, 0, 1, out-of-range); an empty set scores to an empty
   scored set.
8. **Determinism (AC3) + purity (AC4)** — repeat scoring bit-identical;
   `scoreObjectiveSet` on the same set twice bit-identical; candidate-order
   independence (score alone vs. in-set); **the world-mutation pin**:
   collect a real set (fixture), score it, then destroy targets, advance
   time and rewrite knowledge in the world, re-score the *same set value*
   → bit-identical; mirror alignment and set-order preservation (index i
   ↔ index i, slot/production order verbatim).
9. **Explainability (AC1)** — for constructed candidates across the type
   and standing matrix: Σ `factors[i].weighted` == `total` bit-exact
   (enum order), each `weighted` == `raw × weight`, `total` ∈ [0, 1]
   (guarantee 1), and the breakdown reproduces by hand arithmetic from
   candidate + terms (the "explainable" claim, as a test).
10. **Integration** — fixture: fill the slots, generate, collect, score:
    held + generated entries all scored, mirrors aligned, no events
    published by any step (the recorder is clear after resolve — scoring
    adds nothing to deliver), sweep-then-collect-then-score chain runs
    clean (the SIM-023 shape, one level down).

Gates, as every recent ticket: debug full suite + ASan/UBSan full suite,
zero warnings (`-Wall -Wextra`), build exit codes checked explicitly
before any test run (the stale-binary lesson). Baseline before this
ticket: 287 cases / 256,174 assertions; the suite adds ~10 cases.

## 7. Implementation record

Shipped as designed (§1–§6), with implementation-level deviations
recorded in §7.2 and the two review-round outcomes in §7.3.

**Scope-ruling carry-forward (for the issue annotation)**: scoring is a
**library** and is **not wired** — under D7 there is no per-tick run; the
decision chain (collect → score → select) wires at SIM-023, the chain's
first consumer. The evaluator reads nothing outside the decision context
(AC4) — structurally: no signature takes a world, an agent or a clock,
and the include list is the candidates header plus std only. The [0, 1]
scale is established (SIM-020 D11's note): the rule table's 0.5f
placeholder sits mid-scale untouched, and SIM-028 has a documented range
to author player priorities into.

### 7.1 Files

| File | Role |
|---|---|
| `include/barricade/world/objective_scoring.hpp` | Vocabulary + entry points: `UtilityFactor` (six values + `kCount`, generative order asserts), `PerTypeTerms` / `EvaluationTerms` / `kDefaultEvaluationTerms` with three compile guards (range fold, weight-sum 1e-5 tolerance, strict positivity — the last added at review, §7.2 item 4), `kUnitClamp`, `FactorTerm` / `UtilityScore` / `ObjectiveScoreSet`, `scoreObjective` × 2 overloads + `scoreObjectiveSet`. Full `\file` Doxygen. |
| `src/world/objective_scoring.cpp` | Two thin overloads (each origin resolves its own commitment input) + the shared `scoreFromFactors` (deduced-size `raws` array + size static_assert; weights through the normaliser; enum-order summation) + `perTypeTermsFor`'s index guard + `scoreObjectiveSet`'s mirror. |
| `tests/test_objective_scoring.cpp` | 10 cases / tag `[scoring]` — world-free core (aggregates from literals) + the `ScoringWorld` fixture port for the two integration cases. |
| `CMakeLists.txt`, `tests/CMakeLists.txt` | One line each, after the SIM-021 entries. |
| `include/barricade/world/objective_candidates.hpp` | Comment-only amend (§4.4): ranking and selection attributed to SIM-023. |
| `docs/systems/objectives.md` | New "Scoring: the utility evaluation" section (factor table, terms, append-a-factor recipe, breakdown, what scoring is not, attribute posture, wiring status); "What is deliberately absent", Determinism and Boundaries updated (Storage-vs-scoring rewritten, new Scoring-vs-selection bullet, Candidates-vs-scoring updated); References. |
| `CONTEXT.md` | Objective term extended + new **Utility score** term. |

### 7.2 Deviations from the proposal text

1. **`ObjectiveScoreSet` is aggregate-only, not trivially copyable.**
   §4.1 grouped it with the "aggregate + trivially-copyable" types; a
   type holding `std::vector`s cannot be trivially copyable. The
   static_asserts reflect this: `ObjectiveScoreSet` asserts aggregate
   only; `UtilityScore` / `FactorTerm` / `EvaluationTerms` /
   `PerTypeTerms` assert both.
2. **`kUnitClamp` maps `+inf` → 0, not → 1.** §3.7's original sketch
   clamped `+inf` to 1.0 via the `> 1.0` branch, while the prose beside
   it says non-finite → 0. The shipped code follows the prose — fail
   closed: a broken priority is not "maximally important" — and §3.7's
   snippet was updated at the bug-hunt round to the shipped form. The
   header is the source of truth.
3. **Weights pass through the normaliser at the arithmetic site**
   (bug-hunt REAL BUG 1). §3.7's net covered the raw channels only; a
   hand-built terms with non-finite weights could poison a total (the
   sharpest falsifier: a NaN raw × an inf weight — 0.0 × inf = NaN —
   escaped as a NaN total). `scoreFromFactors` now normalises every
   weight through `kUnitClamp`; the breakdown reports the effective
   weight, so the explainability arithmetic (raw × weight == weighted)
   stays exact; the doc claims are now true unconditionally. Pinned in
   case 7's new section.
4. **Two compile guards added at review** (review MAJOR-1): aggregate-init
   omission of a weight entry silently value-initialises to 0.0f and
   passes both the range guard (0.0f is in range) and the sum guard
   (1.0 + 0.0 = 1.0). Fixed with a `kUtilityWeightsPositive` fold +
   static_assert (zeroing a factor's default weight is now a
   build-forced, deliberate act) and a deduced-size `raws` array with a
   local size static_assert — the `kGenerationRules` precedent applied
   to the arithmetic site, closing the same silent-init class there.
   Both verified by probe on a mutated copy: adding a factor and
   omitting its weight/raw fails the build with the new assert messages.
5. **§3.11 guarantee 1 rescoped**: `total` ∈ [0, 1] requires the Σ = 1
   premise (compile-checked for the default table); in-range weights
   alone bound the total by their sum. The header's `\file` claim,
   objectives.md and this proposal's guarantee were aligned.
6. **Case 3's "the rule table's 0.5f scores mid-scale" pin** landed in
   case 10 (from the real pipeline: generated priority raw == 0.5f)
   rather than as a case-3 pin — same coverage, different numbering.
7. **`-0.0` pass-through pinned** (review NIT-2 / bug-hunt FRAGILITY 1):
   `kUnitClamp(-0.0f)` returns `-0.0f` — finite and in range, unchanged
   per the documented contract; the bitsEqual pin has teeth on the sign.
   Decision: pass-through, not normalisation, recorded in the pin's
   comment.
8. **The factor-append recipe gained the raws step**: §5.1's recipe
   omitted the `scoreFromFactors` raws entry a new factor needs;
   objectives.md's new "Appending a factor" subsection records all six
   steps including it.

### 7.3 Review and bug-hunt rounds

**Code review** (reviewer-022; read-only; rebuilt and reran both gates,
forced rebuild of the three new TUs, probe-verified the guard gaps):
verdict **approve-with-minor-fixes**. MAJOR-1 (the weight-omission
guard gap) → fixed per §7.2 item 4, probe-verified. NIT-1 (recipe
missing from objectives.md) → added. NIT-2 (the ±0.0 pin) → added. NIT-3
(Tests reference line) → added. NIT-4 (this record) → §7. Verified
correct: D1–D7 conformance; the AC mapping (AC1 ← case 9's hand
arithmetic + case 10; AC2 ← case 2's six independence pins + case 5's
row isolation; AC3 ← case 8's repeat + world-mutation pins; AC4 ← the
structural signatures + case 8's dynamic pin); D4's values bit-exact;
the mirror contract; house style (no trailing newlines, zero runtime
asserts in src/include, Doxygen completeness); float hygiene. No repo
file was modified.

**Bug hunt** (bugger-022; nine probes + a guard-mutation script + a
two-TU ODR check, all under /tmp): verdict **no arithmetic, indexing,
mirroring or determinism bug found** — 2 REAL BUGs (both contract-level:
the weight channel's hole and the stale §3.7 snippet) + 3 FRAGILITYs.
REAL BUG 1 → fixed per §7.2 item 3. REAL BUG 2 → §3.7's snippet updated
to the shipped form. FRAGILITY 1 (-0.0 pin) → already landed in the
review round. FRAGILITY 2 (the mutation pin could not fail on a vacuous
mutation) → strengthened: case 8 now asserts that re-collecting after
the mutation returns a DIFFERENT set (3+1 → 3+0 — beta's position belief
ages past the staleness horizon, so the remainWithGroup premise stops
holding), making the mutation's observability an asserted fact.
FRAGILITY 3 (missing `<utility>` / `<iterator>` includes) → added. The
16-item "not a bug" coverage record stands: ±inf → 0 on all six raw
channels; subnormal and nextafter boundary pass-through; garbage
type/slot enumerators fail closed, ASan/UBSan-clean; the weight sum's
actual value 1.00000011921 (0x3f800001, 1 ulp above 1.0f, within the
documented tolerance); max reachable total under default terms
0.830000103; determinism md5-identical across separate processes and
-O0/-O2/-O3/-O3 `-march=native -ffp-contract=fast`; mirror copy
independence; guard reachability; ODR single-entity.

### 7.4 Gates

Final: **297 cases / 256,953 assertions**, debug and ASan/UBSan both
green, zero warnings, build exit codes checked explicitly before every
test run. Baseline before this ticket: 287 cases / 256,174 assertions →
**+10 cases / +779 assertions** (the `[scoring]` suite: 10 cases).