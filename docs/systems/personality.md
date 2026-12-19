# Personality

SIM-031 (M3 — Character attributes and psychology) establishes the
behavioural-tendency layer of an agent: the four core traits, their
validated signed −100…+100 scale, and the centralised access the rest of
the milestone reads through. The design proposal is
[sim-031-personality-definitions.md](../proposals/sim-031-personality-definitions.md).
See [CONTEXT.md](../../CONTEXT.md) for the Personality and Trait terms.

## The idea

A **personality** is how an agent *tends to behave*, authored once per
character type as immutable data. Four traits ship: risk preference,
sociability, caution and emotional stability. Each is a value on the
signed −100…+100 scale — a **bipolar tendency, not a capability and not a
probability** — and the set is **validate-once**: no instance outside the
range can exist, so every consumer downstream trusts it without
re-validating.

Personality is distinct from its neighbours by construction:
**attributes** ([attributes.md](attributes.md)) say what an agent *can* do
well; **psychology** (SIM-033) says how it currently *feels*;
**relationships** (SIM-035) are directed runtime state between agents.
Personality says how it *tends to behave* — and the layers never derive
from one another.

The module (`personality.hpp`) is pure data — no `WorldState`, no entt, no
behaviour — so it is reusable by future agent kinds and by tooling. SIM-033
is the first consumer: emotional stability modulates the fear channel
(signed — it damps accumulation when positive, amplifies it when negative,
and speeds recovery), read as a fraction through `tendencyFraction`,
fail-closed. SIM-036/037 are the remaining consumers — SIM-035 shipped
the relationship data model but reads no personality (the first-consumer
rule: there was no dynamics to modulate). This ticket ships the data, the
access path and the one scale rule.

## The four traits: a closed vocabulary

`PersonalityTraitKind` is a closed, append-only enum with the
[objectives](objectives.md)/[actions](actions.md)/[attributes](attributes.md)
completeness discipline: a `kCount` sentinel, `kAllPersonalityTraits`
listing every trait in declaration order, and `static_assert`s catching any
omission at compile time. Adding a fifth trait later is a one-line enum
change — the validation loop and the test battery iterate the array sized
by `kPersonalityTraitCount` (values in `kAllPersonalityTraits` order), so
coverage follows automatically.

| Trait | Read by (SIM-033 shipped; SIM-036/037 shipped) |
|---|---|
| `kRiskPreference` | SIM-037 (shipped): the risk composition — `1 + fraction × kRiskPreferenceRiskWeight` scales the risk raw (a choice tendency: the pull toward uncertain outcomes) |
| `kSociability` | SIM-037 (shipped): the social types' benefit raw — `1 + fraction × kSociabilitySocialWeight`, beside leadership's capacity half (the disposition half). SIM-049/050 (cooperation/cohesion) remain the other consumers |
| `kCaution` | SIM-037 (shipped): the risk composition — `1 − fraction × kCautionRiskWeight` scales the risk raw (harm-averse conduct); the "without becoming reckless" counterweight, structurally independent of bravery |
| `kEmotionalStability` | SIM-033 (shipped): fear accumulation (signed) and recovery — composure under emotional load. Scorer-inert by design (SIM-037's ruling: the fear dynamics own the trait) |

There is deliberately **no trait-level Id domain**: traits are not issued
and not looked up individually — they are addressed by kind within a
definition (`Id<Tag>` exists for issued identities: entities, definitions,
rooms, objectives, actions).

## The scale: −100…+100, bipolar, validated once

```cpp
using PersonalityTendency = std::int32_t;
inline constexpr PersonalityTendency kMinPersonalityTendency = -100;
inline constexpr PersonalityTendency kMaxPersonalityTendency = 100;
inline constexpr PersonalityTendency kNeutralPersonalityTendency = 0; // "no leaning"
```

**Tendencies are axes, not quality scales.** Every trait has two workable
poles — risk-seeking vs risk-averse, sociable vs reserved, cautious vs
reckless, steady vs reactive — and neither pole is "better". An unsigned
0–100 scale (the attribute shape) would encode direction as quality; the
signed scale says structurally what the docs say verbally. The sign carries
direction, the magnitude carries strength.

Int, not float: the same authoring discipline SIM-030 established — exact
validation (no NaN/epsilon cases), trivial determinism, `constexpr`
factories. The codebase's floats are continuous quantities (utility scores,
term weights); tendencies are the coarser authored layer, and continuous
math happens at the consumer seam — via `tendencyFraction` or the scoring
terms (SIM-036/037).

`PersonalityDefinition` holds one value per trait (`std::array` indexed by
`PersonalityTraitKind` — not four named fields) and is **validate-once**,
the [rooms](rooms.md)/[attributes](attributes.md) posture:

