# Implementation Proposal — SIM-030: Implement character attributes

| | |
|---|---|
| **Ticket** | [#30 — SIM-030](https://github.com/ajare/barricade/issues/30) |
| **Milestone** | M3 — Character attributes and psychology |
| **Status** | Proposed |
| **Depends on** | SIM-010 (#10, character runtime state) ✅, SIM-017 (#17, objective definitions) ✅ — the ticket's whole blocked-by list, both satisfied |
| **Blocks** | SIM-031 (#31, personality), SIM-033 (#33, fear), SIM-034 (#34, group fear), SIM-036 (#36, attribute modifiers), SIM-039 (#39, threat definitions), SIM-050 (#50, group cohesion) — the ticket's whole blocking list. SIM-030 heads the M3 chain: it is the data layer the rest of the milestone (and SIM-038's exit criteria) stand on |

## 1. Scope

The ticket's purpose, verbatim:

> Represent enduring capabilities that influence performance and evaluation.

Its five implementation bullets, verbatim:

> - Implement `AttributeSet` with the seven core attributes: bravery,
>   intelligence, awareness, strength, agility, stealth and leadership.
> - Use the specification's 0--100 range.
> - Treat values as relative capabilities, not direct probabilities.
> - Provide centralised attribute access and evaluation helpers.
> - Keep attribute definitions separate from character runtime state where
>   appropriate.

Acceptance criteria, verbatim:

> - All seven attributes are represented.
> - Attributes are separate from skills, personality, psychology and physical
>   condition.
> - Attribute values are validated.
> - Systems can query attributes without duplicating calculation rules.

The ground is already prepared for this ticket, explicitly and in three
places:

1. **The placeholder.** `CharacterProperties` (`character.hpp`, SIM-010) is
   a deliberately empty struct whose doc names this ticket as its content:
   *"Exists so later milestones have a named, typed home for character
   content (SIM-030 attributes, SIM-031 personality, SIM-032 physical
   condition, …)"* — and SIM-010 deferred its validation question to exactly
   here: *"Revisit when `CharacterProperties` grows validated content — e.g.
   SIM-030's 0–100 attribute range is exactly the kind of rule that would
   justify it."* `docs/systems/characters.md` records the same obligation
   (*"SIM-030/031/032 fill `CharacterProperties` with validated content; a
   `tryCreate`-style validation factory becomes worth adding then"*).
2. **The seams.** Three shipped named constants are documented as *"the seam
   SIM-030 attributes replace"*: `kPerceptionRange` (SIM-013),
   `kKnowledgeStaleDuration` (SIM-014), `kDefaultMovementSpeed` (SIM-012).
   This ticket ships the data that will fill them; **wiring** the attributes
   into those systems is SIM-036's (first-consumer rule, §3.7).
3. **The attribute posture.** SIM-022 §3.9 ruled: factors are *semantic
   quantities, not probabilities*, and the landing zone for attribute
   modifiers is the scoring terms seam (or a scorer modifier step) — *"M2
   builds no attribute plumbing"*. SIM-030 honours the same posture: values
   are relative capabilities, the scale-conversion helper is a unit
   conversion, and no modifier plumbing is built ahead of SIM-036.

SIM-030 is therefore a **pure data module**: one new header, a small
additive change to `character.hpp`, one test file and docs. No events, no
turn wiring, no behaviour change to any shipped system — nothing reads
attributes until SIM-036.

### 1.1 Terminology used in this proposal

- **Attribute** — one of the seven enduring capabilities: bravery,
  intelligence, awareness, strength, agility, stealth, leadership. The
  domain term `CONTEXT.md` will gain (draft §4.3).
- **AttributeKind** — the closed enum naming the seven attributes.
- **AttributeValue** — one attribute's value on the 0–100 scale.
- **AttributeSet** — the validate-once value holding all seven. *The* SIM-030
  mechanism.
- **Neutral set** — the all-50 set: the default for unauthored characters.
- **Definition-side** — authored, immutable data in `CharacterProperties`,
  as opposed to runtime state on entities.
- **Seam constants** — `kPerceptionRange`, `kKnowledgeStaleDuration`,
  `kDefaultMovementSpeed`: the named-constant seams the attributes will
  replace when SIM-036 lands.

### 1.2 Requirement mapping

| Ticket requirement | Design section | Test pin |
|---|---|---|
| Implement `AttributeSet` with the seven core attributes | §3.1/§3.3 — `AttributeKind` (closed enum, completeness-asserted) + `AttributeSet` (validate-once value) | T1, T2 |
| Use the specification's 0–100 range | §3.2/§3.3 — `kMinAttributeValue`/`kMaxAttributeValue` + `tryCreate` range validation; every instance valid by construction | T3, T4 |
| Treat values as relative capabilities, not direct probabilities | §3.2/§3.6 — integer ordinal scale; `attributeFraction` is unit conversion, documented as neither probability nor bonus; no expectation arithmetic anywhere | T5, doc posture |
| Provide centralised attribute access and evaluation helpers | §3.5/§3.6 — `findAttributeSet` (the single resolution chain) + `attributeFraction` (the single scale→fraction rule) | T5, T6 |
| Keep attribute definitions separate from character runtime state | §3.4 — attributes live only in the definition; `CharacterState` is untouched (definition id by value, the SIM-010 split inherited structurally) | T7, T8 |
| AC1: all seven attributes represented | §3.1 — `kAllAttributes` + `static_assert` completeness; per-kind round-trip | T1, T2 |
| AC2: separate from skills, personality, psychology, physical condition | §3.4 — `CharacterProperties` gains exactly one member (`attributes`); no sibling fields are invented; where the others land is each ticket's decision (§5.1) | T9, regression |
| AC3: attribute values are validated | §3.3 — validate-once construction: no out-of-range instance can exist | T3, T4 |
| AC4: systems query without duplicating calculation rules | §3.5/§3.6 — one access path, one scale rule; SIM-036 builds on them instead of re-deriving | T5, T6 |

### 1.3 Decisions on record (inherited rulings that bind this design)

- **SIM-010's definition/runtime split.** State stores the definition id by
  value, never definition data. Attributes ride in the definition, so they
  inherit the split structurally: no runtime copy exists to drift, and the
  ticket's fifth bullet is discharged by placement, not by new machinery.
- **SIM-010's deferred validation question.** The `tryCreate` revisit it
  recorded is discharged here by decision (§1.4 D3, §5 Q2): validation lives
  in `AttributeSet`, so `CharacterDefinition` stays an aggregate.
- **SIM-008's validate-once invariant** (`RoomDefinition`): the only
  construction paths validate; downstream consumers may trust the invariant
  without re-validating; *"invalid rooms are unconstructable, not merely
  discouraged."* `AttributeSet` gets the same posture (§3.3).
- **SIM-022 §3.9's attribute posture.** Factors are semantic quantities, not
  probabilities; the terms seam is the recorded landing zone for attribute
  modifiers; M2 built no attribute plumbing and SIM-030 builds none either —
  the data and the scale rule ship, the mappings are SIM-036's.
- **SIM-024's closed-enum discipline.** `kCount` sentinel + `kAll*` array +
  `static_assert` completeness; consumers treat the enum as an opaque policy
  key; adding a kind later is compile-time-caught (§3.1).
- **First-consumer rule** (SIM-021 D7 and its inheritors): no wiring ahead of
  the ticket that consumes it. SIM-036 is attributes' first consumer; this
  ticket ships the library surface and nothing reads it (§3.7).
- **SIM-003 access contract.** State types are inert data; queries are free
  functions taking `WorldState&`; `WorldState` is a data container, not an
  orchestrator. `findAttributeSet` follows `findCharacter`/`findAgent`.
- **Determinism** (SIM-012 and the house-wide rule): no randomness, no
  iteration-order dependence, no clock; the module is pure data and is
  constexpr-able end to end.
- **Plan §7 open question 4** (character progression — whether attributes
  change during a scenario) stays open. SIM-030 does not close it; the design
  does not foreclose it (§3.4).

### 1.4 Decisions proposed (flagged for review)

- **D1 — Attributes are definition-side data.** `AttributeSet` fills
  `CharacterProperties::attributes` inside `CharacterDefinition`; runtime
  state keeps only the `AgentDefinitionId` reference (SIM-010's split).
  Enduring capabilities are authored once per character *type*; no runtime
  copy exists, so none can drift.
- **D2 — `AttributeSet` is validate-once.** Private default constructor;
  exactly two construction paths: `tryCreate(values)` (rejects any value
  outside [0, 100] with `std::nullopt`, nothing partial) and `neutral()`
  (all 50, valid by construction). Every `AttributeSet` instance in
  existence satisfies the range invariant; downstream systems trust it
  (the `RoomDefinition` posture).
- **D3 — `CharacterDefinition` stays an aggregate; the neutral default keeps
  every call site compiling.** `CharacterProperties` gains one member with a
  neutral default member initializer, so the ~19 construction sites across 17
  test files and the editor (`CharacterDefinition{name, CharacterProperties{}}`,
  `{"Guard", {}}`) compile **unchanged** and mean "an average character".
  SIM-010's `tryCreate` revisit is discharged by this decision: validation is
  structural at the member level, so a definition-level factory would be
  ceremony over an already-validated member. Revisit if SIM-031's
  personality content makes a definition-level factory worthwhile
  (§5 Q2).
- **D4 — `AttributeValue` is `std::int32_t`; the scale is 0–100 inclusive.**
  Exact validation (no NaN/epsilon cases), trivial determinism, constexpr
  factories. The scale is authored ordinal capability, not a measurement;
  continuous math happens at the consumer seam via `attributeFraction`
  (§3.2, §5 Q1). *Flag: the referenced "Game Design Specification v0.2" is
  not in the repo — the plan/ticket text ("0--100") is the authority; if the
  spec implies fractional attributes, the alias swap is localised.*
- **D5 — Enum-keyed `std::array` storage; no new Id domain.** Values live in
  `std::array<AttributeValue, kAttributeCount>` indexed by `AttributeKind`:
  validation and tests iterate `kAllAttributes`, and an eighth attribute
  later is a one-line enum change with automatic coverage. Attributes are
  addressed by kind within a definition — they are not entities or catalog
  entries, so no `AttributeId` is invented (§5 Q4, Q5).
- **D6 — The evaluation-helper surface is minimal: `attributeFraction` only.**
  The single place that knows the scale maps to [0, 1]. Domain mappings
  (bravery→risk, awareness→detection, …) are SIM-036's via the recorded terms
  seam — building them now would invent reads with no consumer
  (§3.6, §3.7).
- **D7 — `findAttributeSet(world, EntityId)` is the access path.** The
  fail-safe resolution chain (token → live entity → `CharacterState` →
  catalog → definition → attributes), `findAgent`-shaped: the parameter is
  `EntityId` (a `CharacterId` converts implicitly; SIM-039's threats will
  resolve through the same signature with no change). It lives in
  `character.hpp`/`character.cpp` — the chain needs the component and the
  catalog, and `attribute.hpp` stays dependency-free.
- **D8 — `attribute.hpp` is header-only, agent-level, world-free.** Pure data
  + constexpr helpers with no `WorldState`/entt includes (the `events.hpp`,
  `geometry.hpp`, `ids.hpp` precedent): reusable by SIM-039's threat
  definitions and by tooling (the editor links `barricade_core`), and no
  library CMake change is needed.

### 1.5 Out of scope

- **Attribute→system modifiers** — awareness modifying perception, bravery
  modifying fear, strength modifying action feasibility, … SIM-036, via the
  terms seam or scorer modifiers (SIM-022 §3.9). No reads are invented here.
- **Replacing the seam constants** — `kPerceptionRange`,
  `kKnowledgeStaleDuration`, `kDefaultMovementSpeed` stay as they are; the
  replacement lands in SIM-036, where the attribute-driven semantics get
  their first consumers. Replacing them now would change shipped behaviour
  with nothing consuming the new semantics.
- **Personality** (SIM-031), **physical condition** (SIM-032),
  **psychology/fear** (SIM-033/034), **relationships** (SIM-035) — each is
  its own ticket's content; `CharacterProperties` gains no sibling fields
  here (AC2's separation, structurally).
- **Skills** — no ticket plans them; AC2's "separate from skills" is
  honoured by not inventing them.
- **Runtime attribute mutation / character progression** — plan §7 open
  question 4 stays open. The authored set is the baseline; a progression
  ticket would add a runtime overlay, which this design does not foreclose
  (§3.4).
- **Threat definitions** — the `AttributeSet` type and `findAttributeSet`
  signature are agent-level and ready; `ThreatDefinition`/`ThreatState` and
  the resolution arm are SIM-039's.
- **Events, turn wiring, scheduler tasks** — attributes are inert data with
  no consumer yet; nothing publishes or updates them.
- **Definition serialisation** — the codebase has none (editor JSON covers
  blueprints, not agent definitions); attribute data rides whatever
  definition-loading path exists when one is needed.
- **Editor UI for attributes** — `sim_session.cpp` can already read
  `properties.attributes` through the unchanged definition shape; surfacing
  them in a panel is a follow-up needing no core change.

## 2. Ground rules inherited

The house rules SIM-030 upholds without re-litigating them (full list:
SIM-028 §2):

1. **Determinism** — pure data: no randomness, no clock, no hidden state, no
   iteration-order dependence. Every operation is `constexpr`-able.
2. **Validate-before-mutate / validate-once** — invalid data is
   unconstructable, not merely discouraged (`RoomDefinition` precedent);
   there is no repair path because there is no invalid state.
3. **Closed vocabularies, appended to only** — `AttributeKind` is closed and
   total over its domain; completeness is compile-time-asserted.
4. **No exceptions** — the whole-codebase posture; `tryCreate` answers
   `std::nullopt`, queries answer `nullptr`.
5. **Systems own behaviour; state is inert** — no method runs the simulation;
   the query is a free function taking `WorldState&` (SIM-003).
6. **Explicit source lists** — no globbing; the new test file joins
   `tests/CMakeLists.txt` by hand. (Header-only module: no library source
   list change — §1.4 D8.)
7. **Value types over handles** — `AttributeSet` is a trivially-copyable
   value; definitions stay cheap immutable values (SIM-010).
8. **First-consumer rule** — library surface ships with its tests; no
   production wiring ahead of SIM-036.

## 3. Design

### 3.1 `AttributeKind` — the seven capabilities (closed enum)

```cpp
/// The seven core attributes, in authored order. Closed: append-only, with
/// the ObjectiveType/ActionKind completeness discipline.
enum class AttributeKind : std::uint8_t {
  kBravery,      ///< Nerve under threat (SIM-033's fear resistance reads this).
  kIntelligence, ///< Problem-solving quality (SIM-036: planning, not skill success).
  kAwareness,    ///< Observant perception (SIM-036: detection calculations).
  kStrength,     ///< Physical power (SIM-036: feasibility and exertion).
  kAgility,      ///< Movement and evasion (SIM-036).
  kStealth,      ///< Noise and visibility (SIM-036).
  kLeadership,   ///< Social influence and coordination (SIM-035/050).
  kCount,        ///< Sentinel: never a real attribute; keeps the completeness
                 ///< static_asserts compile-checked.
};

inline constexpr AttributeKind kAllAttributes[] = {
    AttributeKind::kBravery, AttributeKind::kIntelligence,
    AttributeKind::kAwareness, AttributeKind::kStrength,
    AttributeKind::kAgility, AttributeKind::kStealth,
    AttributeKind::kLeadership};

inline constexpr std::size_t kAttributeCount =
    static_cast<std::size_t>(AttributeKind::kCount);

static_assert(std::size(kAllAttributes) == kAttributeCount,
    "every AttributeKind must appear in kAllAttributes, in enum "
    "declaration order");
```

- **No new Id domain.** Attributes are not entities, not catalog entries:
  they are addressed by kind *within* a definition. `Id<Tag>` exists for
  issued identities (registry, catalog, blueprint); an `AttributeId` would
  invent an issuance path with nothing to issue (§5 Q5).
- The doc-comment mapping (which ticket reads which attribute) is
  documentation, not wiring — SIM-036 owns the mappings.
- The enum's declaration order *is* the authored order: `tryCreate`'s array,
  the validation loop and the test battery all iterate `kAllAttributes`, so
  an eighth attribute added later is caught by the `static_assert` and
  covered by the tests automatically.

### 3.2 The scale: `AttributeValue`, bounds, neutral

```cpp
/// One attribute's value. Integer ordinal scale — see §5 Q1.
using AttributeValue = std::int32_t;

inline constexpr AttributeValue kMinAttributeValue = 0;
inline constexpr AttributeValue kMaxAttributeValue = 100;   // the spec's range
inline constexpr AttributeValue kNeutralAttributeValue = 50; // "average"
```

- **Int, not float** (D4): the 0–100 scale is authored capability level, not
  a measured quantity. Ints give exact validation (no NaN, no epsilon),
  trivial determinism and `constexpr` factories. The codebase's floats
  (`Vec2`, speeds, utility scores) are continuous physical/semantic
  quantities; attributes are the coarser authored layer. Continuous math
  happens where a consumer needs it — via `attributeFraction` (§3.6) or the
  terms seam (SIM-036).
- **The ticket's "specification's 0--100 range"** is taken as inclusive
  [0, 100]. The Game Design Specification v0.2 is not in the repo; the plan
  and ticket text are the authority here (§5 Q1 flag).
- **Neutral = 50**: the midpoint of the authored range — "an average
  character". It exists because unauthored definitions must mean something
  (D3): all-0 would make every test character and every editor-created
  definition degenerate, and an unconstructable default would break ~19 call
  sites. The neutral value is *not* a hidden average used in calculations —
  it is only the default for unauthored data, and authored definitions
  override it explicitly.

### 3.3 `AttributeSet` — validate-once (D2)

```cpp
/// The seven attribute values of one character definition, as a validated
/// immutable value. Validate-once invariant (RoomDefinition posture): the
/// only construction paths are tryCreate (range-validates every value) and
/// neutral() (valid by construction), so every instance in existence holds
/// seven in-range values — downstream consumers (SIM-033/036/039) may trust
/// the invariant without re-validating.
class AttributeSet {
public:
  /// \brief Validate and construct from values in kAllAttributes order.
  /// \return the set, or std::nullopt when any value is outside
  ///   [kMinAttributeValue, kMaxAttributeValue]. No partial construction:
  ///   one bad value rejects the whole set.
  static constexpr std::optional<AttributeSet> tryCreate(
      std::array<AttributeValue, kAttributeCount> values) noexcept;

  /// \brief The all-neutral set (kNeutralAttributeValue everywhere): the
  ///   default for unauthored definitions (D3).
  static constexpr AttributeSet neutral() noexcept;

  /// \brief One attribute's value. Invariant: always in range — no check.
  constexpr AttributeValue get(AttributeKind kind) const noexcept;

  // Value semantics: defaulted copy/move; trivially copyable by contract
  // (static_assert-pinned in tests). C++20 defaulted operator== for
  // value comparison (tests, determinism pins).
  friend constexpr bool operator==(AttributeSet, AttributeSet) = default;

private:
  std::array<AttributeValue, kAttributeCount> values_{};
  AttributeSet() = default; ///< private: only tryCreate/neutral construct
};

/// The single place that knows the scale maps to a fraction:
/// value/100 in [0, 1]. Unit conversion — neither a probability nor a
/// bonus (SIM-022 §3.9's posture). Precondition: a valid value (any
/// AttributeSet::get result); out-of-range inputs cannot come from any set.
constexpr float attributeFraction(AttributeValue value) noexcept;
```

- **Storage is the enum-keyed array, not seven named fields** (D5): the
  validation loop, the neutral fill and the test battery all iterate
  `kAllAttributes`; named fields would duplicate the completeness duty seven
  times and give an added attribute seven more places to forget. The enum
  carries the names (diagnostics, docs, tests).
- **`tryCreate` is `constexpr`** (C++20 `std::optional`): authored sets can
  be compile-time constants where it matters (builtin definitions, tests),
  consistent with the codebase's `inline constexpr` constant style.
- **No clamping anywhere.** Out-of-range input to `tryCreate` is a rejection,
  not a repair; `attributeFraction` documents its precondition instead of
  silently absorbing bad input — a second scale rule is exactly the
  duplication AC4 forbids (§5 Q7).
- **`get` does no bounds check.** The kind is a valid enum value by type,
  and the array covers every kind (completeness-asserted); a check would be
  unreachable code.

### 3.4 `CharacterProperties` gains attributes (D1, D3)

```cpp
// character.hpp (amended)
struct CharacterProperties {
  /// The validated attribute set; neutral until authored. SIM-031 lands
  /// personality as a sibling member here — attributes stay attributes.
  AttributeSet attributes = AttributeSet::neutral();
};
```

- **`CharacterDefinition` stays an aggregate** — `CharacterDefinition{name,
  CharacterProperties{}}` and `{"Guard", {}}` keep compiling at all ~19
  sites (17 test files + `tools/blueprint_editor/src/sim_session.cpp`), and
  the unauthored meaning is "average across the board" (D3). This is the
  discharge of SIM-010's `tryCreate` revisit: the invalid content
  (out-of-range values) is encapsulated in a member that cannot be invalid,
  so a definition-level validation factory would validate nothing (§5 Q2).
- **Definition-side only** (the ticket's fifth bullet): attributes live in
  the definition; `CharacterState` is untouched — still
  `{AgentDefinitionId definition; AgentState agent;}`. Two characters
  spawned from one definition share one set (by value at query time);
  runtime state carries no attribute data, so there is nothing to mutate,
  synchronise or drift.
- **Progression stays open** (plan §7 Q4): if attributes ever change during
  a scenario, the change is a runtime overlay landing in that ticket; the
  authored set remains the baseline. Nothing here forecloses it — and nothing
  here pretends it is decided.
- **Separation from the other M3 content (AC2), structurally:** `CharacterProperties`
  gains exactly one member. No skills field (no ticket plans skills), no
  personality (SIM-031's sibling member), no psychology (SIM-033's
  `PsychologyState` is runtime state, not definition content), no physical
  condition (SIM-032 decides where condition lands — it is *current* bodily
  state, so most likely a runtime component beside `CharacterState`; this
  ticket pre-judges nothing).

### 3.5 Access: `findAttributeSet` (D7)

```cpp
// character.hpp (additive), implemented in src/world/character.cpp
/// \brief The attributes of the agent's definition, or nullptr.
///
/// Resolution chain: token validity → live entity → CharacterState →
/// catalog definition → properties.attributes. Null at any step: invalid,
/// stale, foreign or garbage tokens, dead entities, and live entities
/// without a CharacterState — the findCharacter/findAgent safety posture
/// (never throws, never UB). EntityId parameter per the findAgent precedent:
/// CharacterId converts implicitly, and SIM-039's threats resolve through
/// the same signature (ThreatState arm) with no change.
const AttributeSet *findAttributeSet(const WorldState &world,
                                     EntityId id) noexcept;
```

- Implementation mirrors `findCharacter` exactly: `world.entities().valid(id)`
  → `EntityRegistry::tokenToEntt` → `enttRegistry().try_get<CharacterState>`
  → `world.catalog().get<CharacterDefinition>(state->definition)` →
  `&def->properties.attributes`. Every null answer is fail-safe; after
  `destroy`, the chain answers null (no dangling).
- This is the **single resolution path** AC4 asks for: SIM-033 (fear reads
  bravery), SIM-036 (modifiers) and any future consumer go through here
  instead of re-deriving the component→catalog→definition chain and
  re-checking the definition's presence at every call site.
- The function lives in `character.hpp`/`character.cpp`, not
  `attribute.hpp`: the chain needs `CharacterState` and the catalog, and
  keeping `attribute.hpp` `WorldState`-free preserves its reusability for
  threat definitions and tooling (D8).

### 3.6 Evaluation helpers: `attributeFraction` and what it is not (D6)

`attributeFraction(value)` is the ticket's "evaluation helpers", kept to the
one rule the ticket can own without a consumer: **the scale→fraction
conversion**. 0→0.0, 50→0.5, 100→1.0, linear, total over the valid domain.

- **Not a probability** (the ticket's third bullet, honoured structurally):
  the helper converts units; nothing anywhere reads a fraction as a
  likelihood. SIM-022 §3.9's posture holds — a factor raw of 0.6 means
  "fairly risky", never "60% chance", and attributes influence factors' raws
  through the terms seam when SIM-036 lands.
- **Not a bonus and not universal**: no consumer exists yet, so no attribute
  can become a performance multiplier by accident. SIM-036's AC — *"no
  attribute becomes a universal performance bonus"* — is protected by this
  ticket shipping conversions, not effects.
- **The domain mappings are deliberately absent** (§3.7): bravery→fear
  resistance, awareness→detection range, strength→action feasibility, …
  SIM-036 implements each in its responsible system, and *"attribute
  calculations are centralised and testable"* (SIM-036's AC) is discharged
  by extending this module's one-rule discipline, not by scattering bonuses.

### 3.7 What this ticket deliberately does not build

- **No attribute→system wiring.** Perception keeps `kPerceptionRange`,
  knowledge keeps `kKnowledgeStaleDuration`, movement keeps
  `kDefaultMovementSpeed`; the decision chain keeps its default terms. The
  first-consumer rule: SIM-036 is the ticket whose consumers justify the
  wiring, and it ships the mappings *with* their tests.
- **No modifier arithmetic in the scorer.** SIM-022's terms seam stays as
  shipped; SIM-030 adds no factor, no weight and no scorer change.
- **No events.** Attributes are inert authored data; there is no lifecycle
  to publish (contrast: the action instance's lifecycle events, SIM-027 —
  attributes have none).
- **No runtime state.** No `AttributeState` component, no mutation API, no
  progression path (§3.4, plan §7 Q4).
- **No personality/psychology/condition/relationship content.** Their
  tickets' billing; `CharacterProperties` gains only `attributes`.
- **No editor change.** The definition shape the editor already builds keeps
  compiling; surfacing attributes in the UI is a follow-up.

### 3.8 Guarantees

- **Validation is structural:** no `AttributeSet` instance outside
  [0, 100] per value can exist — not by convention, but by construction
  (private default constructor; two validating/valid-by-construction
  factories). Downstream may trust every value without re-checking.
- **Definition/runtime separation is structural:** attributes are reachable
  only through the definition; `CharacterState` carries no attribute data;
  mutating runtime state cannot touch them because there is nothing to touch.
- **Determinism:** pure data; identical authored values ⇒ identical sets;
  no randomness, no clock, no iteration-order dependence; `constexpr`
  end-to-end.
- **Backward compatibility:** every existing construction site compiles
  unchanged; no shipped system reads attributes, so zero behaviour change —
  pinned by the untouched regression suite.
- **Forward compatibility:** SIM-039 reuses `AttributeSet` for
  `ThreatDefinition` and `findAttributeSet` for threats (EntityId signature,
  §3.5); an eighth attribute later is a one-line enum change with
  compile-time-completeness and automatic test coverage (§3.1).

## 4. Files

### 4.1 Files

| File | Change |
|---|---|
| `include/barricade/world/attribute.hpp` | **New.** `AttributeKind` + `kAllAttributes`/`kAttributeCount` + completeness `static_assert`s; `AttributeValue`, `kMinAttributeValue`/`kMaxAttributeValue`/`kNeutralAttributeValue`; `AttributeSet` (validate-once); `attributeFraction`. Header-only (D8; `events.hpp`/`geometry.hpp`/`ids.hpp` precedent — no `.cpp`, no library CMake change). Full Doxygen `\par` blocks per house style (what/why, the validate-once invariant, the scale, the posture). |
| `include/barricade/world/character.hpp`, `src/world/character.cpp` | `CharacterProperties` gains `attributes` (neutral default); `findAttributeSet` declared + implemented (the `findCharacter` chain + catalog hop); the header's `CharacterProperties` doc amended (no longer "deliberately empty"; SIM-031/032 siblings noted). |
| `tests/test_attributes.cpp` | **New.** Tag `[attribute]`; T1–T9 (§6.1). |
| `tests/CMakeLists.txt` | Register `test_attributes.cpp`. |
| `docs/systems/attributes.md` | **New** system doc: the scale, the validate-once invariant, the access path, the fraction rule, the posture, the boundaries (what lands where: SIM-031/032/033/036/039). |
| `docs/systems/characters.md` | `CharacterProperties` is no longer empty; the SIM-030 obligation line moves to discharged; cross-link to `attributes.md`. |
| `CONTEXT.md` | New **Attributes** glossary section (draft §4.3). |
| `docs/proposals/sim-030-character-attributes.md` | This document. |

Unchanged: `world_state.hpp` (no new member — the catalog and the component
already exist), every other system header, `simulation.cpp`, everything under
`tools/` (the editor compiles untouched — D3's payoff), the seam constants
(`perception.hpp`, `knowledge.hpp`, `movement.hpp`).

### 4.2 New API surface at a glance

| Name | Kind | Role |
|---|---|---|
| `AttributeKind` | enum class | The seven core capabilities + `kCount` sentinel; closed, append-only |
| `kAllAttributes` | `inline constexpr` array | Every kind in declaration order; completeness-asserted |
| `kAttributeCount` | `inline constexpr` | `kCount` as `std::size_t` — the array bound |
| `AttributeValue` | alias | `std::int32_t` — one attribute value on the 0–100 scale |
| `kMinAttributeValue` / `kMaxAttributeValue` / `kNeutralAttributeValue` | `inline constexpr` | 0 / 100 / 50 |
| `AttributeSet` | class | The validate-once value of all seven: `tryCreate`, `neutral`, `get`, defaulted `==`; trivially copyable |
| `attributeFraction` | `constexpr` free function | 0–100 → [0, 1]; the single scale→fraction rule (D6) |
| `CharacterProperties::attributes` | member (amended) | `AttributeSet`, neutral by default — the definition-side home |
| `findAttributeSet` | free function (`character.hpp`) | Fail-safe `EntityId` → `const AttributeSet*` (D7) |

Include hygiene: `attribute.hpp` includes only `<array>`, `<cstddef>`,
`<cstdint>`, `<optional>` — no entt, no ids, no `WorldState` (D8).
`character.hpp` gains nothing new to include (`attribute.hpp` joins its
includes; `WorldState` stays forward-declared). The strict-header gate runs
on both touched headers.

### 4.3 `CONTEXT.md`

New **Attributes** section after **Characters**, matching the existing
format (policy detail owned by the systems docs):

> ### Attributes
>
> **Attribute**:
> An agent's enduring capability on one dimension — bravery, intelligence,
> awareness, strength, agility, stealth, leadership (SIM-030). Authored
> data: part of the character definition, validated to the 0–100 scale,
> never runtime state and never a probability. Capability says what an
> agent *can* do well; personality (SIM-031) says how it tends to behave,
> and physical condition (SIM-032) says how its body currently allows it
> to act.
> _Avoid_: skill, trait, stat, characteristic

(One entry: the glossary defines domain concepts, not C++ types — the
`AttributeSet`/`attributeFraction` spelling lives in the systems doc. SIM-031's
*Personality* entry lands with that ticket, defined against real content —
the same sequencing SIM-017 §4.1 and SIM-024 §4.1 recorded.)

## 5. Resolved questions

**Q1 — Integer or float attribute values?**
Integer (`std::int32_t`). The 0–100 scale is authored ordinal capability:
exact validation (no NaN/epsilon cases), trivial determinism, `constexpr`
factories. The codebase's floats are continuous quantities (`Vec2` metres,
speeds, utility scores); attributes are the coarser authored layer, and the
one place a consumer needs continuity is `attributeFraction` (and the terms
seam, SIM-036). *Flag: the "specification's 0--100 range" refers to the Game
Design Specification v0.2, which is not in the repo — the plan/ticket text is
the authority. If the spec implies fractional attributes, the change is
localised: swap the `AttributeValue` alias; the constants, validation and
`attributeFraction` are unchanged in shape.*

**Q2 — Neutral default, or a mandatory `CharacterDefinition::tryCreate`?**
Neutral default (D3). It keeps `CharacterDefinition` an aggregate, so all
~19 construction sites compile unchanged and unauthored definitions mean
"average" rather than degenerate (all-0) or unconstructable. Validation
stays structural inside `AttributeSet` — a definition-level factory would
validate an already-validated member. SIM-010's revisit is discharged by
this decision, recorded here rather than silent. *Revisit trigger:* when
SIM-031 adds personality content, a definition-level `tryCreate` may become
worthwhile (two members validated together, one place to author); that is
SIM-031's decision with SIM-031's content in hand.

**Q3 — Where does validation live: `AttributeSet`, `CharacterDefinition` or
`AgentCatalog`?**
`AttributeSet` (D2). The catalog is a generic variant store — character-
specific validation there breaks its genericity (SIM-039 adds
`ThreatDefinition` to the same store, and threat attributes would want the
same rule, which is exactly why the rule lives in the shared type).
`CharacterDefinition` is an aggregate over already-validated members
(§3.4). The `RoomDefinition` precedent: validation lives where the invalid
data can exist — here, that is `AttributeSet`'s array.

**Q4 — Seven named fields or an enum-keyed array?**
Array (D5). The validation loop, `neutral()` and the test battery iterate
`kAllAttributes`; an eighth attribute later is a one-line enum change with
automatic coverage (the `static_assert` catches the omission). Seven named
fields would repeat the completeness duty seven times and give every added
attribute seven more places to forget. The enum carries the names — docs,
diagnostics and tests iterate `kAllAttributes` for display.

**Q5 — A new `AttributeId` domain?**
No. `Id<Tag>` exists for issued identities — entities (registry),
definitions (catalog), rooms (blueprint), objectives, actions. Attributes
are not issued and not looked up individually: they are addressed by kind
within a definition. An `AttributeId` would invent an issuance path with
nothing to issue and a lookup with nothing to look up.

**Q6 — `findAttributeSet`: `CharacterId` or `EntityId`?**
`EntityId` (D7), following `findAgent`'s cross-kind precedent: a
`CharacterId` converts implicitly (SIM-001 upcast), and SIM-039's threats
resolve through the same signature — `findAttributeSet(world, threatId)`
works once `ThreatState` exists, with no change to this ticket's contract.
The function resolves only `CharacterState` for now; the `ThreatState` arm
is SIM-039's one-line extension, recorded in §5.1.

**Q7 — Should `attributeFraction` clamp out-of-range inputs?**
No. Values are valid by construction (§3.3), so no `AttributeSet::get`
result can be out of range; clamping would hide authoring bugs and invent a
second scale rule — the duplication AC4 forbids. The precondition is
documented (fail-closed by contract, like the rest of the house's trusted
invariants); `tryCreate` is the gate, and it rejects rather than repairs.

### 5.1 Notes for downstream tickets

- **SIM-031 (personality):** `PersonalityDefinition` lands as a sibling
  member of `CharacterProperties` — data-driven traits, probabilistic/
  evaluative influence, never conflated with attributes (bravery ≠
  leadership ≠ sociability, per the ticket). The definition-level
  `tryCreate` question (Q2) gets its real revisit here.
- **SIM-032 (physical condition):** current bodily state — most naturally a
  runtime component beside `CharacterState` (mutated by action effects),
  independent of the authored `AttributeSet`. This ticket pre-judges nothing;
  SIM-032 decides, and its AC ("condition is independent of attributes") is
  structurally honoured by D1's placement.
- **SIM-033/034 (fear, group fear):** read bravery through
  `findAttributeSet` + `attributeFraction` (or the terms seam, SIM-022
  §3.9's recorded path); bravery modifies fear response and resistance,
  never immunity.
- **SIM-036 (attribute modifiers):** the first consumer and the bulk of the
  wiring. Each attribute influences its intended domain (awareness→
  perception/detection, bravery→risk evaluation, intelligence→planning
  quality, strength→physical feasibility/exertion, agility→movement/evasion,
  stealth→noise/visibility, leadership→social influence), implemented in the
  responsible systems via shared evaluation functions — extending this
  module's one-rule discipline rather than scattering bonuses. The three seam
  constants (`kPerceptionRange`, `kKnowledgeStaleDuration`,
  `kDefaultMovementSpeed`) are replaced here — the seam docs say "SIM-030
  attributes replace", and this is where the replacement lands, with its
  consumers.
- **SIM-037 (psychological modifiers):** fear/relationships/condition enter
  decisions; attributes enter through SIM-036's mappings.
- **SIM-038 (differentiation scenarios):** author explicit `AttributeSet`s
  via `tryCreate` (the battery's per-kind iteration covers any new kind);
  assert on behaviour differences, with SIM-029's diagnostic records as the
  machine-checkable evidence.
- **SIM-039 (threats):** `ThreatDefinition` carries an `AttributeSet`
  (agent-level type, ready); extend `findAttributeSet`'s resolution with the
  `ThreatState` arm — no signature change (Q6).
- **SIM-050 (group cohesion):** reads leadership via the same access path.
- **Editor follow-up:** `sim_session.cpp` already builds the definition
  shape; an attribute inspector panel needs no core change.
- **Open question (plan §7.4, character progression):** if attributes ever
  change mid-scenario, the change is a runtime overlay landing in that
  ticket; the authored set stays the baseline. This proposal neither closes
  nor forecloses it.

## 6. Verification

### 6.1 New tests — `tests/test_attributes.cpp`, tag `[attribute]`

Fixture: most cases need no world — the module is pure data. The
`findAttributeSet` battery uses the `test_characters.cpp` fixture pattern (a
world with one registered room, a catalog definition, a spawned character).
~9 cases:

| # | Case | Pins |
|---|---|---|
| T1 | **Completeness.** `kAllAttributes` holds exactly the seven kinds in declaration order (runtime index check over `kAllAttributes`; the `static_assert` is the compile-time half); every kind's index is distinct and `< kAttributeCount`. | AC1, D5 |
| T2 | **Round-trip.** `tryCreate` with a distinct value per kind; `get(kind)` returns each; `operator==` distinguishes sets differing in one value. | AC1 |
| T3 | **Validation boundaries, per kind.** Iterating `kAllAttributes` (the battery auto-extends with any added kind): 0 and 100 accepted for every kind; −1 and 101 rejected (`nullopt`) for every kind. | AC3, D2 |
| T4 | **No partial construction.** A set with one bad entry rejects whole; a fully valid set constructs; `tryCreate(neutral values)` equals `neutral()`. | AC3, D2 |
| T5 | **The fraction rule.** `attributeFraction`: 0→0.0f, 50→0.5f, 100→1.0f; monotone non-decreasing across the whole valid domain; always within [0, 1]. (The posture pin: a unit conversion, nothing more.) | AC "relative capabilities", D6 |
| T6 | **Access chain.** `findAttributeSet` resolves a live character to its definition's set (equal to the authored values); null for invalid, stale, foreign and garbage tokens, and for a live non-character entity — the `findCharacter` query battery, mirrored. | AC4, D7 |
| T7 | **Definition/runtime separation.** Two characters spawned from one definition resolve to equal sets; the set is the catalog's value (querying twice returns the same pointer/value — no per-instance copy exists). | AC "separate from runtime state", D1 |
| T8 | **Neutral default / backward compatibility.** `neutral()` is all-50 and valid; `CharacterProperties{}` carries neutral attributes; `CharacterDefinition{name, {}}` round-trips through `AgentCatalog` with neutral attributes — the unauthored path the ~19 existing sites use. | D3 |
| T9 | **Triviality and determinism.** `static_assert`s: trivially copyable, `constexpr`-constructible (`static_assert` on `neutral()` equality and on a `tryCreate`-in-range result); two identically authored sets compare equal. | D4, D5, §3.8 |

### 6.2 Regression

- Full suite green before and after. Baseline at proposal time:
  **417 test cases / 261,128 assertions** (measured on the current tree);
  the new file adds ~9.
- **Zero call-site changes:** all ~19 `CharacterDefinition` construction
  sites (17 test files + `tools/blueprint_editor/src/sim_session.cpp`)
  compile untouched — the neutral default (D3) is the compatibility proof,
  and the `[editor]` suite re-running unchanged confirms it.
- `test_characters.cpp` (`[character]`) green untouched — the definition
  shape is additive; no spawn/query behaviour changes.
- **No shipped system reads attributes** (first-consumer rule): the whole
  existing suite passing unchanged *is* the proof that no behaviour moved —
  perception, knowledge, movement, the decision chain and the loop are not
  touched.

### 6.3 Commands

```bash
cmake --build build --target barricade_tests -j"$(nproc)"
./build/tests/barricade_tests "[attribute]"     # the new file
./build/tests/barricade_tests                   # full suite
ctest --test-dir build --output-on-failure
cmake --preset asan && cmake --build build/asan --target barricade_tests -j"$(nproc)"
./build/asan/tests/barricade_tests              # sanitizer sweep
```

Plus the strict-header gate on the two touched headers (`attribute.hpp`
self-contained — the D8 dependency-free include set is the gate's subject;
`character.hpp` self-contained), and, with `BARRICADE_BUILD_TOOLS=ON`, the
`[editor]` suite re-run to confirm the untouched-call-site claim.

Docs land with the implementation: `docs/systems/attributes.md` (new),
`docs/systems/characters.md` (amended), `CONTEXT.md` (glossary entry, §4.3
draft).