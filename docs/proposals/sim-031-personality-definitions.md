# Implementation Proposal — SIM-031: Implement personality definitions

| | |
|---|---|
| **Ticket** | [#31 — SIM-031](https://github.com/ajare/barricade/issues/31) |
| **Milestone** | M3 — Character attributes and psychology |
| **Status** | Implemented. See [docs/systems/personality.md](../systems/personality.md). §7 records the implementation (files, deviations, verification numbers, review-round dispositions). |
| **Depends on** | SIM-010 (#10, character runtime state) ✅, SIM-030 (#30, character attributes) ✅ (committed `57d285b`) — the ticket's whole blocked-by list, both satisfied |
| **Blocks** | SIM-033 (#33, individual fear) and SIM-035 (#35, relationships and trust) list this ticket as a direct dependency; SIM-034/037/038 hang off those transitively. The milestone's psychology chain — fear, group fear, psychological modifiers, differentiation — stands on this data layer |

## 1. Scope

The ticket's purpose, verbatim:

> Represent behavioural tendencies separately from capability.

Its five implementation bullets, verbatim:

> - Implement `PersonalityDefinition`.
> - Define data-driven traits and their behavioural tendencies.
> - Include initial dimensions such as risk preference, sociability, caution
>   and emotional tendencies as appropriate to the design.
> - Keep personality influence probabilistic or evaluative rather than
>   hard-coded commands.
> - Do not conflate bravery with leadership or sociability.

Acceptance criteria, verbatim:

> - Personality is separate from attributes.
> - Personality influences preferences rather than dictating fixed actions.
> - Definitions are data-driven.
> - Personality effects can be tested independently.

The ground is prepared for this ticket in three places, all of them shipped:

1. **The placeholder — and a revisit reserved here.** `CharacterProperties`
   (`character.hpp`, amended by SIM-030) says: *"Later milestones add
   siblings here — SIM-031 personality."* And SIM-030's `CharacterDefinition`
   doc reserves exactly this ticket's decision: SIM-010's deferred
   definition-level `tryCreate` question was discharged by SIM-030 *"if
   SIM-031's personality content makes a definition-level factory
   worthwhile"* — the real revisit is SIM-031's (§1.4 D6, §5 Q4).
   `docs/systems/characters.md` and `docs/systems/attributes.md` record the
   same obligation.
2. **The seams.** SIM-022 §3.9 ruled the landing zone: personality
   data influences the *relevant factors'* raws — *"a bold character's
   effective risk raw for `kInvestigate` comes in lower"* — via per-character
   `EvaluationTerms` or a scorer modifier step, and factors are **semantic
   quantities, not probabilities**. SIM-023 recorded the selection-side
   seam: *"a risk-averse personality could carry a larger `switchMargin`"* —
   both terms aggregates are passed per call, so *"the personality plumbing
   lands without touching the manager or the set."* This ticket ships the
   data those seams will consume; **wiring** is SIM-036/037's (first-consumer
   rule — SIM-021 D7; this proposal §3.8).
3. **SIM-030's notes for downstream** (§5.1): *"`PersonalityDefinition`
   lands as a sibling member of `CharacterProperties` — data-driven traits,
   probabilistic/evaluative influence, never conflated with attributes
   (bravery ≠ leadership ≠ sociability, per the ticket). The definition-level
   `tryCreate` question (Q2) gets its real revisit here."*

SIM-031 is therefore a **pure data module**, exactly like SIM-030: one new
header, a small additive change to `character.hpp`, one test file and docs.
No events, no turn wiring, no decision plumbing, no behaviour change to any
shipped system — nothing reads personality until SIM-033/035/036/037.

### 1.1 Terminology used in this proposal

- **Personality** — an agent's authored behavioural tendencies: how it tends
  to behave, as opposed to what it *can* do (attributes, SIM-030) and how it
  currently *feels* (psychology, SIM-033). The domain term `CONTEXT.md` will
  gain (§4.3).
- **Trait** — one personality dimension: risk preference, sociability,
  caution, emotional stability. With this ticket, *trait* gains a precise
  home: it names a personality dimension and never a capability (§4.3, §5 Q3).
- **Tendency** — one trait's value on the signed −100…+100 scale (§3.2).
- **`PersonalityTraitKind`** — the closed enum naming the four traits.
- **`PersonalityDefinition`** — the validate-once value holding all four
  tendencies. *The* SIM-031 mechanism.
- **Neutral personality** — the all-zero set: no leaning on any axis; the
  default for unauthored characters.
- **Definition-side** — authored, immutable data in `CharacterProperties`,
  as opposed to runtime state on entities (the SIM-010 split).
- **The terms seam** — per-character `EvaluationTerms` (SIM-022) and
  `SelectionTerms` (SIM-023): the recorded landing zone for personality
  influence on decisions, consumed by SIM-036/037.

### 1.2 Requirement mapping

| Ticket requirement | Design section | Test pin |
|---|---|---|
| Implement `PersonalityDefinition` | §3.3 — validate-once value: `tryCreate`/`neutral`/`get`, private constexpr ctor | T2, T4, T10 |
| Define data-driven traits and their behavioural tendencies | §3.1/§3.4 — closed enum + authored data in the catalog-stored `CharacterDefinition` | T1, T2, T8 |
| Initial dimensions: risk preference, sociability, caution, emotional tendencies | §3.1 — the ticket's four, its order; "emotional tendencies" → the emotional-**stability** axis (§5 Q2); §3.5 defends caution against bravery | T1 |
| Keep personality influence probabilistic or evaluative, not hard-coded commands | §3.2/§3.7/§3.8 — signed tendencies are evaluation inputs via the terms seam; no action-dictating path exists or is built; `tendencyFraction` is unit conversion only | T5, doc posture |
| Do not conflate bravery with leadership or sociability | §3.5 — capacity vs tendency; the four-quadrant argument; §5 Q3/Q6 — no derivation, no correlation, no cross-validation anywhere | T9 |
| AC1: personality separate from attributes | §3.4/§3.5 — sibling member; independent enum and scale; structural independence (nothing derives one from the other) | T8, T9 |
| AC2: influences preferences, doesn't dictate actions | §3.7/§3.8 — the module ships data and one scale rule; no consumer wiring (SIM-036/037's billing); no command path exists | §3.8, T5 |
| AC3: definitions are data-driven | §3.4 — traits are authored data in the definition; the enum is closed and append-only; no character-specific behaviour is hard-coded anywhere | T2, T8 |
| AC4: effects testable independently | §6.1 — pure data module: most cases need no world at all; the `[personality]` tag isolates them | all |

### 1.3 Decisions on record (inherited rulings that bind this design)

- **SIM-010's definition/runtime split.** State stores the definition id by
  value, never definition data. Personality rides in the definition, so it
  inherits the split structurally: no runtime copy exists to drift. The
  ticket's purpose ("separately from capability") is honoured by placement:
  attributes and personality are two authored members, two runtime-free
  facts about a character *type*.
- **SIM-010's deferred validation question — the revisit reserved for this
  ticket.** SIM-030 discharged it for attributes and recorded the trigger:
  *"SIM-031 adds personality content, a definition-level `tryCreate` may
  become worthwhile … that is SIM-031's decision with SIM-031's content in
  hand."* The revisit happens here and is answered (§1.4 D6, §5 Q4).
- **SIM-008's validate-once invariant** (`RoomDefinition`) and **SIM-030's
  `AttributeSet` precedent**: the only construction paths validate; every
  instance in existence satisfies the invariant; downstream consumers trust
  it without re-validating; invalid data is unconstructable, not merely
  discouraged. `PersonalityDefinition` gets the same posture (§3.3) —
  including SIM-030's build-error lesson: the private default constructor
  must be explicitly `constexpr` so the class stays a literal type for the
  defaulted `operator==`.
- **SIM-022 §3.9's posture.** Factors are semantic quantities, not
  probabilities; the terms seam is the recorded landing zone for personality
  influence; no expectation arithmetic, no `1 - risk` anywhere. SIM-031 ships
  data and a unit-conversion rule; the mappings and the blending are
  SIM-036/037's.
- **SIM-023's recorded seam.** Per-character `SelectionTerms` (a
  risk-averse personality could carry a larger `switchMargin`); nothing
  stores terms per agent, so personality plumbing lands without touching the
  manager or the set.
