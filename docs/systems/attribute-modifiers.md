# Attribute modifiers

SIM-036 (M3 — Character attributes and psychology) wires the attribute
layer into the systems that read it: the decision scorer, perception,
movement, planning and physical condition. The design proposal is
[sim-036-attribute-modifiers.md](../proposals/sim-036-attribute-modifiers.md);
the data layer itself is [attributes.md](attributes.md) (SIM-030). See
[CONTEXT.md](../../CONTEXT.md) for the Attribute term.

## The idea

An attribute is a *relative capability*, not a probability
([attributes.md](attributes.md)'s posture). SIM-036 turns each capability
into arithmetic in exactly one place — the **responsible system** that owns
the calculation's semantics (perception for detection, movement for budget,
the planner for search bounds, physical condition for exertion, the scorer
for factor raws) — and nowhere else. The three guarantees that shape every
row of the mapping table:

- **One resolution path.** Every consumer reads the agent's attributes
  through `attributeFractionsOf` — no site re-derives the component →
  catalog → definition chain, no site re-implements the scale rule.
- **One arithmetic site per attribute.** There is no shared multiplier and
  no `performanceBonus(f)` helper; one attribute's value cannot reach
  another domain's arithmetic (the no-universal-bonus guarantee below).
- **Neutral preservation.** Every mapping returns the shipped baseline
  bit-exactly at fraction 0.5 (attribute 50), so the pre-SIM-036 suite
  passes unmodified and new behaviour is observable only where explicit
  `AttributeSet`s are authored.

SIM-036 ships **no new events, systems, turn phases or `CONTEXT.md`
terms** — attributes were already inert authored data; this ticket gives
them consumers.

## The resolution path: `attributeFractionsOf` (D1)

```cpp
std::array<float, kAttributeCount> attributeFractionsOf(const WorldState &world,
                                                        EntityId id) noexcept;
```

`findAttributeSet` + `attributeFraction` per kind, in `kAllAttributes`
order — the centralised access SIM-030 reserved, now with its consumers.
**Fail-closed to the neutral set**: invalid, stale, foreign or garbage
tokens, dead entities and live entities without a `CharacterState` all
answer all-`0.5f` — unresolvable means *average*, never extreme, per
`AttributeSet::neutral()`'s doctrine. This differs deliberately from
SIM-033's `.cpp`-local `braveryFractionOf` (fail-closed `0.0f` — fear's
shipped neutral, "no fear"); that resolver predates the neutral-fallback
doctrine and stays as shipped (proposal Q5).

The parameter is `EntityId` per the `findAgent` precedent: a `CharacterId`
converts implicitly, and SIM-039's threats resolve through the same
signature once their state arm extends `findAttributeSet`.

## The consumer-side normaliser: `attributeFractionNormalised` (T2)

```cpp
constexpr float attributeFractionNormalised(float fraction) noexcept;
```

The six public modifier functions take fractions as values — the same
purity discipline as `attributeFraction` — so a caller can hand them
anything. This is the one rule keeping that open door fail-closed:

| Input | Answer |
|---|---|
| within [0, 1] | passes through bit-exactly (every `attributeFraction` result, every `attributeFractionsOf` entry) |
| finite, outside [0, 1] | clamps to the bound — "maximally aware" survives; the exact magnitude was out of scale anyway (the `kUnitClamp` philosophy) |
| non-finite (NaN, ±inf) | the neutral `0.5f` — the no-modulation input of every centred formula |

The non-finite branch is what keeps a domain from failing **open**: a NaN
perception range would make `separation > range` false for every target,
silently detecting everyone. Neutral is the safe answer because every
centred formula `1 + (f − 0.5) × 2 × w` (or its inverted twin) is `× 1.0f`
exactly at `f = 0.5`.

## The mapping table

