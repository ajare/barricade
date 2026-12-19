# Implementation Proposal — SIM-037: Implement psychological decision modifiers

| | |
|---|---|
| **Ticket** | [#37 — SIM-037](https://github.com/ajare/barricade/issues/37) |
| **Milestone** | M3 — Character attributes and psychology |
| **Status** | Proposed — draft, not implemented. |
| **Depends on** | SIM-033 (#33, fear ✅), SIM-034 (#34, group fear ✅), SIM-035 (#35, relationships ✅), SIM-023 (#23, decision selection ✅), SIM-032 (#32, physical condition ✅) — the ticket's whole blocked-by list, all satisfied. Inherited seams this design consumes: SIM-022's `EvaluationContext` (SIM-033's seam ✅, extended SIM-036 ✅), SIM-029's diagnostics store ✅, SIM-036's chain-tier resolution ✅. |
| **Blocks** | SIM-038 (#38, character differentiation test scenarios) and SIM-049 (#49, cooperation) list this ticket as a dependency. Coordinates with SIM-069 (#72, condition-driven objective selection — see Q1). |

## 0. At a glance

The whole ticket in seven lines:

1. **The decision context completes** — `EvaluationContext` gains the two
   missing fields additively with neutral defaults: `personality`
   (`PersonalityDefinition`, resolved through `findPersonalityDefinition`)
   and `condition` (`PhysicalCondition`, resolved through
   `findPhysicalCondition`). Fear and attributes already ride the seam
   (SIM-033/036); `towardTarget` already rides per candidate (SIM-036,
   owner ruling 13). After this ticket the scorer's input set is complete:
   fear, attributes, personality, relationships and condition — nothing
   else is owed to the choosing path.
2. **The risk factor gains two personality modulations** — signed
   multipliers from risk preference and caution, composed in a pinned
   order (fear → bravery → risk preference → caution → clamp). Caution is
   the restraint mechanism the AC's "tolerate greater risk **without
   becoming reckless**" requires (personality.md's billing), and it is
   structurally independent of bravery — the four-quadrant table there
   (disciplined guide / hothead / anxious homebody / panicking hothead)
   becomes expressible end-to-end.
3. **The relationship seam stops being score-inert** — `towardTarget`
   modulates the benefit raw through one pure helper: friendship, trust,
   loyalty and dependency raise the pull of goals whose target is an agent
   the agent is attached to; hostility lowers it. Because an absent pair
   *is* neutral, the modulation is automatically inert for non-agent
   targets — no target-type detection in the scorer, the purity boundary
   untouched. This is the first context input that varies *across* a
   candidate set, so it gets real ranking room (objectives.md's billing).
   Scores shift; selection is never forced — "social context without
   guaranteed compliance".
4. **Sociability gets its first consumer** — a signed multiplier on the
   benefit raw of the `kSocialObjectiveTypes` table's types, beside the
   leadership multiplier (capacity vs. disposition — two axes, two
   sites, no conflation).
5. **Condition enters the effort factor** — a strain helper over health
   and fatigue raises the effort raw of exerting objective types for a
   degraded body (a new completeness-asserted `kExertingObjectiveTypes`
   table declares the types). Feasibility itself is already shipped
   (SIM-032's planner/executor gate — untouched and regression-pinned);
   this adds the preference half. **Coordinates with SIM-069 (#72)**:
   #72's body hands the seam to whichever ticket lands first (Q1).
6. **Diagnostics record the context** — SIM-033's Q6 billing closes: the
   `kSelection` pipeline record gains the resolved agent-level context and
   a per-evaluated-entry `towardTargets` vector (index-aligned with
   `evaluated` and `scores`), so a trace can answer "why was risk damped?"
   and "why did this goal score higher?" from the store alone. Write-only
   posture unchanged.
7. **The contact map is the scope** (§3) — psychology reaches the choice
   of a personal objective through scoring alone: generation stays
   belief-driven and invariant, the selector stays input-blind, GOAP and
   execution keep their shipped condition gate. The agent's state moves
   what it chooses, with no direct contact anywhere else.

The diff touches four shipped headers/sources plus one new test file, and
changes **no** signature any system calls (the context parameter is
already defaulted), **no** event, **no** turn phase, **no** canonical
system count, and **no** selector API (the selector stays input-blind).

## 1. Scope

The ticket's purpose, verbatim:

> Integrate emotional, social and physical state into decisions.

Its implementation details, verbatim:

> - Add fear, relevant personality tendencies, relationships and physical condition to the decision context.
> - Define how fear changes risk evaluation and willingness to pursue objectives.
> - Allow social context to affect decisions without guaranteeing compliance.
> - Ensure physical limitations influence plan feasibility.
> - Record the relevant factors in decision diagnostics.

Acceptance criteria, verbatim:

> - Frightened characters can become reluctant to pursue dangerous objectives.
> - Brave characters tolerate greater risk without becoming reckless.
> - Personality and relationships influence decisions in distinguishable ways.
> - Physical limitations are respected.
> - Behaviour remains explainable.

### 1.1 Terminology used in this proposal

- **The seam** — `EvaluationContext` (`objective_scoring.hpp`): the
  caller-supplied agent-state value the pure scorer sees. Shipped by
  SIM-033 (fear), extended by SIM-036 (attributes, `towardTarget`); this
  ticket completes it. The scorer stays pure — no `WorldState`, no agent,
  no clock in any signature (SIM-022 §3.6's structural boundary).
- **The chain tier** — `runDecisionSelectionTraced`
  (`objective_selection.cpp`): the one place that resolves agent state
  from the world and supplies the context; resolution is fail-closed to
  each field's neutral value (the SIM-036 precedent).
- **Signed work** — a signed scale (−1…+1 via `tendencyFraction`) whose
  sign carries direction, not quality (SIM-031 D3): risk-seeking raises
  the risk pull, caution lowers it; neither pole is "better".
- **Neutral preservation** — every new multiplier is exactly `× 1.0f` at
  the neutral input (tendency 0, healthy condition, neutral relationship),
  bit-for-bit, so pre-SIM-037 behaviour is the neutral case rather than a
  special case (the SIM-033/036 discipline).
- **Score-inert → operative** — SIM-036 passed `towardTarget` into the
  choosing path pinned inert; this ticket writes the arithmetic the pin
  reserved room for. The pin's mirror (T9/T12 of
  `test_attribute_modifiers.cpp`) inverts: inertness becomes a
  neutral-preservation pin.

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Fear in the decision context | Shipped (SIM-033): `fearFraction` → risk damping at one arithmetic site. |
| Relevant personality tendencies in the context | D1: `personality` field; D2/D3: risk preference + caution on risk, sociability on social benefit. Emotional stability stays SIM-033's (its billing is spent there — recorded, not overlooked). |
| Relationships in the context | D1/D3: `towardTarget` (shipped seam) becomes operative through `relationshipAffinityPull`. |
| Physical condition in the context | D1/D4: `condition` field → effort strain on exerting types. |
| Fear changes risk evaluation and willingness | Shipped damping (SIM-033) + D2's personality composition; willingness emerges as the relative shift across candidates (Q4 records why no new fear site). |
| Social context without guaranteed compliance | D3: scores shift; the selector stays input-blind, hysteresis unchanged, nothing forces or removes a goal (the evaluative-not-directive posture). |
| Physical limitations influence plan feasibility | Feasibility shipped (SIM-032: planner gate + executor gate — regression-pinned in T9); D4 adds the preference half. |
| Record the factors in decision diagnostics | D6: context snapshot + per-candidate relationship vector in the `kSelection` record (SIM-033 Q6's billing). |

### 1.3 What the shipped seams already settled (inherited rulings)

1. **The scorer is pure; the context is its boundary** (SIM-021 §5.1,
   SIM-022 AC4): context fields are values the caller supplies; the
   chain tier resolves the world side. This ticket adds fields, never a
   world handle into the scorer.
2. **Neutral defaults reproduce pre-extension scores bit-identically**
   (SIM-033 D8, SIM-036): every field's default is the neutral case;
   `× 1.0f` is exact. Every existing test with neutral definitions stays
   green unmodified.
3. **Per-agent constants are decision-inert; per-candidate values are
   not** (SIM-033 §3.5, objectives.md): a modulation constant across a
   candidate set moves no pairwise difference. Fear rides risk (relative
   across types); `towardTarget` varies across candidates — the first
   input with real ranking room.
4. **Risk reads as appetite under the positive-contribution arithmetic**
   (SIM-033 Q2, SIM-036 D3): a higher risk raw *raises* the total, so
   damping the risk raw lowers the pull toward risk-attractive goals. If
   review rules repulsion semantics, the single-site flip note applies to
   every risk-side modulation at once (Q3).
5. **Scores never become priorities; the store is write-only** (SIM-019
   D3, SIM-029 D7/D9): no write-back, no reader of the store in the
   pipeline.
6. **The selector is input-blind** (CONTEXT.md: *"a score weighs, a
   decision chooses"*): `selectObjective`'s signature does not grow;
   agent-dependent selection terms would fracture `kDefaultSelectionTerms`'
   global tuning (D7 records the switchMargin consideration and its
   rejection).
7. **First-consumer rule** (SIM-017, SIM-021 D7): no wiring ahead of a
   consuming ticket — this ticket *is* the consuming ticket for
   personality, relationship arithmetic and condition-in-decisions; it
   wires nothing beyond them.

## 2. Current state (verified against the tree)

| Surface | State |
|---|---|
| `EvaluationContext` | `fearFraction`, `attributes` (SIM-036), `towardTarget` (SIM-036, score-inert). Trivially copyable, aggregate, compile-asserted. |
| Scorer arithmetic (`scoreFromFactors`) | risk = `clamp(clamp(row.risk) × fearMod × braveryMod)`; benefit = social types × leadership mod. Order pinned fear → bravery → clamp. |
| Chain tier | Resolves `fearFraction`, `findAttributeSet`, per-candidate `relationshipTowardTarget` (an `EntityTarget`'s agent through `findRelationship`, neutral otherwise). |
| Personality resolution | `findPersonalityDefinition(world, EntityId)` ships (SIM-031) — the single access path; **no consumer yet**. |
| Condition in decisions | `findPhysicalCondition` + `conditionPermitsAction` gate the planner's expansions and the executor's step starts (SIM-032); **no scoring or context contact yet**. |
| Relationships | Data model + queries shipped (SIM-035); **no arithmetic reads them yet** (SIM-036 ruling 13's reservation). |
| Diagnostics | `kSelection` records collection, scores with breakdowns, suppressions, decision, commit — **not the context** (SIM-033 D13 deferred it here). |
| Tests pinning the future | `test_attribute_modifiers.cpp` T9/T12 pin `towardTarget` inertness (the reservation this ticket discharges); `test_psychology.cpp` pins fear-only chain behaviour (neutral-preserving premise stays true). |

M3 status: SIM-030…SIM-036 closed; #37's five blockers all closed; #37
blocks #38 (differentiation scenarios) and #49 (cooperation). SIM-069
(#72) is open, blocked only by #32, and coordinates with this ticket (Q1).

## 3. Pipeline contact — where the psychological state reaches

The ticket's central requirement — that an agent takes its current
psychological state into account **when choosing a personal objective** —
is satisfied at exactly one arithmetic contact point (scoring), and the
influence propagates to the chosen objective necessarily: choosing *is*
score, then compare, then pick. The stage map over the nine canonical
systems and the decision sub-pipeline (shipped = already live; this
ticket = added here):

| Turn stage | Psychological contact | Mechanism |
|---|---|---|
| Movement / action execution | condition only (shipped) | the executor's `actionPossibleNow` gate at step start (SIM-032). Fear, personality and relationships never gate a step or a plan (SIM-033 guarantee 5). |
| Perception / knowledge | none | belief formation untouched; the producer side — threat classification feeding `accumulateFear` — is reserved for SIM-039/040. |
| `updateFear` / `updateGroupFear` | producers (shipped) | set up `fearFraction` before every consumer in the turn; write the fear component only — never an objective or a plan. |
| Objective generation | **none — invariant** | belief-driven (SIM-020 D5): psychology affects *choice*, never *proposal*. Pinned boundary (SIM-033/036). |
| Collection | none | eligibility/validity/premise filters; belief gates what is considered. |
| **Scoring** | **all of it** | the one arithmetic contact: context → factor-raw modulation. Shipped: fear damping, bravery/leadership (SIM-033/036); this ticket adds personality, relationships, condition (D2–D4). |
| Selection | indirectly | input-blind API — sees scores only ("a score weighs, a decision chooses"); hysteresis/margin unchanged (D7). |
| GOAP planning / reconciliation | condition gate only (shipped) | the planner consults `conditionPermitsAction` per expansion (SIM-032); this ticket adds **no** planner contact. |
| Diagnostics | recording (this ticket) | the `kSelection` record carries the resolved context and the per-candidate relationships (D6); write-only. |

### Own state at evaluation, belief at proposal

The purity boundary invites the question: how does an agent take its state
into account without omniscience? The answer is the split between the two
channels. **Belief** gates what is *proposed and considered* — collection
reads the `KnowledgeBase`, the non-omniscience channel, untouched here.
**Psychological state** is the agent's *own* condition applied at
evaluation: the context is resolved from components and definitions at the
chain tier (D5), never from knowledge. No belief *about* fear is needed or
shipped — fear is the state being modelled, not a fact about the world, and
the agent need not deliberate to be moved by it. D9 records the ruling.

### A worked example — the influence reaches the choice

With the shipped constants (risk weight 0.15; priors `kInvestigate` risk
0.6 vs `kStay` risk 0.1; fear damping 0.75; `switchMargin` 0.05), an agent
at fear 100 damps the risk raws ×0.25: investigate's risk contribution
drops by 0.45 × 0.15 = **0.0675**, stay's by only 0.075 × 0.15 ≈
**0.011**. The fear-induced differential — ≈ **0.056** — is the same order
as the switch margin: fear alone can flip a close comparison or hold one
shut. (A flip depends on the absolute totals — priority, commitment — so
the example pins the swing's *scale*; T3 pins the chain-level behaviour.)
The mechanism is shipped for fear today (SIM-033); this ticket extends the
same shape to personality, relationships and condition.

### Behavioural limits, by design

Two places where the influence can be muted — both deliberate, both
recorded so they are not misread as gaps:

1. **Hysteresis absorbs small swings.** Commitment bias plus the margin
   mean an agent may keep an incumbent objective it is no longer fully
   fond of when no challenger clears the bar — SIM-023's anti-oscillation
   design working as intended. Psychology changes the *odds* of a switch,
   never guarantees one.
2. **No veto exists.** A frightened agent whose only (or still-best)
   candidate is dangerous pursues it — reluctance, not paralysis. Hard
   fear-driven behaviour (flee, freeze, abandon) would need a different
   mechanism and is out of scope (§10).

The boundary is drawn this way because every governing document says the
same thing: SIM-031's "preferences rather than commands", SIM-033's
guarantee 5 ("an input to decision evaluation rather than directly forcing
an action"), and the AC's own verbs — *reluctant*, *tolerate*,
*influence* — not *refuse*, *flee*, *comply*. Direct contact (fear
removing or forcing objectives) would break the scorer's purity, violate
"social context without guaranteed compliance", and make behaviour
unexplainable; the score-mediated path keeps every influence as arithmetic
in a recorded breakdown.

## 4. Design

### D1 — `EvaluationContext` gains `personality` and `condition`

```cpp
struct EvaluationContext {
  float fearFraction = 0.0f;                        // shipped, SIM-033
  AttributeSet attributes = AttributeSet::neutral();      // shipped, SIM-036
  Relationship towardTarget = Relationship::neutral();    // shipped, SIM-036
  PersonalityDefinition personality =
      PersonalityDefinition::neutral();              // NEW
  PhysicalCondition condition =
      PhysicalCondition::healthy();                 // NEW
};
```

Both new types are the validate-once house lineage (private default
constructor, array storage, trivially copyable) — the context's
`is_trivially_copyable_v` / `is_aggregate_v` static_asserts keep holding.
All four traits and both condition axes ride in; the scorer's arithmetic
reads exactly three traits (risk preference, caution, sociability) and
both condition axes — the SIM-036 "all seven ride in, two read" posture,
extended. **Emotional stability is scorer-inert by design**: its billing
is SIM-033's fear accumulation/recovery (already shipped), and re-reading
it at scoring would double-count composure. Recorded, not overlooked.

Neutral defaults: `PersonalityDefinition::neutral()` (all tendencies 0 →
every signed multiplier `× 1.0f` exactly) and `PhysicalCondition::healthy()`
(strain 0 → `× 1.0f` exactly). A default-constructed context therefore
reproduces every pre-SIM-037 score bit-identically.

### D2 — Risk side: risk preference and caution

Two new signed multipliers on the risk raw, composed in the **pinned
order fear → bravery → risk preference → caution → clamp** (the shipped
order's tail; left-to-right association stays the documented order):

```verbatim
tendency       = tendencyFraction(definition.get(trait))        // −1…+1, one scale rule
riskPrefMod    = 1 + riskPreferenceFraction × kRiskPreferenceRiskWeight
cautionMod     = 1 − cautionFraction × kCautionRiskWeight
risk           = kUnitClamp(kUnitClamp(row.risk) × fearMod × braveryMod
                                             × riskPrefMod × cautionMod)
```

- **Sign does signed work** (SIM-031 D3): risk-seeking (positive) raises
  the pull toward risk-attractive goals, risk-averse lowers it; high
  caution lowers it, negative caution (recklessness) raises it. Neither
  trait derives from bravery — the axes stay independent by construction
  (no code path correlates them), which is what makes the AC's
  "tolerate greater risk without becoming reckless" testable as a
  *choice*: two agents at equal fear and bravery differ only in caution,
  and the cautious one pulls away from the risky goal (T4's four
  quadrants).
- **Constant-range guarantee**: both weights bounded ≤ 0.5 keep each
  multiplier positive over the whole authored range (worst case 0.5), so
  the fear-damped risk product stays non-negative before the clamp — the
  SIM-033 recovery-range precedent, pinned over the full range (T2).
- **Constants**: `kRiskPreferenceRiskWeight`, `kCautionRiskWeight` —
  named placeholders in `objective_scoring.hpp`, isolated and flagged
  (the SIM-032 Q3 / SIM-033 Q4 / SIM-036 D3 pattern; Q6).

### D3 — Benefit side: the relationship arithmetic, and sociability

**The relationship helper** (pure, in `objective_scoring.hpp`):

```verbatim
relationshipAffinityPull(rel) =
      friendshipF × kRelationshipFriendshipWeight
    + trustF      × kRelationshipTrustWeight
    + loyaltyF    × kRelationshipLoyaltyWeight
    + dependencyF × kRelationshipDependencyWeight
    − hostilityF  × kRelationshipHostilityWeight
    where dimF = dimension value / 100 (RelationshipValue's scale)
```

All five dimensions get a role with a distinct named weight — the
"dimensions are independent" AC wants distinguishable influence, and the
completeness culture (every enum member accounted for) favours the full
mapping over a partial one. Hostility is its own axis, never the negative
of friendship (relationship.hpp's declaration honoured literally).

**Composition** (pinned order leadership → sociability → relationship →
clamp; both personality and attribute multipliers are `× 1.0f` at
neutral):

```verbatim
leadershipMod  = 1 + (leadershipFraction − 0.5) × 2 × kLeadershipSocialBenefitWeight  // shipped; social types
sociabilityMod = 1 + sociabilityFraction × kSociabilitySocialWeight                   // NEW; social types
relMod         = 1 + relationshipAffinityPull(towardTarget)                           // NEW; all types

benefit = kIsSocialObjective(type)
  ? kUnitClamp(kUnitClamp(row.benefit) × leadershipMod × sociabilityMod × relMod)
  : kUnitClamp(kUnitClamp(row.benefit) × relMod)
```

Design points:

- **No target-type detection in the scorer.** The modulation applies to
  every candidate, but `towardTarget` is neutral for non-agent targets
  and every fail-safe miss (the chain's shipped resolution), and neutral
  ⇒ pull 0 ⇒ `× 1.0f` exactly. Absence *is* neutral, so the fail-safe and
  the inertness are the same fact — the scorer's purity boundary is
  untouched and the include direction holds.
- **Why benefit, and why all types.** The relationship is with the
  candidate's *target*: trust and attachment raise the desirability of
  goals involving that agent (following an ally, moving to meet them),
  hostility lowers them. Benefit is the appetite channel; risk keeps its
  single fear/bravery/personality composition (a second relationship site
  on risk would scatter the same input over two factors — rejected).
- **Constant-range guarantee**: positive weights sum ≤ 1.0 and
  `kRelationshipHostilityWeight` ≤ 1.0 keep `relMod` positive over the
  whole authored range (T2's battery extends to the relationship input).
- **Social context without guaranteed compliance**: the shift moves
  scores between candidates; nothing removes, forces or dictates an
  objective (the evaluative-not-directive posture — SIM-031's "preferences
  rather than commands", SIM-032's), the selector stays input-blind, and
  hysteresis is unchanged. A character with a maximal relationship still
  loses to a decisively better alternative.
- **Sociability** is the disposition half beside leadership's capacity
  half (attribute vs. trait — the SIM-031 non-conflation directive):
  sociable agents want the group-goal types (`kSocialObjectiveTypes`,
  today `kFollow`) more regardless of any specific relationship. It
  applies only to the social types, through the shipped table — extending
  it when a coordination goal exists is a one-entry act.

### D4 — Effort side: condition strain (coordinated with SIM-069, Q1)

```verbatim
strain    = max(fatigueFraction, 1 − healthFraction)        // [0, 1]; the body's worst limitation
effortMod = 1 + strain × kConditionEffortWeight
effort    = kIsExertingObjective(type)
  ? kUnitClamp(kUnitClamp(row.effort) × effortMod)
  : kUnitClamp(row.effort)
```

- **`kExertingObjectiveTypes`** — a new completeness-asserted table beside
  `kSocialObjectiveTypes` (the enum is the policy key, the table is the
  declaration, garbage types fail closed): proposed membership —
  `kMoveToLocation`, `kFollow`, `kInvestigate` true (they walk);
  `kStay`, `kAvoidArea` false (holding and retreat involve no exertion —
  the SIM-032 Q2 reasoning applied at the objective level). Q7 flags the
  membership for review.
- **Strain is the max, not a sum**: one dominant limitation decides the
  cost bump (an exhausted fresh body and a hurt fresh-minded body each
  strain once), the value stays in [0, 1] without renormalisation, and
  healthy condition is `× 1.0f` exactly. Pure helper over the value —
  no condition-only signature changes (`conditionPermitsAction` keeps its
  type fact intact).
- **Feasibility is already respected and stays so**: SIM-032's planner
  gate (`conditionPermitsAction` at expansion, snapshot-read) and
  executor gate (`actionPossibleNow` at step start) are untouched; T9
  regression-pins them under this ticket's AC ("physical limitations are
  respected"). D4 adds the *preference* half: a degraded body depriorises
  exertion-heavy goals instead of planning them exactly as a fresh one —
  #72's purpose statement, reached through SIM-037's seam.
- **Q1 — the #72 coordination.** #72's body rules "whichever ticket lands
  first owns the decision-context seam; the other composes on it". This
  ticket lands first and would own both the seam (D1) and the arithmetic
  (D4), covering #72's purpose and all five of its ACs as a subset.
  Recommended disposition: **close #72 as covered by SIM-037** (its ACs
  land here in full, tested in T8); the alternative — SIM-037 ships the
  field score-inert and #72 keeps the arithmetic — is rejected as a third
  consecutive score-inert seam deferral (SIM-035 → SIM-036 → SIM-037),
  the exact pattern this ticket exists to discharge. Owner ruling asked
  (Q1).

### D5 — Chain-tier resolution (`objective_selection.cpp`)

The traced chain's context construction extends additively:

```verbatim
EvaluationContext context{fearFraction(world, agent)};          // shipped
context.attributes   = findAttributeSet(...) ?: neutral;        // shipped
context.personality  = findPersonalityDefinition(world, agent)
                       ? *findPersonalityDefinition(...) : neutral;   // NEW
context.condition    = findPhysicalCondition(world, agent)
                       ? *findPhysicalCondition(...) : healthy;       // NEW
```

- `findPersonalityDefinition` is the shipped single access path (SIM-031);
  a miss falls back to `neutral()` — the fail-closed doctrine with
  neutral behaviour (the `attributeFractionsOf` precedent).
- `findPhysicalCondition`'s miss falls back to `healthy()` — scoring is
  preference, not permission: an unresolvable condition modulates nothing
  (the fear-0 precedent), while the executor's permission gate stays
  fail-closed independently ("cannot be proven able"). The split is
  recorded so the two fail-closed postures are not confused.
- Per-candidate `towardTarget` resolution is unchanged (shipped). The
  loop also **captures each resolved value into the diagnostics vector**
  (D6) — one extra push per candidate, no extra world reads.
- The scorer, the selector, the commit and the manager are untouched;
  `runDecisionSelection` keeps inheriting by delegation.

### D6 — Diagnostics: record the context (SIM-033 Q6's billing)

`SelectionDiagnostics` gains two fields (additive; the typed appender
`appendSelection` takes the whole struct by value, so the store's API is
unchanged):

```cpp
struct SelectionDiagnostics {
  CollectionRecord collection;             // shipped
  std::vector<UtilityScore> scores;        // shipped
  EvaluationContext context;               // NEW — agent-level resolved
                                           // context (fear, attributes,
                                           // personality, condition;
                                           // towardTarget stays neutral
                                           // at this level)
  std::vector<Relationship> towardTargets; // NEW — per evaluated entry,
                                           // index-aligned with
                                           // collection.evaluated and
                                           // scores (the mirror contract
                                           // extended once more)
  std::vector<SuppressedCandidate> suppressed;  // shipped
  SelectionDecision decision;                   // shipped
  SelectionCommitResult commit = ...;            // shipped
};
```

- **Why in `kSelection`, not a new kind**: same turn, same pipeline
  moment, same agent — a separate record would split one decision's
  explanation in two and double the ring's cadence. The record kinds stay
  six.
- **Why a parallel vector, not a full context per candidate**: the
  agent-level inputs (fear, attributes, personality, condition) are
  constant across a turn's evaluation; repeating them per entry would
  bloat the bounded ring for no information. The only per-candidate
  input is the relationship — it gets its own aligned vector (the
  `scores` mirror discipline, one field wider).
- **Explainability closed**: the breakdown already carries the *damped*
  raws; the context record carries the *inputs* that produced them.
  "Why was risk damped?" answers from `context.fearFraction` +
  `context.personality` + `context.attributes`; "why did this goal win?"
  answers from `towardTargets[i]` beside `scores[i]`. Arithmetic, not
  narrative — SIM-022's philosophy inherited whole.
- **Write-only preserved**: no decision function reads the store
  (SIM-029 D7); the clear-then-rerun pin extends to the new fields (T11).
  Memory: `EvaluationContext` is trivially copyable data; one
  `Relationship` (five integers) per evaluated entry — bounded by the
  ring cap as before.

### D7 — The selector stays input-blind (switchMargin considered, rejected)

personality.md floated SIM-023's `switchMargin` as "a caution-shaped
consumer". Rejected: `kDefaultSelectionTerms` is a global authored table,
and agent-dependent selection terms would fracture the terms-centralisation
discipline and the selector's input-blindness. Caution's restraint lands
where the choice actually happens — at evaluation (D2) — and the
selector's job stays "a score weighs, a decision chooses". Recorded so
the consideration is not re-litigated.

### D8 — No new events, no write-back, no new systems, no new modules

- **No event types**: the decision-side modulation is stateless scoring;
  state movement already announces through `PsychologyChanged`,
  `PhysicalConditionChanged`, `RelationshipChanged` (shipped producers).
  The diagnostics store publishes nothing (SIM-029 D9).
- **No write-back**: scores never become priorities (SIM-019 D3); no
  context value is stored in the world's decision state.
- **No new canonical systems**: the nine stay nine; this ticket touches
  the scoring layer and the chain tier inside the existing decision phase.
- **No new modules**: every addition lives in the shipped homes —
  `objective_scoring.hpp/.cpp` (context fields, constants, helpers,
  arithmetic), `objective_selection.cpp` (resolution, capture),
  `decision_diagnostics.hpp` (record fields). The scorer's include list
  gains nothing world-layer: `personality.hpp` and `physical_condition.hpp`
  are world-free value modules (both forward-declare `WorldState`), so
  `objective_scoring.hpp` still cannot name a world type — the include
  direction holds exactly as SIM-036 ruled.

### D9 — Own state at evaluation, belief at proposal

The context is resolved from the agent's **own components and definitions**
(`fearFraction`, `findAttributeSet`, `findPersonalityDefinition`,
`findPhysicalCondition`, `findRelationship`) — never from its
`KnowledgeBase`. Belief gates what is proposed and considered (collection,
untouched); psychological state is applied as the agent's own condition at
evaluation. Consequences, recorded: no "belief about fear" layer is needed
or shipped — the agent need not know it is frightened to be moved by it
(fear is the state being modelled, not a fact about the world); the
non-omniscience posture survives intact, because fear, condition,
personality and relationships are the agent's *internal* state, not
information about the world; and future producers (SIM-039/040's threat
classification, SIM-044's attacks) move the state through the shipped
channels, after which the same evaluation-time contact applies unchanged.

## 5. Change map

| File | Change |
|---|---|
| `include/barricade/world/objective_scoring.hpp` | Two context fields; six new named constants (`kRiskPreferenceRiskWeight`, `kCautionRiskWeight`, `kSociabilitySocialWeight`, four relationship weights — or a documented sub-table); `kExertingObjectiveTypes` table + `kIsExertingObjective`; pure helpers `relationshipAffinityPull`, `conditionStrain`; header doc updates (the seam's field table, the pinned orders). |
| `src/world/objective_scoring.cpp` | `scoreFromFactors`: extend the risk composition (D2), the benefit composition (D3) and a new effort composition (D4); the raws-array completeness assert and the breakdown stay as shipped. |
| `src/world/objective_selection.cpp` | Chain tier: resolve personality + condition (D5); capture per-candidate `towardTarget` into the diagnostics vector (D6). |
| `include/barricade/world/decision_diagnostics.hpp` | `SelectionDiagnostics`: two fields (D6); doc updates. |
| `tests/test_psychological_modifiers.cpp` | **New** — the battery below; registered in `tests/CMakeLists.txt`. |
| `tests/test_attribute_modifiers.cpp` | The T9/T12 inertness pins invert to neutral-preservation pins; the two chain-wiring tests author explicit values where their premises predate the modulation (the SIM-036 "only test edits" precedent). |
| Docs | `objectives.md` (seam section: fields, formulas, orders), `psychology.md` (SIM-037 boundary: shipped), `relationships.md` (arithmetic landed; resolver ruling), `attribute-modifiers.md` (reservation discharged), `physical-condition.md` (decision contact; #72 disposition), `personality.md` (trait-consumer table: risk preference/caution/sociability consumers land), `decision-diagnostics.md` (record fields). |
| Issues | #37 comment + close on completion; #72 disposition per Q1; #38/#49 unblocked. |

**Untouched**: `goap_planner.hpp/.cpp`, `action_executor.cpp`,
`psychology.hpp/.cpp`, `relationship.hpp/.cpp`, `physical_condition.hpp/.cpp`
(the query pair is consumed, not modified), `objective_selection.hpp`
(terms), `decision_loop.cpp`, `simulation.hpp`, the event catalog,
`WorldState`'s members (the store's payload struct gains fields; the
member type is unchanged).

## 6. Neutral preservation and determinism

- **Neutral preservation**: every new multiplier is `× 1.0f` bit-exactly
  at its neutral input — tendency 0 (`(0) × w = 0`, `1 + 0 = 1`), healthy
  condition (strain 0), neutral relationship (pull 0, all five
  dimensions 0). A default-constructed context reproduces every
  pre-SIM-037 score bit-identically; every existing test with neutral
  definitions stays green unmodified; the fail-closed fallbacks
  (neutral personality, healthy condition) *are* the neutral behaviour,
  not a second scale rule.
- **Determinism**: every helper is a pure function of value inputs; the
  compositions are fixed-order single IEEE-754 multiplies with one clamp
  at the end (the shipped arithmetic's discipline); no RNG, no clock, no
  iteration-order dependence; per-agent isolation is structural (the
  chain resolves one agent's context; cross-agent reads never enter).
  Same world + same operations ⇒ bit-identical scores, decisions and
  diagnostic records (pinned in T12).
- **Fail-safe posture**: non-finite context fractions pass through
  `kUnitClamp` (fail closed to neutral — the shipped normaliser covers
  every raw); garbage type enumerators are neither social nor exerting
  (fail-closed, the `perTypeTermsFor` posture); the constant-range pins
  keep every multiplier positive across the whole authored space so no
  extreme combination can invert a factor's sign.

## 7. Test battery (`tests/test_psychological_modifiers.cpp`)

House style: unit pins on the pure helpers, arithmetic-site pins on the
scorer, chain-level pins on the traced selection, record pins on the
store; determinism last.

- **T1 — Composition order and neutral exactness.** The risk raw under
  neutral fear/bravery/risk-preference/caution is bit-identical to the
  pre-SIM-037 value; perturbing each input in turn moves only the
  expected product term; the pinned order (fear → bravery → risk
  preference → caution → clamp; leadership → sociability → relationship
  → clamp) is pinned by per-term evaluation.
- **T2 — Constant ranges over the full authored space.** For every
  extreme combination (bravery 0/100, fear 0/100, all four traits
  ±100, all five relationship dimensions 0/100, health/fatigue 0/100):
  every modulating multiplier stays positive, every raw stays finite and
  in [0, 1] post-clamp, and the total stays in [0, 1] under the default
  terms (the SIM-033 recovery-range precedent, extended to the new inputs).
- **T3 — Frightened reluctance (AC1).** Chain-level: same world, one
  agent with authored fear (via `applyPsychologyDelta` /
  `accumulateFear`), the other neutral — the frightened agent's
  risk-attractive candidates (kInvestigate, risk prior 0.6) score lower
  relative to safe ones (kStay), and the traced selection prefers the
  safe candidate where the margin permits. The relative-shift shape
  (risky damps more than safe in absolute terms) is pinned, not just the
  winner.
- **T4 — Brave without reckless (AC2).** The four-quadrant pin
  (personality.md's table): high bravery + high caution → risk pull
  restrained; high bravery + low caution → the hothead tolerates risk
  even at raised fear; low bravery + high caution → the anxious homebody
  avoids it; varying caution alone (equal fear, equal bravery) changes
  the choice. Caution never derives from bravery (structural pin: no
  shared code path — the independence test mirrors SIM-031 T9 at the
  decision level).
- **T5 — Personality distinguishability (AC3a).** Two agents differing
  only in risk preference, then only in caution, then only in
  sociability: each produces a different decision attributable to a
  different factor coordinate in the recorded breakdowns.
- **T6 — Relationship arithmetic (AC3b).** Vary one dimension at a time:
  friendship/trust/loyalty/dependency raise the agent-targeted
  candidate's benefit contribution, hostility lowers it — each
  distinguishable in the breakdown; non-agent targets (neutral) are
  bit-identical; an absent pair is neutral (the fail-safe pin); a
  maximal relationship still loses to a decisively better alternative
  (no guaranteed compliance).
- **T7 — Sociability × leadership sites.** Distinct inputs, distinct
  effects on the social types' benefit; both inert on non-social types;
  the `kSocialObjectiveTypes` / `kExertingObjectiveTypes` tables pinned
  completeness-style (garbage type: neither social nor exerting).
- **T8 — Condition strain (AC4).** Fatigued and hurt agents score
  exertion-heavy candidates' effort higher (deprioritised relative to
  safe candidates); non-exertion types invariant; healthy condition
  bit-identical; **independence pin**: varying condition moves only the
  effort raw — attributes, personality and psychology inputs bit-identical
  (the T10 mirror of `test_attribute_modifiers.cpp`).
- **T9 — Feasibility regression (AC4).** Below `kMinHealthForAction`,
  gated actions are still refused by the planner's expansions and the
  executor's step starts (SIM-032 behaviour, pinned here as this ticket's
  "physical limitations are respected").
- **T10 — Chain resolution.** `findPersonalityDefinition` miss → neutral;
  `findPhysicalCondition` miss → healthy; per-candidate `towardTarget`
  resolves for `EntityTarget` agents and stays neutral for room/point/
  area targets; the mirror shape of the scored set is unchanged.
- **T11 — Diagnostics.** The `kSelection` record carries the context
  snapshot and a `towardTargets` vector index-aligned with `evaluated`
  and `scores`; the store's write-only pin extends (clear-then-rerun
  changes no future behaviour, new fields included); records are
  bit-identical across reruns of the same world.
- **T12 — Determinism.** Repeat scoring bit-identical; permuted spawn
  order produces identical selections and identical records (the chain
  resolves per agent independently — no cross-agent leak).
- **T13 — Explainability (AC5).** Σ `factors[i].weighted == total`
  bit-exact holds with every new modulation active; the breakdown raws
  are the modulated values; the context record + breakdown together
  answer "why was risk damped?" and "why did this goal win?" without
  consulting live state.

## 8. Acceptance criteria mapping

| AC | Landing |
|---|---|
| Frightened characters can become reluctant to pursue dangerous objectives | Shipped fear damping + D2 composition; T3 pins the chain-level behaviour. |
| Brave characters tolerate greater risk without becoming reckless | Bravery's risk pull (shipped) + caution's restraint (D2); T4's four quadrants; the axes' independence is structural. |
| Personality and relationships influence decisions in distinguishable ways | D2/D3 sites per trait and per relationship dimension; T5/T6 pins per-input distinguishability in the breakdowns. |
| Physical limitations are respected | Feasibility gates shipped and regression-pinned (T9); effort strain deprioritises exertion (D4, T8). |
| Behaviour remains explainable | The breakdown carries the modulated raws; D6's context record carries the inputs; T1/T13 pin the arithmetic and the record. |

## 9. Open questions (flagged for review)

| # | Question | Proposal's answer |
|---|---|---|
| Q1 | **The #72 split.** SIM-069 owns "the physical-condition path into decision-making" per its body, but the seam-ownership rule hands it to whichever ticket lands first. | SIM-037 lands first: owns the seam (D1) and the arithmetic (D4); **#72 closed as covered** (its ACs land here in full). Alternative rejected as a third score-inert deferral. Owner ruling. |
| Q2 | **Relationship dimension mapping.** Which dimensions modulate, and how. | All five, distinct weights; four positive axes raise, hostility lowers; benefit side only (risk keeps its single composition). |
| Q3 | **Risk semantics.** SIM-033 Q2's assumption (risk reads as appetite) underpins every risk-side sign. | Inherited; if review rules repulsion semantics, D2's personality multipliers flip at the same single site as the shipped fear/bravery ones — one decision, one flip, flagged. |
| Q4 | **"Willingness to pursue objectives" for fear.** Does fear need a site beyond the risk damping? | No. The damping already moves willingness *relatively* (risk-attractive goals down against safe ones — the only shape that moves a ranking); a second fear site would either be decision-inert (a per-agent constant) or scatter one input over two factors. Recorded for the ticket's wording. |
| Q5 | **Diagnostics shape.** Context snapshot + parallel vector (D6) vs a full context per candidate. | Snapshot + vector: the agent-level inputs are constant across the set; per-candidate repetition would bloat the bounded ring for no information. |
| Q6 | **Placeholder constants.** `kRiskPreferenceRiskWeight`, `kCautionRiskWeight`, `kSociabilitySocialWeight`, the relationship weights, `kConditionEffortWeight`, and `kExertingObjectiveTypes` membership. | Named, isolated, flagged as gameplay placeholders (the house pattern); ranges chosen so every multiplier stays positive across the authored space; values tunable in one place. |
| Q7 | **`kExertingObjectiveTypes` membership.** move/follow/investigate true; stay/avoid false. | As proposed — the SIM-032 Q2 reasoning (exertion = physically demanding actions) applied at the objective level; one-entry extension when new types land. |

## 10. Out of scope

- **Fear in generation rules, planning or execution** — still forbidden
  (SIM-033's guarantee 5; this ticket composes at evaluation only). The
  planner and the executor gain no psychology contact.
- **Selector changes** — no agent-dependent terms, no `switchMargin`
  modulation (D7), no new selection vocabulary.
- **Threats** — SIM-039/041/042/043's territory; the resolution
  signatures (`EntityId`) already cover future agent kinds.
- **Relationship dynamics** — no producers, no drift, no tenth system
  (SIM-035's producer posture stands; SIM-044/049 wire the automatic
  producers). This ticket reads, never writes.
- **Cooperation and cohesion semantics** — SIM-049/050 consume the
  relationship arithmetic and the group layer; this ticket ships the
  evaluation-side influence only.
- **New events, new diagnostic kinds, new canonical systems** (D8).
- **Score → priority write-back** — forbidden (SIM-019 D3).
- **Authored starting fear/condition/relationships** — scenario authors
  drive the shipped channels after spawn (the standing posture).
- **Glossary changes** — no new terms; the seam is an implementation
  surface, and CONTEXT.md's decision vocabulary already covers it.

## 11. Implementation record

### 11.1 What shipped

**New:**

| File | Contents |
|---|---|
| `tests/test_psychological_modifiers.cpp` | 13 test cases (tag `[psychological-modifiers]`): T1 the pure helpers + neutral preservation + the pinned risk-composition order (mirrored left-to-right with non-exact intermediates, so a reassociation or re-clamp would differ in the last bits), T2 the constant ranges over the whole authored space (risk 2×2×3×3, relationship 2⁵, condition 2×2 corners), T3 frightened reluctance at the chain level (AC1 — the no-incumbent comparison setup: throwaway primary suspended, both challengers secondary, so the decision is a pure function of the two totals), T4 brave-without-reckless (AC2 — equal fear, equal bravery, opposite caution: the decisions diverge and the risk raws mirror the composition exactly), T5 per-trait distinguishability (each trait moves its billed coordinate; stability inert at both poles), T6 the relationship arithmetic per dimension + the no-guaranteed-compliance pin, T7 sociability × leadership (compose, clamp at 1.0, neither touches risk or the non-social benefit), T8 condition strain (max semantics, non-exerting types untouched, independence pin), T9 the feasibility regression (rule + executor query), T10 chain resolution + the resolver fail-safe posture, T11 the record's alignment + the write-only pin extended to the new fields, T12 determinism + per-agent isolation (the fatigue-asymmetry twin test), T13 explainability under the full stack (Σ weighted == total bit-exact; the record's own context re-derives the risk and benefit raws) |
| `docs/proposals/sim-037-psychological-decision-modifiers.md` | This proposal |

**Modified:**

| File | Changes |
|---|---|
| `include/barricade/world/objective_scoring.hpp` | `EvaluationContext` gains `personality` + `condition` (D1, neutral-defaulted, trivially-copyable/aggregate asserts hold); nine new named constants (D2/D3/D4 — five relationship weights as five individual `inline constexpr`s with Doxygen, not a sub-table); `kExertingObjectiveTypes` + `kIsExertingObjective` (completeness-asserted, fail-closed on garbage); `relationshipDimensionFraction`, `relationshipAffinityPull`, `conditionStrain` (D3/D4 — pure, constexpr, fixed summation order); header + struct + overload docs rewritten for the five-field context and the three compositions |
| `src/world/objective_scoring.cpp` | `scoreFromFactors`: the risk composition extended (D2, order pinned fear → bravery → risk preference → caution → clamp), the benefit composition extended (D3, leadership → sociability → relationship → clamp, every type), and the new effort composition (D4, exerting types only); the raws-array completeness assert and the breakdown unchanged |
| `include/barricade/world/decision_diagnostics.hpp` | `SelectionDiagnostics` gains `context` + `towardTargets` (D6, index-aligned with `collection.evaluated`); `relationship.hpp` include; the stale aggregate-assert message ("all four fields") corrected to be count-independent |
| `src/world/objective_selection.cpp` | The chain tier (D5): resolves personality (`findPersonalityDefinition`, neutral fallback) and condition (`findPhysicalCondition`, healthy fallback — preference, not permission); captures the per-candidate `towardTarget` values into `diagnostics.towardTargets` alongside the scoring loop; `diagnostics.context` set from the agent-level context (its `towardTarget` stays neutral) |
| `include/barricade/world/relationship.hpp` | **Comment-only** (the change map listed this file as untouched): the two boundary notes corrected for the shipped seam — the scorer reads relationships through the affinity pull; the fraction conversion and the pull live on the scoring side, the module stays pure data |
| `tests/CMakeLists.txt` | `test_psychological_modifiers.cpp` registered (after `test_relationships.cpp`) |
| `tests/test_attribute_modifiers.cpp` | The T9/T12 inertness pins invert (predicted in §5): the set-level mirror becomes a per-candidate mirror (`mirrorScores` — `EntityTarget` reads through `findRelationship`, exactly the chain's loop) and a new inverted pin compares authored-relationship vs neutral-relationship benefit raws (the agent-targeted candidate moves; the point-targeted one stays bit-identical) |
| `docs/systems/` | `objectives.md` (the seam section rewritten: five fields, three compositions, the helpers, the nine weights), `psychology.md` (SIM-037's extension note + the boundary row shipped), `relationships.md` (the seam discharged; the resolver ruling recorded), `attribute-modifiers.md` (the reservations discharged), `physical-condition.md` (the preference half shipped; #72 pending the owner ruling), `personality.md` (the trait-consumer table shipped; the determinism note; the boundary row), `decision-diagnostics.md` (the record fields + the traced-chain note), `characters.md` (the obligation line) |

No new canonical system (nine stays nine); no new events; no
`simulation.hpp/.cpp` or turn-resolution change; no `CONTEXT.md` change;
no editor change; no selector change (D7 held); the scorer's purity
untouched (no world, no agent, no clock in any signature).

### 11.2 Deviations and refinements

1. **T4's scope — the decision-level pin is the caution-varying axis.**
   §7 asked for the four-quadrant pin at the decision level; what ships
   is the axis that carries the AC (equal fear, equal bravery 100,
   opposite caution → the decisions diverge), with the other quadrants'
   structural independence covered at the unit level (T5's per-trait
   domain isolation) and by the no-derivation guarantee (no code path
   derives caution from bravery — nothing to test at the decision level
   beyond the two poles' divergence).
2. **T9's scope — rule + executor, not the planner's expansions.** The
   planner-side gate stays pinned where SIM-032 pinned it
   (`test_physical_condition.cpp`); re-pinning it here would duplicate a
   shipped battery without adding coverage. What ships is `conditionPermitsAction`
   at its boundaries plus `actionPossibleNow` through the live component
   (the executor's question) and the fail-closed unresolvable-agent query.
3. **T12's permutation clause — covered structurally.** "Permuted spawn
   order produces identical selections" reduces to per-agent isolation
   (the chain resolves one agent's context; the set's walk is ascending-
   token); the shipped pin is the fatigue-asymmetry twin test — the
   fatigued agent's effort raw exceeds its twin's while every non-exerting
   candidate's risk raw stays bit-identical across agents (a cross-agent
   leak would be a fairness bug, not a style issue).
4. **Review finding (test-side): the explainability mirror carried the
   wrong prior.** T13's first draft mirrored the risk raw with
   investigate's prior (0.6) for a **follow** candidate — the table's
   follow row is `{0.7, 0.4, 0.4}`. The suite caught it (the mirror
   disagreed bit-for-bit); fixed to the candidate's own row. The lesson
   is recorded in the test: a mirror must carry the candidate's row, not
   a remembered one.
5. **Review findings (docs/comments): two stale surfaces.** The
   `SelectionDiagnostics` aggregate assert's message said "all four
   fields" (stale since before SIM-037); corrected to be count-independent.
   `relationship.hpp`'s two boundary notes still said the seam was
   score-inert; corrected for the shipped arithmetic (comment-only — no
   code change, so the change map's "untouched" list holds for behaviour).
6. **The chain's fallback branches are defensive.** Spawned characters
   always resolve personality and condition, so the chain's miss paths
   (neutral/healthy fallbacks) have no live trigger; the resolver-level
   miss posture (`EntityId{}` → nullptr) is pinned in T10, and the
   fallbacks *are* the neutral behaviour (§6), so an unreachable branch
   cannot drift from a reachable one.
7. **Q1 (#72) stays open.** The effort arithmetic shipped as designed;
   issue #72's disposition (close as covered vs SIM-069 keeps the
   effort arithmetic) awaits the owner ruling — the system docs record
   it as pending, not decided.

### 11.3 Verification

`./build.sh` clean, zero warnings; `barricade_tests`: **530 test cases,
266,992 assertions, all passing** — including every pre-SIM-037 suite
unmodified except the predicted T9/T12 inversion: the neutral-preservation
guarantee holds at suite level (`test_psychology.cpp`,
`test_objective_scoring.cpp`, `test_decision_diagnostics.cpp`,
`test_objective_selection.cpp`, `test_decision_loop.cpp` all green
without edits — every neutral context reproduces the shipped scores).

## References

- Ticket: [#37 — SIM-037](https://github.com/ajare/barricade/issues/37);
  coordinating ticket
  [#72 — SIM-069](https://github.com/ajare/barricade/issues/72).
- Plan: [SIM-037 section of the staged plan](../survival_simulation_implementation_plan.md#sim-037-----implement-psychological-decision-modifiers).
- Shipped seams this composes:
  [sim-033-individual-fear.md](sim-033-individual-fear.md) (the seam,
  Q6's billing),
  [sim-036-attribute-modifiers.md](sim-036-attribute-modifiers.md)
  (ruling 13's seam, the resolution doctrine),
  [sim-029-decision-diagnostics.md](sim-029-decision-diagnostics.md)
  (the record store).
- System docs: [objectives.md](../systems/objectives.md),
  [psychology.md](../systems/psychology.md),
  [relationships.md](../systems/relationships.md),
  [attribute-modifiers.md](../systems/attribute-modifiers.md),
  [personality.md](../systems/personality.md),
  [physical-condition.md](../systems/physical-condition.md),
  [decision-diagnostics.md](../systems/decision-diagnostics.md).
- Code: `include/barricade/world/objective_scoring.hpp` (the seam),
  `src/world/objective_scoring.cpp` (the arithmetic),
  `src/world/objective_selection.cpp` (the chain tier),
  `include/barricade/world/decision_diagnostics.hpp` (the record).