- **SIM-024's closed-enum discipline.** `kCount` sentinel + `kAll*` array +
  `static_assert` completeness; adding a trait later is a one-line enum
  change with compile-time-caught coverage.
- **First-consumer rule** (SIM-021 D7 and its inheritors): no wiring ahead
  of the ticket that consumes it. SIM-033 (fear reads emotional stability),
  SIM-035 (relationships read sociability), SIM-036/037 (decision
  modifiers) are the consumers; this ticket ships the library surface and
  nothing reads it (§3.8).
- **SIM-003 access contract.** State types are inert data; queries are free
  functions taking `WorldState&`. `findPersonalityDefinition` follows
  `findAttributeSet`/`findAgent` exactly (§3.6).
- **Determinism** (house-wide): no randomness, no iteration-order
  dependence, no clock; the module is pure data and is `constexpr`-able end
  to end. Personality's *influence* may be probabilistic downstream (SIM-037
  via the sim's RNG); the data itself is deterministic.
- **The ticket's own conflation directive** — *"do not conflate bravery with
  leadership or sociability"* — generalised here to a structural rule:
  attributes and personality traits are independent axes; no code path
  derives, correlates or cross-validates one from the other (§3.5, §5 Q6).
- **Plan §7 open question 4** (character progression) stays open, same
  posture as SIM-030: the authored set is the baseline; a progression ticket
  would add a runtime overlay. This design neither closes nor forecloses it.

### 1.4 Decisions proposed (flagged for review)

