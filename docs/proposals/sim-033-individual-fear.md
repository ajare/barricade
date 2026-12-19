# Implementation Proposal — SIM-033: Implement individual fear system

| | |
|---|---|
| **Ticket** | [#33 — SIM-033](https://github.com/ajare/barricade/issues/33) |
| **Milestone** | M3 — Character attributes and psychology |
| **Status** | Implemented. |
| **Depends on** | SIM-014 (#14, character knowledge base) ✅, SIM-030 (#30, committed `57d285b`, character attributes) ✅, SIM-031 (#31, committed `28bba67`, personality definitions) ✅, SIM-032 (#32, committed `1e63e4d`, physical condition) ✅ — the ticket's whole blocked-by list, all satisfied. |
| **Blocks** | SIM-034 (#34, group fear influence) and SIM-037 (#37, psychological decision modifiers) list this ticket as a direct dependency. SIM-069 (#72, condition-driven objective selection) **coordinates** rather than depends: its body rules that "whichever ticket lands first owns the decision-context seam" — §3.5 proposes this ticket as the seam's first owner (Q5). |

## 0. At a glance

The whole ticket in five lines:

1. Every character carries **psychology** as a runtime state component, attached at spawn beside `PhysicalCondition` — starting with one number: **fear** (0 = calm, 100 = overwhelmed; spawns at 0).
2. **One operation** writes it — `applyPsychologyDelta`, clamped, announced by `PsychologyChanged` — and **one rule-modulated channel** (`accumulateFear`) is how a perceived danger raises fear: bravery damps accumulation but never to zero (no immunity), emotional stability damps or amplifies it (a signed trait).
3. **One system** (`updateFear`, a new canonical slot after the knowledge prune) decays fear every turn — stability and bravery both accelerate recovery. When producers fall silent, fear returns to calm; while they persist, accumulation and recovery reach an equilibrium.
4. **One seam into decisions**: the traced selection chain resolves the agent's fear into a new `EvaluationContext` value; the scorer damps the **risk** factor's raw by it — a frightened agent weighs risk-attractive goals lower relative to safe ones. Fear 0 reproduces today's scores **bit-identically** (the neutral-context compatibility fact).
5. Fear **never gates or forces**: no planner or executor contact — it shifts preference between candidates and nothing else (the ticket's "input to decision evaluation rather than directly forcing an action"; SIM-037 composes further).

Everything psychology-related lives in **one new module** (`psychology.hpp/.cpp`, the SIM-032 D1 precedent). Shipped files get a bounded set of edits (§3.7): the event catalog append, the spawn attach, the scoring seam, the system registration. The producer question — what *raises* fear before threats exist (SIM-039/040) — is settled by the first-consumer rule and recorded as Q1.

## 1. Scope

The ticket's purpose, verbatim:

> Model fear as a changing psychological state that responds to perceived danger.

Its implementation details, verbatim:

> - Implement `PsychologyState` and `FearSystem`.
> - Track current fear and its changes over time.
> - Define fear accumulation from perceived threats and relevant observations.
> - Define recovery when danger subsides.
> - Use bravery to modify fear response and resistance, without turning bravery into immunity.
> - Expose fear as an input to decision evaluation rather than directly forcing an action.

Acceptance criteria, verbatim:

> - Fear responds to perceived danger.
> - Fear can recover over time.
> - Bravery modifies fear responses.
> - Fear influences objective evaluation.
> - Fear behaviour is reproducible and testable.

### 1.1 Terminology used in this proposal

- **Psychology** — an agent's current emotional state: runtime state attached at spawn, changed only through controlled operations. The glossary's pre-resolved term (`CONTEXT.md`: "psychology (SIM-033) says how it currently *feels*"); this ticket lands its entries (§4.3). Never "mood" or "emotion" (the glossary's avoid-list).
- **Fear** — the first axis of psychology: a 0–100 magnitude, 0 calm. The ticket's single dimension; the dimension enum is open for later axes (§3.1).
- **The accumulation channel** — `accumulateFear`: the rule-modulated write path through which a *perceived danger* raises fear (damped by bravery and emotional stability). Producers today are scenario authors and tests; SIM-034/039/040/044 wire the automatic ones (§3.3, Q1).
- **Recovery** — the per-turn decay `updateFear` applies: when producers fall silent ("danger subsides"), fear returns to calm (§3.4).
- **The seam** — `EvaluationContext`: the agent-state half of the decision context, carried into the pure scorer beside `EvaluationTerms` (the model half). Fear is its first field (§3.5).
- **Risk damping** — the scorer's one fear-modulated arithmetic site: the risk factor's raw is scaled by `(1 − fearFraction × kFearRiskDamping)` (§3.5).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `PsychologyState` | §3.1 — a validate-once value attached as an entt component at spawn (the `PhysicalCondition` precedent) |
| …and `FearSystem` | §3.4 — `updateFear`, the new canonical system (recovery tick; the accumulation rules live beside it) |
| Track current fear and its changes over time | §3.1/§3.2 — the component tracks the value; the only changes are controlled operations, each announced |
| Define fear accumulation from perceived threats and relevant observations | §3.3 — the accumulation channel is the contract through which perceived danger arrives; the observation-reading wiring lands with SIM-039/040 when classified threats exist (Q1, §3.8 change map) |
| Define recovery when danger subsides | §3.4 — unconditional per-turn recovery; producers silent ⇒ net decay to calm (Q3 records the gated alternative) |
| Bravery modifies fear response and resistance, without immunity | §3.3 — accumulation resistance is a fraction < 1 (pinned: bravery 100 still accumulates); §3.4 — bravery also accelerates recovery |
| Expose fear as an input to decision evaluation, not forcing actions | §3.5 — `EvaluationContext` + risk damping inside the pure scorer; §3.10 guarantee 5 — no planner/executor contact exists |
| AC: fear responds to perceived danger | §3.3 + Q1 — the channel is the response contract; tests drive it exactly as the perception pipeline will (the `applyConditionDelta`-after-spawn precedent, SIM-032) |
| AC: fear can recover over time | §3.4 — the recovery invariant (≥ 1 per turn whenever fear > 0) is a tested constant-range fact |
| AC: bravery modifies fear responses | §3.3/§3.4 rules + the unit battery over the full authored range |
| AC: fear influences objective evaluation | §3.5 + the seam tests — the relative shift (risky goals down more than safe ones) is pinned, not just the totals |
| AC: fear behaviour is reproducible and testable | §3.10 — integer state, pure rules, fixed order; determinism pins in §6 |

### 1.3 Decisions on record (inherited rulings that bind this design)

1. **Runtime state attaches at spawn, always present, never detached** (SIM-032 R1/D2, continuing `MovementState`/`Senses`/`KnowledgeBase`). Psychology joins the family; `spawnCharacter` attaches `PsychologyState::calm()`.
2. **Controlled operations are free functions taking `WorldState&`; queries are fail-safe null-returning** (the `findPhysicalCondition`/`findCharacter` posture: never throws, never UB, null at every step — invalid, stale, foreign, garbage, dead).
3. **Validate-once value types are the house lineage** (SIM-030 `AttributeSet`, SIM-031 `PersonalityDefinition`, SIM-032 `PhysicalCondition`): private default constructor (must be `constexpr` — SIM-030's build lesson), `tryCreate` all-or-nothing, a named default factory, equality pinned, literal-type discipline.
4. **Closed-enum discipline**: `kCount` sentinel, `kAll*` array, size and order `static_assert`s; an added dimension is a one-line enum change with automatic table coverage.
5. **One write path, event-only-on-change** (SIM-032 D6/D8): the component moves only through the clamped operation; the event is published only when the value actually moved — the event's name is a promise that something changed.
6. **Scale semantics** (SIM-031 D3's contrast): unsigned magnitudes for states of *being* (condition, and here fear — there is no meaningful "zero direction"), signed scales for *dispositions* (personality). Fear is unsigned; the traits that modulate it are signed, and the rules take the fractions, never re-derive scales.
7. **The first-consumer rule** (SIM-017, SIM-021 D7): no wiring ahead of a consuming ticket. This binds the producer question (Q1) and keeps fear out of generation rules and planning (SIM-037's territory).
8. **The scorer is pure; the decision context is its boundary** (SIM-021 §5.1 "self-contained (no re-querying)"; SIM-022 AC4/§3.6 — no `WorldState`, no agent, no clock in any signature). The seam extends what the *caller* supplies — the set, the terms, and now an agent-context value — never the world into the scorer.
9. **Terms are centralised; rule thresholds are module constants** (SIM-022 §3.3 for the table; SIM-032 D4/Q3 for named placeholder constants like `kMinHealthForAction`). Fear's damping and recovery constants follow the SIM-032 pattern: isolated, named, flagged as gameplay placeholders.
10. **The attribute/trait billing is already on record**: `docs/systems/attributes.md` bills `kBravery` to "SIM-033/034: fear response and resistance; group reassurance"; `docs/systems/personality.md` bills `kEmotionalStability` to "SIM-033: fear accumulation and recovery — composure under emotional load". This ticket honours both billings; SIM-034 takes the reassurance half of bravery's billing.
11. **Attributes and personality are definition data, resolved through the centralised access paths** (`findAttributeSet`, `findPersonalityDefinition` — the SIM-030/031 access contracts). The fear rules read fractions through these paths and nothing else; no code path derives one layer from another (the independence is structural).
12. **Fairness: ascending token order, own-state-only reads and writes** (the SIM-012/016/028 rules). `updateFear` writes only the processed agent's component.
13. **Score ≠ priority; scores are stored nowhere** (SIM-019 D3, SIM-022 guarantee 6): the seam passes a value into arithmetic; nothing about fear or any score is written back into the world's decision state by this ticket.
14. **Event catalog discipline** (SIM-005): payloads append to `AnyEvent` with the `kIsAnyEventAlternative` specialisation; the catalog is closed per release of the ticket.
15. **No runtime asserts in `src/`/`include/`**: guards are `static_assert` over authored tables and fail-closed runtime normalisation (`kUnitClamp` and the house's null-returning queries), nothing else.
16. **The glossary already references psychology** (SIM-033) in the `Attribute` and `Personality` entries — the term is pre-resolved; this ticket lands the **Psychology** and **Fear** entries (§4.3) without disturbing the existing cross-references.

### 1.4 Decisions proposed (flagged for review)

| # | Decision | Detail |
|---|---|---|
| D1 | One new module owns everything psychology-related | `psychology.hpp/.cpp`: the component, the write path, the accumulation and recovery rules, the system, the queries. Shipped files get bounded edits only (§3.7) |
| D2 | One unsigned 0–100 axis to start | fear (0 calm … 100 overwhelmed); `PsychologyValue = std::int32_t`; unsigned because fear is a magnitude of emotional state, not a disposition (inherited ruling 6) |
| D3 | `PsychologyDimension` closed enum | `kFear`, `kCount` + completeness asserts; later axes (if any ticket ever authors one) are one-line enum changes |
| D4 | **The write path** — `applyPsychologyDelta` | Validate-first, clamped through `PsychologyState::withDelta`, atomic; the only writes; emits `PsychologyChanged` only on actual movement (SIM-032 D6/D8 template) |
| D5 | **The accumulation channel** — `accumulateFear(world, agent, signal)` | The rule-modulated write: effective delta = signal damped by bravery (resistance < 1 — never immunity) and signed by emotional stability; negative signals are rejected (`kFailure` — the channel accumulates; calming goes through the raw write path); routes through D4 |
| D6 | **Recovery** — `fearRecoveryPerTurn` pure rule + `updateFear` system | Integer recovery per turn, accelerated by stability and bravery; constant ranges pin recovery ≥ 1 whenever fear > 0 (eventual recovery holds across the whole authored space); unconditional per turn (Q3) |
| D7 | `updateFear` is the new canonical system, sixth of eight | Registered after `updateKnowledge`, before generation: agent state refreshed on the turn's finalised facts, current before every consumer in the turn; ascending token order, own-state-only writes |
| D8 | **The seam** — `EvaluationContext` | A plain-data aggregate (trivially copyable, aggregate, the `EvaluationTerms` discipline) carrying `fearFraction` ([0, 1], normalised at the arithmetic site); a defaulted third parameter on the three scorer entry points; default = neutral |
| D9 | Fear modulates **risk**, at one arithmetic site | The risk factor's raw is damped by `(1 − fearFraction × kFearRiskDamping)` inside the shared scorer path; fear 0 ⇒ bit-identical to today (multiply-by-1.0f is exact); the direction assumes risk-as-appetite semantics (Q2) |
| D10 | The traced chain is the seam's only world-side caller | `runDecisionSelectionTraced` resolves `fearFraction(world, agent)` (fail-closed 0.0f) and passes the context; `runDecisionSelection` inherits it by delegation; the decision loop's call site is untouched |
| D11 | Queries — `findPsychologyState` + `fearFraction` | `EntityId` parameter per the `findAgent` precedent (SIM-039's threats resolve through the same signature); `fearFraction` is fail-closed 0.0f at every step where the component cannot be resolved |
| D12 | One event — `PsychologyChanged` | `{agent, dimension, before, after}` — the `PhysicalConditionChanged` shape; appended to the catalog (D4's emission rule) |
| D13 | Diagnostics unchanged | The damped risk raw is already visible in the existing per-factor breakdowns; recording the *context* (fear level itself) is SIM-037's billing ("record the relevant factors in decision diagnostics") — Q6 |
| D14 | No perception→fear wiring yet | The observation-reading danger rule has no classification to read until threats exist (SIM-039/040); shipping it empty would be wiring ahead of a producer (inherited ruling 7). Q1 records the trade-off; §3.8 maps exactly where the producers land |

### 1.5 Out of scope

- **Perception→fear wiring** (reading observations, classifying danger): lands with SIM-039/040, which author classified threats; `ThreatDetected` (catalogued in SIM-005, no emitter today) is a candidate channel (§3.8).
- **Group fear** (SIM-034): propagation and reassurance between agents; this ticket ships the state and the channel they will use.
- **Fear in generation rules** and **fear in planning/execution** (SIM-037): fear never gates, cancels or rewrites a plan here; the planner and executor are untouched.
- **Attacks → fear** (SIM-044): the first automatic producer besides group influence; lands as an `accumulateFear`/`applyPsychologyDelta` call at the attack resolution point.
- **Psychology dimensions beyond fear**: the enum is open (D3) but no ticket today authors a second axis; shipping speculative axes would be authoring data without a consumer.
- **Authored starting fear**: scenario authors call `applyPsychologyDelta` after spawn (the SIM-032 "no authored starting condition" posture).
- **Fear-level diagnostics records**: the selection pipeline record is unchanged (D13, Q6).
- **Fear → priority write-back**: forbidden by inherited ruling 13 (the two vocabularies never mix).
- **Recovery gating on "a signal arrived this turn"**: requires per-turn signal tracking with no consumer today; Q3 records the decision.
- **Threat fear**: whether threats carry psychology is SIM-039's authoring decision; the query signatures already cover them (D11).

## 2. Ground rules inherited

- **Determinism discipline** (SIM-003/012/022): no RNG, no clock, no hidden mutable state, bit-identical repeats; integer state and pure rules make the fear dynamics reproducible from the operation journal alone.
- **Event catalog discipline** (SIM-005): one appended payload, one variant alternative, one specialisation; delivery stays in phase 5 like every non-observation event.
- **Fail-closed posture** (the `rulePremiseHolds`/`findSet`/`kUnitClamp` precedents): garbage in contributes nothing and never throws — an unresolvable psychology component answers null (query) or 0.0f (fraction), never a panic and never an invented value.
- **Zero runtime asserts**: `static_assert` completeness over the dimension table; `kUnitClamp` is the scorer's fail-closed net for the context's float.
- **Definition/runtime separation** (SIM-010): bravery and stability are read from the immutable definition through the centralised access paths; psychology is the runtime state beside it; no layer derives from another.
- **The planner is pure** (SIM-025) and **the executor re-checks at step start** (SIM-027): both are untouched — fear has no contact with either (D5's guarantee).
- **Scoring stores nothing** (SIM-022 guarantee 6) and **selection stays pure** (SIM-023): the seam adds an input, not a store and not a policy.
- **The decision loop composes shipped surfaces** (SIM-028): its call site is unchanged; the seam lives below it, in the chain it already calls.
- **Test tiers** (SIM-007): unit (value + rule), system (turn behaviour), scenario (the decision shift end-to-end), named seeds, failure reproduction.

## 3. Design

### 3.1 `PsychologyState` — the component and its value (D1, D2, D3)

The `PhysicalCondition` shape, dimension for dimension:

- **`PsychologyValue = std::int32_t`** on 0–100 (`kMinPsychologyValue`/`kMaxPsychologyValue`): an unsigned magnitude of emotional state — fear has no meaningful "zero direction" the way personality's signed scale does (inherited ruling 6). Exact validation, trivial determinism, `constexpr` factories — the SIM-030 authoring discipline.
- **`PsychologyDimension`**: closed and append-only — `kFear`, `kCount` sentinel, `kAllPsychologyDimensions`, size and order `static_assert`s (the `PhysicalDimension` completeness discipline). SIM-034's group influence moves `kFear` — it needs no new axis; a future ticket that authors a second emotion is a one-line enum change with automatic table and test coverage.
- **`PsychologyState`**: validate-once value — the only construction paths are `tryCreate` (all-or-nothing; out-of-range input rejected, never repaired) and `calm()` (fear 0 — the spawn default, the `healthy()` analogue: "a character untroubled"). Storage is the enum-keyed array; `get`, `withDelta` (overflow-safe clamped pure rule — the SIM-032 implementation verbatim in shape), defaulted `operator==`, private `constexpr` default constructor (literal type).
- **Attachment**: `spawnCharacter` emplaces `PsychologyState::calm()` beside `PhysicalCondition::healthy()` (one emplace + comment — §3.7). Always present, never detached, for characters; SIM-039 decides whether threats carry one.

Why a component and not a `WorldState` member: psychology is per-agent state in the `MovementState`/`KnowledgeBase`/`PhysicalCondition` family — reached through the `EntityRegistry`'s entt seam, owned by nobody else. `WorldState` gains no member (SIM-032 set the precedent).

### 3.2 The write path — `applyPsychologyDelta` (D4, D12)

The single write path, the SIM-032 operation transposed:

- Validate-first (live character, component present — the `setLocation` shape: all checks are reads, nothing mutates until every check passes), then clamp through `PsychologyState::withDelta` and write atomically. A delta over the cap lands at the cap, under the floor at the floor: clamping is the semantics, never rejection.
- **Event semantics**: `PsychologyChanged{agent, dimension, before, after}` publishes only when the value actually moved — a clamped no-op at the floor (calm character, −5) applies, returns `kOk`, publishes nothing.
- The event is cause-agnostic on the bus: recovery, an accumulation, a scenario author's adjustment are indistinguishable there — the producer knows, and diagnostics read the stream (the `PhysicalConditionChanged` posture).

`accumulateFear` (D5) routes through it; `updateFear` (D6) routes through it. There is no second write path, so the clamping and event rules exist exactly once.

### 3.3 The accumulation channel — `accumulateFear` (D5)

The rule-modulated channel through which a **perceived danger** raises fear. One pure modulation rule plus one world operation:

```
effectiveDelta = round(signal
    × (1 − braveryFraction   × kBraveryAccumulationResistance)
    × (1 − stabilityFraction × kStabilityAccumulationWeight))
```

- `braveryFraction` — the agent's `kBravery` through `findAttributeSet` → `attributeFraction` ([0, 1]; fail-closed 0 when the definition cannot be resolved). `kBraveryAccumulationResistance = 0.75` — a placeholder (Q4): bravery 100 accumulates **25% of the signal, never 0%** — the ticket's "without turning bravery into immunity" is a constant-range fact, pinned by test.
- `stabilityFraction` — the agent's `kEmotionalStability` through `findPersonalityDefinition` → `tendencyFraction` ([-1, 1]; fail-closed 0). `kStabilityAccumulationWeight = 0.5`: a composed character (+100) accumulates half; a reactive one (−100) accumulates one and a half. The signed trait does signed work — the axis, not a quality (SIM-031 D3).
- `signal` is a `PsychologyValue` magnitude ≥ 0: **negative signals are rejected** (`Status::kFailure`, no write, no event — the channel accumulates; SIM-034's reassurance and any calming go through the raw write path, which is signed by nature).
- The world operation validates (live character, component present, signal in range), computes the effective delta with `std::lround` (one deterministic rounding op), and routes it through `applyPsychologyDelta`.

**Producers** (the state of the world at M3, stated plainly): there are no automatic producers today — characters perceive only characters, no threat classification exists, and `ThreatDetected` has no emitter. The channel's producers this ticket ship are **scenario authors and tests**; the automatic ones land where they belong (Q1, §3.8): SIM-034's group propagation, SIM-040/042's threat detection, SIM-044's attacks. This is the first-consumer rule applied exactly as SIM-032 applied it to authored starting condition ("scenario authors call `applyConditionDelta` after spawn").

### 3.4 Recovery and the system — `fearRecoveryPerTurn` + `updateFear` (D6, D7)

**The rule** — one pure function, integer arithmetic:

```
recovery = round(kBaseRecoveryPerTurn
    × (1 + stabilityFraction × kStabilityRecoveryWeight)
    × (1 + braveryFraction   × kBraveryRecoveryWeight))
```

`kBaseRecoveryPerTurn = 5`, both weights `0.5` (placeholders, Q4). The constant ranges guarantee **recovery ∈ [3, 11] for every authored bravery/stability** (worst case — stability −1, bravery 0: 5 × 0.5 × 1.0 = 2.5 → 3; best case — stability +1, bravery 1: 5 × 1.5 × 1.5 = 11.25 → 11; stability is *signed*, [−1, 1] via `tendencyFraction`) — the lower bound is what makes "fear can recover over time" true across the whole space, not just at neutral; the test battery pins it over the full range (a floor-hack would hide the trait's real effect; constant ranges express it structurally).

**The system** — `updateFear(WorldState&)`, registered sixth of eight (D7): walks live characters with the component in ascending token order and routes `−recovery` through `applyPsychologyDelta` (event-only-on-change makes the calm no-op silent). Own-state-only writes: the fairness argument extends unchanged (simulation.hpp's order holds).

**"Danger subsides"**: recovery is unconditional (Q3). A producer that fires every turn holds fear at an equilibrium (accumulation vs recovery); one that falls silent sees fear decay to calm. The gated alternative — recover only when no signal arrived this turn — needs per-turn signal tracking with no consumer today; if SIM-034 or SIM-044 ever needs it, the system is the single place to add it.

**Placement**: after `updateKnowledge`, before generation — psychology is agent state refreshed on the turn's finalised facts (positions, doors, beliefs all settled), current before every consumer in the turn (generation today reads none of it; the decision loop reads the fear fraction at selection). Placing it immediately before the decision loop would behave identically today; the knowledge-adjacent slot keeps "state systems before decision systems" and is already right for any future consumer earlier in the turn.

**Registration consequence**: the canonical order grows to eight systems; `runDecisionLoop` becomes the **eighth** canonical system. The stale count claims are normalised in the same edit: `decision_loop.hpp` says "sixth" (already wrong against `simulation.hpp`'s seven), `CONTEXT.md`/`docs/systems/decision-loop.md`/`decision-diagnostics.md` say "seventh" → all become "eighth"; `simulation.hpp`'s order list and `simulation.cpp`'s registration comments gain the new slot with its fairness note (§3.7).

### 3.5 The decision seam — `EvaluationContext` and risk damping (D8, D9, D10)

The ticket requires fear as an **input to decision evaluation**; the scorer's boundary (inherited ruling 8) says the input must arrive as a value the caller supplies. The seam:

**The value** — `EvaluationContext`, in `objective_scoring.hpp` beside `EvaluationTerms`:

```
struct EvaluationContext {
  float fearFraction;   // [0, 1]; normalised at the arithmetic site
};
```

Plain data — trivially copyable, aggregate, the `EvaluationTerms` static_asserts; default `EvaluationContext{}` is **neutral** (fear 0). One field today; SIM-037 adds personality/relationship/condition fields and SIM-036 attribute fields additively — the context is the decision-context seam SIM-069's body already anticipates ("a condition term in the evaluation context"; Q5 owns the sequencing).

**The arithmetic** — one site, in the shared scorer path (`scoreFromFactors`), on the **risk** factor only:

```
f      = kUnitClamp(context.fearFraction)            // fail-closed: NaN/±inf → 0 → no modulation
raw    = kUnitClamp(row.risk)                        // the existing clamp, unchanged
damped = kUnitClamp(raw × (1.0f − f × kFearRiskDamping))
```

`kFearRiskDamping = 0.75f` (placeholder, Q4): at full fear the risk factor contributes a quarter of its unmodulated raw; at fear 0 the factor is `(1 − 0) × raw` — **multiply-by-1.0f is exact in IEEE-754, so every shipped score is bit-identical under the neutral context** — the compatibility fact the existing determinism pins ride on. `kUnitClamp` is the existing fail-closed net; no new normalisation machinery.

**Why risk, and why this direction** (Q2 records the semantics question): the shipped six-factor arithmetic adds every factor's weighted raw with a strictly positive weight — risk is expressed as a **positive** contribution (the M2 priors read it as risk-attraction: investigate's 0.6 lifts it, stay's 0.1 barely). Under that arithmetic the only coherent fear expression is **damping risk attraction**: a frightened agent's risky goals lose more absolute score than safe ones (0.6 damps harder than 0.1), so selection shifts relatively toward safety — without touching the factor vocabulary, the weight-sum guard, or the sign convention. A seventh "fear" factor would be **decision-inert**: fear is per-agent, so its raw is constant across one set, a constant shift leaves every pairwise difference — and therefore the winner and the margin comparison — unchanged. If review rules that risk should read as repulsion (danger that *lowers* utility), the same single site flips; SIM-022 §3.9 already reserves the terms seam for that revisitation with SIM-036/037.

**The caller** — `runDecisionSelectionTraced` resolves `fearFraction(world, agent)` once per agent and passes `EvaluationContext{f}` to `scoreObjectiveSet`; `runDecisionSelection` inherits the behaviour by delegation (its doc pins it bit-identical to the chain); the decision loop's call site is untouched. The chain's purity contract is unchanged: the world is read at the chain tier, exactly as collection already does; the scorer still sees values only.

**What the breakdown shows**: the kRisk `FactorTerm` carries the damped raw — the explanation "I rejected this because risk weighed less than it looked" is readable from the existing record shape with no diagnostics change (D13; recording the fear level itself is SIM-037's, Q6).

### 3.6 The queries — `findPsychologyState` + `fearFraction` (D11)

- `findPsychologyState(world, EntityId) -> const PsychologyState*` — the `findPhysicalCondition` shape: `EntityId` per the `findAgent` precedent (a `CharacterId` converts implicitly; SIM-039's threats resolve through the same signature), null at every step — invalid, stale, foreign, garbage, dead, no component.
- `fearFraction(world, EntityId) -> float` — the seam's resolver: the component's `kFear` over 100, or **0.0f fail-closed** wherever the component cannot be resolved (an agent without psychology modulates nothing — the neutral-context behaviour, by construction).

### 3.7 Wiring — the edits to shipped files

| File | Edit |
|---|---|
| `events.hpp` | Append `PsychologyChanged` payload + `AnyEvent` alternative + `kIsAnyEventAlternative` specialisation (catalog discipline) |
| `character.cpp` | `spawnCharacter` emplaces `PsychologyState::calm()` beside `PhysicalCondition` (one emplace + comment) |
| `CMakeLists.txt` | `src/world/psychology.cpp` in `barricade_core`'s explicit source list |
| `objective_scoring.hpp/.cpp` | `EvaluationContext` aggregate + defaulted third parameter on the three entry points + the damping site in the shared path + header-doc update ("the decision context **is** the evaluation set plus the caller-supplied terms" → plus the caller-supplied agent context) |
| `objective_selection.cpp` | The traced chain resolves `fearFraction` → context → `scoreObjectiveSet` (one resolve + one argument) |
| `simulation.hpp/.cpp` | Register `updateFear` after `updateKnowledge`; canonical-order doc gains the slot with its fairness note; the count claims normalise (eighth canonical system — D7) |
| `decision_loop.hpp`, `CONTEXT.md`, `docs/systems/decision-loop.md`, `decision-diagnostics.md` | The stale "sixth"/"seventh canonical system" claims → "eighth" (D7) |
| `docs/systems/attributes.md`, `personality.md` | The consumer tables' intent rows become shipped facts (bravery → fear wiring; stability → accumulation/recovery wiring) |
| New at implementation | `docs/systems/psychology.md`; `CONTEXT.md` entries (§4.3) |

Untouched, deliberately: the planner, the executor, the decision loop body, the diagnostics store, the manager, the generation rules, `WorldState` (no member — psychology is a component).

### 3.8 The change map — where future changes land

| Future change | Lands at |
|---|---|
| SIM-034 group fear (propagation, reassurance) | Reads neighbours via `findPsychologyState`; writes via `accumulateFear`/`applyPsychologyDelta`; no new module, no new dimension (it moves `kFear`); the update-order fairness question is SIM-034's |
| SIM-037 psychological decision modifiers | Adds fields to `EvaluationContext` (personality, relationships, condition) — additive, neutral defaults; owns the diagnostics recording of the context (Q6) |
| SIM-036 attribute modifiers | Uses `findAttributeSet` per domain; **bravery's fear path is already wired here** — SIM-036 must not double-wire it; its attribute→domain table records the billing as satisfied |
| SIM-039/040/042 threat perception | Threats attach `PsychologyState` at spawn if authored (queries already take `EntityId`); the danger classification (threat definitions/knowledge) feeds `accumulateFear` at detection; `ThreatDetected` is the candidate event channel |
| SIM-044 attacks | Fear response at the attack resolution point via `accumulateFear`/`applyPsychologyDelta` — the first automatic character-side producer |
| A second psychology axis | One enum member + `kAllPsychologyDimensions` entry; tables and the test battery iterate the array — coverage follows automatically (D3) |
| Authored starting fear | Scenario authors call `applyPsychologyDelta` after spawn (SIM-032 posture) |
| Fear in generation rules | A generation rule reading `fearFraction` — SIM-037+ territory; `updateFear`'s placement is already before generation |
| Fear gating plans/execution | Would be a **new ruling** against this ticket's evaluative posture (D5/guarantee 5); the condition-gate precedent (`conditionPermitsAction`) is the shape it would take |
| Risk-semantics revisitation (appetite vs repulsion) | The single damping site (§3.5) + the terms seam SIM-022 §3.9 reserved; SIM-036/037 |
| Recovery gating ("only when no signal") | `updateFear` is the single place (Q3) |

### 3.9 What this ticket deliberately does not build

1. **Perception→fear wiring** — no classified danger exists to read (Q1, D14).
2. **A fear utility factor** — decision-inert as shown in §3.5; the factor vocabulary stays at six.
3. **Fear-driven replanning or interruption** — the executor and planner are untouched; plan interruption stays an executor/manager matter (SIM-026/027).
4. **Group effects** — SIM-034.
5. **Fear diagnostics records** — the existing breakdowns carry the damped raw; the context record is SIM-037's (Q6).
6. **Death/incapacitation at fear 100** — no ticket owns fear lethality; 100 is "overwhelmed", and like condition's health-0 posture, the scale's top means the rule bites hardest, not that anything ends.
7. **Randomised fear** — every rule here is deterministic; a stochastic fear model would need the `RandomService` and a per-agent stream, and no ticket asks for one today.

### 3.10 Guarantees

1. **Determinism**: integer state, pure rules, fixed system order, ascending token order — same setup + same operation journal ⇒ identical psychology state and identical event stream.
2. **Event-only-on-change**: `PsychologyChanged` publishes only when the value moved; the calm no-op is silent.
3. **Fail-closed everywhere**: unresolvable component ⇒ null query, 0.0f fraction, skipped system pass, neutral context — never a throw, never an invented value.
4. **Neutral-context compatibility**: fear 0 reproduces today's scores bit-identically (exact IEEE multiply); every shipped scoring/selection/diagnostics pin rides on this.
5. **Evaluative, never directive**: no planner, executor, manager or generation surface reads fear; fear shifts preference between candidates and nothing else.
6. **Independence is structural**: the rules take fractions as values; no code path derives psychology from attributes/personality/condition or vice versa (inherited ruling 11).
7. **One write path**: every change moves through `applyPsychologyDelta`; the clamping and event rules exist once.
8. **Scores stored nowhere** (SIM-022 guarantee 6 honoured): the context is a value in, a returned score out; nothing about fear enters the world's decision state.
9. **No runtime asserts**: `static_assert`s over the dimension table; `kUnitClamp` is the arithmetic site's net.

## 4. Files

### 4.1 Files

**New:**

| File | Contents |
|---|---|
| `include/barricade/world/psychology.hpp` | `PsychologyValue`, bounds, `PsychologyDimension` + completeness asserts, `PsychologyState` (validate-once value), `applyPsychologyDelta`, `accumulateFear` + modulation constants, `fearRecoveryPerTurn` + recovery constants, `updateFear`, `findPsychologyState`, `fearFraction` |
| `src/world/psychology.cpp` | The world operations and the system; the pure rules stay header-side (`constexpr` where the lineage demands) |
| `tests/test_psychology.cpp` | The test plan below — tags `[psychology]`, `[fear-system]`, `[fear-scenario]` |
| `docs/systems/psychology.md` | The concept doc (at implementation) |
| `docs/proposals/sim-033-individual-fear.md` | This proposal |

**Modified:** the bounded edit set of §3.7 — `events.hpp`, `character.cpp`, `CMakeLists.txt`, `objective_scoring.hpp/.cpp`, `objective_selection.cpp`, `simulation.hpp/.cpp`, the four count-claim docs, the two consumer-table docs, `tests/test_objective_scoring.cpp` (the seam cases), `CONTEXT.md` (entries at implementation).

### 4.2 New API surface at a glance

```cpp
// psychology.hpp
using PsychologyValue = std::int32_t;                    // 0..100
enum class PsychologyDimension : std::uint8_t { kFear, kCount };
inline constexpr PsychologyDimension kAllPsychologyDimensions[];
class PsychologyState {                                  // validate-once value
  static constexpr std::optional<PsychologyState> tryCreate(PsychologyValue fear);
  static constexpr PsychologyState calm();
  constexpr PsychologyValue get(PsychologyDimension) const;
  constexpr PsychologyState withDelta(PsychologyDimension, PsychologyValue) const;
};
const PsychologyState *findPsychologyState(const WorldState &, EntityId);
float fearFraction(const WorldState &, EntityId);        // fail-closed 0.0f
Status applyPsychologyDelta(WorldState &, CharacterId, PsychologyDimension, PsychologyValue);
Status accumulateFear(WorldState &, CharacterId, PsychologyValue signal); // rules applied
constexpr PsychologyValue fearRecoveryPerTurn(PsychologyValue fear, float stabilityFraction,
                                              float braveryFraction);
void updateFear(WorldState &);                           // the canonical system

// events.hpp (append)
struct PsychologyChanged { EntityId agent; PsychologyDimension dimension;
                           PsychologyValue before, after; };

// objective_scoring.hpp (seam)
struct EvaluationContext { float fearFraction; };       // default {} = neutral
UtilityScore scoreObjective(const ObjectiveEntry &, const EvaluationTerms & = ...,
                            const EvaluationContext & = {});
// ... the generated overload and scoreObjectiveSet likewise
```

### 4.3 `CONTEXT.md` — draft entries

(Landed with the implementation, per the SIM-032 §4.3 precedent; the glossary's existing `Attribute`/`Personality` cross-references to "psychology (SIM-033)" stay as they are.)

> **Psychology**:
> An agent's current emotional state — runtime state: attached at spawn beside `CharacterState`, changed only through controlled operations; never authored data, never part of the character definition. Psychology says how an agent currently *feels*; attributes say what it *can* do, personality how it *tends to* behave, and physical condition how the body currently allows it to act. Fear (SIM-033) is its first content; group influence (SIM-034) acts on the same state.
> _Avoid_: mood, emotion, attribute, temperament
>
> **Fear**:
> The fear axis of psychology (SIM-033): 0–100, 0 calm, 100 overwhelmed. Accumulated from perceived danger through the accumulation operation — damped by bravery (never to nothing: bravery is not immunity) and by emotional stability; recovered one turn's decay at a time whenever producers fall silent. Influences objective evaluation by damping the risk factor; it never gates, forces or removes an objective — it shifts preference, and nothing more.
> _Avoid_: panic, terror, mood, attribute

## 5. Questions flagged for review

- **Q1 — Producer posture for accumulation (the ticket's central call).** This proposal ships `accumulateFear` as the fear-raising channel with scenario authors/tests as today's producers, and defers the observation-reading wiring to SIM-039/040 (no threat classification exists; `ThreatDetected` has no emitter; first-consumer rule). The alternative — wire `updateFear` to read this turn's observations now against an empty danger table — would ship dead wiring whose AC demonstration is untestable. **Recommended: as proposed.** Reviewers wanting the AC "fear responds to perceived danger" demonstrated through the perception pipeline itself should say so before implementation starts; that ruling would pull a minimal danger-classification decision into this ticket.
- **Q2 — Risk-factor semantics.** The damping direction (§3.5) assumes the shipped positive-contribution arithmetic reads risk as attraction/appetite. If the intended semantics is repulsion (danger lowering utility), the single site flips sign — and the six-factor vocabulary itself needs a revisitation ruling (SIM-022 §3.9 reserved it for SIM-036/037). **Recommended: damping as proposed; the semantics revisitation stays billed to SIM-036/037.**
- **Q3 — Recovery gating.** Unconditional per-turn recovery (equilibrium model) vs "recover only when no fear signal arrived this turn" (needs per-turn signal tracking). **Recommended: unconditional** — simpler, deterministic, and "danger subsides" is expressed by producers falling silent; the gated rule can land in `updateFear` alone if SIM-034/044 ever need it.
- **Q4 — Tuning constants.** `kBraveryAccumulationResistance = 0.75`, `kStabilityAccumulationWeight = 0.5`, `kBaseRecoveryPerTurn = 5`, `kStabilityRecoveryWeight = 0.5`, `kBraveryRecoveryWeight = 0.5`, `kFearRiskDamping = 0.75` — gameplay placeholders in the SIM-032 Q3 spirit: named, isolated, one-number-editable, ranges pinned by tests. The recovery-constant ranges are chosen so recovery ≥ 1 across the whole authored space (structural eventual recovery).
- **Q5 — Seam sequencing with SIM-069.** SIM-069's body: "whichever ticket lands first owns the decision-context seam; the other composes on it." SIM-033 needs the seam for its AC; SIM-069 is open and unblocked. This proposal takes SIM-033 as first owner (`EvaluationContext` with `fearFraction`; SIM-069 adds a condition field additively). If SIM-069 is scheduled first, this ticket composes onto its context instead — the design is unchanged either way. **Reviewers to confirm the order.**
- **Q6 — Diagnostics scope.** Record the fear level (the context) in the selection pipeline record now, or leave it to SIM-037 ("record the relevant factors in decision diagnostics")? **Recommended: SIM-037** — the damped risk raw is already in the existing breakdowns, and the context record grows meaningfully when SIM-037 fills it.
- **Q7 — System placement.** `updateFear` sixth of eight (after the knowledge prune) vs immediately before the decision loop — identical behaviour today. **Recommended: knowledge-adjacent** (§3.4's rationale).

### 5.1 Notes for downstream tickets

- **SIM-034**: the state and channel are ready — read neighbours via `findPsychologyState`, write via `accumulateFear`/`applyPsychologyDelta`; the update-order fairness argument (who influences whom within a turn) is yours to make; consider whether influence reads this turn's or last turn's values.
- **SIM-037**: `EvaluationContext` is yours to extend (additive, neutral defaults keep prior scores bit-identical per field); you own the diagnostics recording (Q6) and any fear→generation wiring; the evaluative-not-directive posture (guarantee 5) is the line your composition must respect unless a review rules otherwise.
- **SIM-036**: bravery's fear path is shipped here — do not double-wire; your attribute→domain table should record the billing as satisfied by SIM-033.
- **SIM-039/040/042**: threat psychology is an authoring decision; the query signatures (`EntityId`) already cover threats; the danger classification feeds `accumulateFear` at detection — that is the moment the AC's "perceived danger" becomes automatic.
- **SIM-044**: attacks raise fear through the channel at the resolution point; the `PsychologyChanged` event is cause-agnostic on the bus, so attack-driven fear needs no new event.

## 6. Verification

### 6.1 New tests — `tests/test_psychology.cpp`

**`[psychology]` — unit (value, rules, operations):**

1. `tryCreate` bounds battery (−1/0/100/101 at both ends of the future enum's single axis), `calm()` == `tryCreate(0)`, equality pinned, literal-type/`constexpr` construction pinned (the SIM-030 build lesson).
2. `withDelta` overflow-safe extremes (±2^31-scale deltas at both bounds), clamping semantics, purity (no write, no event).
3. Dimension completeness: `kAllPsychologyDimensions` size/order `static_assert` exists; the test battery iterates the array (coverage follows any added axis).
4. `findPsychologyState` fail-safe battery: invalid, stale, foreign, garbage, dead, no-component — every step null, never UB (the ASan preset rides these).
5. `applyPsychologyDelta`: validate-first (failure ⇒ no state change, no event), clamped landing, **event-only-on-change** (floor no-op silent; cap no-op silent), `PsychologyChanged` payload exactness (before/after straddle the delta), `AnyEvent` membership.
6. `accumulateFear` rule battery: bravery 0/50/100 monotone damping; **bravery 100 still accumulates > 0 for any positive signal** (the no-immunity pin); stability −100/+100 amplifies/damps symmetrically around neutral; signal 0 and negative rejection (`kFailure`, no write); rounding determinism (same inputs ⇒ same delta, repeatedly).
7. `fearRecoveryPerTurn` pure table: monotone in stability and bravery; **recovery ∈ [3, 11] over the full authored range** (the structural eventual-recovery pin; recovery is fear-level-independent by construction — Q3's unconditional posture); integer determinism.
8. `fearFraction`: fail-closed 0.0f at every find-battery step; exact `fear/100` otherwise.

**`[fear-system]` — system (turn behaviour):**

9. Recovery to calm: fear 100, no producers, N steps ⇒ fear 0; `PsychologyChanged` events exactly match the movement (silent at the floor).
10. Equilibrium: repeated `accumulateFear` every step holds fear at the accumulation-vs-recovery balance (pinned value for fixed constants); silence after ⇒ decay resumes.
11. Ascending token order and own-state-only: two agents, fear written to one leaves the other untouched; the event stream order is canonical.
12. Component-less agent skipped without event (fail-closed system pass); dead agent skipped.
13. Reproducibility: same seed + same operation journal ⇒ identical state and identical event stream (the harness's event recorder compares).

**`[fear-scenario]` — scenario (the decision shift, `SimHarness`):**

14. Two characters, identical definitions except bravery; same `accumulateFear` signal ⇒ different fear after one turn (the bravery-modification AC end-to-end).
15. The selection shift: an agent with held candidates of differing risk priors (investigate vs stay) — as fear rises, the scored set shows the risk raw damped and the relative totals shift toward safety; pinned at the score level (the breakdown) and at the decision level where the margin allows (hysteresis respected — a shift below the margin holds, as SIM-023 rules).
16. Neutral compatibility end-to-end: a world stepped with no fear written produces the same decisions as the pre-SIM-033 baseline pins.

**Seam cases — `tests/test_objective_scoring.cpp` (extended, `[scoring]`):**

17. Neutral-context bit-identity: every existing score pin re-run with `EvaluationContext{}` equals the pinned value bit-for-bit (the compatibility guarantee as a test).
18. Damping arithmetic: fear 0.5/1.0 on a fixed entry shifts the kRisk raw by the exact formula; Σ contributions == total still bit-exact under damping; non-finite `fearFraction` (NaN/±inf) ⇒ no modulation (fail-closed via `kUnitClamp`).
19. Context independence: the context touches risk only — the other five factors' raws are unchanged at any fear level (the structural independence pin).

### 6.2 Regression

- The full suite green (`ctest`), including the existing scoring/selection/diagnostics determinism pins — they are the neutral-compatibility proof.
- The ASan/UBSan preset clean over the new battery (the fail-safe queries and the component reads are the UB surfaces).
- The editor fixture check unaffected (`check_fixtures` — no blueprint surface touched).

### 6.3 Commands

```sh
cmake --preset debug && cmake --build --preset debug
./build/debug/tests/barricade_tests "[psychology],[fear-system],[fear-scenario],[scoring]"
ctest --test-dir build/debug --output-on-failure
cmake --preset asan && cmake --build --preset asan   # sanitizer pass over the new battery
```

## 7. Implementation record

Implemented uncommitted for the user's review (the house posture — the
user commits SIM tickets). This section records what shipped, where it
deviated from the plan above, the verification numbers, and the review
dispositions (§7.4).

### 7.1 What shipped

| Area | File(s) | Content |
|---|---|---|
| The module | `include/barricade/world/psychology.hpp` (new), `src/world/psychology.cpp` (new) | `PsychologyValue` (int32, 0–100) + bounds; `PsychologyDimension` (`kFear`/`kCount`) + `kAllPsychologyDimensions` + completeness assert; `PsychologyState` (validate-once: `tryCreate`, `calm()`, `get`, overflow-safe clamped `withDelta`, defaulted `operator==`, private constexpr ctor); the constants `kBraveryAccumulationResistance = 0.75`, `kStabilityAccumulationWeight = 0.5`, `kBaseRecoveryPerTurn = 5`, `kStabilityRecoveryWeight = 0.5`, `kBraveryRecoveryWeight = 0.5`; `accumulateFearDelta` (constexpr pure rule); `fearRecoveryPerTurn` (pure rule, [3, 11] envelope); `findPsychologyState`, `fearFraction`, `applyPsychologyDelta`, `accumulateFear`, `updateFear`. |
| The event | `include/barricade/world/events.hpp` | `PsychologyChanged {agent, dimension, before, after}` — the three-place change (payload + variant arm + trait specialisation), appended after `PhysicalConditionChanged`. |
| Spawn attach | `src/world/character.cpp` | `spawnCharacter` attaches `PsychologyState::calm()` after `PhysicalCondition` — the runtime-state family, never detached. |
| The decision seam | `include/barricade/world/objective_scoring.hpp`, `src/world/objective_scoring.cpp` | `EvaluationContext { float fearFraction = 0.0f }` aggregate; `kFearRiskDamping = 0.75` + range asserts; the defaulted third parameter on all three entry points; the one damping site in `scoreFromFactors` (`kUnitClamp(kUnitClamp(row.risk) × (1 − fear × damping))`). |
| The traced chain | `src/world/objective_selection.cpp` | `runDecisionSelectionTraced` builds `EvaluationContext{fearFraction(world, agent)}` and passes it to `scoreObjectiveSet` — the only production context fill. |
| The system registration | `include/barricade/world/simulation.hpp`, `src/world/simulation.cpp` | `updateFear` registered sixth of eight (after `updateKnowledge`, before generation); generation → 7th, decision loop → 8th; "all eight systems". |
| Count normalisation | `include/barricade/world/decision_loop.hpp` | The stale "sixth" claims (×3) → "eighth" (§3.4's registration consequence). |
| Tests | `tests/test_psychology.cpp` (new, 17 cases, tags `[psychology]`/`[fear-system]`/`[fear-scenario]`), `tests/test_objective_scoring.cpp` (+3 seam cases, `[scoring]`), `tests/CMakeLists.txt`, `CMakeLists.txt` | §6.1's items 1–19 shipped as 16 + 3 cases (the mapping is 1:1; several planned items consolidated into one case each), plus T17 — the end-to-end registration case the review round added (§7.2). |
| Catalog pin | `tests/test_objective_selection.cpp` | The structural `std::variant_size_v<AnyEvent>` pin 27 → 28 (the counted three-place change). |
| Docs | `docs/systems/psychology.md` (new); `CONTEXT.md` (Psychology / Fear entries; decision loop "eighth"); `turn-resolution.md` (eight systems, the order table, fairness point 8, the dismissed-candidates list); `decision-loop.md`, `decision-diagnostics.md` ("eighth"); `attributes.md`, `personality.md` (SIM-033 recorded as the first consumer); `objectives.md` (the seam subsection); `event-system.md` (`PsychologyChanged`); `characters.md` (the SIM-033 reservation discharged); `perception.md` (the producer-posture note); `physical-condition.md` (the psychology link) | — |

### 7.2 Deviations and refinements from the plan above

1. **The recovery-range arithmetic was corrected mid-implementation.**
   The proposal's original range claim did not survive contact with the
   shipped formula: with stability *signed* ([−1, 1] via
   `tendencyFraction`), the worst case is stability −1, bravery 0:
   5 × 0.5 × 1.0 = 2.5 → 3 (round-half-away-from-zero), and the best case
   is stability +1, bravery 1: 5 × 1.5 × 1.5 = 11.25 → 11. The envelope is
   **[3, 11]**; §3.4 and §6.1 item 7 were corrected in the same edit and
   the test battery pins it over a dense sweep of the full input space
   (bravery 0–100 step 5, stability −100–100 step 5).
2. **`fearRecoveryPerTurn` ships without a fear parameter.** Recovery is a
   pure function of the two fractions — fear-level-independent, which is
   Q3's unconditional posture stated as a signature. §6.1 item 7's
   "× every fear level" phrasing was corrected accordingly (vacuously
   true, but misleading about the shipped shape).
3. **The accumulation rule's stability factor is signed in the shipped
   form.** D5's "signed emotional stability" ships as
   `(1 − stabilityFraction × kStabilityAccumulationWeight)`: positive
   stability damps accumulation (up to 50%), negative stability amplifies
   it (up to 1.5×). Both rules' factors are positive across the whole
   authored range, so a non-negative signal stays non-negative and the
   write path's clamping is the only bound.
4. **The event recorder reads *delivered* events — tests must settle the
   queue before counting.** The first test run failed six cases on this
   alone (queued `PsychologyChanged` events invisible to the recorder).
   The fixture gained a `settle()` helper (resolve-then-count, the
   physical-condition suite's pattern), and every counting point in the
   new file uses it. No production code changed — the bus's phase-5
   delivery is the shipped semantics.
5. **T10's equilibrium pins a cycle, not a single value.** Sustained
   +10/turn against recovery 5/turn holds fear at the cap-pinned cycle
   [95, 100] (the accumulation lands at the cap, the recovery steps one
   down) rather than at one fixed number; the test pins the cycle, the
   boundary clamp no-op at the cap, and the decay-to-calm after silence.
6. **Environment note (not a code deviation).** The presets pin
   `clang++-19`; this machine carries clang 21.1.8 at `/usr/bin/clang++`
   (the debug cache already resolved to it). Release and ASan were
   verified with an explicit compiler override; the clang-only policy is
   honoured (no GCC anywhere).
7. **A targeted review round added T17 and fixed a stale comment.** The
   first implementation's system tests called `updateFear` directly —
   the *registration* (sixth of eight, running within the full step
   lifecycle, delivering through phase 5) was verified by inspection
   only. The review round added T17 (`[fear-scenario]`): the canonical
   installation recipe over a compiled environment, fear written, steps
   run — decay pinned at exactly one recovery per step, events asserted
   through the real phase-5 delivery, the floor no-op pinned through the
   lifecycle. It also corrected `test_simulation.cpp`'s fixture comment
   ("now seven systems" → eight). The review otherwise confirmed the
   high-stakes claims: the damping site's clamp order and fail-closed
   normalisation, bit-identity at fear 0, the single production scoring
   path (the untraced entry delegates to the traced one — no bypass),
   the write path's validate-first ordering (no mutation before every
   check, publish-queued-never-dispatched), `withDelta`'s distance-to-
   bound overflow safety, and the [3, 11] envelope's exactness at its
   extremes (stability −1/bravery 0 computes 2.5 exactly; the interior
   has float-error slack of orders of magnitude).

### 7.3 Verification

Baseline before SIM-033: 451 cases / 262,652 assertions (the post-SIM-032
green).

| Gate | Result |
|---|---|
| `cmake --build build` (debug) | green, no errors |
| `./build/tests/barricade_tests` (full) | **471 cases / 264,831 assertions** green (+20 cases, +2,179 assertions — 17 in the new file, 3 seam cases in `test_objective_scoring.cpp`) |
| Release preset, full suite | green (471 / 264,831) |
| ASan+UBSan preset, full suite | green (471 / 264,831) |
| Event catalog pin | `test_objective_selection.cpp`'s `variant_size_v<AnyEvent>` assert updated 27 → 28 in the same edit |

### 7.4 Review dispositions

The seven flagged questions were dispositioned at implementation start per
the proposal's recommendations (the user's instruction: implement with the
recommended dispositions). One targeted review round ran post-implementation
(§7.2 item 7): the scorer seam and the write path — the high-stakes surfaces
— were re-derived against the code, and the one gap it found (the
registration's end-to-end coverage) is closed by T17.

- **Q1 (producer posture)**: as recommended — `accumulateFear` ships as
  the channel with scenario authors/tests as today's producers; no
  perception→fear wiring (no threat classification exists; the
  first-consumer rule holds until SIM-039/040).
- **Q2 (risk-factor semantics)**: as recommended — damping under the
  shipped positive-contribution arithmetic (risk reads as appetite);
  the six-factor vocabulary revisitation stays billed to SIM-036/037.
- **Q3 (recovery gating)**: as recommended — unconditional per-turn
  recovery; "danger subsides" is expressed by producers falling silent.
- **Q4 (tuning constants)**: as proposed — 0.75 / 0.5 / 5 / 0.5 / 0.5 /
  0.75, named and isolated; the recovery envelope came out [3, 11]
  (structurally ≥ 3, stronger than the question's "≥ 1" claim).
- **Q5 (seam sequencing)**: SIM-033 takes first ownership of
  `EvaluationContext` (it ships here); SIM-069 (#72) extends the same
  aggregate additively rather than opening a parallel seam.
- **Q6 (diagnostics scope)**: as recommended — unchanged; SIM-037 owns
  the context recording (the damped risk raw is already in the existing
  per-factor breakdowns).
- **Q7 (system placement)**: as recommended — `updateFear` sixth of
  eight, knowledge-adjacent; the stale count claims normalised to
  "eighth" in the same edit (§3.4's registration consequence).