| Attribute | Domain | Function | Site | Weight (placeholder) |
|---|---|---|---|---|
| bravery | risk evaluation | centred multiplier on the risk raw | `scoreFromFactors` ([objectives.md](objectives.md)) | `kBraveryRiskWeight = 0.25` |
| leadership | social benefit | centred multiplier on social types' benefit raw | `scoreFromFactors` | `kLeadershipSocialBenefitWeight = 0.25` |
| awareness | detection range | `effectivePerceptionRange(awareness, stealth)` | `detectSameRoom` ([perception.md](perception.md)) | `kAwarenessRangeWeight = 0.3` |
| awareness | search contest (searcher term) | centred multiplier on the contest chance — SIM-045 | `resolveSearch` ([action-execution.md](action-execution.md)) | `kSearchAwarenessWeight = 0.3` |
| stealth | detection range | same function, target side | `detectSameRoom` | `kStealthVisibilityWeight = 0.3` |
| stealth | search contest (defender term) | inverted centred multiplier on the contest chance — SIM-045 | `resolveSearch` | `kSearchStealthWeight = 0.3` |
| intelligence | search reach | `planningBoundsFor(intelligence)` | the plan manager's context construction ([planning.md](planning.md)) | shrink-only, capped at the default |
| strength | exertion | `exertionScale(strength)` | `applyActionConditionEffects` ([physical-condition.md](physical-condition.md)) | `kStrengthExertionWeight = 0.5` |
| agility | movement speed | `movementSpeed(agility)` | `updateMovement`'s budget computation ([movement.md](movement.md)) | `kAgilitySpeedWeight = 0.5` |
| agility | search contest (defender term) | inverted centred multiplier on the contest chance — SIM-045, the spent evasion hook (below) | `resolveSearch` | `kSearchAgilityWeight = 0.3` |

Every weight is a **gameplay placeholder** in the SIM-032 Q3 / SIM-033 Q4
sense: one number per function, isolated in the responsible system's
header, flagged, editable in one place. (The SIM-045 contest constants are
the one exception to "header" — they live in the executor's `.cpp`
beside the draw, the `kAttackStreamKey` posture; same placeholder
status, flagged SIM-063.)

## The decision context: attributes and the relationship seam (D2, D5)

`EvaluationContext` — the scorer's agent-state input (SIM-033's seam) —
grows two fields, both defaulting to neutral:

```cpp
struct EvaluationContext {
  float fearFraction = 0.0f;                        // SIM-033
  AttributeSet attributes = AttributeSet::neutral();     // SIM-036
  Relationship towardTarget = Relationship::neutral();  // SIM-036, ruling 13
};
```

**Attributes** ride in for all seven kinds; the scorer's arithmetic reads
exactly two — bravery (risk) and leadership (social benefit) — and the
other five are inert at the scorer *by design*: their effects live in the
responsible systems above, never as universal factor modifiers (the
per-attribute domain-isolation test pins this). The struct stays trivially
copyable and an aggregate (compile-asserted), so the scorer's purity is
untouched: no world, no agent, no clock in any signature.

**Bravery → risk** (D3), composed with the shipped fear damping in pinned
order (fear → bravery → clamp):

```verbatim
braveryMod = 1 + (braveryFraction − 0.5) × 2 × kBraveryRiskWeight
riskRaw    = kUnitClamp(kUnitClamp(row.risk) × (1 − fear × kFearRiskDamping) × braveryMod)
```

The shipped model reads risk as a *pull* — a higher risk raw raises the
total (objectives.md's SIM-033 billing) — so bravery strengthens the pull
and timidity weakens it: the personality-side counterweight to fear,
mirroring SIM-033's own bravery billing (slower fear accumulation, faster
recovery). Fear response itself is SIM-033's territory — inherited,
untouched.

**Leadership → social benefit** (D4): the centred shape applies to the
benefit raw of the types `kSocialObjectiveTypes` marks — today exactly
`kFollow` (`kStay` is deliberately *not* social: staying put is safety/
holding behaviour, not coordination — proposal Q2). The table is
completeness-asserted; extending it when a coordination goal exists is a
one-entry act, never a scattered conditional. A garbage type is not social
(fail-closed, the `perTypeTermsFor` posture).