| Construction | Rule |
|---|---|
| `PersonalityDefinition::tryCreate(tendencies)` | Rejects any value outside [−100, +100] with `std::nullopt` — all-or-nothing; one bad value rejects the whole set. Out-of-range input is rejected, never repaired: clamping would hide authoring bugs and invent a second scale rule. |
| `PersonalityDefinition::neutral()` | All-0, valid by construction — the default for unauthored definitions ("no leaning"). |
| default constructor | **Private** — and explicitly `constexpr`, because the defaulted `operator==` requires a literal type (SIM-030's build error is the lesson). Only the two paths above construct definitions. |

So every `PersonalityDefinition` instance in existence holds four in-range
tendencies; the invariant is structural, not a convention. The neutral
midpoint (0) rather than all-minimum or "unconstructable" because unauthored
definitions must mean something: *balanced across the board*.

## Caution is not bravery

The ticket's conflation directive ("do not conflate bravery with leadership
or sociability") gets its sharpest test here, because the pairs it warns
about are exactly the pairs a naive design merges. Bravery (attribute) is a
**capacity** — how much threat an agent tolerates before it breaks; SIM-033
reads it to modify fear dynamics; it shapes how fear *feels*. Caution
(trait) is a **disposition** — whether evaluations skew harm-averse
regardless of feeling; it shapes what the agent *chooses*. Fear is a state
that rises and falls; caution is not.

| | High caution | Low caution |
|---|---|---|
| **High bravery** | The disciplined guide: feels little fear, still follows procedure | The hothead: feels little fear, chooses not to care either |
| **Low bravery** | The anxious homebody: panics easily, stays safe | The panicking hothead: panics easily *and* acts on it |

Two of the four characters vanish if caution is derived from bravery — and
SIM-037/038's acceptance criteria (*"tolerate greater risk **without
becoming reckless**"*) explicitly require the restraint mechanism the
independent axis provides. They also land in different machinery: bravery
shapes runtime fear state (SIM-033); caution shapes preference ordering at
evaluation time through the terms seam (SIM-023's `switchMargin` note is a
caution-shaped consumer). Risk preference is not caution either: it is the
pull toward uncertain *outcomes* (choice), caution harm-averse *conduct*
(execution) — the gambler/novice split.

The structural guarantee: no code path derives, correlates or
cross-validates traits against attributes — separate enums, separate
scales, separate validation, no shared code.
`tests/test_personality.cpp` T9 pins the independence at the authored-data
level. Full argument: [SIM-031 proposal §3.5](../proposals/sim-031-personality-definitions.md).

## The definition-side home: `CharacterProperties`

Personality is SIM-010's placeholder's second content — the sibling slot
SIM-030 reserved:

```cpp
struct CharacterProperties {
  AttributeSet attributes = AttributeSet::neutral();                     // SIM-030
  PersonalityDefinition personality = PersonalityDefinition::neutral(); // SIM-031
};
```

- **Definition-side data.** `CharacterProperties` lives in
  `CharacterDefinition`, which lives in the `AgentCatalog`; runtime state
  references the definition by `AgentDefinitionId` and never copies
  tendency data. The [characters](characters.md) definition/runtime split
  is inherited structurally — there is no runtime personality state to
  drift, and no API mutates the authored set. Whether personality ever
  changes during a scenario (the plan's open question on character
  progression) stays open; the authored set is the baseline and a
  progression ticket would add a runtime overlay.
- **Backward compatibility.** The neutral member default keeps
  `CharacterDefinition` an aggregate: every construction site predating
  SIM-031 (`CharacterDefinition{name, CharacterProperties{}}`,
  `{"Guard", {}}`) compiles unchanged and means "average capability, no
  leaning". SIM-010's deferred `tryCreate` question was revisited here and
  declined again — both members are validate-once and no cross-member
  invariant is justified (attributes↔personality independence is exactly
  what the ticket demands) — so the revisit is **closed**
  ([SIM-031 proposal §5 Q4](../proposals/sim-031-personality-definitions.md)).
- **Tendency vs state, structurally.** SIM-033's `PsychologyState` is
  runtime state that *changes*; `PersonalityDefinition` is authored data
  that *doesn't*. The two meet only in consumers.
- **Separation from the other M3 content is structural.**
  `CharacterProperties` gains exactly one member per content type, when its
  ticket lands: physical condition (SIM-032) is *current* bodily state and
  **did** land as runtime state beside `CharacterState`, not here
  ([physical-condition.md](physical-condition.md)); psychology (SIM-033) is
  runtime state; skills have no ticket and are deliberately absent.

## Access: `findPersonalityDefinition`

The single resolution path (SIM-031's counterpart of `findAttributeSet`),
in `character.hpp` next to `findCharacter`/`findAgent`/`findAttributeSet`:

```cpp
const PersonalityDefinition *findPersonalityDefinition(const WorldState &world,
                                                       EntityId id) noexcept;
```

Resolution chain: token validity → live entity → `CharacterState` → catalog
definition → `properties.personality`. Null at any step — invalid, stale,
foreign or garbage tokens, dead entities, live entities without a
`CharacterState` — the `findCharacter`/`findAgent` safety posture (never
throws, never UB). Consumers (SIM-033's fear, SIM-036/037's modifiers) go
through here instead of re-deriving the component → catalog → definition
chain at every call site.

The parameter is `EntityId` per the `findAgent`/`findAttributeSet`
precedent: a `CharacterId` converts implicitly, and future agent kinds
resolve through the same signature once their state components exist — no
signature change. Only `CharacterState` resolves for now.

## The evaluation helper: `tendencyFraction`

```cpp
constexpr float tendencyFraction(PersonalityTendency tendency) noexcept;
// -100 → -1.0, 0 → 0.0, +100 → +1.0, linear, sign-preserving, total
// over the domain.
```

The ticket's "evaluation helpers", kept to the one rule this ticket can own
without a consumer: **the scale→fraction conversion**, and nothing else.
**Not a probability, not a bonus, not an interpretation**: the sign carries
direction and the magnitude carries strength, but nothing reads a fraction
as a likelihood (SIM-022 §3.9's posture), and what a leaning *means* for a
given domain is the consumer's mapping (SIM-036/037). Precondition: a valid
value — any `PersonalityDefinition::get` result. Out-of-range inputs cannot
come from a definition; the helper neither clamps nor rejects (a silent
repair would be a second scale rule).

## The personality posture — what this is not

- `tendencyFraction` converts units; **nothing reads a fraction as a
  likelihood**. "Probabilistic or evaluative" influence (the ticket's
  fourth bullet) is a property of the *consumers'* arithmetic — the
  terms-seam landing zone SIM-022 §3.9 and SIM-023 recorded — not of this
  data.
- It is **not a bonus and not universal**: no consumer exists yet, so no
  trait can become a performance multiplier by accident. SIM-036's AC —
  *no attribute becomes a universal performance bonus* — is protected here
  by the first-consumer rule extending to personality.
- The **domain mappings are deliberately absent**: which trait shifts which
  factor's raw, by how much — SIM-036/037 implement each in the
  responsible system.
- **No trait interactions** (no "impulsivity = f(risk preference,
  caution)"): consumers own combinations, in the systems where they are
  read.
- No events, no turn wiring, no scheduler tasks: personality is inert
  authored data with no lifecycle.

## Determinism

Pure data: no randomness, no clock, no hidden state, no iteration-order
dependence. Identical authored values produce equal definitions
(`operator==` is value comparison); every operation is `constexpr`-able, so
authored definitions can be compile-time constants where it matters.
Personality's *influence* shipped deterministic (SIM-037: fixed signed
multipliers at the scorer's arithmetic site — no RNG in the decision
path); the data itself was always deterministic. The catalog hop in
`findPersonalityDefinition` inherits the catalog's ordered-map determinism
([characters](characters.md)).

## Boundaries

- **Decision wiring shipped (SIM-037)** — three of the four traits reach
  the scorer through `EvaluationContext.personality`: risk preference and
  caution compose onto the risk raw, sociability onto the social types'
  benefit raw (pinned orders, neutral-preserving; the chain tier resolves
  the definition with a neutral fallback on a miss). Emotional stability
  stays inert at the scorer — SIM-033's fear dynamics own it. SIM-036
  landed the attribute side of the same seam; SIM-049/050 will read the
  traits again for cooperation/cohesion.
- **No psychology/fear content** — SIM-033/034's billing; this module is
  what they may read, never what they are.
- **No runtime personality state** — no mutation API, no progression path
  (the plan's open question stays open; a runtime overlay would land
  there).
- **No attribute↔personality coupling** — no cross-validation, no
  derivation: the ticket's conflation directive forbids building any.
- **No threat personality — yet** — whether `ThreatDefinition` (SIM-039)
  carries a `PersonalityDefinition` is SIM-039's call; the type is
  agent-level and ready, and the `ThreatState` arm extends
  `findPersonalityDefinition` with no signature change.
- **No definition serialisation** — the codebase has none; personality data
  rides whatever definition-loading path exists when one is needed.
- **No editor change** — the definition shape the editor builds keeps
  compiling; surfacing personality in the UI is a follow-up needing no core
  change.

## References

- Proposal:
  [sim-031-personality-definitions.md](../proposals/sim-031-personality-definitions.md)
- Ticket: [#31 — SIM-031](https://github.com/ajare/barricade/issues/31)
- Code: `include/barricade/world/personality.hpp`,
  `include/barricade/world/character.hpp`, `src/world/character.cpp`
- Tests: `tests/test_personality.cpp` (tag `[personality]`)
- Related: [characters.md](characters.md) (the definition/runtime split and
  the catalog), [attributes.md](attributes.md) (SIM-030's capability layer
  and the sibling `CharacterProperties` member)
- Precedents: [attributes.md](attributes.md) (the validate-once posture and
  the M3 data-module shape), [rooms.md](rooms.md) (validate-once
  definitions)