- **D1 — Personality is definition-side data.** `PersonalityDefinition`
  fills `CharacterProperties::personality` inside `CharacterDefinition`;
  runtime state keeps only the `AgentDefinitionId` reference (SIM-010's
  split). Behavioural tendencies are authored once per character *type*; no
  runtime copy exists, so none can drift. Tendency (authored, stable) and
  psychology (runtime, changing — SIM-033's `PsychologyState`) are distinct
  layers that meet only in consumers.
- **D2 — `PersonalityDefinition` is validate-once.** Private default
  constructor (explicitly `constexpr` — SIM-030's lesson); exactly two
  construction paths: `tryCreate(tendencies)` (rejects any value outside
  [−100, +100] with `std::nullopt`, nothing partial) and `neutral()` (all-0,
  valid by construction). Every instance in existence satisfies the range
  invariant; downstream systems trust it (the `RoomDefinition`/`AttributeSet`
  posture).
- **D3 — `PersonalityTendency` is `std::int32_t` on a signed −100…+100
  scale; neutral is 0.** Tendencies are **bipolar axes, not quality
  scales**: neither pole of risk preference, sociability, caution or
  emotional stability is "better", and a signed scale says so structurally
  (an unsigned scale would encode direction as quality — "caution 0 =
  bad"). Neutral 0 means "no leaning", so unauthored definitions mean
  *balanced*, mirroring attributes' neutral-50 = *average*. Signed weights
  feed the terms-seam blending SIM-022/023 recorded directly. int32 keeps
  SIM-030's authoring discipline: exact validation, trivial determinism,
  `constexpr` factories. *Flag: the Game Design Specification v0.2 is not
  in the repo and the ticket fixes no scale — the plan/ticket text is the
  authority; §5 Q1 records the alternative considered.*
- **D4 — Four traits, the ticket's set in the ticket's order:**
  `kRiskPreference`, `kSociability`, `kCaution`, `kEmotionalStability`
  (+ `kCount` sentinel, `kAllPersonalityTraits`, completeness
  `static_assert`). "Emotional tendencies" is implemented as the
  emotional-**stability** axis (composure and recovery under emotional load)
  — the lever SIM-033's fear system will read (§5 Q2). The enum is closed
  and append-only: no fifth trait is built ahead of a consumer (§5 Q2).
- **D5 — Enum-keyed `std::array` storage; no new Id domain.** Tendencies
  live in `std::array<PersonalityTendency, kPersonalityTraitCount>` indexed
  by `PersonalityTraitKind`: validation and tests iterate the array, and a
  fifth trait later is a one-line enum change with automatic coverage.
  Traits are addressed by kind *within* a definition — not entities, not
  catalog entries — so no `PersonalityId` or trait-level Id is invented
  (the SIM-030 Q5 argument applies verbatim).
- **D6 — `CharacterDefinition` stays an aggregate: the reserved revisit is
  exercised and the definition-level `tryCreate` is declined again.** With
  both members validate-once and no justified cross-member invariant
  (attributes↔personality independence is exactly what the ticket demands —
  §5 Q6), a definition-level factory would validate already-validated
  members: ceremony, now with two members' worth of evidence. The neutral
  member default keeps every existing construction site compiling
  unchanged (§3.4). The revisit is recorded as **discharged and closed**
  (§5 Q4) — no future ticket inherits it by silence.
- **D7 — `findPersonalityDefinition(world, EntityId)` is the access path.**
  The fail-safe resolution chain (token → live entity → `CharacterState` →
  catalog → definition → personality), `findAttributeSet`-shaped: the
  parameter is `EntityId` (a `CharacterId` converts implicitly; future agent
  kinds resolve through the same signature with no change). It lives in
  `character.hpp`/`character.cpp` — the chain needs the component and the
  catalog, and `personality.hpp` stays dependency-free.
- **D8 — The evaluation-helper surface is minimal: `tendencyFraction`
  only.** The single place that knows the scale maps to [−1, 1]. Domain
  mappings (which trait shifts which factor's raw, by how much) are
  SIM-036/037's via the recorded terms seam — building them now would invent
  reads with no consumer (§3.7, §3.8).
- **D9 — `personality.hpp` is header-only, agent-level, world-free.** Pure
  data + constexpr helpers with no `WorldState`/entt includes (the
  `attribute.hpp`, `events.hpp`, `geometry.hpp` precedent): reusable by
  future agent kinds and by tooling (the editor links `barricade_core`), and
  no library CMake change is needed.

### 1.5 Out of scope

- **Decision wiring** — personality influence on objective evaluation,
  selection margins, risk raws: SIM-036/037, via the recorded terms seam
  (SIM-022 §3.9, SIM-023). No terms aggregate changes, no scorer changes, no
  modifier arithmetic here. No reads are invented.
- **Psychology/fear runtime state** — SIM-033's `PsychologyState`/`FearSystem`
  and SIM-034's group influence. Personality is the *authored tendency* that
  those systems may read; it is never itself runtime state.
- **Relationships** — SIM-035's `Relationship`/`RelationshipMap`: runtime,
  directed, asymmetric. Sociability is an authored input tendency; it is not
  a relationship.
- **Trait interactions** — no derived combinations (no "impulsivity = f(risk
  preference, caution)"): consumers own combinations, in the systems where
  they are read. Deriving them here would pre-judge SIM-036/037's mappings.
- **More traits** — nothing beyond the ticket's four (§5 Q2); the enum is
  append-only when a consumer needs one.
- **Runtime personality mutation / progression** — plan §7 open question 4
  stays open (same posture as SIM-030 §1.5): the authored set is the
  baseline; a progression ticket would add a runtime overlay.
- **Threat personality** — whether `ThreatDefinition` (SIM-039) carries a
  `PersonalityDefinition` is SIM-039's call; the type is agent-level and
  ready, and `findPersonalityDefinition`'s signature needs no change when
  the `ThreatState` arm lands (§5.1).
- **Attribute↔personality coupling** — no cross-validation, no derivation,
  no correlation rules (§3.5, §5 Q6): the ticket's conflation directive
  forbids building any.
- **Events, turn wiring, scheduler tasks** — personality is inert data with
  no consumer yet; nothing publishes or updates it.
- **Definition serialisation** — the codebase has none (editor JSON covers
  blueprints, not agent definitions); personality data rides whatever
  definition-loading path exists when one is needed.
- **Editor UI for personality** — `sim_session.cpp` can already read
  `properties.personality` through the unchanged definition shape; surfacing
  it in a panel is a follow-up needing no core change.

## 2. Ground rules inherited

The house rules SIM-031 upholds without re-litigating them (full list:
SIM-028 §2):

1. **Determinism** — pure data: no randomness, no clock, no hidden state, no
   iteration-order dependence. Every operation is `constexpr`-able.
2. **Validate-before-mutate / validate-once** — invalid data is
   unconstructable, not merely discouraged (`RoomDefinition` precedent,
   `AttributeSet` precedent); there is no repair path because there is no
   invalid state.
3. **Closed vocabularies, appended to only** — `PersonalityTraitKind` is
   closed and total over its domain; completeness is compile-time-asserted.
4. **No exceptions** — the whole-codebase posture; `tryCreate` answers
   `std::nullopt`, queries answer `nullptr`.
5. **Systems own behaviour; state is inert** — no method runs the
   simulation; the query is a free function taking `WorldState&` (SIM-003).
6. **Explicit source lists** — no globbing; the new test file joins
   `tests/CMakeLists.txt` by hand. (Header-only module: no library source
   list change — §1.4 D9.)
7. **Value types over handles** — `PersonalityDefinition` is a
   trivially-copyable value; definitions stay cheap immutable values
   (SIM-010).
8. **First-consumer rule** — library surface ships with its tests; no
   production wiring ahead of SIM-033/035/036/037.

## 3. Design

### 3.1 `PersonalityTraitKind` — the four tendencies (closed enum)

```cpp
/// The core behavioural tendencies, in authored order (the ticket's list
/// order). Closed: append-only, with the ObjectiveType/ActionKind/
/// AttributeKind completeness discipline.
enum class PersonalityTraitKind : std::uint8_t {
  kRiskPreference,     ///< Pull toward uncertain outcomes — a choice
                       ///<   tendency (SIM-036/037 risk evaluation).
  kSociability,        ///< Pull toward company and cooperation — SIM-035's
                       ///<   relationships read this tendency.
  kCaution,            ///< Harm-averse conduct — an execution tendency,
                       ///<   not a capacity (§3.5); SIM-036/037 risk
                       ///<   evaluation; the "without becoming reckless"
                       ///<   counterweight SIM-037/038 require.
  kEmotionalStability, ///< Composure and recovery under emotional load
                       ///<   (the ticket's "emotional tendencies"; SIM-033's
                       ///<   fear accumulation/recovery reads this).
  kCount,              ///< Sentinel: never a real trait; keeps the
                       ///< completeness static_assert compile-checked.
};

inline constexpr PersonalityTraitKind kAllPersonalityTraits[] = {
    PersonalityTraitKind::kRiskPreference, PersonalityTraitKind::kSociability,
    PersonalityTraitKind::kCaution, PersonalityTraitKind::kEmotionalStability};

inline constexpr std::size_t kPersonalityTraitCount =
    static_cast<std::size_t>(PersonalityTraitKind::kCount);

static_assert(std::size(kAllPersonalityTraits) == kPersonalityTraitCount,
    "every PersonalityTraitKind must appear in kAllPersonalityTraits, in "
    "enum declaration order");
```

- **The ticket's four dimensions, its order.** "Risk preference, sociability,
  caution and emotional tendencies" maps one-to-one; "emotional tendencies"
  becomes the emotional-**stability** axis — the classic composure/recovery
  dimension, and the one SIM-033's fear system has a lever for (§5 Q2).
- **No new Id domain** (D5): traits are not entities, not catalog entries —
  they are addressed by kind *within* a definition.
- The doc-comment mapping (which ticket reads which trait) is documentation,
  not wiring — SIM-033/035/036/037 own the mappings.
- The enum's declaration order *is* the authored order: `tryCreate`'s array,
  the validation loop and the test battery all iterate the array sized
  `kPersonalityTraitCount`, so a fifth trait added later is caught by the
  `static_assert` and covered by the tests automatically.

### 3.2 The scale: `PersonalityTendency`, bounds, neutral (D3)

```cpp
/// One trait's tendency value. Signed integer on the −100…+100 bipolar
/// scale — see §5 Q1.
using PersonalityTendency = std::int32_t;

inline constexpr PersonalityTendency kMinPersonalityTendency = -100;
inline constexpr PersonalityTendency kMaxPersonalityTendency = 100;
inline constexpr PersonalityTendency kNeutralPersonalityTendency = 0; // "no leaning"
```

- **Signed, because tendencies are axes, not quality scales.** Every
  personality dimension has two workable poles: risk-seeking vs
  risk-averse, sociable vs reserved, cautious vs reckless, steady vs
  reactive. An unsigned 0–100 scale (the attribute shape) would encode
  direction as quality — "the lower half is worse" — which is exactly the
  value judgment personality must not carry. The signed scale says
  structurally what the docs say verbally: both poles are valid characters.
- **Neutral = 0: "no leaning".** The unauthored default must mean something
  (D6): all-zero is *balanced across the board*, mirroring attributes'
  neutral-50 = *average*. Like the attribute neutral, it is only the default
  for unauthored data — never a hidden input to calculations — and authored
  definitions override it explicitly.
- **Int, not float** (D3): the same authoring discipline SIM-030 established
  for `AttributeValue` — exact validation (no NaN/epsilon cases), trivial
  determinism, `constexpr` factories. Continuous math happens where a
  consumer needs it — via `tendencyFraction` (§3.7) or the terms seam
  (SIM-036/037).
- **Signed weights are directly usable downstream**: SIM-022's recorded path
  (a bold character's effective risk raw comes in lower) and SIM-023's
  (a risk-averse personality carries a larger `switchMargin`) both need a
  signed quantity; `tendencyFraction` hands it over in [−1, 1] with the sign
  carrying the direction.
- *Flag:* the ticket fixes no scale (the Game Design Specification v0.2 is
  not in the repo). §5 Q1 records the unsigned alternative and why it was
  not taken; the change, if the spec ever mandates one, is localised to the
  constants and `tendencyFraction`.

### 3.3 `PersonalityDefinition` — validate-once (D2)

```cpp
/// The four behavioural tendencies of one character definition, as a
/// validated immutable value. Validate-once invariant (RoomDefinition /
/// AttributeSet posture): the only construction paths are tryCreate
/// (range-validates every tendency, all-or-nothing) and neutral() (valid by
/// construction), so every instance in existence holds four in-range
/// tendencies — downstream consumers (SIM-033/035/037) may trust the
/// invariant without re-validating.
class PersonalityDefinition {
public:
  static constexpr std::optional<PersonalityDefinition> tryCreate(
      std::array<PersonalityTendency, kPersonalityTraitCount> tendencies) noexcept;

  static constexpr PersonalityDefinition neutral() noexcept;

  constexpr PersonalityTendency get(PersonalityTraitKind trait) const noexcept;

  friend constexpr bool operator==(PersonalityDefinition,
                                   PersonalityDefinition) = default;

private:
  std::array<PersonalityTendency, kPersonalityTraitCount> tendencies_{};

  /// Private: only tryCreate and neutral() construct, so every instance
  /// satisfies the range invariant. Explicitly constexpr so the class stays
  /// a literal type — the defaulted operator== requires it (SIM-030's
  /// build error is the lesson: attribute.hpp's private ctor had to learn
  /// this the hard way).
  constexpr PersonalityDefinition() = default;
};
```

- **All-or-nothing** (the `AttributeSet` posture): one tendency outside
  [−100, +100] rejects the whole set; out-of-range input is rejected, never
  repaired — clamping would hide authoring bugs and invent a second scale
  rule.
- **`get` has no bounds check**, by the same documented-contract posture as
  `AttributeSet::get`: every instance satisfies the invariant by
  construction, and every kind below `kCount` indexes the array
  (completeness-asserted). `kCount` is a sentinel; passing it is a
  programming error.
- **Enum-keyed array, not four named fields** (D5): the validation loop,
  `neutral()` and the test battery iterate the array; a fifth trait later is
  a one-line enum change with automatic coverage. The enum carries the
  names.
- **A plain value**: trivially copyable, no identity, no behaviour; authored
  once, shared by every instance spawned from the definition.

### 3.4 `CharacterProperties` gains personality (D1, D6)

```cpp
// character.hpp (amended)
struct CharacterProperties {
  /// The validated attribute set; neutral until authored (SIM-030).
  AttributeSet attributes = AttributeSet::neutral();
  /// The validated personality; neutral (no leaning) until authored
  /// (SIM-031). Attributes say what the character can do; personality says
  /// how it tends to behave — never derived from one another (§3.5).
  PersonalityDefinition personality = PersonalityDefinition::neutral();
};
```

- **`CharacterDefinition` stays an aggregate** — every existing construction
  site (19 files: 18 test files plus `tools/blueprint_editor/src/sim_session.cpp`)
  compiles **unchanged**, and the unauthored meaning is "average capability,
  no leaning" (D6). This is the discharge of the revisit SIM-030 reserved
  for this ticket (§5 Q4).
- **Definition-side only** (the ticket's purpose, honoured by placement):
  personality lives in the definition; `CharacterState` is untouched — still
  `{AgentDefinitionId definition; AgentState agent;}`. Two characters
  spawned from one definition share one personality (by value at query
  time); runtime state carries no personality data, so there is nothing to
  mutate, synchronise or drift.
- **Tendency vs state, structurally:** `PsychologyState` (SIM-033) is
  runtime state that *changes*; `PersonalityDefinition` is authored data
  that *doesn't*. The two meet only in consumers (SIM-033 reads emotional
  stability to shape fear dynamics; SIM-037 blends both into decisions). No
  API here mutates, copies or mirrors personality into runtime state.
- **Progression stays open** (plan §7 Q4): if personality ever changed
  during a scenario, the change would be a runtime overlay landing in that
  ticket; the authored set remains the baseline. Nothing here forecloses it.
- **Separation from the other M3 content (AC1), structurally:**
  `CharacterProperties` gains exactly one member per content type. Physical
  condition (SIM-032) is *current* bodily state and lands as runtime state
  beside `CharacterState` — that ticket decides, this one pre-judges nothing;
  psychology (SIM-033) is runtime state; skills have no ticket and are
  deliberately absent.

### 3.5 Caution is not bravery — and preference is not caution

The ticket's conflation directive deserves its own section, because the
pairs it warns about are exactly the pairs a naive design would merge.

**Capacity vs tendency.** Bravery (SIM-030) says *how much threat a
character tolerates before it breaks* — SIM-033 reads it to modify fear
accumulation and resistance; it shapes how fear *feels*. Caution (SIM-031)
says *how the character habitually acts* — whether evaluations skew
harm-averse regardless of feeling; it shapes what the character *chooses*.
Fear is a state that rises and falls (SIM-033); caution is a stable
disposition that does not. The four combinations are all expressible
characters, and two of them vanish if caution is derived from bravery:

| | High caution | Low caution |
|---|---|---|
| **High bravery** | The disciplined guide: feels little fear, still follows procedure | The hothead: feels little fear, chooses not to care either |
| **Low bravery** | The anxious homebody: panics easily, stays safe | The panicking hothead: panics easily *and* acts on it |

If caution were "inverse bravery", the low-caution column would be
inexpressible — high bravery would *force* recklessness, because there would
be no independent axis holding conduct back. That is not a hypothetical
gap: it is an acceptance criterion. **SIM-037**: *"Brave characters tolerate
greater risk without becoming reckless."* **SIM-038**: *"High bravery
increases risk tolerance without making characters reckless."* With bravery
alone, risk tolerance rises monotonically — nothing in the model could
produce "tolerant but not reckless". Caution is the counterweight axis
those criteria implicitly require.

**Different machinery.** Bravery lands in SIM-033's fear dynamics (runtime
state) and SIM-036's risk-evaluation modifiers. Caution lands at evaluation
time, before fear is even computed: it shifts preference ordering through
the terms seam — SIM-023's own note, *"a risk-averse personality could carry
a larger `switchMargin`"*, is a caution-shaped consumer. A character can be
calm (low fear) and still choose cautiously; a frightened character can
still choose the safe option — that choice *is* cautious behaviour, and
bravery only determined how the fear felt.

**Risk preference is not caution either.** Risk preference is the pull
toward uncertain *outcomes* (a choice tendency); caution is harm-averse
*conduct* (an execution tendency). They vary independently: the professional
gambler is high risk-pref / low caution; the nervous novice is the reverse.
Both feed SIM-036/037's risk evaluation, from different angles — which is
why the ticket lists them separately and this design keeps them separate.

**The ticket's own parallel.** "Do not conflate bravery with leadership or
sociability": leadership is the social *capacity*, sociability the social
*tendency*. The pattern generalises — each capability has a tendency-side
counterpart in a different layer, and merging them collapses the
definition/runtime-split discipline SIM-010 established for a different
pairing.

**Structural guarantee.** No code path derives, correlates or
cross-validates traits against attributes (§5 Q6): separate enums, separate
scales, separate validation, no shared code. T9 pins the independence at
the authored-data level.

### 3.6 Access: `findPersonalityDefinition` (D7)

```cpp
// character.hpp (additive), implemented in src/world/character.cpp
/// \brief The personality of the agent's definition, or nullptr.
///
/// Resolution chain: token validity → live entity → CharacterState →
/// catalog definition → properties.personality. Null at any step: invalid,
/// stale, foreign or garbage tokens, dead entities, and live entities
/// without a CharacterState — the findCharacter/findAgent/findAttributeSet
/// safety posture (never throws, never UB). EntityId parameter per the
/// findAgent precedent: CharacterId converts implicitly, and future agent
/// kinds resolve through the same signature (ThreatState arm) with no
/// change.
const PersonalityDefinition *findPersonalityDefinition(const WorldState &world,
                                                       EntityId id) noexcept;
```

- Implementation mirrors `findAttributeSet` exactly: `world.entities().valid(id)`
  → `EntityRegistry::tokenToEntt` → `enttRegistry().try_get<CharacterState>`
  → `world.catalog().get<CharacterDefinition>(state->definition)` →
  `&def->properties.personality`. Every null answer is fail-safe; after
  `destroy`, the chain answers null (no dangling — the catalog is an
  append-only ordered map; node addresses are stable).
- This is the **single resolution path** for personality, matching SIM-030's
  centralised-access precedent: SIM-033 (fear reads emotional stability),
  SIM-035 (relationships read sociability), SIM-036/037 (modifiers) go
  through here instead of re-deriving the component→catalog→definition chain
  at every call site.
- The function lives in `character.hpp`/`character.cpp`, not
  `personality.hpp`: the chain needs `CharacterState` and the catalog, and
  keeping `personality.hpp` `WorldState`-free preserves its reusability for
  future agent kinds and tooling (D9).

### 3.7 Evaluation helper: `tendencyFraction` and what it is not (D8)

```cpp
/// The scale's single conversion rule: −100…+100 → [−1, 1].
constexpr float tendencyFraction(PersonalityTendency tendency) noexcept {
  return static_cast<float>(tendency) / static_cast<float>(kMaxPersonalityTendency);
}
```

−100→−1.0, 0→0.0, +100→+1.0, linear, sign-preserving, total over the valid
domain. This is the ticket's "evaluation helpers", kept to the one rule the
ticket can own without a consumer:

- **Not a probability** (the ticket's fourth bullet, honoured structurally):
  the helper converts units; nothing anywhere reads a fraction as a
  likelihood. SIM-022 §3.9's posture holds — a factor raw of 0.6 means
  "fairly risky", never "60% chance" — and personality influences factors'
  raws through the terms seam when SIM-036/037 land. "Probabilistic or
  evaluative" influence is a property of the *consumers'* arithmetic, not of
  this data.
- **The sign is direction, not value**: `tendencyFraction` hands the signed
  weight over; it never interprets it. Which direction helps which objective
  is a domain mapping — SIM-036/037's — and the helper stays mute about it.
- **Not a bonus and not universal**: no consumer exists yet, so no trait can
  become a performance multiplier by accident. The SIM-036 AC ("no attribute
  becomes a universal performance bonus") is protected here by shipping
  conversions, not effects — and the same protection extends to personality
  via the first-consumer rule.
- **No clamping** (the SIM-030 Q7 posture): values are valid by construction
  (§3.3), so no `get` result can be out of range; the precondition is
  documented, and a silent repair would be a second scale rule.
- **Why ship it at all with no consumer** (the SIM-030 `attributeFraction`
  precedent): four consumers (SIM-033/035/036/037) will need the scale
  converted; one documented rule prevents four divergent ad-hoc conversions.
  It is a scale rule, not an effect.

### 3.8 What this ticket deliberately does not build

- **No decision wiring.** The scoring terms, selection terms, scorers and
  the decision chain keep their shipped default behaviour; personality
  influences nothing yet. The first-consumer rule: SIM-036/037 are the
  tickets whose consumers justify the wiring, and they ship the mappings
  *with* their tests, through the recorded terms seam.
- **No modifier arithmetic.** No trait→factor mapping, no weight tables, no
  scorer change (SIM-022's terms seam stays as shipped).
- **No events.** Personality is inert authored data; there is no lifecycle
  to publish (contrast: the action instance's lifecycle events, SIM-027 —
  personality has none).
- **No runtime state.** No personality component on entities, no mutation
  API, no progression path (§3.4, plan §7 Q4).
- **No psychology/fear.** `PsychologyState`, `FearSystem`, group influence —
  SIM-033/034's billing. This module is what they may read, never what they
  are.
- **No trait interactions.** No derived combinations (§1.5): consumers own
  combinations in the systems where they are read.
- **No attribute↔personality coupling.** No cross-validation, no derivation
  (§3.5, §5 Q6).
- **No editor change.** The definition shape the editor already builds keeps
  compiling; surfacing personality in the UI is a follow-up.

### 3.9 Guarantees

- **Validation is structural:** no `PersonalityDefinition` instance outside
  [−100, +100] per trait can exist — not by convention, but by construction
  (private constexpr default constructor; two validating/valid-by-construction
  factories). Downstream may trust every value without re-checking.
- **Definition/runtime separation is structural:** personality is reachable
  only through the definition; `CharacterState` carries no personality data;
  mutating runtime state cannot touch it because there is nothing to touch.
- **Trait/attribute independence is structural:** no code path derives,
  correlates or cross-validates the two; the conflation the ticket forbids
  has no place to hide (§3.5).
- **Determinism:** pure data; identical authored values ⇒ identical
  definitions; no randomness, no clock, no iteration-order dependence;
  `constexpr` end-to-end.
- **Backward compatibility:** every existing construction site compiles
  unchanged; no shipped system reads personality, so zero behaviour change —
  pinned by the untouched regression suite.
- **Forward compatibility:** a fifth trait later is a one-line enum change
  with compile-time-completeness and automatic test coverage (§3.1);
  `findPersonalityDefinition`'s `EntityId` signature extends to future agent
  kinds with no change (SIM-039's `ThreatState` arm); the type itself is
  agent-level and reusable.

## 4. Files

### 4.1 Files

| File | Change |
|---|---|
| `include/barricade/world/personality.hpp` | **New.** `PersonalityTraitKind` + `kAllPersonalityTraits`/`kPersonalityTraitCount` + completeness `static_assert`; `PersonalityTendency`, `kMinPersonalityTendency`/`kMaxPersonalityTendency`/`kNeutralPersonalityTendency`; `PersonalityDefinition` (validate-once); `tendencyFraction`. Header-only (D9; `attribute.hpp` precedent — no `.cpp`, no library CMake change). Full Doxygen `\par` blocks per house style (what/why, the validate-once invariant, the bipolar scale semantics, the non-conflation posture). |
| `include/barricade/world/character.hpp`, `src/world/character.cpp` | `CharacterProperties` gains `personality` (neutral default); `findPersonalityDefinition` declared + implemented (the `findAttributeSet` chain); the `CharacterProperties` doc amended (SIM-031 sibling recorded), the `CharacterDefinition` doc amended (the reserved revisit discharged and closed, §5 Q4). |
| `tests/test_personality.cpp` | **New.** Tag `[personality]`; T1–T10 (§6.1). |
| `tests/CMakeLists.txt` | Register `test_personality.cpp`. |
| `docs/systems/personality.md` | **New** system doc: the tendency model, the four traits, the bipolar scale, the validate-once invariant, the access path, the fraction rule, the caution≠bravery argument, the boundaries (what lands where: SIM-032/033/035/036/037/039). |
| `docs/systems/characters.md` | `CharacterProperties` bullet updated (personality sibling); `findPersonalityDefinition` joins the controlled-operations table; the SIM-030/031 obligation lines move to discharged (revisit closed); boundaries + references updated. |
| `docs/systems/attributes.md` | The `CharacterProperties` code block now shows both members; the backward-compat bullet's revisit note gets its resolution (§5 Q4 of this proposal); the separation bullet moves to past tense ("landed as a sibling member"); the boundaries bullet updated (personality is a sibling member, not this module's); references cross-link. |
| `CONTEXT.md` | New **Personality** glossary section (§4.3 draft). |
| `docs/proposals/sim-031-personality-definitions.md` | This document. |

Unchanged: `world_state.hpp` (no new member — the catalog and the component
already exist), every other system header, `simulation.cpp`, everything under
`tools/` (the editor compiles untouched — D6's payoff), the seam constants,
every existing test file, `attribute.hpp` (SIM-030's module is not touched —
the two content types stay independent, §3.5).

### 4.2 New API surface at a glance

| Name | Kind | Role |
|---|---|---|
| `PersonalityTraitKind` | enum class | The four behavioural tendencies + `kCount` sentinel; closed, append-only |
| `kAllPersonalityTraits` | `inline constexpr` array | Every trait in declaration order; completeness-asserted |
| `kPersonalityTraitCount` | `inline constexpr` | `kCount` as `std::size_t` — the array bound |
| `PersonalityTendency` | alias | `std::int32_t` — one trait's value on the signed −100…+100 scale |
| `kMinPersonalityTendency` / `kMaxPersonalityTendency` / `kNeutralPersonalityTendency` | `inline constexpr` | −100 / +100 / 0 |
| `PersonalityDefinition` | class | The validate-once value of all four tendencies: `tryCreate`, `neutral`, `get`, defaulted `==`; trivially copyable |
| `tendencyFraction` | `constexpr` free function | −100…+100 → [−1, 1]; the single scale→fraction rule (D8) |
| `CharacterProperties::personality` | member (amended) | `PersonalityDefinition`, neutral by default — the definition-side home |
| `findPersonalityDefinition` | free function (`character.hpp`) | Fail-safe `EntityId` → `const PersonalityDefinition*` (D7) |

Include hygiene: `personality.hpp` includes only `<array>`, `<cstddef>`,
`<cstdint>`, `<iterator>` (for `std::size` in the completeness
`static_assert`), `<optional>` — no entt, no ids, no `WorldState`, and no
`<utility>` (SIM-030's review found that include dead in `attribute.hpp`;
this module does not repeat it). `character.hpp` gains `personality.hpp` in
its includes; `WorldState` stays forward-declared. The strict-header gate
runs on both touched headers.

### 4.3 `CONTEXT.md`

New **Personality** section after **Attributes**, matching the existing
format (policy detail owned by the systems docs):

> ### Personality
>
> **Personality**:
> An agent's authored behavioural tendencies — risk preference, sociability,
> caution and emotional stability (SIM-031). Signed on a −100…+100 scale
> where 0 means no leaning; authored data: part of the character definition,
> validated at construction, never runtime state. Personality says how an
> agent *tends to behave*; attributes say what it *can* do, and psychology
> (SIM-033) says how it currently *feels*.
> _Avoid_: mood, emotion, attribute
>
> **Trait**:
> One behavioural tendency dimension of personality (SIM-031): risk
> preference, sociability, caution or emotional stability. A trait is always
> a personality dimension — never a capability; calling an attribute a trait
> is the conflation SIM-031 exists to prevent.
> _Avoid_: attribute, skill, stat

(The Attribute entry's *_Avoid_: skill, trait, stat, characteristic* list
stays valid — and gets sharper: with this ticket *trait* has a precise home
(a personality dimension), so the avoid-list now guards a defined boundary
rather than an empty word. Two entries because the glossary defines domain
concepts, not C++ types — the `PersonalityDefinition`/`tendencyFraction`
spelling lives in the systems doc. The same sequencing SIM-017 §4.1,
SIM-024 §4.1 and SIM-030 §4.3 recorded: the *Personality* entry SIM-030
reserved lands with this ticket, defined against real content.)

## 5. Resolved questions

**Q1 — Signed [−100, +100] or unsigned 0–100 (the attribute shape)?**
Signed (D3). Personality dimensions are bipolar axes — risk-seeking vs
risk-averse, sociable vs reserved, cautious vs reckless, steady vs reactive —
and neither pole is "better". An unsigned scale encodes direction as
quality ("the lower half is worse"), which is a value judgment personality
must not carry; it also makes the terms-seam blending SIM-022/023 recorded
(signed weights, e.g. a larger `switchMargin` for risk-averse personalities)
awkward, since consumers would re-centre every value. Neutral 0 ("no
leaning") plays the same role for personality that neutral 50 ("average")
plays for attributes: unauthored data means something sensible. int32 keeps
SIM-030's authoring discipline. *Flag: the ticket fixes no scale and spec
v0.2 is absent; if the spec ever mandates one shape, the change is
localised to the three constants and `tendencyFraction`.*

**Q2 — Which traits, and why exactly these four?**
The ticket's four, its order (D4): risk preference, sociability, caution,
emotional stability. "Emotional tendencies" is implemented as the
emotional-**stability** axis — composure and recovery under emotional load —
because it is the dimension SIM-033's fear system has a lever for
(accumulation and recovery rates), and because "tendencies" plural would
otherwise invent several unnamed axes with no consumer. Two alternatives
considered and rejected:
- **Merge risk preference + caution into one axis.** They are near-duplicates
  on a signed scale, but they are not the same thing: risk preference is the
  pull toward uncertain *outcomes* (choice), caution is harm-averse
  *conduct* (execution) — the gambler/novice split in §3.5. The ticket names
  both, and SIM-036/037's risk evaluation wants both angles.
- **Extend toward Big Five now** (openness, agreeableness, …). Rejected by
  the first-consumer rule: those axes have no consumer in any M3 ticket, and
  an unused trait is an unmaintained trait. The enum is closed and
  append-only — a consumer that needs a fifth trait adds it with
  compile-time-caught coverage (§3.1).

**Q3 — Isn't caution redundant with the bravery attribute?**
No — this is the ticket's conflation directive in its sharpest form, and the
full argument is §3.5. Summary: bravery is a *capacity* (how much threat one
tolerates before breaking — SIM-033's fear dynamics), caution is a
*disposition* (how one habitually acts — evaluation-time preference). The
four-quadrant table shows two expressible characters (the hothead, the
panicking hothead) that a bravery-derived caution would make inexpressible;
SIM-037/038's acceptance criteria (*"tolerate greater risk **without becoming
reckless**"*) explicitly require a restraint mechanism independent of
bravery — with bravery alone, risk tolerance rises monotonically and nothing
can produce "tolerant but not reckless". They also land in different
machinery: bravery shapes runtime fear state; caution shapes preference
ordering at evaluation time (SIM-023's `switchMargin` note is a
caution-shaped consumer). Fear is a state that rises and falls; caution is
not.

**Q4 — The reserved revisit: does `CharacterDefinition` get a
definition-level `tryCreate` now?**
No — declined, and the revisit recorded as **discharged and closed** (D6).
SIM-030's Q2 deferred the question to this ticket on the theory that two
validated members might justify "one place to author". With the content in
hand: both members are validate-once (no invalid member can exist to catch),
and the only candidate cross-member rule — some consistency constraint
between attributes and personality — is exactly what the ticket's
conflation directive forbids (§5 Q6). A factory would validate
already-validated members and break aggregate initialisation at 19 files for
nothing. If a future ticket ever adds a genuinely fallible or
cross-validating member to `CharacterProperties`, the decision reopens with
that content — recorded here so no ticket inherits it by silence.

**Q5 — Why the `Definition` suffix if it is not catalog-resident?**
The `*Definition` types that live in `AgentCatalog` (`CharacterDefinition`,
`RoomDefinition`) are named for the definition/runtime split, not for the
catalog: `PersonalityDefinition` is the **authored half of personality**,
against SIM-033's runtime `PsychologyState` — the same definition/state
pairing the ticket's purpose rests on. The catalog connotation is noted
(this type has no id and is never stored in the catalog); the ticket names
the type `PersonalityDefinition`, and the ticket's naming is authoritative.
The alternative (`PersonalitySet`, mirroring `AttributeSet`) was considered
and not taken: it would rename the mechanism the ticket and the plan name,
and "set" says nothing about the definition/state split that matters here.

**Q6 — Should attributes and personality be cross-validated** (e.g.
"high bravery implies low caution")?
No — structurally impossible by design (§3.5). The ticket's directive
("do not conflate bravery with leadership or sociability") forbids building
any coupling: separate enums, separate scales, separate validation, no
shared code, no derivation. The four-quadrant argument shows the coupling
would delete expressible characters. T9 pins the independence.

**Q7 — `findPersonalityDefinition`: `CharacterId` or `EntityId`?**
`EntityId` (D7), the `findAttributeSet`/`findAgent` precedent: a
`CharacterId` converts implicitly (SIM-001 upcast), and future agent kinds
resolve through the same signature — `findPersonalityDefinition(world,
threatId)` works the moment a `ThreatState` arm exists, with no change to
this ticket's contract. Only `CharacterState` resolves for now.

**Q8 — Ship `tendencyFraction`, or leave the conversion to consumers?**
Ship it (D8), the `attributeFraction` precedent: four consumers
(SIM-033/035/036/037) will need the scale converted, and one documented rule
prevents four divergent ad-hoc conversions. It is unit conversion — not a
probability, not a bonus, mute about sign direction (§3.7) — so it invents
no reads and forecloses no mappings.

**Q9 — Compile-pin declaration order, as `objective.hpp` does?**
Not this ticket. The SIM-030 code review noted that `objective.hpp`
additionally compile-pins enum order (an index-sequence fold) while
`attribute.hpp` — and this proposal — ship the size assert only, with order
pinned at runtime by the test battery. `personality.hpp` follows
`attribute.hpp` for consistency within the M3 data modules; reordering the
enum while consistently updating `kAllPersonalityTraits` would still
compile, and order is internal (nothing serialises trait indices). If the
house wants the parity upgrade, it is a one-line assert per enum across all
three — a better fit for a house-wide follow-up than for this ticket.

### 5.1 Notes for downstream tickets

- **SIM-032 (physical condition):** current bodily state — most naturally a
  runtime component beside `CharacterState` (mutated by action effects),
  independent of both authored members. This proposal pre-judges nothing;
  SIM-032 decides. Its AC ("condition is independent of attributes") is
  structurally honoured by D1's placement, and the same placement honours
  independence from personality.
- **SIM-033 (fear):** reads `kEmotionalStability` (personality) and bravery
  (attribute) — emotional stability shapes fear accumulation/recovery,
  bravery modifies response and resistance; neither is immunity, and neither
  is a command. Personality enters as an authored input to the fear
  dynamics; `PsychologyState` is the runtime half this module never touches.
  Resolution via `findPersonalityDefinition` + `findAttributeSet`.
- **SIM-034 (group fear):** proximity-driven influence; whether sociability
  modulates influence *receptivity* is SIM-034's call — the trait is an
  available input, not a promised read. Keep distinct from leadership
  (attribute) per the ticket.
- **SIM-035 (relationships):** sociability is the authored approach/avoidance
  tendency; `Relationship`/`RelationshipMap` are runtime, directed,
  asymmetric state — the layers meet in the relationship system's inputs,
  never in this module.
- **SIM-036 (attribute modifiers):** the attribute→domain mappings land
  here; personality enters decisions via the recorded terms seam (per-
  character `EvaluationTerms`, SIM-022 D5's configurability) or a scorer
  modifier step when the modifier needs more than terms can carry —
  SIM-036/037 decide the shape. `tendencyFraction` is the scale rule if a
  consumer needs continuity; the sign is direction, the domain decides
  meaning.
- **SIM-037 (psychological decision modifiers):** the first bulk consumer of
  personality in decisions — fear, tendencies, relationships and condition
  enter the decision context; relevant tendencies belong in the decision
  diagnostics (SIM-029's diagnostic-record pattern is the precedent).
- **SIM-038 (differentiation scenarios):** author explicit
  `PersonalityDefinition`s via `tryCreate` (the battery's per-trait
  iteration covers any added kind); the §3.5 quadrants are ready-made
  scenarios — disciplined-brave vs hothead vs anxious-homebody — and the
  "tolerant but not reckless" AC is testable exactly because caution is an
  independent axis.
- **SIM-039 (threats):** `findPersonalityDefinition` resolves
  `CharacterState` only for now; if `ThreatDefinition` carries a
  `PersonalityDefinition` (SIM-039's call — SIM-030's note has threats
  carrying an `AttributeSet`; personality is uncommitted), the `ThreatState`
  arm extends the resolution with no signature change (Q7).
- **SIM-050 (group cohesion):** reads leadership via the attribute path;
  sociability is the personality-side input if the ticket wants it.
- **Editor follow-up:** `sim_session.cpp` builds the definition shape
  unchanged; a personality inspector panel needs no core change.
- **Open question (plan §7 Q4, character progression):** if personality ever
  changes mid-scenario, the change is a runtime overlay landing in that
  ticket; the authored set stays the baseline. This proposal neither closes
  nor forecloses it.

## 6. Verification

### 6.1 New tests — `tests/test_personality.cpp`, tag `[personality]`

Fixture: most cases need no world — the module is pure data (the
`test_attributes.cpp` pattern). The `findPersonalityDefinition` battery uses
the `test_characters.cpp`/`test_attributes.cpp` fixture pattern (a world
with one registered room, a catalog definition, a spawned character).
**10 cases**:

| # | Case | Pins |
|---|---|---|
| T1 | **Completeness.** `kAllPersonalityTraits` holds exactly the four kinds in declaration order (runtime index check over the array; the `static_assert` is the compile-time half); every kind's index is distinct and `< kPersonalityTraitCount`. | D4, D5 |
| T2 | **Round-trip.** `tryCreate` with a distinct value per trait (including negative values); `get(trait)` returns each; `operator==` distinguishes definitions differing in one tendency. | AC3 |
| T3 | **Validation boundaries, per trait.** Iterating `kAllPersonalityTraits` (the battery auto-extends with any added trait): −100, 0 and +100 accepted for every trait; −101 and +101 rejected (`nullopt`) for every trait; `numeric_limits` extremes rejected. | D2, §3.3 |
| T4 | **No partial construction.** A set with one bad entry rejects whole; a fully valid set constructs; `tryCreate(neutral values)` equals `neutral()`. | D2 |
| T5 | **The fraction rule.** `tendencyFraction`: −100→−1.0f, −50→−0.5f, 0→0.0f, +25→0.25f, +100→+1.0f (endpoints **and interior linearity** — the SIM-030 review's OBS-B lesson); monotone non-decreasing across the whole valid domain; always within [−1, 1]; sign-preserving. (The posture pin: a unit conversion, nothing more.) | ticket bullet 4, D8 |
| T6 | **Access resolution.** `findPersonalityDefinition` resolves a live character to its definition's personality (equal to the authored values). | D7 |
| T7 | **Fail-safe battery.** Null for invalid, stale, foreign and garbage tokens, for a live non-character entity, and after `destroy` — the `findAttributeSet` null battery, mirrored. | D7 |
| T8 | **Definition/runtime separation.** Two characters spawned from one definition resolve to equal personalities and the **same catalog pointer** (no per-instance copy exists); the comment claims only what the shape pins (the SIM-030 review's MINOR-1 lesson). | D1, AC1 |
| T9 | **Non-conflation.** Two definitions authored for the §3.5 quadrants — the hothead (high bravery, high risk preference, low caution) and the anxious safe-hand (low bravery, negative risk preference, high caution) — each constructs and reads back exactly as authored; the axes are independent and nothing derives one from the other. | Ticket directive, §3.5 |
| T10 | **Neutral default / backward compatibility / triviality.** `neutral()` is all-zero and valid; `CharacterProperties{}` carries neutral personality *and* neutral attributes; `CharacterDefinition{name, {}}` round-trips through `AgentCatalog` with the neutral set — the unauthored path every existing site uses. Pins: trivially copyable, literal type (via a `static constexpr` variable), `constexpr`-constructible (`neutral()` equality pinned in a `static_assert`). | D3, D6, D9, §3.9 |

### 6.2 Regression

- Full suite green before and after. Baseline at proposal time:
  **427 test cases / 261,566 assertions** (measured on the current tree,
  HEAD `57d285b` — SIM-030 committed); the new file adds **10**, so the
  expected total is **437 test cases** (assertion count recorded at
  implementation).
- **Zero call-site changes:** all existing `CharacterDefinition`
  construction sites (19 files: 18 test files plus
  `tools/blueprint_editor/src/sim_session.cpp`) compile untouched — the
  neutral default (D6) is the compatibility proof.
- `test_characters.cpp` (`[character]`) and `test_attributes.cpp`
  (`[attribute]`) green untouched — the definition shape is additive; no
  spawn/query/attribute behaviour changes.
- **No shipped system reads personality** (first-consumer rule): the whole
  existing suite passing unchanged *is* the proof that no behaviour moved —
  perception, knowledge, movement, the decision chain and the loop are not
  touched.
- **Editor caveat (environmental, recorded not hidden):** the `[editor]`
  runtime suite cannot execute in the current container (missing GLFW/GTK
  system deps; the checked-in `build-tools/` dir is a stale artifact of
  another machine). Verification falls back to a syntax-only compile of
  `sim_session.cpp` — the only editor file constructing a
  `CharacterDefinition` — against the amended headers. A host with the
  deps re-runs the `[editor]` suite as the SIM-030 verification did.

### 6.3 Commands

```bash
cmake --build build --target barricade_tests -j"$(nproc)"
./build/tests/barricade_tests "[personality]"     # the new file
./build/tests/barricade_tests                     # full suite
ctest --test-dir build --output-on-failure
cmake --preset asan && cmake --build build/asan --target barricade_tests -j"$(nproc)"
./build/asan/tests/barricade_tests                # sanitizer sweep (ASan+UBSan)
```

Plus the strict-header gate on the two touched headers (`personality.hpp`
self-contained — the D9 dependency-free include set is the gate's subject;
`character.hpp` self-contained), and the editor syntax check of
`sim_session.cpp` per §6.2's caveat.

Docs land with the implementation: `docs/systems/personality.md` (new),
`docs/systems/characters.md` (amended), `docs/systems/attributes.md`
(revisit-resolution pointer), `CONTEXT.md` (glossary entries, §4.3 draft).

## 7. Implementation record

**Files** (as built, matching §4.1):

- `include/barricade/world/personality.hpp` — new, header-only:
  `PersonalityTraitKind` + `kAllPersonalityTraits`/`kPersonalityTraitCount`
  + completeness `static_assert`; `PersonalityTendency`,
  `kMinPersonalityTendency`/`kMaxPersonalityTendency`/
  `kNeutralPersonalityTendency`; `PersonalityDefinition` (validate-once,
  private `constexpr` default constructor); `tendencyFraction`. Include set
  exactly as §4.2 specifies (`<array>`, `<cstddef>`, `<cstdint>`,
  `<iterator>`, `<optional>` — no `<utility>`).
- `include/barricade/world/character.hpp` — includes `personality.hpp`;
  `CharacterProperties::personality` (neutral default);
  `findPersonalityDefinition` declaration; doc updates (sibling slot filled;
  the SIM-010 revisit recorded as exercised and closed).
- `src/world/character.cpp` — `findPersonalityDefinition` implementation
  (the `findAttributeSet` chain; the code review confirmed it is
  byte-identical to `findAttributeSet` apart from the final member access).
- `tests/test_personality.cpp` — new, tag `[personality]`, T1–T10 as speced
  (10 TEST_CASEs).
- `tests/CMakeLists.txt` — registered after `test_attributes.cpp`.
- Docs: `docs/systems/personality.md` (new); `docs/systems/characters.md`,
  `docs/systems/attributes.md` (amended); `CONTEXT.md` (Personality + Trait
  entries — verbatim to the §4.3 draft, verified by the docs review).

**Deviations from the proposal:** none at the design level — D1–D9 all
shipped as proposed, and §4.2's API table matches the shipped code line for
line. Three implementation-level notes:

- T10 pins literal-type-ness via a `static constexpr` variable rather than
  `std::is_literal_type_v` (deprecated in C++20) — the same pin in a
  stronger, warning-free form; the §6.1 T10 row was updated accordingly.
- The T9 test implements §3.5's two "vanishing quadrants" (the hothead:
  bravery 90 / risk pref +80 / caution −70; the anxious safe-hand: bravery
  10 / risk pref −80 / caution +70) — stronger than §6.1's original
  single-definition wording; the row was updated to describe what shipped
  (both review rounds independently flagged the original wording).
- `tendencyFraction` divides by `kMaxPersonalityTendency`, which is
  equivalent to a centered conversion only while `kMin == −kMax` (the scale
  symmetry is documented in D3/Q1; the constants are pinned by T10). A
  future asymmetric rescale must touch the helper in the same change.
  (Code-review observation — accepted as shipped.)

**Verification** (measured at implementation):

- Build: clean (clang++-19, project flags).
- `barricade_tests "[personality]"`: **10 test cases / 759 assertions** —
  all pass.
- Full suite: **437 test cases / 262,325 assertions** — all pass (baseline
  at `57d285b`: 427 / 261,566; +10 cases, +759 assertions — exactly the new
  file, matching §6.2's prediction to the digit).
- ASan+UBSan preset (`build/asan`): full suite green (437 / 262,325).
- Strict-header gate: `personality.hpp` and `character.hpp` pass
  self-contained (the only diagnostic is the expected `#pragma once in main
  file` artifact).
- Editor: `tools/blueprint_editor/src/sim_session.cpp` syntax-checks clean
  against the amended headers (`-Wall -Wextra`). The `[editor]` runtime
  suite cannot execute in this container (missing GLFW/GTK system deps;
  `build-tools/` is a stale foreign-machine artifact) — the environmental
  limitation recorded in §6.2 stands.
- Zero call-site changes: no existing test file or editor file touched; all
  19 construction-site files compile untouched (the code review re-verified
  the count by grep and re-checked `sim_session.cpp` syntax).

**Review-round dispositions:**

- **Code review** (adversarial, report-only): verdict **SHIP** — no
  critical, major or minor findings. 17 adversarial probes passed
  (validate-once unbypassable — five negative compile probes; per-trait
  boundary semantics; copy/move validity; constexpr correctness including a
  regression simulation of SIM-030's literal-type build error; all seven
  aggregate-init shapes compile and yield neutral; the
  `findPersonalityDefinition` chain byte-identical to `findAttributeSet`;
  first-consumer rule — zero production reads; ODR/linkage; header
  self-containedness). All four SIM-030 review lessons verified absorbed
  (constexpr ctor, no dead includes, honest T8 comment scope, T5 interior
  linearity). Dispositions:
  - NIT-1 (`personality.md` missing the SIM-039 boundary line): **fixed** —
    added to Boundaries.
  - OBSERVATION (T9 vs the original §6.1 wording): **moot** — the §6.1 row
    was already rewritten to describe the shipped test (docs-review
    finding 1).
  - OBSERVATION (`tendencyFraction` scale symmetry): **accepted as
    shipped** — documented in D3/Q1; recorded above.
  - OBSERVATION (trailing newlines): **no action** — matches repo
    convention (verified against HEAD).
- **Docs review** (report-only): verdict
  **consistent-with-minor-findings** — every name, value, signature and
  semantic verified against the code; all cross-links resolve; the suite
  numbers check out to the digit; terminology and house style hold.
  Dispositions:
  - MINOR-1 (§6.1 T9 row stale): **fixed** — rewritten to describe the
    shipped two-definition test.
  - MINOR-2 (dangling AC labels "validated"/"evaluative"): **fixed** —
    T3 → `D2, §3.3`; T5 → `ticket bullet 4, D8`; the test file's header
    comment reworded (the validate-once and unit-conversion postures are
    design decisions, not ACs).
  - MINOR-3 (minus-sign drift): **fixed** — U+2212 in `CONTEXT.md` and
    `personality.md` prose (the house convention); ASCII kept inside code
    fences.
  - NIT-4 (§1 seam-citation ambiguity): **fixed** — "SIM-022 §3.9" for the
    landing zone; the first-consumer rule cited as "SIM-021 D7; this
    proposal §3.8".
  - NIT-5 (T10 literal-type wording): **fixed** — "via a `static constexpr`
    variable".
  - NIT-6 (§4.1 under-reports the attributes.md edit): **fixed** — the row
    now lists all five amended spots.
  - OBSERVATION-7 (`objectives.md:803-805` stale tense): **not actioned** —
    part of the SIM-030 stale-reference cluster the user declined to fix;
    recorded here for the record.
- Post-review re-verification: build clean; `[personality]` 10 / 759; full
  suite 437 / 262,325 — all green.