**The relationship seam** (D5, owner ruling 13): relationships are
directed pairs (SIM-035), so the honest per-agent input is *"the agent's
relationship toward this candidate's target"*. `towardTarget` is resolved
**per candidate** at the chain tier through `findRelationship` — an
`EntityTarget`'s agent when the candidate carries one, neutral for every
other target payload (a room, a point or an area has no social state) and
every fail-safe miss (an absent pair *is* neutral). The chain therefore
scores through the existing per-candidate entry point in a
mirror-preserving loop (held slots first, then generated production order
— exactly the shape `scoreObjectiveSet` produces). SIM-036 shipped the
value **score-inert**; SIM-037 shipped the arithmetic that reads it (the
affinity pull modulates the benefit raw — a neutral relationship pulls
0, so the inertness moved to the neutral case, where it is exact), and
the suite pins both the per-candidate resolution and the authored-vs-
neutral differential. This amends SIM-035's written reservation ("no
decision seam until SIM-037") for the plumbing: SIM-036 ships the seam,
SIM-037 keeps the arithmetic — both shipped.

## Detection: one range calculation, two inputs (D6)

```cpp
float effectivePerceptionRange(float awarenessFraction,
                               float stealthFraction) noexcept;
// kPerceptionRange × (1 + (a − 0.5) × 2 × 0.3) × (1 − (s − 0.5) × 2 × 0.3)
```

Awareness and stealth share **one** function — the ticket's "shared
evaluation functions rather than scattered unrelated bonuses" taken
literally for the detection domain: detection stays one range calculation
with two inputs, never a stack of per-attribute bonuses. The observer's
awareness resolves once per observer (loop-invariant); the observed
entity's stealth resolves per target. Both fractions pass through the
normaliser; at neutral/neutral the function returns `kPerceptionRange`
(10 m) bit-for-bit, so the pre-SIM-036 gate is the neutral case. The gate's
shape is unchanged: inclusive boundary, the non-finite-separation fail-closed
check stays. The constant survives as the neutral anchor, not as the read.

**The function's shape is untouched by SIM-045** — `effectiveRangeFrom`
keeps its two-input shape (owner ruling Q4-A): the search contest does not
feed the range arithmetic. What SIM-045 adds is a **second, separate
site** for three of the same attributes — the search contest's centred
terms (`resolveSearch`, the executor's resolution block: searcher
awareness up, contender stealth and agility down —
[action-execution.md](action-execution.md), *The search resolution*). The
no-universal-bonus guarantee's structural core holds: no shared multiplier,
no `performanceBonus(f)` helper, one arithmetic site per **domain** — the
contest is its own domain with its own isolated constants
(`kSearchBaseChance`, the three `kSearch*Weight`s, all flagged SIM-063).

## Movement: per-agent speed (D9)

```cpp
float movementSpeed(float agilityFraction) noexcept;
// kDefaultMovementSpeed × (1 + (f − 0.5) × 2 × 0.5)   →  0.5–1.5 m/s
```

The budget site is `updateMovement`'s per-agent computation, from the
agent's **own** definition through `attributeFractionsOf` — movement reads
no cross-agent state (the `simulation.hpp` invariant), and the multiply
happens inside the existing token-ordered loop, so determinism holds by
construction. Neutral agility is `1.0` m/s exactly; `kDefaultMovementSpeed`
survives as the neutral anchor.

