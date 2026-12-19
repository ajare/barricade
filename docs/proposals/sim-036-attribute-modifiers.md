# Implementation Proposal — SIM-036: Implement attribute modifiers in decision-making

| | |
|---|---|
| **Ticket** | [#36 — SIM-036](https://github.com/ajare/barricade/issues/36) |
| **Milestone** | M3 — Character attributes and psychology |
| **Status** | Proposed — draft, not implemented. |
| **Depends on** | SIM-030 (#30, attributes ✅), SIM-022 (#22, utility evaluation ✅), SIM-025 (#25, GOAP planner ✅), SIM-013 (#13, basic perception ✅) — the ticket's whole blocked-by list, all satisfied. Inherited seams this design consumes: SIM-033 (#33, fear — `fearFraction` and the shipped `EvaluationContext` seam ✅), SIM-035 (#35, relationships — `findRelationship` query ✅). |
| **Blocks** | SIM-038 (#38, character differentiation test scenarios), SIM-045 (#45, hiding and detection interactions) and SIM-054 (#54, lighting) list this ticket as a dependency. |

## 0. At a glance

The whole ticket in six lines:

1. **One central resolver** — `attributeFractionsOf(world, EntityId)` beside `findAttributeSet` in `character.hpp`: the single path every consumer resolves attribute fractions through, fail-closed to the neutral set. One scale rule (`attributeFraction`, SIM-030), one resolution path, no site re-deriving the chain.
2. **One shared evaluation function per domain, each wired at exactly one existing site** — awareness+stealth share one effective-range function in perception; agility scales the movement budget; intelligence scales the planner's bounds caller-side; strength scales fatigue at the condition module's single mutation path. Every function is pure (value → value), lives in the responsible system's header, and returns the shipped constant bit-exactly at attribute 50.
3. **The decision context carries all three input families** — `EvaluationContext` gains an `AttributeSet` field (all seven attributes passed; bravery and leadership get arithmetic this ticket, the other five ride inert at the scorer) and a `Relationship` field resolved per candidate toward the candidate's target. Fear already rides the same seam (SIM-033, shipped). The choice inherits everything the context carries — the selector itself stays input-blind (score weighs, decision chooses).
4. **The relationship seam ships now by owner ruling, arithmetic later** — the directed-pair value is resolved at the chain tier through SIM-035's `findRelationship` and passed per candidate, score-inert (test-pinned) until SIM-037 writes the modulation. This overrides SIM-035's recorded reservation of the seam (§1.3 ruling 13, Q3).
5. **No universal bonus, structurally** — attributes touch exactly one arithmetic site each; there is no shared multiplier any attribute feeds. The AC is a test: vary one attribute, watch only its own domain move (T10, the mirror of SIM-022's factor-independence pin).
6. **Neutral preservation everywhere** — every formula is centred on fraction 0.5 and reproduces the pre-SIM-036 constant exactly, so every existing test using neutral definitions stays green unmodified; new behaviour is observable only in tests that author explicit `AttributeSet`s (which is exactly what SIM-038 will).

The diff touches seven shipped headers/sources plus the chain tier, adds one test file, and changes **no** signature any system calls, **no** event, **no** turn phase, **no** canonical system count.

## 1. Scope

The ticket's purpose, verbatim:

> Connect each attribute to the system responsible for its effects.

Its implementation details, verbatim:

> - Awareness modifies perception and detection calculations.
> - Bravery modifies fear response and risk evaluation.
> - Intelligence modifies planning/problem-solving quality, not specialised skill success.
> - Strength modifies physical action feasibility and exertion.
> - Agility modifies movement and evasion.
> - Stealth modifies noise and visibility calculations.
> - Leadership modifies social influence and coordination.
> - Use shared evaluation functions rather than scattered unrelated bonuses.

Acceptance criteria, verbatim:

> - Each attribute influences its intended domain.
> - Effects are implemented in the responsible systems.
> - Attribute calculations are centralised and testable.
> - No attribute becomes a universal performance bonus.

**Owner ruling on the decision seam** (recorded in §1.3 as ruling 13): attributes and fear/relationships should affect an agent's personal objective *choice*; at minimum they are **passed into the choosing path even where the arithmetic lands later**. The choice path is the chain tier (`runDecisionSelectionTraced`) → `EvaluationContext` → scorer → selector; "passed into" means the context carries them and the scorer's inputs are complete, not that `selectObjective`'s signature grows (it stays input-blind by design — CONTEXT.md: *"a score weighs, a decision chooses"*).

### 1.1 Terminology used in this proposal

- **Attribute / attribute fraction** — SIM-030's terms: the seven core capabilities on the 0–100 scale and `attributeFraction`'s [0, 1] conversion. Never a probability (SIM-022 §3.9's posture).
- **Seam constant** — a named constant whose header already bills it for attribute replacement: `kPerceptionRange`, `kKnowledgeStaleDuration`, `kDefaultMovementSpeed` (`attributes.md`, SIM-030 proposal §1.5). "Replacing" a seam means its *read sites* become function outputs; the constant itself survives as the neutral baseline.
- **Neutral preservation** — every mapping's value at attribute 50 (fraction 0.5) equals the shipped constant exactly, bit-for-bit, so pre-SIM-036 behaviour is the neutral case rather than a special case.
- **Centred multiplier** — the shared formula shape `1 + (f − 0.5) × 2 × w`: exactly 1.0 at neutral, linear over [0, 1], symmetric (an attribute above neutral pushes one way, below the other).
- **Responsible system** — the module that owns a calculation's semantics: perception for detection, movement for budget, the planner for search bounds, physical condition for exertion, the scorer for factor raws. Effects live there (AC2), as named constants beside their arithmetic — the SIM-033 bravery pattern.
- **The chain tier** — `runDecisionSelectionTraced` (`objective_selection.cpp`): the one place that resolves agent state from the world and supplies the scorer's context; the scorers themselves stay pure (SIM-022 §3.6's structural boundary, untouched).
- **Score-inert** — a context field that is resolved and passed but read by no arithmetic yet; pinned by tests so its inertness is a fact, not a hope (the SIM-033 fear-0 precedent, one step wider).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Awareness modifies perception and detection calculations | §3.7 (D6) — one shared effective-range function, observer-side term; `kPerceptionRange`'s read site replaced |
| Bravery modifies fear response and risk evaluation | Fear response **already shipped** (SIM-033: accumulation damping, recovery acceleration, group reassurance — inherited, untouched); risk evaluation §3.4 (D3) |
| Intelligence modifies planning/problem-solving quality, not specialised skill success | §3.8 (D7) — search reach (`PlanningBounds`), caller-side; cost estimates and the search itself untouched |
| Strength modifies physical action feasibility and exertion | §3.9 (D8) — exertion scaled at the single mutation path; feasibility follows through SIM-032's existing gate (weaker agents tire into it sooner); the gate's signature is untouched |
| Agility modifies movement and evasion | §3.10 (D9) — per-agent movement speed; evasion has no mechanic today (SIM-045), hook recorded, not built |
| Stealth modifies noise and visibility calculations | §3.7 (D6) — the visibility half (target-side term of the shared range function); no noise model exists in M1 perception, recorded as a change-map entry |
| Leadership modifies social influence and coordination | §3.5 (D4) — decision-side: benefit raw of social goal types; the group-cohesion consumer is SIM-050 (billing corrected in `attributes.md`) |
| Use shared evaluation functions rather than scattered unrelated bonuses | §3.2 (D1) one resolver; §3.7 one function for two attributes; §3.12 the structural no-universal-bonus argument |
| AC: each attribute influences its intended domain | §3.4–§3.10 + tests T3–T9 |
| AC: effects are implemented in the responsible systems | Every formula and constant lives in the responsible system's header (§3, per subsection) |
| AC: attribute calculations are centralised and testable | §3.2 (D1) + pure functions + T1/T10 |
| AC: no attribute becomes a universal performance bonus | §3.12 + T10 (per-attribute domain pins) |
| Owner ruling: fear/relationships/attributes passed into the choosing path | §3.3 (D2) + §3.6 (D5) — context extension + per-candidate resolution |

### 1.3 Decisions on record (inherited rulings that bind this design)

1. **Validate-once attributes, one scale rule** (SIM-030 D4–D7): `AttributeSet` instances always hold seven in-range values; `attributeFraction` is the only scale→fraction conversion; `findAttributeSet` is the only resolution chain (token → live entity → `CharacterState` → catalog → definition).
2. **Attributes are relative capabilities, never probabilities** (SIM-022 §3.9, SIM-030 D6): no expectation arithmetic, no `1 − x` likelihood reads; modifiers influence *factor raws* — semantic quantities — via the recorded landing zone (the terms seam or scorer modifiers).
3. **The terms seam is the landing zone** (SIM-022 §3.9): attribute effects enter the scorer as modulations of the relevant factors' raws, never as a seventh factor and never through a changed factor enum or breakdown.
4. **`EvaluationContext` extends additively with neutral defaults** (SIM-022's field doc, SIM-033's Q5 precedent): each field's absence is the neutral behaviour, so adding one never changes a score computed without it; the context is a value the caller supplies — the world-side resolution happens at the chain tier, and scorer purity (no world type in any signature) is untouched.
5. **A score weighs, a decision chooses** (SIM-022 D3, SIM-023, CONTEXT.md): agent-state inputs enter at scoring; `selectObjective` consumes scores and selection terms only and stays input-blind.
6. **Fear already flows through the context** (SIM-033, shipped): `fearFraction` damps the risk raw at the scorer's one arithmetic site, fail-closed 0.0f, multiply-by-1.0f exactness at the neutral. This ticket inherits the seam and the site; it does not re-open either.
7. **The bravery wiring pattern** (SIM-033, shipped): named placeholder constant in the responsible system's header + pure arithmetic function + fail-closed resolver in the `.cpp`; constants flagged "gameplay placeholder", isolated for one-place editing (the SIM-032 Q3 precedent).
8. **One contact per rule, change map over speculation** (SIM-032's single-home ruling, SIM-035 D8/D9): systems contain one contact with each rule; no speculative machinery — where a future consumer lands is recorded, not pre-built (first-consumer rule: SIM-017, SIM-021 D7, SIM-033 Q1).
9. **Physical condition is attribute-independent by type fact** (SIM-032): `conditionPermitsAction` takes the condition value alone — no attributes in its signature. This ticket routes strength through the exertion side, keeping the type fact (§3.9, D8).
10. **Movement reads no other agent's state** (`simulation.hpp` invariant 5): a character's movement reads its own plan, geometry and door state. Agility reads the agent's **own** definition — permitted; nothing cross-agent enters movement.
11. **The planner is pure and bounded** (SIM-025): search over `PlanningContext`, deterministic total order, no world mutation. Bounds are caller-tunable by design (D9) — the intelligence seam is caller-side, inside the planner's own contract.
12. **Determinism**: fixed iteration order, single multiplies, no randomness in any mapping; same world + same operations ⇒ bit-identical results (the SIM-012/022/033 lineage).
13. **Owner ruling (this ticket's review): the decision context carries attributes, fear and relationships; at minimum they are passed into the choosing path even where the arithmetic lands later.** This supersedes SIM-035's recorded reservation (*"No decision seam — `EvaluationContext` carries no relationship field until SIM-037"*, `relationship.hpp` boundary note) for the **plumbing**: SIM-036 resolves and passes the relationship value; SIM-037 still owns the arithmetic, the personality/condition fields and the diagnostics recording. The boundary note is corrected at implementation.

### 1.4 Decisions proposed (flagged for review)

| # | Decision | Detail |
|---|---|---|
| D1 | **One central resolver: `attributeFractionsOf`** | `std::array<float, kAttributeCount> attributeFractionsOf(const WorldState&, EntityId)` in `character.hpp` — `findAttributeSet` + `attributeFraction` per kind; **fail-closed to the neutral set** (all 0.5f) where resolution fails. Every consumer resolves through it; no site re-derives the chain. The neutral fallback follows `AttributeSet::neutral()`'s doctrine (*"unauthored means average, not degenerate"*) and differs deliberately from SIM-033's `braveryFractionOf` (fail-closed 0.0f) — that resolver stays as shipped (Q5) (§3.2) |
| D2 | **`EvaluationContext` gains `AttributeSet attributes = AttributeSet::neutral()`** | All seven attributes pass into the scorer; default is the neutral set (every existing score bit-identical). Include direction verified: `attribute.hpp` is world-free, so the scorer header's "cannot name world types" purity survives. SIM-036 arithmetic reads bravery (§3.4) and leadership (§3.5); the other five ride inert at the scorer — their effects live in the responsible systems, not the factor arithmetic (T11 pins presence, T10 pins inertness) (§3.3) |
| D3 | **Bravery modulates the risk raw — centred, composed, clamped** | At the scorer's one arithmetic site (`objective_scoring.cpp`'s shared path): `risk = kUnitClamp(kUnitClamp(row.risk) × fearDamp × centred(bravery, kBraveryRiskWeight))`, order pinned fear → bravery → clamp; `kBraveryRiskWeight = 0.25f` placeholder. Neutral → factor exactly 1.0; brave → stronger risk pull, timid → weaker (the shipped model treats risk as a pull — fear "damps that pull", psychology.md — so bravery is the personality-side counterweight that amplifies what fear damps; SIM-033 already bills bravery as fear-reducing: accumulation resistance + recovery bonus). The breakdown's kRisk row shows the modulated raw (SIM-033's precedent); un-modulated priors stay recoverable from terms + context (§3.4) |
| D4 | **Leadership modulates the benefit raw of social goal types** | `kSocialObjectiveTypes` — a closed, completeness-asserted table indexed by `ObjectiveType`; today exactly `kFollow` is true (Q2). `benefit = kUnitClamp(kUnitClamp(row.benefit) × centred(leadership, kLeadershipSocialBenefitWeight))` for those types only; weight 0.25f placeholder. "Coordination" today means following-with-the-group; a future coordination goal extends the table, one entry (§3.5) |
| D5 | **The relationship seam: per-candidate `Relationship`, resolved at the chain tier** | `EvaluationContext` gains `Relationship towardTarget = Relationship::neutral()` (include direction verified — `relationship.hpp` is world-free). The chain resolves, per candidate, the agent's relationship toward the candidate's target: `EntityTarget` → `findRelationship(world, agent, entity)` (SIM-035's fail-safe pair query; absent pair or dead/garbage target → neutral); any other target payload → neutral. Because the value is per-candidate, the chain scores through the **existing per-candidate entry point** `scoreObjective(entry, terms, context)` in a mirror-preserving loop instead of `scoreObjectiveSet` (which stays for other callers with the neutral field). Score-inert until SIM-037 (T9 pins inertness and resolution) (§3.6) |
| D6 | **Awareness + stealth: one shared function, `effectivePerceptionRange`** | `effectivePerceptionRange(awarenessFraction, stealthFraction) -> float` in `perception.hpp`: `kPerceptionRange × centred(a, kAwarenessRangeWeight) × (1 − (s − 0.5) × 2 × kStealthVisibilityWeight)`; weights 0.3f placeholders. One function serves both attributes — the anti-scattering rule made concrete: detection stays one calculation with two inputs. The read site is `detectSameRoom`'s range gate (`perception.cpp`); inclusivity of the boundary, the non-finite fail-closed gate and the LOS rule are untouched; observer awareness resolves once per observer, target stealth per target (§3.7) |
| D7 | **Intelligence scales search reach, caller-side** | `planningBoundsFor(intelligenceFraction) -> PlanningBounds` in `goap_planner.hpp` (constexpr, pure): neutral → `{32, 4096}` exactly; below neutral, `maxSteps` shrinks linearly toward a floor of 1; `maxStates` unchanged; above neutral, capped at the default (Q4). The call site is `plan_manager.cpp`'s `PlanningContext` construction, replacing `PlanningBounds{}`. The search algorithm, `SimState`, cost policy and grounding are untouched; low intelligence fails long chains decisively (`kNoPlan`/`kDepthLimit`), never hangs (§3.8) |
| D8 | **Strength scales exertion at the single mutation path** | `exertionScale(strengthFraction)` in `physical_condition.hpp`; `applyActionConditionEffects` scales **positive** (exertion) deltas by it — `lround(delta × scale)`, weight 0.5f placeholder (Q6 for the rounding posture); negative (recovery) deltas pass unscaled (recovery is treatment, SIM-051's channel, not strength-governed exertion). `conditionPermitsAction` keeps its condition-only signature (SIM-032's type fact); feasibility follows indirectly — weaker agents tire into the existing gate sooner. The executor is untouched: it already calls the one function (§3.9) |
| D9 | **Agility scales per-agent movement speed** | `movementSpeed(agilityFraction)` in `movement.hpp`: `kDefaultMovementSpeed × centred(f, kAgilitySpeedWeight)` (weight 0.5f placeholder → 0.5–1.5 m/s). The read site is `updateMovement`'s budget computation, per moving agent, from the agent's **own** definition (invariant 10 holds). Neutral → 1.0 m/s exactly; determinism: per-agent fixed-order multiply inside the existing token-ordered loop. **Evasion is recorded, not built**: no evasion mechanic exists (SIM-045 owns hiding/detection interactions; the hook is agility's target-side detection term or a dodge — first-consumer rule) (§3.10) |
| D10 | **`kKnowledgeStaleDuration` is deferred with a record** | The ticket's awareness domain is "perception and detection calculations"; staleness is memory retention, not detection. The seam reservation (`knowledge.hpp`) is acknowledged and the deferral recorded in the change map (Q1); awareness → per-agent staleness windows stays a future ruling, not silent rot (§3.11) |

### 1.5 Out of scope

1. **Personal objective generation** — SIM-020's D5 read contract (own `AgentState`, own `KnowledgeBase`, own holdings) is untouched: attributes are capabilities, not beliefs; the candidate set stays attribute-invariant. Attributes affect *choice* (scoring), never *proposal*. The deferred "personal need" generator is a needs/vitals **fact** input (its own ticket), not an attribute-bias mechanism.
2. **Relationship arithmetic** — which dimensions modulate which factors, and toward which targets' semantics, is SIM-037's (ruling 13's arithmetic half). This ticket passes the value; it does not read it in any formula.
3. **Personality and physical-condition context fields** — SIM-037's additive extension of `EvaluationContext`; this ticket ships no trait/condition field.
4. **Noise mechanics** — M1 perception has no noise model (visual, same-room only); stealth's "noise" half is a change-map entry for the ticket that introduces noise (SIM-040/045 territory). The visibility half ships (§3.7).
5. **Evasion** — no mechanic exists; recorded hook only (D9).
6. **Graded observation confidence** — `kDefaultObservationConfidence` stays constant; the graded-semantics seam stays recorded for a future perception ticket.
7. **Attribute cost pricing** — action duration/cost estimates stay global tables; SIM-032 D11's deferral stands (a strong character does not get cheaper plans).
8. **Attribute progression / runtime mutation** — the plan's open question stays open; the authored set is the baseline.
9. **Threat-side resolution** — SIM-039 extends `findAttributeSet`'s chain with a `ThreatState` arm; no signature changes here (`EntityId` posture already carries it).
10. **Editor surface** — no editor change; attributes already ride `CharacterProperties`.
11. **Group fear, relationships dynamics, leadership in SIM-034's system** — SIM-034's boundary ("distinct from leadership") stands; SIM-050 reads leadership through the access path when it lands.

## 2. Ground rules inherited

- **Neutral preservation is the backward-compatibility mechanism**: every formula is centred on 0.5 and exact there; every pre-existing test using neutral definitions must pass **unmodified**. New behaviour is observable only where explicit `AttributeSet`s are authored (SIM-038's territory).
- **Fail-closed everywhere**: unresolvable attributes → the neutral set (D1); unresolvable fear → 0.0f (shipped); absent relationship → neutral (SIM-035 D4); non-finite separations fail the range gate closed (shipped). Never a throw, never an invented value.
- **Purity at the boundaries**: scorers see values only (no world type in any signature — the include lists are the guard); planner search is pure; movement reads no cross-agent state. Attribute resolution happens in the system functions that own the site, never inside a pure formula.
- **Determinism**: fixed iteration order, single multiplies, no randomness; same setup + same operations ⇒ bit-identical results. Every new constant is a placeholder flagged for one-place editing (the SIM-032 Q3 / SIM-033 Q4 precedent).
- **The glossary's vocabulary**: attribute, character, agent, evaluation context, factor — no new domain terms are introduced; `CONTEXT.md` needs no new entry (§4.3).

## 3. Design

### 3.1 The two landing zones

SIM-036's seven domains fall into exactly two shapes, both pre-recorded by shipped tickets:

1. **Seam-constant replacements** — perception range, movement speed, planner bounds, condition exertion. Each site already reads a named constant that its header bills for attribute replacement; the replacement is a pure function of the relevant fraction, wired at the single read site, with the constant surviving as the neutral baseline.
2. **The evaluation context** — bravery (risk) and leadership (social benefit) enter the scorer through `EvaluationContext`, the seam SIM-022 built and SIM-033 exercised; the relationship value joins them by owner ruling (ruling 13).

Include-direction check (the structural guard on shape 2): `attribute.hpp` and `relationship.hpp` include only `core/ids.hpp`, `core/status.hpp` and the standard library, and forward-declare `WorldState` — `objective_scoring.hpp` can carry `AttributeSet` and `Relationship` fields while its "cannot name world types" purity holds. Verified against both headers before this proposal was written.

### 3.2 The central resolver — `attributeFractionsOf` (D1)

```cpp
// character.hpp, beside findAttributeSet
std::array<float, kAttributeCount> attributeFractionsOf(
    const WorldState &world, EntityId id) noexcept;
```

`findAttributeSet` + `attributeFraction` per kind, in `kAllAttributes` order. Resolution failure (invalid, stale, foreign, garbage, dead entity, non-character) yields **all 0.5f** — the neutral set's fractions — because `AttributeSet::neutral()`'s doctrine is that unresolvable means *average*, not degenerate, and because every mapping is exact at neutral: a fail-closed fallback that changed behaviour would be a second scale rule.

This is AC3's "centralised" made concrete: one path, one test surface (T1), and every consumer below resolves through it. The divergence from SIM-033's `braveryFractionOf` (fail-closed 0.0f, shipped, .cpp-local) is deliberate and recorded (Q5): that resolver predates the neutral-fallback doctrine and its 0.0f is fear's shipped neutral ("no fear"); it stays untouched rather than re-pinning shipped behaviour.

### 3.3 The context extension (D2)

```cpp
struct EvaluationContext {
  float fearFraction = 0.0f;                          // SIM-033 — shipped
  AttributeSet attributes = AttributeSet::neutral();  // SIM-036 — all seven
  Relationship towardTarget = Relationship::neutral();// SIM-036 — per-candidate (D5)
  // SIM-037 extends additively: personality, condition.
};
```

Both new fields keep the aggregate's discipline (trivially copyable, plain data, neutral default → scores computed without them are bit-identical). `AttributeSet` and `Relationship` are validate-once values exactly like `PhysicalCondition` and the rest of the M3 lineage — no re-validation at the arithmetic site, the invariant is structural.

The chain tier (`runDecisionSelectionTraced`) resolves all three families from the world in one place — `fearFraction` (shipped), `attributeFractionsOf`/`findAttributeSet` (D1), `findRelationship` per candidate (D5) — preserving SIM-033's division: the chain reads the world, the scorer sees values.

### 3.4 Bravery → risk evaluation (D3)

The shared arithmetic path (both scorer overloads funnel through it) gains the bravery term at the risk site, composed with the shipped fear damping in pinned order:

```
fearDamp   = (1 − clamp(fearFraction) × kFearRiskDamping)     // shipped, unchanged
braveryMod = 1 + (braveryFraction − 0.5) × 2 × kBraveryRiskWeight
risk       = kUnitClamp(clamp(row.risk) × fearDamp × braveryMod)
```

- Neutral bravery (0.5) → `braveryMod` is exactly 1.0f → the factor is bit-identical to today's.
- Brave (1.0) → `1 + w`; timid (0) → `1 − w` — the centred shape reads as *bravery strengthens the risk pull, timidity weakens it*: the shipped model treats the risk factor as a pull (psychology.md's SIM-033 billing — "fear damps that pull"), and bravery is the personality-side counterweight amplifying what fear damps, mirroring SIM-033's own bravery billing (slower fear accumulation, faster recovery). This is the ticket's "risk evaluation" domain in both directions without ever becoming immunity or a probability.
- `kBraveryRiskWeight = 0.25f` — gameplay placeholder, one place, flagged (SIM-033 Q4 precedent).
- Fear response itself (accumulation damping, recovery, reassurance) is SIM-033's shipped territory — inherited, untouched; the ticket's "bravery modifies fear response **and** risk evaluation" is discharged across SIM-033 (shipped) and this site.
- The breakdown keeps explaining itself: the kRisk row's `raw` is the modulated value (SIM-033's recorded semantics); un-modulated priors stay recoverable from terms + context.
- Why not a seventh factor: per-agent constants are constant across one evaluation set, and a constant shift leaves every pairwise difference — and therefore the winner and margin — unchanged (SIM-033's decision-inertness rationale, inherited).

### 3.5 Leadership → social benefit (D4)

```
kSocialObjectiveTypes[ObjectiveType]  // closed, completeness-asserted; today: {kFollow: true}
benefit = kUnitClamp(kUnitClamp(row.benefit) × centred(leadership, kLeadershipSocialBenefitWeight))
          for social types; unchanged for the rest
```

`kLeadershipSocialBenefitWeight = 0.25f` placeholder. The table is the policy key (the `kActionConditionGated` pattern): "which goal types count as coordination" is authored data, and a future coordination goal extends the table with one entry — never a scattered `if`. Non-social types' benefits are bit-identical at every leadership value (pinned, T4). SIM-050 (group cohesion) remains the group-level consumer through the access path; this is the decision-side landing only.

### 3.6 The relationship seam (D5)

**Why per-candidate.** Relationships are directed pairs (`A.map[B]`, SIM-035 D3/D4); the only candidates that consume them are agent-targeted (`kFollow`'s `EntityTarget` today). A per-agent aggregate would either average away direction or invent a scalar no relationship semantics produce; the honest input is "the agent's relationship toward *this candidate's* target".

**Resolution at the chain tier.** Per candidate: `EntityTarget` → `findRelationship(world, agent, target.entity)` — SIM-035's fail-safe pair query (null for absent pair, dead target, garbage token → `Relationship::neutral()`, the absent-pair-is-neutral doctrine); any other target payload (`RoomTarget`, `StayTarget`, `PointTarget`, `AreaTarget`) → neutral, unconditionally.

**Mechanics — no signature changes.** `EvaluationContext.towardTarget` is per-candidate, so the chain scores through the existing per-candidate entry point `scoreObjective(entry, terms, context)` in a loop mirroring the set's order (held slots, then production order) and assembles the same `ObjectiveScoreSet` shape `scoreObjectiveSet` produces — the mirror contract, SIM-029's diagnostics flattening and the determinism facts all survive. `scoreObjectiveSet` itself stays for other callers (tests, future inspectors) with the neutral field.

**Score-inert until SIM-037.** No arithmetic reads `towardTarget` in this ticket; T9 pins both halves — resolution correctness (real value flows, absent/garbage → neutral) and inertness (a real relationship produces bit-identical scores to neutral). SIM-037 then writes only arithmetic: which dimensions modulate which factors, per its own design.

### 3.7 Awareness + stealth → one detection calculation (D6)

```cpp
// perception.hpp
float effectivePerceptionRange(float awarenessFraction,
                               float stealthFraction) noexcept;
// = kPerceptionRange × (1 + (a − 0.5) × 2 × kAwarenessRangeWeight)
//                   × (1 − (s − 0.5) × 2 × kStealthVisibilityWeight)
```

One function, two attributes — the ticket's "shared evaluation functions rather than scattered unrelated bonuses" taken literally for the detection domain: there is exactly one range calculation, and both inputs feed it. Weights 0.3f placeholders → range spans [0.49, 1.69] × `kPerceptionRange` over the full attribute domain.

The wiring is one site: `detectSameRoom`'s range gate (`perception.cpp`) reads `effectivePerceptionRange(observerAwareness, targetStealth)` instead of the bare constant. Observer awareness resolves once per observer (through D1's resolver); target stealth resolves per target through the same resolver — both through the observables seam the rule already uses for target state, so no new read path appears. Everything around the gate is untouched: the boundary stays inclusive, non-finite separations still fail closed, the LOS and same-room rules stand, `kPerceptionRange` survives as the neutral anchor (at 50/50 the function returns it exactly).

`updatePerception`'s stamped confidence stays constant (out-of-scope item 6); the graded-semantics seam stays recorded.

### 3.8 Intelligence → search reach (D7)

```cpp
// goap_planner.hpp
constexpr PlanningBounds planningBoundsFor(float intelligenceFraction) noexcept;
// neutral → {32, 4096} exactly; below neutral: maxSteps shrinks linearly
// toward a floor of 1; at or above neutral: the default (Q4).
```

Problem-solving **capacity** is search reach: an agent that cannot plan long chains gets fewer steps to search them in, and `kNoPlan`/`kDepthLimit` reports it decisively (SIM-025's bounded-search guarantee — no hang, no unbounded memory). Above-neutral agents keep the default bounds: the shipped caps are "generous for M2", and expanding them would multiply search cost for no acceptance criterion (Q4 records the rejected bidirectional reading).

The wiring is caller-side and one site: `plan_manager.cpp`'s `PlanningContext` construction replaces `PlanningBounds{}` with `planningBoundsFor(attributeFractionsOf(...)[kIntelligence])`. The planner's search, `SimState` (`{room, moving, doors}` — no attribute or condition fields), cost policy, grounding and tie-breaks are untouched; "not specialised skill success" holds because no cost estimate, duration or effect is attribute-priced (out-of-scope item 7).

### 3.9 Strength → exertion (D8)

```cpp
// physical_condition.hpp
constexpr float exertionScale(float strengthFraction) noexcept;
// = 1 − (f − 0.5) × 2 × kStrengthExertionWeight  (weight 0.5f → scale ∈ [0.5, 1.5])
```

Applied at `applyActionConditionEffects` — the module's **single mutation path** and the executor's only contact with condition effects: positive (exertion) deltas become `lround(delta × scale)`; negative (recovery) deltas pass unscaled — recovery is the reserved treatment channel (SIM-051), not strength-governed exertion, and no negative delta exists in `kActionConditionEffects` today (Q6 pins the rounding posture and the neutral exactness: scale 1.0 ⇒ `lround(delta)` ⇒ the shipped delta).

**Feasibility follows through the existing gate, deliberately.** `conditionPermitsAction` keeps its condition-only signature — SIM-032's "independence from attributes is a type fact" survives. A weak agent exhausts sooner (larger deltas) and is refused by the *same* gate sooner; the planner's snapshot consult and the executor's step-start question are unchanged. The rejected alternative — strength inside the gate — would break that type fact and duplicate the gate at both call sites; the indirect route gives the ticket's "feasibility and exertion" with one mechanism (Q6 records the flag).

Consequence worth recording: since fatigue is not simulated within a search (SIM-025's `SimState` has no condition fields), strength has no intra-search effect — a plan made fresh can still be executed into a fatigue refusal at a later step boundary, which SIM-032 already designed for. SIM-036 changes how fast agents reach that boundary.

### 3.10 Agility → movement speed (D9)

```cpp
// movement.hpp
float movementSpeed(float agilityFraction) noexcept;
// = kDefaultMovementSpeed × (1 + (f − 0.5) × 2 × kAgilitySpeedWeight)
// weight 0.5f → 0.5–1.5 m/s over the domain; neutral → 1.0 exactly.
```

The read site is `updateMovement`'s budget computation: per moving agent, in the existing token-ordered loop, the agent's **own** definition's agility resolves through D1's resolver — invariant 10 holds (no cross-agent read; own state is exactly what the invariant permits), determinism holds (per-agent fixed-order multiply; positions still written only through `setLocation`). Legs, crossings, door handling and the budget's shape are untouched; `kDefaultMovementSpeed` survives as the neutral anchor.

**Evasion is recorded, not built.** No evasion mechanic exists anywhere in the simulation (SIM-045 owns hiding/detection interactions; SIM-039+ owns threats). Building a target-side agility term now would invent reads with no consumer — the first-consumer rule's exact case. The change map records the two candidate shapes (agility as a target-side detection term alongside stealth, or a dodge/evasion roll under SIM-045) for whichever ticket lands first.

### 3.11 `kKnowledgeStaleDuration` — deferred with a record (D10)

The seam's header bills it for attribute replacement alongside the other two constants, and SIM-030's proposal lists it among the three SIM-036 replaces. This proposal defers it: the ticket's awareness domain is "perception and detection calculations", and a fact's staleness window is memory retention — downstream of detection, with no detection semantics to modify. Wiring it would mean per-agent resolution inside knowledge's query and prune paths (wider blast radius: planner, generation and executor all consult staleness) for a mapping the ticket does not ask for. The deferral is recorded here and in `knowledge.md`'s seam note so the reservation does not rot silently; awareness → per-agent windows stays a future ruling (Q1).

### 3.12 The no-universal-bonus argument (AC4)

The AC is protected structurally, not by discipline:

- Each attribute feeds **exactly one** arithmetic site: bravery → the risk raw; leadership → the social benefit raws; awareness + stealth → the perception range; intelligence → the bounds; strength → the exertion deltas; agility → the speed. There is no shared multiplier, no `performanceBonus(f)` helper, no code path through which one attribute's value can reach another domain's arithmetic.
- The resolver returns the full set, but a resolver is not an effect: every consumer picks one index (or the one function's two inputs). T10 pins this per attribute — vary attribute A, and every number outside A's domain is bit-identical. It is the mirror of SIM-022's factor-independence pin, one layer up.
- The five attributes with no scorer arithmetic (awareness, stealth, intelligence, strength, agility) are *more* protected than if they had some: their only reach is their own system's single site.

### 3.13 Guarantees

1. **Neutral preservation**: neutral `AttributeSet` ⇒ every output bit-identical to pre-SIM-036 (range 10.0 m, speed 1.0 m/s, bounds {32, 4096}, unscaled deltas, unmodulated scores). Pinned per domain (T2) and by the regression suite passing unmodified.
2. **Monotonicity**: each attribute moves its domain's output monotonically in the authored direction (T3–T8).
3. **Domain isolation (AC4)**: varying one attribute leaves every other domain bit-identical (T10).
4. **Purity**: no scorer signature names a world type (include lists unchanged in direction); the planner stays pure; movement reads no cross-agent state.
5. **Determinism**: same world + same operations ⇒ bit-identical results; no randomness anywhere in this ticket.
6. **Fail-closed**: unresolvable attributes → neutral; absent relationship → neutral; non-finite inputs → the shipped gates behave as before.
7. **No new events, no new systems, no turn changes**: nine systems stay nine; the event catalog is untouched.

## 4. Files

### 4.1 Files

| File | Change |
|---|---|
| `include/barricade/world/character.hpp`, `src/world/character.cpp` | `attributeFractionsOf` (D1) |
| `include/barricade/world/objective_scoring.hpp`, `src/world/objective_scoring.cpp` | Context fields (D2), risk composition (D3), social benefit (D4), `kSocialObjectiveTypes` table |
| `src/world/objective_selection.cpp` | Chain tier: resolve attributes + per-candidate relationship; mirror-preserving scoring loop (D5) |
| `include/barricade/world/perception.hpp`, `src/world/perception.cpp` | `effectivePerceptionRange` + gate site (D6) |
| `include/barricade/world/movement.hpp`, `src/world/movement.cpp` | `movementSpeed` + budget site (D9) |
| `include/barricade/world/goap_planner.hpp`, `src/world/plan_manager.cpp` | `planningBoundsFor` + context construction site (D7) |
| `include/barricade/world/physical_condition.hpp`, `src/world/physical_condition.cpp` | `exertionScale` + apply path (D8) |
| `include/barricade/world/attribute.hpp` | Doc-comment updates only (the "SIM-036 owns the mappings" notes now resolve); no behaviour change |
| `tests/test_attribute_modifiers.cpp`, `tests/CMakeLists.txt` | New suite (tag `[attribute-modifiers]`) |
| `tests/test_perception.cpp`, `test_movement.cpp`, `test_objective_scoring.cpp`, `test_objective_selection.cpp`, `test_goap_planner.cpp`, `test_physical_condition.cpp` | Seam-level additions |
| `docs/systems/attribute-modifiers.md` | New system doc |
| `docs/systems/attributes.md`, `perception.md`, `movement.md`, `planning.md`, `objectives.md`, `physical-condition.md`, `knowledge.md`, `relationships.md` | Seam-note and billing corrections (leadership's "no consumer yet" line, `relationship.hpp`'s boundary note, the three seam constants' statuses) |
| `CONTEXT.md` | No change expected (§4.3) |

### 4.2 New API surface at a glance

```cpp
// character.hpp
std::array<float, kAttributeCount> attributeFractionsOf(
    const WorldState &world, EntityId id) noexcept;

// objective_scoring.hpp (fields added to the existing aggregate)
struct EvaluationContext {
  float fearFraction = 0.0f;                           // shipped
  AttributeSet attributes = AttributeSet::neutral();   // new
  Relationship towardTarget = Relationship::neutral(); // new
};
inline constexpr bool kSocialObjectiveTypes[kObjectiveTypeCount]; // kFollow: true

// perception.hpp
float effectivePerceptionRange(float awarenessFraction,
                               float stealthFraction) noexcept;

// movement.hpp
float movementSpeed(float agilityFraction) noexcept;

// goap_planner.hpp
constexpr PlanningBounds planningBoundsFor(float intelligenceFraction) noexcept;

// physical_condition.hpp
constexpr float exertionScale(float strengthFraction) noexcept;
```

Six functions, six named weights (`kBraveryRiskWeight`, `kLeadershipSocialBenefitWeight`, `kAwarenessRangeWeight`, `kStealthVisibilityWeight`, `kStrengthExertionWeight`, `kAgilitySpeedWeight`) — every gameplay number in one place each, every one flagged as a placeholder.

### 4.3 `CONTEXT.md` — draft entries

None. The ticket introduces no new domain term: every concept it touches (attribute, character, agent, factor, evaluation context, relationship) is already in the glossary. If implementation coins one, it lands here first (the SIM-032 §4.3 precedent).

## 5. Questions flagged for review

- **Q1 — `kKnowledgeStaleDuration`: defer or wire (D10).** The seam docs and SIM-030's proposal list it among the three constants SIM-036 replaces; the ticket's awareness domain ("perception and detection calculations") does not cover memory retention. **Recommended: defer with the record** (§3.11) — wiring means per-agent resolution inside knowledge's query/prune paths (consulted by planner, generation and executor) for a mapping the ticket does not ask for. If the owner wants it wired, it is additive to this proposal: one resolver read at the two staleness sites, neutral-exact, same shape as D6.
- **Q2 — Which goal types are "social" (D4).** `kFollow` only vs `kFollow` + `kStay`. **Recommended: `kFollow` only** — staying put is safety/holding behaviour, not coordination; the table makes extending it a one-entry act when a coordination goal exists.
- **Q3 — The ruling-13 scope line.** This proposal splits the owner ruling: SIM-036 ships the relationship **plumbing** (resolution + passing, score-inert), SIM-037 keeps the **arithmetic** and the personality/condition fields. The alternative reading — SIM-036 also writes the relationship arithmetic — would pull SIM-037's core billing forward and leave SIM-037 with only personality/condition. **Recommended: the split**, with SIM-035's boundary note corrected to "SIM-036 ships the seam; SIM-037 owns the arithmetic". Reviewer confirmation requested since it amends a written ruling.
- **Q4 — Intelligence bounds: shrink-only vs bidirectional (D7).** **Recommended: shrink-only, capped at the default** — degradation for below-neutral is the meaningful half of "planning quality"; expanding shipped caps above neutral multiplies worst-case search for no criterion. Bidirectional scaling stays a one-line change in `planningBoundsFor` if review rules it in.
- **Q5 — The fail-closed divergence (D1).** `attributeFractionsOf` falls back to the neutral set; SIM-033's `braveryFractionOf` falls back to 0.0f. **Recommended: keep both, as stated** — the new doctrine ("unresolvable means average") follows `AttributeSet::neutral()`'s own billing and makes every fallback bit-identical to neutral behaviour; re-pinning SIM-033's shipped resolver would change shipped behaviour for no criterion.
- **Q6 — Strength rounding and the gate (D8).** `lround` on scaled deltas, positive-only, `conditionPermitsAction` untouched. **Recommended: as stated** — the neutral case is exact by construction (`delta × 1.0`), the type fact survives, and the indirect feasibility route gives both ticket words ("feasibility and exertion") with one mechanism. The rejected alternative (strength inside the gate) would need SIM-032's type-fact note rewritten and the gate duplicated at two call sites.

### 5.1 Notes for downstream tickets

- **SIM-037**: `EvaluationContext` now carries `attributes` and `towardTarget`; your additive fields extend the same aggregate (neutral defaults keep prior scores bit-identical per field — the discipline this proposal extends). The per-candidate resolution mechanism is proven by the chain loop; your arithmetic reads `towardTarget`'s dimensions against the candidate type. You own the diagnostics recording of the new fields and the evaluative-not-directive composition (SIM-033 guarantee 5).
- **SIM-038**: author explicit `AttributeSet`s via `tryCreate` (the battery's per-kind iteration covers every kind); your differentiation assertions can lean on T10's domain pins as the machine-checkable evidence, with SIM-029's records as the decision-side trace.
- **SIM-039**: `ThreatState` extends `findAttributeSet`'s chain — no signature change anywhere in this ticket's surface; `attributeFractionsOf` inherits the arm automatically.
- **SIM-040/041**: the noise model's first consumers are the recorded landing zone for stealth's other half; threat knowledge extends the observables seam D6 already reads through.
- **SIM-045**: evasion — the two recorded hook shapes (target-side detection term vs dodge roll) are yours to rule; agility's target-side shape composes with `effectivePerceptionRange`'s existing inputs.
- **SIM-050**: group cohesion reads leadership through `attributeFractionsOf` (or `findAttributeSet` directly); the decision-side landing (§3.5) is independent of it.
- **SIM-051**: recovery deltas are the reserved channel strength deliberately does not scale (§3.9); treatment mechanics own them.

## 6. Verification

### 6.1 New tests — `tests/test_attribute_modifiers.cpp`, tag `[attribute-modifiers]`

| # | Test | Pins |
|---|---|---|
| T1 | `attributeFractionsOf`: resolution through the catalog chain; fail-closed to all-0.5f for invalid/stale/foreign/garbage tokens, dead entities, non-characters | D1 |
| T2 | Neutral preservation, per domain: neutral set ⇒ range gate behaves at 10.0 m (inclusive edge), speed 1.0 m/s, bounds {32, 4096}, deltas unscaled, scores bit-identical to the pre-SIM-033 arithmetic baseline | §3.13 guarantee 1 |
| T3 | Bravery: risk raw increases monotonically with bravery, decreases below neutral; bit-exact 1.0 factor at 50; composes with fear (order pin: fear → bravery → clamp); breakdown kRisk row shows the modulated raw and still sums bit-exactly to the total | D3 |
| T4 | Leadership: `kFollow` benefit moves monotonically; every non-social type's benefit bit-identical at every leadership value | D4 |
| T5 | Awareness/stealth: boundary inclusivity preserved at the effective range; monotonic in each input; fail-closed non-finite separation unchanged; 50/50 ⇒ exactly `kPerceptionRange` | D6 |
| T6 | Intelligence: a goal needing a chain longer than the scaled `maxSteps` yields `kNoPlan`/`kDepthLimit` for low attributes and a plan at neutral; bounds bit-exact at 50 | D7 |
| T7 | Strength: strong agents accumulate less fatigue per completed action; neutral deltas exact; negative (recovery) deltas unscaled; `conditionPermitsAction` behaviour unchanged at every health/fatigue value | D8 |
| T8 | Agility: fast agents arrive on earlier turns; neutral speed exact; token-order determinism preserved (two-world bit-identical pin) | D9 |
| T9 | Relationship: `EntityTarget` candidates resolve the real relationship; absent pair, dead/garbage target and non-entity targets → neutral; **score-inertness** — a real relationship produces bit-identical scores to neutral | D5 |
| T10 | No universal bonus (AC4): for each of the seven attributes, varying it alone moves only its own domain's outputs — every other domain bit-identical | §3.12 |
| T11 | Context presence: all seven attributes reach the scorer's context through the chain; the five without scorer arithmetic move no score | D2 |
| T12 | Chain determinism: the per-candidate scoring loop reproduces `scoreObjectiveSet`'s mirror shape exactly (order, totals) for a neutral context | §3.6 |

### 6.2 Regression

The full existing suite must pass **unmodified** — neutral preservation (guarantee 1) is exactly the property the shipped fixtures exercise: every test character spawns with `AttributeSet::neutral()` and `RelationshipMap` empty, so every pre-SIM-036 number is the neutral case. Any failing pre-existing test is a neutral-preservation bug, not an acceptable behaviour change. The scoring/selection suites' bit-identical pins are the sharpest instrument here.

### 6.3 Commands

```sh
cmake -S . -B build && cmake --build build -j
./build/tests/barricade_tests                       # full suite — regression gate
./build/tests/barricade_tests "[attribute-modifiers]"  # the new battery
# sanitizers:
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined" && cmake --build build-asan -j
./build-asan/tests/barricade_tests "[attribute-modifiers]"
```

## 7. Implementation record

### 7.1 What shipped

**New:**

| File | Contents |
|---|---|
| `tests/test_attribute_modifiers.cpp` | 14 test cases (tag `[attribute-modifiers]`): T1 resolver + fail-closed battery, T2 normaliser, the pure-function pins (range/speed/bounds/exertion), T3 bravery (monotonic, neutral bit-exact, fear composition, breakdown sum), T4 leadership (social-only, monotonic), T10 domain isolation per attribute (AC4), T5 detection-gate integration (awareness widens, stealth shrinks — same-observer equal-distance control), T7 exertion integration (exact neutral deltas, `lround` floor effect, gate unchanged), T8 movement integration (arrival timing per agility band) + the two-world determinism pin, T9/T11/T12 the chain tier (mirror shape, relationship inertness, observable attribute resolution) |
| `docs/systems/attribute-modifiers.md` | The system doc: the resolution path, the normaliser, the mapping table, the context extension, each domain's landing, the recorded-not-built halves, the AC4 argument, neutral preservation |
| `docs/proposals/sim-036-attribute-modifiers.md` | This proposal |

**Modified:**

| File | Changes |
|---|---|
| `include/barricade/world/attribute.hpp` | `attributeFractionNormalised` — the consumer-side fail-closed normaliser (§7.2 #2); `<cmath>`; the enum intro now resolves its "SIM-036 owns the mappings" note |
| `include/barricade/world/character.hpp`, `src/world/character.cpp` | `attributeFractionsOf` (D1) — the central resolver, fail-closed to the neutral set |
| `include/barricade/world/objective_scoring.hpp`, `src/world/objective_scoring.cpp` | `EvaluationContext` gains `attributes` + `towardTarget` (D2, both neutral-defaulted, trivially-copyable/aggregate asserts hold); `kBraveryRiskWeight`, `kLeadershipSocialBenefitWeight`, `kSocialObjectiveTypes` + `kIsSocialObjective`; the risk composition (D3, order pinned fear → bravery → clamp) and the social benefit modulation (D4) |
| `src/world/objective_selection.cpp` | The chain tier (D5): resolves the authored attribute set; `relationshipTowardTarget` per candidate (`EntityTarget` → `findRelationship`, neutral otherwise); the mirror-preserving per-candidate scoring loop |
| `include/barricade/world/perception.hpp`, `src/world/perception.cpp` | `effectivePerceptionRange` + the two weights (D6); the gate's bound is the shared function — observer awareness resolved once per observer, target stealth per target |
| `include/barricade/world/movement.hpp`, `src/world/movement.cpp` | `movementSpeed` + `kAgilitySpeedWeight` (D9); the budget site reads the agent's own definition through the resolver |
| `include/barricade/world/goap_planner.hpp`, `src/world/plan_manager.cpp` | `planningBoundsFor` (D7) + the named `kDefaultPlanningMaxSteps`/`kDefaultPlanningMaxStates` (the `PlanningBounds` defaults); the context-construction site reads the planner's own intelligence |
| `include/barricade/world/physical_condition.hpp`, `src/world/physical_condition.cpp` | `exertionScale` + `kStrengthExertionWeight` (D8); `applyActionConditionEffects` scales positive deltas (`lround`), negative pass unscaled; the gate's signature untouched |
| `include/barricade/world/knowledge.hpp` | The D10 deferral record on `kKnowledgeStaleDuration`'s seam note |
| `include/barricade/world/relationship.hpp` | The boundary note corrected for ruling 13: the seam ships with SIM-036 (score-inert), SIM-037 owns the arithmetic |
| `tests/CMakeLists.txt` | `test_attribute_modifiers.cpp` registered (after `test_attributes.cpp`) |
| `tests/test_psychology.cpp` | The two chain-wiring tests' premises corrected for the authored hero (bravery 0) — §7.2 #5 |
| `tests/test_goap_planner.cpp` | T6's integration pin: the 4-step `ChainWorld` scenario under `planningBoundsFor` (intelligence 0 → `kDepthLimit`; 0.25 and 0.5 → the plan) — tagged `[planner][attribute-modifiers]` |
| `docs/systems/` | `attributes.md` (the mapping table, the normaliser, the posture), `objectives.md` (the context seam extended; the attribute posture), `perception.md` (the range row + the shared calculation), `movement.md` (the speed section), `planning.md` (the bounds row + the search section), `physical-condition.md` (the effect table + the mutation path + a posture bullet), `knowledge.md` (the deferral record), `relationships.md` (the seam shipped), `psychology.md` (SIM-036's billing, shipped without double-wiring), `characters.md` (the two obligation lines) |

No new canonical system (nine stays nine); no new events; no `simulation.hpp/.cpp`
or turn-resolution change; no `CONTEXT.md` change (§4.3's expectation held —
no new terms); no editor change.

### 7.2 Deviations and refinements

1. **Bravery direction — a proposal-internal contradiction, resolved
   against the shipped model.** §3.4's formula (`braveryMod = 1 +
   (f − 0.5) × 2 × w`) and its prose bullet ("brave (1.0) → `1 − w`")
   contradicted each other, and T3's row followed the prose. The shipped
   model decides it: the risk factor is a **pull** — under the
   positive-contribution arithmetic a higher risk raw raises the total
   (objectives.md's SIM-033 billing, verbatim) — fear damps that pull,
   and SIM-033 bills bravery as fear-*reducing* (accumulation resistance
   + recovery bonus). Bravery therefore **amplifies** the pull: the
   formula as written is correct, the prose was wrong, and the
   counterweight reading (bravery ↔ fear on one axis) is the coherent
   one. Fixed in the proposal (the D3 row, §3.4's bullet, T3's row) and
   in the `kBraveryRiskWeight` Doxygen; the implementation followed the
   formula throughout.
2. **`attribute.hpp` shipped the normaliser, not "doc comments only".**
   §4.1's row for the file said docs-only; `attributeFractionNormalised`
   (T2's fail-closed rule — the one thing keeping the modifier functions'
   open fraction door safe) landed there instead of being scattered
   across the six consumers. One rule, one home — the ticket's own AC3.
3. **The normaliser initially diverged from its own Doxygen.** The first
   implementation returned the neutral 0.5 for *every* out-of-range input;
   the documented spec (and T2) say finite out-of-range **clamps to the
   bound** (the `kUnitClamp` philosophy) and only non-finite falls to
   neutral. Caught in the bug-hunt pass; fixed. (`std::isfinite` in a
   `constexpr` function: verified on the project compiler — clang 21 —
   and on GCC 15 as a portability data point, C++20.)
4. **Q1–Q6 all shipped as recommended.** Staleness deferred with the
   record (D10); `kFollow` only (Q2); the ruling-13 split — SIM-036 ships
   the plumbing, SIM-037 the arithmetic (Q3); shrink-only intelligence
   bounds, capped at the default (Q4); both fail-closed doctrines kept
   (Q5); `lround`, positive-deltas-only, gate untouched (Q6).
5. **Test-side corrections during development** (not implementation
   bugs). `test_psychology.cpp`'s two chain-wiring tests carried stale
   premises: the fixture hero is authored **bravery 0**, so the
   pre-SIM-036 "fear-only context equals the chain's context" equivalence
   became a full-resolution mirror (fear + attributes); the fear
   arithmetic pins (0.6 → 0.15) survive untouched one level up, under a
   neutral-attribute context. The perception integration fixture needed
   `environment().compile()` — `hasLineOfSight` fail-safes on uncompiled
   rooms (no runtime, no walls, no sight), so an uncompiled fixture
   detects nothing at any range.
6. **T6's placement.** The `kDepthLimit` integration pin landed in
   `test_goap_planner.cpp` (the `ChainWorld` fixture's 4-step scenario,
   tagged `[planner][attribute-modifiers]` so the battery filter catches
   it) rather than in the new suite; the plan-manager wiring itself is a
   single resolver read — pinned by T1 (the resolver), T10 (the domain)
   and the pure-bounds test.

### 7.3 Verification

- Core build (`build/`, clang debug) — clean, no warnings.
- `./build/tests/barricade_tests "[attribute-modifiers]"` — **15 test
  cases, 391 assertions, all pass** (14 in the new suite + the planner
  pin).
- `./build/tests/barricade_tests` (full default suite) — **517 test
  cases, 266,101 assertions, all pass** (pre-SIM-036: 502/265,710 — the
  delta is exactly the new battery). The existing suite passes
  **unmodified** except the two psychology tests (§7.2 #5) — neutral
  preservation (§6.2) held.
- Tools build (`BARRICADE_BUILD_TOOLS=ON`, `build-tools/`) — **599 test
  cases, 267,125 assertions, all pass**: the core suite plus the
  `[editor]` suite, with no editor change needed (attribute resolution
  rides the existing catalog path).
- ASan/UBSan (`-fsanitize=address,undefined`,
  `-fno-sanitize-recover=all`, clang 21 — the `asan` preset's exact
  flags; the preset's pinned `clang++-19` is not installed on this host,
  the SIM-035 §7.2 #4 condition, untouched): the full default suite —
  **517 test cases, 266,101 assertions, all pass**, no memory or
  undefined-behaviour reports.

### 7.4 Review dispositions

- **Q1 (staleness)** — deferred with the record, as recommended: the
  deferral lives in `knowledge.hpp`'s seam note, `knowledge.md`'s
  staleness section and this proposal (§3.11); awareness → per-agent
  windows stays a future ruling.
- **Q2 (social types)** — `kFollow` only, as recommended; the table makes
  a future coordination goal a one-entry act.
- **Q3 (the ruling-13 split)** — shipped as recommended: SIM-036 passes
  the relationship value (per-candidate resolution, score-inert, pinned),
  SIM-037 keeps the arithmetic; `relationship.hpp`'s boundary note is
  corrected from "no decision seam until SIM-037" to "the seam ships with
  SIM-036; the first-consumer rule governs the arithmetic".
- **Q4 (intelligence bounds)** — shrink-only, capped at the default, as
  recommended; bidirectional scaling stays a one-line change in
  `planningBoundsFor`.
- **Q5 (the fail-closed divergence)** — both doctrines kept, as
  recommended: `attributeFractionsOf` falls to the neutral set; SIM-033's
  `braveryFractionOf` stays at 0.0f, untouched.
- **Q6 (strength rounding/gate)** — as recommended: `lround`,
  positive-deltas-only, `conditionPermitsAction`'s signature untouched
  (SIM-032's type fact survives, pinned).