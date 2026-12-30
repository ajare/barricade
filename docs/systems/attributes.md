# Attributes

SIM-030 (M3 — Character attributes and psychology) establishes the
enduring-capability layer of an agent: the seven core attributes, their
validated 0–100 scale, and the centralised access the rest of the milestone
reads through. The design proposal is
[sim-030-character-attributes.md](../proposals/sim-030-character-attributes.md).
See [CONTEXT.md](../../CONTEXT.md) for the Attribute term.

## The idea

An **attribute** is what an agent *can* do well, authored once per character
type as immutable data. Seven of them ship: bravery, intelligence,
awareness, strength, agility, stealth and leadership. Each is a value on the
specification's 0–100 scale — a **relative capability, not a direct
probability** — and the set is **validate-once**: no instance outside the
range can exist, so every consumer downstream trusts it without
re-validating.

The module (`attribute.hpp`) is pure data — no `WorldState`, no entt, no
behaviour — so it is reusable by every agent kind (characters now, threats
from SIM-039) and by tooling. SIM-033 is the first consumer: bravery
modulates the fear channel (accumulation damping and recovery acceleration,
read as a fraction through `attributeFraction`, fail-closed). SIM-034 adds
group reassurance (a brave source calms nearby characters' fear). SIM-036
ships the remaining attribute→system mappings — each in its responsible
system, through one resolution path and one scale rule
([attribute-modifiers.md](attribute-modifiers.md)). This ticket ships the
data, the access path and the one scale rule.

## The seven attributes: a closed vocabulary

`AttributeKind` is a closed, append-only enum with the
[objectives](objectives.md)/[actions](actions.md) completeness discipline:
a `kCount` sentinel, `kAllAttributes` listing every kind in declaration
order, and `static_assert`s catching any omission at compile time. Adding
an eighth attribute later is a one-line enum change — the validation loop,
`neutral()` and the test battery all iterate `kAllAttributes`, so coverage
follows automatically.

| Kind | Read by (SIM-036 shipped the second column; [attribute-modifiers.md](attribute-modifiers.md) owns the detail) |
|---|---|
| `kBravery` | SIM-033 (shipped): damps fear accumulation (never immunity) and accelerates recovery; SIM-034 (shipped): group reassurance; SIM-036 (shipped): strengthens the risk pull in decision scoring |
| `kIntelligence` | SIM-036 (shipped): search reach — shrink-only plan bounds, *not* specialised skill success |
| `kAwareness` | SIM-036 (shipped): widens the detection range (the knowledge-staleness seam is deferred — SIM-036 proposal D10) |
| `kStrength` | SIM-036 (shipped): exertion scaling at the condition mutation path — feasibility follows indirectly through the unchanged gate |
| `kAgility` | SIM-036 (shipped): movement speed; SIM-045 (shipped): the search contest's defender term — evasion's hook spent (the dodge-roll shape was ruled out, Q4-A) |
| `kStealth` | SIM-036 (shipped): shrinks the detection range; the noise half waits for a noise model |
| `kLeadership` | SIM-036 (shipped): strengthens the benefit raw of social goal types (today `kFollow`). SIM-035 shipped the relationship data model; SIM-050 (group cohesion) remains a candidate |

There is deliberately **no `AttributeId` domain**: attributes are not
issued and not looked up individually — they are addressed by kind within a
definition (`Id<Tag>` exists for issued identities: entities, definitions,
rooms, objectives, actions).

## The scale: 0–100, validated once

```cpp
using AttributeValue = std::int32_t;
inline constexpr AttributeValue kMinAttributeValue = 0;
inline constexpr AttributeValue kMaxAttributeValue = 100;   // the spec's range
inline constexpr AttributeValue kNeutralAttributeValue = 50; // "average"
```

The scale is an integer ordinal: exact validation (no NaN/epsilon cases),
trivial determinism, `constexpr` factories. The codebase's floats are
continuous quantities (`Vec2` metres, speeds, utility scores); attributes
are the coarser authored layer, and continuous math happens at the consumer
seam — via `attributeFraction` or the scoring terms (SIM-036).

`AttributeSet` holds one value per kind (`std::array` indexed by
`AttributeKind` — not seven named fields) and is **validate-once**, the
[rooms](rooms.md) `RoomDefinition` posture applied to attributes:

| Construction | Rule |
|---|---|
| `AttributeSet::tryCreate(values)` | Rejects any value outside [0, 100] with `std::nullopt` — all-or-nothing; one bad value rejects the whole set. Out-of-range input is rejected, never repaired: clamping would hide authoring bugs and invent a second scale rule. |
| `AttributeSet::neutral()` | All-50, valid by construction — the default for unauthored definitions. |
| default constructor | **Private.** Only the two paths above construct sets. |

So every `AttributeSet` instance in existence holds seven in-range values;
the invariant is structural, not a convention. The default is the neutral
midpoint rather than all-0 or "unconstructable" because unauthored
definitions must mean something: *average across the board* (see below).

## The definition-side home: `CharacterProperties`

Attributes fill SIM-010's placeholder — the named home this ticket was
reserved for:

```cpp
struct CharacterProperties {
  AttributeSet attributes = AttributeSet::neutral();                     // SIM-030
  PersonalityDefinition personality = PersonalityDefinition::neutral(); // SIM-031
};
```

- **Definition-side data.** `CharacterProperties` lives in
  `CharacterDefinition`, which lives in the `AgentCatalog`; runtime state
  references the definition by `AgentDefinitionId` and never copies
  attribute data. The [characters](characters.md) definition/runtime split
  is inherited structurally — there is no runtime attribute state to
  drift, and no API mutates the authored set. Whether attributes ever
  change during a scenario (the plan's open question on character
  progression) stays open; the authored set is the baseline and a
  progression ticket would add a runtime overlay.
- **Backward compatibility.** The neutral member default keeps `CharacterDefinition`
  an aggregate: every construction site predating SIM-030
  (`CharacterDefinition{name, CharacterProperties{}}`, `{"Guard", {}}`)
  compiles unchanged and means "an average character". SIM-010's deferred
  `tryCreate` question is discharged by this placement: the definition's
  only fallible content is validate-once itself, so a definition-level
  validation factory would be ceremony. SIM-031 exercised that revisit and
  declined the factory again — both members are validate-once and no
  cross-member invariant is justified — so the revisit is closed
  ([SIM-031 proposal](../proposals/sim-031-personality-definitions.md) §5 Q4).
- **Separation from the other M3 content is structural.**
  `CharacterProperties` gains exactly one member per content type, when
  its ticket lands: personality (SIM-031) landed as a sibling member
  ([personality.md](personality.md));
  physical condition (SIM-032) is *current* bodily state and **did** land
  as runtime state beside `CharacterState`, not here
  ([physical-condition.md](physical-condition.md)); psychology (SIM-033) is
  runtime state; skills have no ticket and are deliberately absent.

## Access: `findAttributeSet`

The single resolution path (SIM-030's centralised access), in
`character.hpp` next to `findCharacter`/`findAgent`:

```cpp
const AttributeSet *findAttributeSet(const WorldState &world,
                                     EntityId id) noexcept;
```

Resolution chain: token validity → live entity → `CharacterState` →
catalog definition → `properties.attributes`. Null at any step — invalid,
stale, foreign or garbage tokens, dead entities, live entities without a
`CharacterState` — the `findCharacter`/`findAgent` safety posture (never
throws, never UB). Consumers (SIM-033's fear, SIM-036's modifiers) go
through here instead of re-deriving the component → catalog → definition
chain at every call site.

The parameter is `EntityId` per the `findAgent` precedent: a `CharacterId`
converts implicitly, and SIM-039's threats resolve through the same
signature once `ThreatState` exists — no signature change. Only
`CharacterState` resolves for now.

SIM-036 adds the fraction twin on top of this path —
`attributeFractionsOf(world, id) -> std::array<float, kAttributeCount>`
(`character.hpp`): `findAttributeSet` + `attributeFraction` per kind,
fail-closed to the all-`0.5f` neutral set. Every attribute consumer reads
through it; no site re-derives the chain.

## The evaluation helper: `attributeFraction`

```cpp
constexpr float attributeFraction(AttributeValue value) noexcept;
// 0 → 0.0, 50 → 0.5, 100 → 1.0, linear and total over the domain.
```

The ticket's "evaluation helpers", kept to the one rule this ticket can own
without a consumer: **the scale→fraction conversion**, and nothing else.
Precondition: a valid value — any `AttributeSet::get` result. Out-of-range
inputs cannot come from a set; the helper neither clamps nor rejects (a
silent repair would be a second scale rule).

SIM-036 adds the consumer-side twin, `attributeFractionNormalised`
(`attribute.hpp`): the six public modifier functions take fractions as
values, so a hand-supplied non-finite fraction fails closed to the neutral
(a NaN perception range would fail the detection gate *open*) and a finite
out-of-range one clamps to the bound. Valid inputs never reach those
branches.

## The attribute posture — what this is not

Values are **relative capabilities, not direct probabilities** (the
ticket's third detail), honouring the posture SIM-022 recorded:

- `attributeFraction` converts units; **nothing reads a fraction as a
  likelihood**. No expectation arithmetic, no `1 - x` anywhere.
- It is **not a bonus and not universal**: SIM-036's AC — *no attribute
  becomes a universal performance bonus* — is protected structurally: each
  attribute feeds exactly one arithmetic site in its responsible system,
  there is no shared multiplier, and the suite pins the domain isolation
  per attribute ([attribute-modifiers.md](attribute-modifiers.md)).
- The **domain mappings live in the responsible systems**, not here: this
  module ships conversions and data; SIM-036 implements each mapping where
  its calculation's semantics live (the scorer for factor raws, perception
  for the detection range, movement for the budget, the planner for the
  bounds, physical condition for exertion). Two of the three named-constant
  seams (`kPerceptionRange`, `kDefaultMovementSpeed`) shipped as the
  neutral anchors of attribute-scaled functions; the third
  (`kKnowledgeStaleDuration`) is deferred with a record (SIM-036 proposal
  D10).
- No events, no turn wiring, no scheduler tasks: attributes are inert
  authored data with no lifecycle.

## Determinism

Pure data: no randomness, no clock, no hidden state, no iteration-order
dependence. Identical authored values produce equal sets (`operator==` is
value comparison); every operation is `constexpr`-able, so authored sets
can be compile-time constants where it matters. The catalog hop in
`findAttributeSet` inherits the catalog's ordered-map determinism
([characters](characters.md)).

## Boundaries

- **No attribute→system effects here** — the mappings live in the
  responsible systems ([attribute-modifiers.md](attribute-modifiers.md));
  this module ships data, the one scale rule and the normaliser.
- **No runtime attribute state** — no mutation API, no progression path
  (the plan's open question stays open; a runtime overlay would land
  there).
- **No psychology, condition or relationship content** — their tickets'
  billing; personality (SIM-031) is a sibling member of
  `CharacterProperties` ([personality.md](personality.md)), not this
  module's.
- **No definition serialisation** — the codebase has none; attribute data
  rides whatever definition-loading path exists when one is needed.
- **No editor change** — the definition shape the editor builds keeps
  compiling; surfacing attributes in the UI is a follow-up needing no core
  change.

## References

- Proposal:
  [sim-030-character-attributes.md](../proposals/sim-030-character-attributes.md)
- Ticket: [#30 — SIM-030](https://github.com/ajare/barricade/issues/30)
- Code: `include/barricade/world/attribute.hpp`,
  `include/barricade/world/character.hpp`, `src/world/character.cpp`
- Tests: `tests/test_attributes.cpp` (tag `[attribute]`)
- Related: [personality.md](personality.md) (SIM-031's tendency layer and
  the sibling `CharacterProperties` member),
  [attribute-modifiers.md](attribute-modifiers.md) (SIM-036's mappings —
  the consumers of this layer)
- Precedents: [characters.md](characters.md) (the definition/runtime split
  and the catalog), [rooms.md](rooms.md) (validate-once definitions),
  [objectives.md](objectives.md) (the attribute posture, SIM-022 §3.9)