**Evasion landed with SIM-045 — as the search contest's defender term.**
The hook this section once recorded ("agility as a target-side detection
term alongside stealth, or a dodge/evasion roll under SIM-045") is spent,
and the ruling (Q4-A) picked the first shape and refused the second:
agility joins the **search contest** (`resolveSearch`'s centred
multiplier — the defender's term, neutral-preserving at 50 exactly,
weight 0.3, flagged SIM-063;
[action-execution.md](action-execution.md), *The search resolution*). It
is **not** a range-arithmetic input — `effectiveRangeFrom` keeps its
two-input shape (the detection section above) — and there is **no dodge
roll** anywhere in the codebase. The evasion vocabulary the reservation
named stays unshipped as vocabulary; what shipped is the contest term.

## Planning: search reach, shrink-only (D7)

```cpp
constexpr PlanningBounds planningBoundsFor(float intelligenceFraction) noexcept;
// f ≥ 0.5 → the shipped default caps {32, 4096}, bit-for-bit
// f < 0.5 → maxSteps = max(1, round(32 × 2f)); maxStates untouched
```

Problem-solving *capacity* as search reach: an agent that cannot plan long
chains gets fewer steps to search them in, and the bounded search reports
it decisively (`kNoPlan`/`kDepthLimit` — no hang, no unbounded memory).
**Shrink-only by design** (proposal Q4): the shipped caps are "generous
for M2", and expanding them above neutral would multiply worst-case search
for no acceptance criterion — the meaningful half of "planning quality" is
degradation, not super-search. Bidirectional scaling stays a one-line
change here if review rules it in. The read site is the plan manager's
context construction (the planner's own definition); `PlanningBounds`'
defaults are now the named constants `kDefaultPlanningMaxSteps` /
`kDefaultPlanningMaxStates`, so the neutral case is an anchor, not a magic
number. Only plan reach degrades — the visited-state budget is search-cost
policy (SIM-025 D9) and stays fixed. Intelligence does **not** touch
specialised skill success (the ticket's explicit carve-out) and has no
intra-search effect: `SimState` carries no attribute or condition fields,
so a plan's own steps are never re-evaluated mid-search.

## Condition: exertion only (D8)

```cpp
constexpr float exertionScale(float strengthFraction) noexcept;
// 1 − (f − 0.5) × 2 × 0.5   →  strength 100 halves exertion, 0 raises it by half
```

Applied at `applyActionConditionEffects` — the module's single mutation
path for action effects — to **positive** (exertion) deltas only:
`lround(delta × scale)` (half away from zero; the neutral scale is exact,
`delta × 1.0 ⇒ lround(delta) ⇒ the shipped delta`). Negative (recovery)
deltas pass unscaled — recovery is the reserved treatment channel
(SIM-051), not strength-governed exertion. The executor's two call sites
need no change: they already route here.

**The gate is untouched.** `conditionPermitsAction` keeps its
condition-only signature — SIM-032's "independence from attributes is a
type fact" survives. Feasibility follows *indirectly*: weaker agents tire
into the same gate (`kMaxFatigueForAction`) sooner, so the ticket's
"feasibility and exertion" arrive with one mechanism and no duplicated
gate.

## Recorded, not built

The first-consumer rule governs every deferred half — recorded here so the
reservations do not rot silently:

- **Evasion** (agility's second domain) — **spent with SIM-045**: the
  search contest's defender term (the movement section above and the
  mapping table; the dodge-roll shape was ruled out by Q4-A). Removed
  from this list — it is no longer a reservation.
- **Noise** (stealth's first-listed domain) — still **recorded, not
  built**: M1 perception is visual and same-room only, and SIM-045's
  concealment gate left hearing untouched (there is no noise model to
  gate — SIM-048's orbit; the gate's definition keeps those tickets from
  needing rework). The change-map entry waits for the ticket that
  introduces sound.
- **Knowledge staleness** (`kKnowledgeStaleDuration`, awareness's
  recorded seam) — deferred with a record (proposal D10): staleness is
  memory retention, downstream of detection, and the ticket's awareness
  domain is "perception and detection calculations". Awareness →
  per-agent windows stays a future ruling; `knowledge.hpp`'s seam note
  carries the deferral.
- **Relationship arithmetic** — SIM-037 owns which dimensions modulate
  which factors (ruling 13's arithmetic half); SIM-036 passed the value,
  no formula read it. SIM-037 shipped: the affinity pull (`objective_scoring.hpp`)
  reads all five dimensions — the four attachment axes raise the benefit,
  hostility lowers it.
- **Objective generation is invariant** — SIM-020's D5 read contract
  (own `AgentState`, own `KnowledgeBase`, own holdings) is belief-driven
  and untouched: attributes are capabilities, not beliefs. The candidate
  set stays attribute-invariant; attributes affect *choice* (scoring),
  never *proposal*.

## The no-universal-bonus guarantee (AC4)

Protected **structurally**, not by discipline:

1. Each attribute feeds exactly one arithmetic site **per domain** (the
   mapping table) — SIM-045 added a second domain for awareness, stealth
   and agility (the search contest's terms, one row each in the table);
   the guarantee's structural core is the next clause.
2. There is no shared multiplier, no `performanceBonus(f)` helper, no code
   path through which one attribute's value can reach another domain's
   arithmetic.
3. The suite pins it per attribute: varying one attribute moves only its
   own domain's coordinates and leaves every other bit-identical
   (`tests/test_attribute_modifiers.cpp`, T10).

The scorer's two reads (bravery, leadership) are factor-local by
construction — bravery never touches benefit, leadership never touches
risk — and the five non-scorer attributes never touch the scorer at all.

## Neutral preservation

Every mapping is exact at fraction 0.5 — the centred multipliers are
`× 1.0f` bit-exactly (0.5 is an exact binary float; `(0.5 − 0.5) × 2 × w`
is `0.0f`; `x × 1.0f` is `x`), and `attributeFractionsOf`'s fail-closed
answer *is* the neutral set. Consequences, all pinned by the suite:

- every pre-SIM-036 test passes **unmodified** (the only test edits are
  two psychology chain-wiring tests whose premises predated the authored
  hero's bravery 0 — they now mirror the chain's full resolution);
- every unauthored (neutral-set) character behaves exactly as before;
- the fail-closed resolver fallback is bit-identical to neutral behaviour —
  it is not a second scale rule.

New behaviour is observable only where explicit `AttributeSet`s are
authored — which is where the tests put it.

## Determinism

Every read is a pure function of the world's authored definition data and
the agent's own identity: no randomness, no clock, no iteration-order
dependence. `attributeFractionsOf` inherits the catalog's ordered-map
determinism; the perception and movement reads happen inside the existing
token-ordered loops; the planner bounds are computed once per replan from
the planner's own definition. Same world + same operations ⇒ bit-identical
scores, observations, routes and plans.

## Boundaries

- **No attribute state, no mutation** — the authored set stays immutable
  ([attributes.md](attributes.md)); progression would land as a runtime
  overlay, a ticket of its own.
- **No attribute reads in generation** — the candidate set is
  belief-driven (SIM-020 D5); attributes affect choice, never proposal.
- **No relationship arithmetic** — the seam shipped score-inert; SIM-037
  discharged the billing (the affinity pull).
- **No personality or condition fields** in `EvaluationContext` — SIM-037's
  additive extension, shipped.
- **No threat attributes** — SIM-039's billing; the resolution signatures
  (`EntityId` parameters) are already widened for it.
- **No universal performance modifier** — the AC's structural guarantee
  above.

## References

- Proposal:
  [sim-036-attribute-modifiers.md](../proposals/sim-036-attribute-modifiers.md)
- Ticket: [#36 — SIM-036](https://github.com/ajare/barricade/issues/36)
- Proposal (SIM-045 — the search contest's attribute consumption, Q4-A):
  [sim-045-hiding-and-detection.md](../proposals/sim-045-hiding-and-detection.md)
- Code: `include/barricade/world/attribute.hpp` (normaliser),
  `include/barricade/world/character.hpp` + `src/world/character.cpp`
  (resolver), the six modifier functions in their responsible systems'
  headers; the SIM-045 contest's four isolated constants live in
  `src/world/action_executor.cpp` beside the draw (the `kAttackStreamKey`
  posture)
- Tests: `tests/test_attribute_modifiers.cpp` (tag
  `[attribute-modifiers]`)
- Related: [attributes.md](attributes.md) (the data layer),
  [objectives.md](objectives.md) (the scoring seam),
  [perception.md](perception.md), [movement.md](movement.md),
  [planning.md](planning.md),
  [physical-condition.md](physical-condition.md),
  [action-execution.md](action-execution.md) (the search contest —
  agility's spent evasion hook),
  [knowledge.md](knowledge.md) (the deferred seam),
  [relationships.md](relationships.md) (the directed-pair values)
- Precedents: [psychology.md](psychology.md) (SIM-033's fear seam — the
  context's first field and the bravery/fear composition),
  [characters.md](characters.md) (the definition/runtime split),
  [physical-condition.md](physical-condition.md) (SIM-032's gate type
  fact)