# Implementation Proposal — SIM-035: Implement relationships and trust

| | |
|---|---|
| **Ticket** | [#35 — SIM-035](https://github.com/ajare/barricade/issues/35) |
| **Milestone** | M3 — Character attributes and psychology |
| **Status** | Implemented. |
| **Depends on** | SIM-010 (#10, character runtime state) ✅, SIM-031 (#31, committed `28bba67`, personality definitions) ✅ — the ticket's whole blocked-by list, both satisfied. |
| **Blocks** | SIM-037 (#37, psychological decision modifiers), SIM-049 (#49, cooperation) and SIM-050 (#50, group cohesion) list this ticket as a direct dependency. The M3 exit criterion "relationships and trust are represented" is this ticket's to satisfy. |

## 0. At a glance

The whole ticket in five lines:

1. **One new module** — `relationship.hpp/.cpp`, the single home of all relationship logic (the SIM-032/033 single-home ruling, one step wider: the first M3 content type that is **not one agent's own state** but state *between* agents), plus one new component and one new event.
2. **One value** — `Relationship`: five independent validate-once dimensions (**friendship, trust, loyalty, hostility, dependency**), each an unsigned 0–100 magnitude, neutral all-zero. Hostility is its own axis, never the negative of friendship — the ticket's "separate dimensions" and "dimensions are independent", made structural.
3. **One storage shape** — `RelationshipMap`: a per-agent component attached at spawn (empty), a map of *target → what this agent feels*. **Asymmetry is structural**: A's feeling toward B lives in A's map and B's in B's — two independent stores that never share data. Entries are lazy; an absent pair *is* neutral.
4. **One write path, one event-driven surface, no producers** — `applyRelationshipDelta` is the only writes (validate-first, clamped, `RelationshipChanged` event-only-on-change); `installRelationships` ships the `EntityDestroyed` cleanup handler (the knowledge proposal D1 precedent — registry integrity, not gameplay). No automatic producers and **no new canonical system** (nine stays nine): the SIM-033 producer posture — the channel ships with scenario authors and tests as drivers; the automatic ones land where they belong (SIM-044's attacks, SIM-049's cooperation). Q1 records the one real interpretation call.
5. **Queryable, never coupled** — `findRelationshipMap`/`findRelationship` are const queries over `WorldState&`; no planner, executor, decision or generation surface reads relationships. SIM-037 consumes them through the `EvaluationContext` seam it owns; SIM-049/050 through the queries directly. The AC "queried without coupling to AI implementation" holds structurally — there is no code path to couple.

Everything lands in a **new module** (`relationship.hpp/.cpp`). Shipped files get a bounded edit set: the spawn attach, the event catalog, the install call, two doc billing corrections, the glossary.

## 1. Scope

The ticket's purpose, verbatim:

> Represent directed social relationships between individual characters.

Its implementation details, verbatim:

> - Implement `Relationship` and `RelationshipMap`.
> - Support friendship, trust, loyalty, hostility and dependency as separate dimensions.
> - Allow A's relationship toward B to differ from B's relationship toward A.
> - Define event-driven or system-driven relationship changes.
> - Provide queries for later social and cooperation systems.

Acceptance criteria, verbatim:

> - Relationships are individual and potentially asymmetric.
> - Relationship dimensions are independent.
> - Relationships can change through simulation events.
> - Relationship data can be queried without coupling to AI implementation.

### 1.1 Terminology used in this proposal

- **Relationship** — one agent's directed social state toward another agent: five independent dimension values (§3.2). The ticket's subject. Lives in the new relationship module (§3.1).
- **RelationshipMap** — the per-agent component: the map of *target → Relationship* one agent holds (§3.3). The ticket names it; "outgoing" is the direction it stores.
- **Dimensions** — the five axes: friendship, trust, loyalty, hostility, dependency (§3.2). A closed, append-only vocabulary with the house completeness discipline.
- **Directed / asymmetric** — A's relationship toward B is A's own state and can differ from B's toward A (§3.3). The storage layout makes asymmetry the default, not a special case.
- **The write path** — `applyRelationshipDelta`: the only writes, clamped, `RelationshipChanged`-only-on-change (§3.4).
- **Neutral** — the all-zero Relationship: "no particular feeling toward this agent"; an absent pair *is* neutral (§3.2/§3.3).
- **Producers** — the code paths that move relationship values automatically. None ship here; the drivers are scenario authors and tests (the SIM-033 producer posture; §3.7, Q1).
- **The cleanup handler** — `installRelationships`' `EntityDestroyed` subscriber: registry integrity, not gameplay (§3.6).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `Relationship` and `RelationshipMap` | §3.2/§3.3 — the validate-once five-dimension value and the per-agent map component |
| Support friendship, trust, loyalty, hostility and dependency as separate dimensions | §3.2 — five enum dimensions, each an independent 0–100 axis; hostility is its own axis, not the negative of friendship |
| Allow A's relationship toward B to differ from B's relationship toward A | §3.3 — per-agent storage: two independent maps; asymmetry is structural, pinned by test T7 |
| Define event-driven or system-driven relationship changes | §3.4/§3.6/§3.7 — the write path announces every change (`RelationshipChanged`); the shipped event-driven surface is the cleanup handler; the system-driven alternative and the automatic producers are change-map entries (§3.9). Q1 records the reading and flags it for review |
| Provide queries for later social and cooperation systems | §3.5 — `findRelationshipMap`/`findRelationship`, const queries over `WorldState&`; the iteration surface group scans (SIM-050) need |
| AC: relationships are individual and potentially asymmetric | §3.3 + test T7 |
| AC: relationship dimensions are independent | §3.2 + test T8 |
| AC: relationships can change through simulation events | §3.4/§3.6 + tests T6/T10/T13 (Q1) |
| AC: relationship data can be queried without coupling to AI implementation | §3.5/§3.7 + tests T9/T12 |

### 1.3 Decisions on record (inherited rulings that bind this design)

1. **Validate-once values** (the SIM-030/031/032/033 lineage): the only construction paths are `tryCreate` (all-or-nothing) and a neutral factory; the default constructor is private; every instance holds an in-range state and consumers trust the invariant without re-validating.
2. **Closed, append-only vocabularies carry the completeness discipline** (`AttributeKind`/`PersonalityTraitKind`/`PhysicalDimension`/`PsychologyDimension`): a `kCount` sentinel, a `kAll…` array in declaration order, and `static_assert`s catching any omission at compile time. A sixth dimension is a one-line enum change with automatic table and test coverage.
3. **Runtime state attaches at spawn beside `CharacterState`, always present, never detached** (the `MovementState`/`Senses`/`KnowledgeBase`/`PhysicalCondition`/`PsychologyState` family); definitions and runtime state never mix (SIM-010). `personality.md` already promises the shape: "relationships (SIM-035) are **directed runtime state between agents**".
4. **One write path per state category, event-only-on-change** (SIM-032 D6/D8, SIM-033 D4): the mutation path is the only write surface; its event is cause-agnostic on the bus; a clamped boundary no-op applies, returns `kOk`, publishes nothing.
5. **Fail-closed queries** (the `findCharacter`/`findAgent`/`findPsychologyState` posture): never throws, never UB; null at every step — invalid, stale, foreign or garbage tokens, dead entities, wrong-kind entities, absent data.
6. **`EntityId`-typed parameters** (the `findAgent` precedent): a `CharacterId` converts implicitly (SIM-001 upcast), and future agent kinds resolve through the same signature — no signature change when SIM-039's threats arrive.
7. **Registry integrity via bus handlers** (knowledge proposal D1): an `EntityDestroyed` subscriber drops references to destroyed tokens; installed once per world, before the first resolve (the bus has no unsubscribe API).
8. **First-consumer rule** (SIM-017, SIM-021 D7, SIM-033 Q1): no wiring ahead of consumers — a channel ships with scenario authors and tests as its drivers when the automatic producers' owning tickets have not landed.
9. **No speculative machinery** (SIM-032 D11, SIM-033's producer question): no rule without a consumer; the change map records where a future rule lands instead of pre-building it.
10. **Determinism**: ascending-token walks, integer state where the lineage allows, same setup + same operation journal ⇒ identical state and event stream (the SIM-012/016/033 lineage).
11. **No runtime asserts in `src/`/`include/`** — fail-closed resolution, skip-on-null, `static_assert` over authored tables.
12. **The glossary's vocabulary**: agent, character, attribute, personality, psychology, runtime state — new terms land in `CONTEXT.md` at implementation (the SIM-032 §4.3 precedent).

### 1.4 Decisions proposed (flagged for review)

| # | Decision | Detail |
|---|---|---|
| D1 | A new module — `relationship.hpp/.cpp`, the single home | All relationship logic lives here and nowhere else; no planner, executor, scorer, manager or decision surface reads relationships (§3.1). Not a psychology section: relationships are social state between agents, not one agent's emotional state (`psychology.md`'s distinctness section says so) |
| D2 | `Relationship`: five independent dimensions, unsigned 0–100, validate-once | `RelationshipDimension { kFriendship, kTrust, kLoyalty, kHostility, kDependency, kCount }` with the completeness discipline; `RelationshipValue = std::int32_t`; `tryCreate`/`neutral()`/`withDelta` in the `PsychologyState` shape. Hostility is its own axis — the ticket's "separate dimensions" (§3.2). Signed scales are reserved for personality's bipolar tendencies (SIM-031 D3); a single affinity axis would contradict independence (Q2) |
| D3 | `RelationshipMap`: the per-agent component, outgoing direction, attached at spawn | `std::map<EntityId, Relationship> outgoing` — one slot per target agent, ordered for deterministic iteration (the `KnowledgeBase::known` rationale). A's map and B's map are separate stores: asymmetry is structural. Rejected alternatives: a world-owned manager (no id issuance; the manager pattern is for holdings with lifecycle rules; breaks the spawn-attach family rule) and dense pre-population (O(n²), lifecycle coupling, no consumer) (§3.3) |
| D4 | Lazy entries; absence *is* neutral | An entry is created by the first delta write to that pair; `findRelationship` answers null for an absent pair. Neutral is all-zero — "no particular feeling toward this agent"; authored starting bonds are scenario authors' business via the write path (the SIM-032 posture) (Q3) |
| D5 | One write path — `applyRelationshipDelta` | Validate-first (both endpoints live characters — the kind guard; self-relationship rejected), clamp through `Relationship::withDelta`, write atomically, create the entry lazily. Publishes `RelationshipChanged{holder, target, dimension, before, after}` only when the value actually moved (D4's event semantics, inherited ruling 4). No second write surface (§3.4) |
| D6 | Queries: `findRelationshipMap` + `findRelationship`, fail-closed | The `findPsychologyState` shape for the component; the pair query re-validates target liveness (`EntityRegistry::valid`) so a stale token is inert even where the cleanup handler was never installed (knowledge's double-safety posture). No fraction-style resolver ships — SIM-037 is its first consumer and owns its shape (Q6) (§3.5) |
| D7 | `installRelationships` — the `EntityDestroyed` cleanup handler | Erases the destroyed token from every holder's map (the `knowledgeHolders` shape, sorted); registry integrity, not gameplay; once-per-world-before-first-resolve precondition; called from `sim_session.cpp` beside `installKnowledge`. The shipped, testable **event-driven** map mutation — and the pattern future producers follow from bus handlers (§3.6) |
| D8 | No automatic producers; no new canonical system | Nothing in the simulation moves a relationship on its own today; the drivers are scenario authors and tests (the SIM-033 Q1 posture). A dynamics system (drift toward neutral, shared-experience accumulation) would need a rule the ticket does not specify and a consumer that does not exist yet; when one lands it registers as the tenth system with the SIM-034 snapshot discipline. Nine systems stay nine; `simulation.hpp/.cpp` and the editor's system panel are untouched (§3.7, Q1) |
| D9 | Personality and attributes are not read | There is no dynamics to modulate, so sociability and leadership have nothing to attach to; the layer-independence ruling extends (no layer derives from another). The `personality.md`/`attributes.md` billing lines that name SIM-035 are corrected to the consumers that actually read them (Q4) |

### 1.5 Out of scope

1. **Decision wiring** — SIM-037 owns the `EvaluationContext` relationship fields and the diagnostics recording; no scorer, selection, planner or generation surface reads relationships here (the first-consumer rule).
2. **Automatic producers** — SIM-044 (hostility at the attack resolution point), SIM-049 (cooperation → trust/friendship); scenario authors and tests drive the channel today (Q1).
3. **Relationship dynamics** — no per-turn system ships (no rule to implement, no consumer; D8). The drift/shared-experience question is a future ruling with a rule specified.
4. **Cohesion** — SIM-050 computes the group-level value from relationships; this ticket ships the individual-level data it computes from.
5. **Leadership/sociability modulation** — neither is read (D9); the billing lines are corrected, not consumed.
6. **Threat relationships** — characters only (Q5); SIM-039 widens if authored, without a signature change (the `EntityId` posture).
7. **Authored starting relationships** — scenario authors call `applyRelationshipDelta` after spawn (the SIM-032 "no authored starting condition" posture).
8. **Relationship ids** — pairs are addressed by `(holder, target)`; the "no trait-level Id domain" reasoning applies (relationships are not issued and not looked up individually).
9. **Editor display** — `sim_session.cpp` gets the install call; a relationships panel in the blueprint editor is a later nicety no ticket asks for.
10. **Randomised drift** — every rule here is deterministic; no `RandomService` contact (SIM-033's posture).

## 2. Ground rules inherited

- Determinism: integer state throughout (this module has no floats), no RNG, fixed iteration order — same setup + same journal ⇒ identical state and event stream (the SIM-012/016 lineage).
- Fail-closed everywhere: unresolvable component or endpoint ⇒ null/reject, never a throw, never an invented value.
- The glossary's vocabulary: **agent**, **character**, **runtime state** — and the new **relationship** once `CONTEXT.md` lands it (§4.3); never "affinity", "reputation", "bond", "rapport" (no concept authors them today).

## 3. Design

### 3.1 Module placement — a new module, the single home (D1)

`relationship.hpp/.cpp` — the SIM-032 (`physical_condition.hpp/.cpp`) and SIM-033 (`psychology.hpp/.cpp`) shape: one module owns all logic for its content type, and the rest of the engine contains none of it.

- **Header-side**: the dimension enum and its completeness asserts, the bounds, the `Relationship` value (validate-once, all `constexpr`), the `RelationshipMap` component struct, the operation and query declarations. The SIM-030 build lesson applies: every class stays a literal type where the defaulted `operator==` requires it.
- **Source-side**: the world operations (write path, queries), the cleanup handler, the holder-iteration helper (the `knowledgeHolders` shape — a sorted `view<RelationshipMap>` walk).
- **Why not a psychology section**: relationships are not one agent's emotional state — they are state *between* agents, and `psychology.md`'s distinctness section ("Distinct from leadership and relationships") already rules them a separate thing. A separate module also keeps the `psychology.hpp` header from growing a second ownership story.
- **Why not `character.hpp`**: that module owns one agent's definition/runtime-state root; a relationship spans two agents. The component attaches at spawn like the rest of the family, but the logic does not belong to the character module.
- **Dependencies**: `core` (ids, status) and a forward-declared `WorldState` only — the same one-way direction as psychology/condition. Nothing imports relationships except the future consumers (SIM-037/049/050) and the test battery.

### 3.2 `Relationship` — the value and its dimensions (D2)

A validate-once value class in the SIM-030/031/032/033 lineage — the `PsychologyState` shape, five axes instead of one:

```cpp
using RelationshipValue = std::int32_t;              // 0…100
inline constexpr RelationshipValue kMinRelationshipValue = 0;
inline constexpr RelationshipValue kMaxRelationshipValue = 100;

enum class RelationshipDimension : std::uint8_t {
  kFriendship, kTrust, kLoyalty, kHostility, kDependency, kCount};
inline constexpr RelationshipDimension kAllRelationshipDimensions[] = {
    kFriendship, kTrust, kLoyalty, kHostility, kDependency};
inline constexpr std::size_t kRelationshipDimensionCount =
    static_cast<std::size_t>(RelationshipDimension::kCount);
// + size and order static_asserts (the PsychologyDimension pattern)

class Relationship {
public:
  static constexpr std::optional<Relationship>
  tryCreate(RelationshipValue friendship, RelationshipValue trust,
            RelationshipValue loyalty, RelationshipValue hostility,
            RelationshipValue dependency) noexcept;   // all-or-nothing
  static constexpr Relationship neutral() noexcept;   // all-zero
  constexpr RelationshipValue get(RelationshipDimension) const noexcept;
  /// The clamped value rule: a delta over the cap lands at 100, under the
  /// floor at 0. Pure — writes nothing, emits nothing. Overflow-safe (the
  /// comparison is against the distance to the bound, PsychologyState's shape).
  constexpr Relationship withDelta(RelationshipDimension, RelationshipValue delta) const noexcept;
  friend constexpr bool operator==(Relationship, Relationship) = default;
private:
  std::array<RelationshipValue, kRelationshipDimensionCount> values_{};
  constexpr Relationship() = default;  // constexpr: the SIM-030 lesson
};
```

The five dimensions, what each is for:

| Dimension | Reading | Named future consumer |
|---|---|---|
| `kFriendship` | Positive attachment: the pull toward the other's company | SIM-049 cooperation evaluation |
| `kTrust` | Reliance: the expectation that the other acts predictably and safely | SIM-044/045 attacks and detection; SIM-050 cohesion |
| `kLoyalty` | Commitment: standing by the other through difficulty | SIM-050 cohesion |
| `kHostility` | Antagonism: ill will toward the other — **its own axis**, never the negative of friendship | SIM-044 attacks; SIM-050 "recent conflicts" |
| `kDependency` | Need: how much the agent relies on the other (support, protection, resources) | SIM-049 helping-injured cases |

Design notes:

- **Unsigned 0–100 magnitudes** (Q2): each dimension is a magnitude of one feeling — 0 none, 100 maximal — the same reading as `PsychologyValue`/`ConditionValue`. Signedness is reserved for personality's bipolar *tendencies* (SIM-031 D3: "neither pole is better"); no dimension here has a meaningful "zero direction" the way a tendency does. The ticket's "separate dimensions" + "dimensions are independent" is also why a single signed affinity axis is rejected: hostility as the negative of friendship would couple two axes the ticket separates.
- **`tryCreate` is all-or-nothing**: any out-of-range dimension yields `nullopt`, the whole state is rejected together (the `AttributeSet`/`PersonalityDefinition` battery). Out-of-range input is rejected, never repaired — clamping is a runtime-drift rule (`withDelta`), a different operation with different semantics (SIM-033's posture).
- **`neutral()` is the all-zero state**: "no particular feeling toward this agent" — the `PersonalityDefinition::neutral()` analogue ("no leaning"), not the `calm()`/`healthy()` flavour names (those describe a pole of one axis; neutral here describes the absence of all five).
- **`withDelta` clamps, never rejects**: overflow-safe at the `int32` extremes (the `PsychologyState::withDelta` shape, pinned by test), pure, and the one clamping definition the write path routes through.
- **Completeness discipline**: `kCount` sentinel, `kAllRelationshipDimensions` in declaration order, the `static_assert`; a sixth dimension (e.g. a future "respect") is a one-line enum change — the validation loop and the test battery iterate the array sized by `kRelationshipDimensionCount`, so coverage follows automatically.
- **No tuning constants ship**: there is no rule to tune — no drift, no recovery, no modulation (D8). When a dynamics rule lands, its constants land with it, flagged as placeholders (the SIM-032 Q3/SIM-033 Q4/SIM-034 Q3 precedent).

### 3.3 `RelationshipMap` — storage, laziness, asymmetry (D3, D4)

```cpp
/// One agent's outgoing relationships: an entt component attached at
/// spawn, always present, never detached (the KnowledgeBase family).
struct RelationshipMap {
  std::map<EntityId, Relationship> outgoing;  // target → what THIS agent feels
};
```

- **Per-agent, outgoing direction.** "A's relationship toward B" is `A.map[B]` — A's own state, in A's own component. This is what `personality.md:23` already promises ("directed runtime state between agents") made concrete.
- **Asymmetry is structural** (the AC "individual and potentially asymmetric"): B's feeling toward A lives in B's map; nothing synchronises the two because nothing is shared. A writes to its own map only — the write path never touches the target's map, so no operation can accidentally make a relationship mutual.
- **`std::map`, ordered by `EntityId`** — the `KnowledgeBase::known` rationale verbatim: deterministic iteration, never entt's create/destroy-dependent order.
- **Lazy entries** (D4, Q3): an entry exists from the first delta write to that pair onward; an absent pair *is* the neutral all-zero Relationship, so queries can treat "no entry" and "neutral" as one state without storing millions of zeros. Dense pre-population at spawn was rejected: O(n²) storage per group, a lifecycle obligation to insert entries for every future spawn and erase on every destroy, and no consumer that needs a dense map today (SIM-050's cohesion scan iterates holders and treats absence as neutral — the same fact the query layer provides).
- **Runtime state, never authored data**: `RelationshipMap` is not a member of `CharacterProperties`/`CharacterDefinition` — two characters spawned from one definition share nothing social; the SIM-010 definition/runtime split is inherited structurally.
- **Attached at spawn, empty**: `spawnCharacter` emplaces the default-empty component beside `PhysicalCondition`/`PsychologyState` (one emplace + the doc-comment sentence); always present, never detached. Because the family rule holds, the cleanup handler's scan and the queries can assume the component on every live character (the SIM-039 threat posture: a future kind that lacks it fails closed).

### 3.4 The write path — `applyRelationshipDelta` (D5)

The single mutation path, the `applyPsychologyDelta` transposed to a pair:

```cpp
Status applyRelationshipDelta(WorldState &world, EntityId from, EntityId to,
                              RelationshipDimension dimension,
                              RelationshipValue delta);
```

- **Validate-first** (all checks are reads; nothing mutates until every check passes — the `applyPsychologyDelta` shape): `from` resolves to a live character with a `RelationshipMap` (the kind guard); `to` resolves to a live character (Q5 — the ticket's scope is "between individual characters"); `from != to` (a self-relationship is a programming error, rejected like any invalid input). `EntityId` parameters per the `findAgent` precedent: a `CharacterId` converts implicitly at the call site, and SIM-039 can widen `to` without a signature change.
- **Clamp through `Relationship::withDelta`, write atomically**: a delta over the cap lands at the cap, under the floor at the floor — clamping is the semantics, never rejection. The entry is created lazily on the first write to the pair (D4).
- **Event semantics**: `RelationshipChanged{holder, target, dimension, before, after}` publishes only when the value actually moved — a delta clamped at a boundary the pair already sits at (neutral, −5) applies, returns `kOk`, publishes **nothing** (the event's name is a promise that something changed; inherited ruling 4). `before`/`after` are the in-range values straddling the change (post-clamp), the `PsychologyChanged` posture.
- **Cause-agnostic on the bus**: a scenario author's adjustment, (SIM-044) attack-driven hostility and (SIM-049) cooperation-driven trust are indistinguishable there — the producer knows, and diagnostics read the stream.
- **Catalog discipline**: the payload joins `AnyEvent` and gets its `kIsAnyEventAlternative` specialisation (events.hpp's compile-time gate rejects anything else).
- **No second write surface**: no bulk op, no direct map access from outside the module, no "set relationship" — push-to-zero through the delta path covers every current need; an explicit removal op is a change-map entry (§3.9) if a producer ever demands one.

### 3.5 The queries — `findRelationshipMap` + `findRelationship` (D6)

```cpp
const RelationshipMap *findRelationshipMap(const WorldState &world,
                                           EntityId id) noexcept;
const Relationship *findRelationship(const WorldState &world,
                                     EntityId from, EntityId to) noexcept;
```

- `findRelationshipMap` — the `findPsychologyState` shape (runtime component resolution): null at every step — invalid, stale, foreign or garbage tokens; dead entities; live entities without a `CharacterState` (the kind guard) or without the component (unreachable for spawned characters; the SIM-039 threat posture).
- `findRelationship` — resolves the holder's component, looks up the target token, **and re-validates the target's liveness** (`EntityRegistry::valid`) before answering: a stale token is inert even where the cleanup handler was never installed — knowledge's double-safety posture (handler + fail-safe query). Null for an absent pair: absence *is* neutral (D4), and callers that want "the neutral value" construct it rather than have a dangling pointer dressed up as data.
- **The iteration surface**: a holder's `outgoing` map is ordered and directly iterable — the scan SIM-050's cohesion computes over (and SIM-049's "who does this agent value" evaluations) needs no new API.
- **No fraction-style resolver ships** (Q6): `fearFraction` shipped because SIM-033's decision seam consumed it in the same ticket; relationships have no consumer until SIM-037, and the resolver's shape (which dimension, which aggregation, fail-closed value or optional) is SIM-037's call against its own context fields. The first-consumer rule again.

### 3.6 The event-driven mechanism — `installRelationships` (D7)

```cpp
void installRelationships(WorldState &world);
```

Subscribes one handler to the world's bus, the knowledge proposal D1 transposed:

- **The `EntityDestroyed` handler**: erase the destroyed token from every holder's `RelationshipMap` (the `relationshipHolders` helper — a sorted `view<RelationshipMap>` walk, the `knowledgeHolders` shape). A registry-integrity measure rather than gameplay: holders would otherwise keep entries for agents that no longer exist, and the token-recycling hazard (a reused slot mints a different version, so the stale entry never matches a query again) is covered.
- **Precondition**: call **once per world, before the first resolve** (the bus has no unsubscribe API — the `installKnowledge` precondition verbatim). Double-install is wasteful, not wrong: the erase is idempotent.
- **Call sites**: `sim_session.cpp` beside `installKnowledge` (the editor's session wiring), and the cleanup tests directly. No production system calls it — like `installKnowledge`, it is a wiring obligation, not a scheduled step.
- **Timing**: `EntityDestroyed` is enqueued at destroy (the `LifecycleBridge`) and delivered in phase 5's resolve — the same delivery the knowledge cleanup rides.
- **Why this is the ticket's event-driven surface**: the ticket asks to "define event-driven or system-driven relationship changes". The cleanup handler is the shipped, testable event-driven map mutation; every future producer drives `applyRelationshipDelta` from a bus handler or a system the same way (the change map, §3.9). Q1 records the reading of the AC this supports.

### 3.7 What this ticket deliberately does not build (D8, D9)

**The producer posture, stated plainly** (the SIM-033 Q1 shape): there are no automatic producers today — nothing in the simulation yet moves a relationship on its own. The ticket's own text supports the posture: its purpose is to *represent* relationships, and its queries are for "**later** social and cooperation systems". The channel's drivers this ticket ship are **scenario authors and tests**; the automatic ones land where they belong:

- SIM-044's attacks — hostility at the attack resolution point (the first automatic character-side producer);
- SIM-049's cooperation — trust/friendship from shared cooperative episodes;
- SIM-050's cohesion — the first *reader* (a derived group-level value, its update rules a new ruling);
- SIM-037's decision context — the first decision-side consumer.

**No dynamics system.** A per-turn relationship system (drift toward neutral, shared-experience accumulation, proximity effects) would become the tenth canonical system — but it needs a rule the ticket does not specify ("define event-driven **or** system-driven changes" is a definition obligation, not a demand for both), a consumer that does not exist yet, and it would perturb the nine-system canonical order, the editor's system panel and the turn-resolution doc for no acceptance criterion. The house rejects speculative machinery (SIM-032 D11, SIM-033's "no ticket asks for one today"); when a dynamics rule lands with its producer or consumer, it registers as the tenth system with the SIM-034 snapshot discipline — the change map records the shape (§3.9).

**No layer reads.** Sociability (`kSociability`) and leadership (`kLeadership`) have nothing to modulate in a ticket with no dynamics; reading them would invent a rule. The `personality.md`/`attributes.md` billing lines that name SIM-035 are corrected to the consumers that actually read them (Q4), and the layer-independence ruling extends: relationships derive from no authored layer, and no authored layer's values are derived from relationships.

### 3.8 Wiring — the edits to shipped files

| File | Edit |
|---|---|
| `include/barricade/world/events.hpp` | Append the `RelationshipChanged` payload + `AnyEvent` alternative + `kIsAnyEventAlternative` specialisation (the catalog discipline) |
| `src/world/character.cpp` + `include/barricade/world/character.hpp` | `spawnCharacter` emplaces the empty `RelationshipMap` beside `PhysicalCondition`/`PsychologyState` (one emplace + comment); the spawn doc's component list gains the sentence |
| `CMakeLists.txt` | `src/world/relationship.cpp` in `barricade_core`'s explicit source list |
| `tests/CMakeLists.txt` | `test_relationships.cpp` |
| `tools/blueprint_editor/src/sim_session.cpp` | `installRelationships(*world_)` beside `installKnowledge` (one line + comment) |
| `CONTEXT.md` | The new **Relationships** glossary section (§4.3 draft) |
| `docs/systems/relationships.md` | The new concept doc (at implementation — the psychology.md shape: the idea, the dimensions, the storage and asymmetry, the write path, the queries, the cleanup, the producer posture, determinism, boundaries, references) |
| `docs/systems/characters.md` | The attached-at-spawn component list gains `RelationshipMap` (the SIM-032/033 treatment) |
| `docs/systems/personality.md` | The `kSociability` billing row and the consumer mentions corrected (Q4) |
| `docs/systems/attributes.md` | The `kLeadership` billing row corrected (Q4) |
| `docs/systems/psychology.md` | The "Distinct from leadership and relationships" section: `RelationshipMap` now exists — the reference gains its link; the distinctness ruling is unchanged (group fear still reads neither) |

Untouched, deliberately: `simulation.hpp/.cpp` (no new system — nine stays nine), `docs/systems/turn-resolution.md`, the editor's `kSystemLabel`/`kSystemDesc` panel (still nine), the decision loop, the scorer (`EvaluationContext` is SIM-037's seam), `WorldState` (no member — relationships are components, the SIM-033 note applies), the planner, the executor, the manager.

### 3.9 The change map — where future changes land

| Future change | Lands at |
|---|---|
| SIM-037 decision composition | Adds relationship-derived fields to `EvaluationContext` (additive, neutral defaults — the SIM-033 Q5 precedent); consumes `findRelationship`; owns the diagnostics recording of the context; may add its own fail-closed resolver (Q6) |
| SIM-044 attacks | The first automatic character-side producer: hostility via `applyRelationshipDelta` at the attack resolution point; `RelationshipChanged` is cause-agnostic — no new event |
| SIM-049 cooperation | Reads `findRelationship` in the cooperation evaluations; the request/accept/refuse rules are the ticket's; successful cooperation grows trust/friendship through the write path |
| SIM-050 cohesion | Computes the group-level value from the maps (holder scans — the iteration surface); its update rules (per-turn system vs derived value) are a new ruling; a dynamics system would register as the tenth system with the SIM-034 snapshot discipline |
| SIM-034 relationship-weighted influence | The pair loop is the recorded single site (SIM-034 proposal §3.9): multiply the pair contribution by a relationship weight; the snapshot and the write path are untouched |
| SIM-039 threats | Widen `to`'s validation (Q5) or attach `RelationshipMap` to threats if authored relationships involving threats are wanted; the queries are already `EntityId`-typed — no signature change |
| A sixth dimension | One enum member + `kAllRelationshipDimensions` entry; the validation loop and the battery iterate the array — coverage follows automatically (D2's machinery) |
| Relationship dynamics (drift, shared experiences) | A new per-turn system with the SIM-034 snapshot discipline; the write path and the queries are unchanged |
| Authored starting relationships | Scenario authors call `applyRelationshipDelta` after spawn (the SIM-032 posture) |
| Explicit removal (rifts, betrayals) | Push-to-zero through the write path covers most needs; a removal op (erase the entry) is a new ruling if a producer demands one |
| Editor display | A relationships panel in the blueprint editor's sim session; no ticket asks for one today |

### 3.10 Guarantees

1. **Determinism**: integer state throughout (no floats in the module), no RNG, ordered iteration, phase-5 handler delivery — same setup + same journal ⇒ identical maps and identical event stream; pinned by test (T13).
2. **Asymmetry is structural**: A's feeling toward B and B's toward A are entries in two separate components; no operation writes both, and no shared record exists to drift. The AC is a storage fact, not a convention.
3. **Dimension independence is structural**: the write path moves exactly one dimension; the other four are bit-identical after every write (pinned by test T8).
4. **One write path, event-only-on-change**: `applyRelationshipDelta` is the only mutation surface (plus the cleanup handler's erase); `RelationshipChanged` is cause-agnostic; a clamped boundary no-op is silent. The clamping rule exists exactly once (`Relationship::withDelta`).
5. **Fail-closed everywhere**: unresolvable endpoints or components ⇒ null/reject, never a throw, never an invented value; a stale target token is inert even without the cleanup handler (the liveness re-check).
6. **Neutral compatibility**: a world with no relationship writes carries empty maps and publishes zero `RelationshipChanged` events — every other surface (the nine-system turn, the decision pipeline, the editor) is bit-identical to the pre-SIM-035 behaviour (pinned by test T14 and the regression suite).
7. **No AI coupling**: no planner, executor, scorer, selection, generation or diagnostics surface reads relationships; the module touches no decision state. "Queried without coupling to AI implementation" holds structurally — there is no code path to couple (pinned behaviourally by test T12).
8. **Registry integrity**: destroyed tokens are erased from every map (handler) and inert at the query layer (liveness re-check) — the knowledge D1 double-safety, transposed.

## 4. Files

### 4.1 Files

**New:**

| File | Contents |
|---|---|
| `include/barricade/world/relationship.hpp` | `RelationshipValue`, bounds, `RelationshipDimension` + completeness asserts, `Relationship` (validate-once value), `RelationshipMap` (the component), `findRelationshipMap`, `findRelationship`, `applyRelationshipDelta`, `installRelationships`. The file header carries the house doc set: what this is, the producer question, the boundaries, determinism, references |
| `src/world/relationship.cpp` | The world operations (write path, queries), the cleanup handler, the `relationshipHolders` helper; the value type stays header-side (`constexpr` throughout, the lineage) |
| `tests/test_relationships.cpp` | The test plan below — tag `[relationships]` |
| `docs/systems/relationships.md` | The concept doc (at implementation) |
| `docs/proposals/sim-035-relationships-and-trust.md` | This proposal |

**Modified:** the bounded edit set of §3.8 — `events.hpp`, `character.hpp/.cpp`, `CMakeLists.txt`, `tests/CMakeLists.txt`, `sim_session.cpp`, `CONTEXT.md`, `docs/systems/{characters,personality,attributes,psychology}.md`.

No new canonical system, no `WorldState` member, no scoring-seam change, no editor panel change.

### 4.2 New API surface at a glance

```cpp
// relationship.hpp — the value and the dimensions
using RelationshipValue = std::int32_t;                    // 0..100
inline constexpr RelationshipValue kMinRelationshipValue = 0;
inline constexpr RelationshipValue kMaxRelationshipValue = 100;

enum class RelationshipDimension : std::uint8_t {
  kFriendship, kTrust, kLoyalty, kHostility, kDependency, kCount};
inline constexpr RelationshipDimension kAllRelationshipDimensions[];
inline constexpr std::size_t kRelationshipDimensionCount = 5;

class Relationship {                                       // validate-once value
  static constexpr std::optional<Relationship>
  tryCreate(RelationshipValue friendship, RelationshipValue trust,
            RelationshipValue loyalty, RelationshipValue hostility,
            RelationshipValue dependency) noexcept;
  static constexpr Relationship neutral() noexcept;        // all-zero
  constexpr RelationshipValue get(RelationshipDimension) const noexcept;
  constexpr Relationship withDelta(RelationshipDimension, RelationshipValue) const noexcept;
};

// relationship.hpp — the component and the operations
struct RelationshipMap {                                   // the per-agent component
  std::map<EntityId, Relationship> outgoing;                // target → feeling
};

const RelationshipMap *findRelationshipMap(const WorldState &, EntityId) noexcept;
const Relationship *findRelationship(const WorldState &, EntityId from, EntityId to) noexcept;

Status applyRelationshipDelta(WorldState &, EntityId from, EntityId to,
                              RelationshipDimension, RelationshipValue delta);
void installRelationships(WorldState &);                    // the cleanup subscriber

// events.hpp (append)
struct RelationshipChanged {
  EntityId holder;                 // whose map moved — the agent feeling
  EntityId target;                 // toward whom
  RelationshipDimension dimension; // which axis moved
  RelationshipValue before, after; // the in-range values straddling the change
};
```

### 4.3 `CONTEXT.md` — draft entries

(Landed with the implementation, per the SIM-032/033 precedent. A new **Relationships** section after Psychology, before Movement; the existing entries' cross-references stay as they are.)

> ### Relationships
>
> **Relationship**:
> A directed social state one agent holds toward another (SIM-035): runtime state — a per-agent `RelationshipMap` attached at spawn, holding one validated `Relationship` per target agent, changed only through controlled operations. Directed and asymmetric by construction: A's relationship toward B is A's own state and can differ from B's toward A. Five independent dimensions — friendship, trust, loyalty, hostility and dependency — each 0–100, neutral ("no particular feeling toward this agent") until moved. Relationships are queried, never assumed: none drives a decision by itself; the social and cooperation systems (SIM-037/049/050) consume them.
> _Avoid_: affinity, reputation, bond, rapport

No second glossary entry: the five dimensions are enumerated inside **Relationship** (they are its axes, the way Fear is Psychology's axis — but Fear earned its own entry with a dynamics story SIM-035 does not have yet). If a reviewer wants a separate entry, say so before implementation.

## 5. Questions flagged for review

- **Q1 — What "relationships can change through simulation events" requires (the ticket's one real interpretation call).** The AC, with the implementation detail "define event-driven **or** system-driven relationship changes", admits three readings: **(a) the mechanism reading** — the sole write path announces every change (`RelationshipChanged` on the bus), the shipped event-driven surface is the cleanup handler, and event handlers/systems are the channel through which changes happen; automatic producers land with their owning tickets; **(b) a minimal automatic producer now** — something in the sim moves a relationship without an author call; **(c) a per-turn dynamics system now** — e.g. drift toward neutral, the tenth canonical system. This proposal takes **(a)**: (b) would ship a rule no ticket specifies (which event? which direction? which magnitude?) against the first-consumer and anti-speculation rulings — the SIM-033 Q1 precedent shipped the channel with "scenario authors and tests as its drivers" for exactly this reason; (c) would perturb the nine-system canonical order, the editor panel and the turn-resolution doc for no acceptance criterion, and a drift rule invented here would have to be un-invented or ratified by SIM-049/050 later. Tests pin the mechanism both ways: emission on every real change (T6) and handler-driven map mutation through phase-5 resolution (T10). **Recommended: (a), with reviewer sign-off** — this is the ticket's only dynamics criterion, and the stricter readings would each add scope the ticket text does not ask for.
- **Q2 — The scale.** Unsigned 0–100 per dimension with all-zero neutral (D2) vs a signed −100…+100 per dimension vs a single signed affinity axis. **Recommended: unsigned per dimension** — the ticket demands independent dimensions with hostility as its own axis; magnitudes of feeling match psychology/condition/attributes; signedness is reserved for personality's bipolar tendencies (SIM-031 D3); a single axis contradicts independence outright.
- **Q3 — Lazy vs dense entries.** Lazy (D4) vs pre-populating every pair at spawn (and every future spawn). **Recommended: lazy** — absence *is* neutral, the query layer already answers it, and dense storage buys nothing for SIM-049/050 (they iterate holders and read through the queries) while costing O(n²) memory and a spawn/destroy lifecycle obligation.
- **Q4 — Billing corrections in shipped docs.** `personality.md` bills `kSociability` to "SIM-035: relationships" and `attributes.md` bills `kLeadership` to "SIM-035/050: social influence and coordination"; this ticket reads neither (D9 — no dynamics to modulate). **Recommended: correct both** — sociability to the consumers that read it in relationships and cooperation (SIM-037/049/050), leadership to SIM-050 (and SIM-037+ for decision-side influence) — noting that SIM-035 ships the data model those consumers read. The alternative is to have SIM-035 read one of them, which would require specifying a dynamics rule the ticket does not contain (Q1's (b)/(c) scope).
- **Q5 — The `to` endpoint's kind.** Characters only (the ticket: "between individual characters"), validated as live characters in the write path. **Recommended: characters only** — widening to any agent (SIM-039's threats) is a change-map entry, and the `EntityId` parameters mean no signature change when it happens.
- **Q6 — A fail-closed resolver now?** `relationshipValue(world, from, to, dimension)`-style (the `fearFraction` shape) vs queries only. **Recommended: queries only** — `fearFraction` shipped because SIM-033's decision seam consumed it in the same ticket; the resolver's shape is SIM-037's call against its context fields (first-consumer rule).
- **Q7 — Cleanup handler now vs fail-closed queries only.** **Recommended: ship both** (D7) — the knowledge proposal D1 precedent is exactly this double safety: the handler keeps the maps clean, the liveness re-check keeps queries honest even where the handler was never installed. The handler is also the ticket's shipped, testable event-driven surface (Q1's (a)).

### 5.1 Notes for downstream tickets

- **SIM-037**: `EvaluationContext` is yours to extend (additive, neutral defaults keep prior scores bit-identical per field — the SIM-033 Q5 precedent); relationship-derived fields consume `findRelationship`; you own the context's diagnostics recording and may add the fail-closed resolver (Q6); the evaluative-not-directive posture (SIM-033 guarantee 5) is the line your composition must respect — relationships shift preference, they never command.
- **SIM-044**: attacks are the first automatic producer candidate — hostility via `applyRelationshipDelta` at the attack resolution point; `RelationshipChanged` is cause-agnostic on the bus, so attack-driven relationship changes need no new event.
- **SIM-049**: cooperation evaluations read `findRelationship(holder, partner)` — the query surface is yours; accept/refuse explainability rides SIM-037's context and the SIM-029 diagnostics; successful cooperation writes trust/friendship through the write path.
- **SIM-050**: cohesion computes from the maps — iterate holders (the `relationshipHolders` shape) or scan character pairs; absence is neutral, so a group with no authored relationships computes from neutral; your update rules (per-turn system vs derived value) are a new ruling, and a dynamics system would register as the tenth system with the SIM-034 snapshot discipline.
- **SIM-034**: the pair loop in `updateGroupFear` phase B is the recorded single site for relationship-weighted influence (this proposal's §3.9 takes the entry from SIM-034's own change map); a future ruling multiplies the pair contribution by a relationship weight — the snapshot and the write path are untouched.
- **SIM-039**: if authored relationships involving threats are wanted, widen `to`'s validation (Q5) or attach `RelationshipMap` at threat spawn; the queries are already `EntityId`-typed, and a character holding a relationship toward a threat-free world is unaffected.

## 6. Verification

### 6.1 New tests — `tests/test_relationships.cpp`, tag `[relationships]`

Fixtures: programmatic rooms and characters (the `test_psychology.cpp` shapes), explicit named seeds, `EventRecorder` for events, `SimHarness` for turn-level steps.

**Value type (unit, pure):**

- T1 — `tryCreate` rejects each out-of-range dimension all-or-nothing (the five-dimension battery); `neutral()` is the all-zero floor; `get` round-trips every dimension; `operator==` discriminates.
- T2 — Vocabulary completeness: `kAllRelationshipDimensions` lists all five in declaration order; `kRelationshipDimensionCount` is five; the `kCount` sentinel is never indexed (the compile-time assert is the primary guard; the test iterates the array).
- T3 — `withDelta`: clamps at both bounds; overflow-safe at the `int32` extremes; pure (writes nothing, emits nothing).

**Component and queries:**

- T4 — Spawn: `spawnCharacter` attaches an empty `RelationshipMap`; `findRelationshipMap` resolves for characters and answers null across the battery (invalid/stale/foreign/garbage tokens, dead entities, a non-character live entity).
- T9 — `findRelationship` fail-closed: absent pair ⇒ null; stale target token with the cleanup handler **not** installed ⇒ null (the liveness re-check); dead/invalid/non-character holder ⇒ null; never throws, never UB.

**Write path:**

- T5 — Validation battery: invalid/stale/foreign/garbage `from`/`to`, dead, non-character endpoints, self-relationship ⇒ `kFailure`, no state change, no event.
- T6 — Success and event discipline: lazy entry creation on first write; clamping semantics (clamp, never reject); `RelationshipChanged` publishes only on real movement with `before`/`after` straddling the change post-clamp; a boundary no-op applies, returns `kOk`, publishes nothing.

**Structural guarantees (the ACs):**

- T7 — Asymmetry: A→B and B→A are independent entries; writing one leaves the other bit-identical (the AC "individual and potentially asymmetric" — the storage layout makes it actual, and the test pins it).
- T8 — Independence: a delta on one dimension leaves the other four bit-identical (the AC "dimensions are independent").
- T12 — No AI coupling: across relationship writes and cleanup, holdings, plans, in-flight actions and orders are unchanged, and no decision-side event appears in the stream (the AC "queried without coupling to AI implementation", behavioural half).

**Event-driven mechanism:**

- T10 — `installRelationships` cleanup: destroy erases the token from every holder's map; delivery rides phase-5 resolution (harness step); double install is wasteful-not-wrong; post-cleanup queries are null.
- T11 — Event shape: `RelationshipChanged` is an `AnyEvent` alternative (compiles through subscribe/publish — the catalog discipline); the `EventRecorder` sees holder/target/dimension/before/after exactly as published.

**Determinism and neutrality:**

- T13 — Journal pin: same seed + same operation journal ⇒ identical maps and identical event stream across two runs (the SIM-033 T13 shape).
- T14 — Neutral compatibility: a run with no relationship writes publishes zero `RelationshipChanged` events and leaves every other surface untouched (the component attaches empty; the nine-system turn is unchanged).

### 6.2 Regression

- The full existing battery — `test_event_bus.cpp` especially (the new `AnyEvent` alternative compiles through the catalog discipline), `test_characters.cpp` (the spawn component list grows by one), `test_simulation.cpp`.
- `test_editor_turns.cpp`: the `walkSystemCount() == 9` canary is **untouched** — no new system registers (D8); the editor's `[editor]` suite (built with `BARRICADE_BUILD_TOOLS=ON`) must stay green with the `sim_session.cpp` install call.

### 6.3 Commands

```sh
cmake --preset debug && cmake --build build
./build/tests/barricade_tests "[relationships]"     # the new battery
ctest --test-dir build --output-on-failure          # or ./build.sh && ./build/tests/barricade_tests
# sanitizers:
cmake --preset asan && cmake --build build && ctest --test-dir build --output-on-failure
# editor suite (the sim_session install call):
cmake --preset tools-debug && cmake --build build/tools-debug
```

## 7. Implementation record

### 7.1 What shipped

**New:**

| File | Contents |
|---|---|
| `include/barricade/world/relationship.hpp` | The module: the scale (`RelationshipValue`, bounds), the closed dimension vocabulary, `Relationship` (validate-once value: `tryCreate`/`neutral`/`withDelta`/`get`), `RelationshipMap` (the spawn-attached component), the queries (`findRelationshipMap`/`findRelationship`), the single write path (`applyRelationshipDelta`) and `installRelationships` |
| `src/world/relationship.cpp` | The implementation: the sorted holder walk, the mutable resolver, the validate-first write path, the cleanup handler |
| `tests/test_relationships.cpp` | 14 test cases (tag `[relationships]`; the two canonical-run cases also carry `[relationship-scenario]`): T1 validate-once value, T2 vocabulary completeness, T3 `withDelta` clamping/overflow/purity, T4 spawn attach + query fail-safety, T5 write-path validation battery, T6 lazy creation + event discipline, T7 asymmetry, T8 dimension independence, T9 query fail-closed battery, T10 cleanup handler (incl. double-install), T11 event shape (catalog discipline), T12 no-AI-coupling (canonical systems behave identically with and without writes), T13 determinism (same seed + journal ⇒ identical maps and event stream), T14 neutral compatibility |
| `docs/systems/relationships.md` | The system doc |
| `docs/proposals/sim-035-relationships-and-trust.md` | This proposal |

**Modified:**

| File | Changes |
|---|---|
| `include/barricade/world/events.hpp` | `RelationshipChanged` (struct + `kIsAnyEventAlternative` specialisation + `AnyEvent` variant arm + include) — the deliberate three-place change |
| `src/world/character.cpp` | The spawn attach: `emplace<RelationshipMap>` (empty) beside the other runtime-state components |
| `include/barricade/world/character.hpp` | `spawnCharacter` doc: the component list grows by `RelationshipMap` |
| `CMakeLists.txt` | `src/world/relationship.cpp` added |
| `tests/CMakeLists.txt` | `test_relationships.cpp` added |
| `tests/test_objective_selection.cpp` | The catalog-size canary 28 → 29 (`RelationshipChanged`, the counted three-place change) |
| `tools/blueprint_editor/include/barricade_editor/sim_session.hpp` | The `relationship.hpp` include |
| `tools/blueprint_editor/src/sim_session.cpp` | `installRelationships(*world_)` beside `installKnowledge` — the once-per-world, before-first-resolve wiring obligation |
| `CONTEXT.md` | The **Relationships** section (the **Relationship** entry, per §4.3's draft) |
| `docs/systems/event-system.md` | The catalog paragraph: `RelationshipChanged` |
| `docs/systems/characters.md` | The SIM-035 obligation bullet (discharged) |
| `docs/systems/personality.md` | `kSociability` billing corrected (Q4): SIM-035 reads no personality; the remaining consumers are SIM-036/037, with SIM-037/049/050 the first candidates |
| `docs/systems/attributes.md` | `kLeadership` billing corrected (Q4): SIM-035 reads no attributes; SIM-050 and the decision-side influence (SIM-037+) are the first candidates |
| `docs/systems/psychology.md` | "Distinct from leadership and relationships": relationships exist (SIM-035) but group influence reads no relationship data |

No new canonical system (nine stays nine — D8); no `simulation.hpp/.cpp` change;
no editor panel change (`app.cpp`'s `kSystemLabel`/`kSystemDesc` untouched);
no `turn-resolution.md` change.

### 7.2 Deviations and refinements

1. **`insert_or_assign`, not `operator[]`.** The first `std::map` whose mapped
   value is a validate-once type: `Relationship`'s private default
   constructor (the deliberate posture) makes `operator[]` uncompilable —
   it default-constructs the mapped value on a missing key. The write path
   uses `insert_or_assign`, which never default-constructs; the no-op early
   return still guarantees no entry exists that no operation moved (the
   lazy-entry rule holds structurally).
2. **Q1–Q7 all shipped as recommended** — the mechanism reading (a),
   unsigned 0–100, lazy entries, the two billing corrections, characters-only
   targets, no resolver yet, handler **and** fail-closed queries.
3. **Test-side corrections during development** (not implementation bugs):
   T5 first miscounted the events of its own legitimate write (the recorder
   is now cleared after it); T7's mixed-case assertion first contradicted its
   own earlier step (bob→alice hostility was legitimately 60 by then);
   T8 dereferenced a `Relationship` value against `nullptr` (fixed to the
   pointer form); T9's foreign-world alias gained the explicit
   `aliased.raw() == fx.alice.raw()` REQUIRE so the alias claim is pinned,
   not assumed.
4. **Environment note (no repo change):** the `asan`/`debug`/`release`
   presets pin `clang++-19`, which is not installed on this host (only
   `clang++`/`clang++-21`; the existing `build/` was configured by the bare
   `build.sh` path against `/usr/bin/clang++`). The sanitizer run used the
   `asan` preset's exact flags with the available clang. Pre-existing
   condition, untouched.

### 7.3 Verification

- Core build (`build/`, clang debug) — clean, no warnings.
- `./build/tests/barricade_tests "[relationships]"` — **14 test cases,
  416 assertions, all pass**.
- `./build/tests/barricade_tests` (full default suite) — **502 test cases,
  265,710 assertions, all pass** (pre-SIM-035: 488/265,294 — the delta is
  exactly the new battery); no regressions.
- Tools build (`BARRICADE_BUILD_TOOLS=ON`, `build-tools/`) — **584 test
  cases, 266,734 assertions, all pass**: the core suite plus the `[editor]`
  suite, with the `sim_session.cpp` install call and the untouched
  `walkSystemCount() == 9` canary.
- ASan/UBSan (`-fsanitize=address,undefined`,
  `-fno-sanitize-recover=all`, clang): the full default suite — **502 test
  cases, 265,710 assertions, all pass**, no memory or undefined-behaviour
  reports.

### 7.4 Review dispositions

- **Q1 (the AC's interpretation)** — shipped as recommended (a): the
  mechanism reading. The write path announces every real change;
  `installRelationships` is the shipped event-driven surface; no automatic
  producer, no dynamics system.
- **Q2 (the scale)** — shipped as recommended: unsigned 0–100 per
  dimension, all-zero neutral.
- **Q3 (lazy vs dense)** — shipped as recommended: lazy; a no-op
  materialises nothing (pinned by T6).
- **Q4 (billing corrections)** — shipped as recommended: `personality.md`
  and `attributes.md` corrected; SIM-035 reads neither trait.
- **Q5 (the `to` endpoint's kind)** — shipped as recommended: characters
  only; the `EntityId` parameters keep the widening a validation change.
- **Q6 (a fail-closed resolver)** — shipped as recommended: queries only;
  the resolver's shape is SIM-037's call.
- **Q7 (handler now vs queries only)** — shipped as recommended: both.
  The handler keeps the maps clean; the liveness re-check keeps the queries
  honest without it (both pinned by T9/T10).
