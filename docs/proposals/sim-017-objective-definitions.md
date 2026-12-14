# Implementation Proposal — SIM-017: Implement objective definitions

| | |
|---|---|
| **Ticket** | [#17 — SIM-017](https://github.com/ajare/barricade/issues/17) |
| **Milestone** | M2 — Objectives and decision-making |
| **Status** | Implemented (D1–D8 as proposed; implementation record §7) |
| **Depends on** | SIM-001 (#1, core identifiers and types) ✅, SIM-010 (#10, character runtime state) ✅ |
| **Blocks** | SIM-018 (#18, instances and lifecycle) and SIM-020 (#20, personal generation) and SIM-022 (#22, utility evaluation) by the plan's dependency list; transitively the whole M2 decision chain (SIM-019 → SIM-029), which consumes this vocabulary throughout |

## 1. Scope

Ticket purpose, verbatim:

> Define the reusable types of goals agents can pursue.

Ticket implementation details, verbatim:

> - Define `ObjectiveDefinition`, objective type and source.
> - Represent target requirements, priority/urgency defaults and persistence policy.
> - Include player-directed and internally generated objective sources.
> - Keep definitions immutable and separate from active objective instances.
> - Start with move-to-location, follow, stay, investigate and avoid-area objective types.

Acceptance criteria, verbatim:

> - Objectives are represented independently of actions.
> - Objectives can originate from player orders or internal generation.
> - Definitions are data-driven.
> - Objective types can be extended without changing the objective manager's core lifecycle.

**The gap this fills.** M1 ends with intent that is *spent the moment it
lands*: `interpretOrder` (SIM-015) validates an order, selects a route and
commits movement in one call, and then there is no order object at all —
orders.hpp documents this explicitly: *"Persistent order state and
lifecycles belong to SIM-018/019, which replace this translation with
objective creation without changing the entry point's shape."* M2's whole
deliverable — *"a character can receive a high-level order, select an
objective, plan a sequence of actions, execute it and recover sensibly from
interruptions"* — needs a durable thing to recover *for*. This ticket mints
that thing's type vocabulary: what kinds of objective exist, what each kind
needs as a target, and what defaults attach to each kind. Instances,
lifecycle, the manager and every consumer (generation, scoring, selection,
planning, execution) are later tickets; this one is the immutable,
source-neutral data layer beneath all of them.

The ticket is pure vocabulary by design: no simulation state is created,
read or modified; no events fire; nothing installs on a `WorldState`. Its
acceptance criteria are about *representation* — independence from actions,
dual origins, data-driven definitions, extensible types — and this proposal
ships exactly that and nothing more (plan §6.1: do not overbuild early).

### 1.1 Terminology used in this proposal

- **Objective** (new `CONTEXT.md` term, §4.1): an agent's intended state of
  affairs — the durable *why* of action. The plan's principle 6 states the
  triad this ticket lives in: *"an objective describes what an agent wants
  to achieve, a plan describes a proposed sequence, and actions are concrete
  operations."*
- **Objective definition** (this ticket): the immutable, reusable *type* of
  an objective — kind plus priority/urgency defaults plus persistence
  policy. The analogue of `CharacterDefinition` (SIM-010) and
  `RoomDefinition` (SIM-008): authored data, never runtime state.
- **Objective instance** (SIM-018, *not* here): one agent's live
  pursual of an objective — definition plus concrete target plus lifecycle
  status. The analogue of `CharacterState`. This ticket defines the
  definition side of that split and nothing on the instance side.
- **Target requirement** (ticket term): *what kind of target* an objective
  kind needs (a room, an entity, a point, an area, nothing) — as opposed to
  the concrete target value an instance supplies. Represented by a
  compile-time table indexed by objective type (§3.2), the `KnowledgeFact`
  precedent for "enum as policy key, side tables indexed by it".
- **Source** (ticket term): where an objective *came from* — the player's
  order or the agent's own generation. Defined here as a vocabulary
  (`ObjectiveSource`), recorded on instances by SIM-018 (decision D1).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Define `ObjectiveDefinition` | `struct ObjectiveDefinition` — type + priority/urgency defaults + persistence policy (§3.3) |
| …objective type… | `enum class ObjectiveType` — the five plan kinds, closed and append-only (§3.1) |
| …and source | `enum class ObjectiveSource` — `kPlayer`, `kInternal`; recorded on instances, not definitions (D1, §3.4) |
| Represent target requirements | `ObjectiveTargetKind` + `kObjectiveTargetKinds` table indexed by type + `ObjectiveTarget` payload variant with compile-time correspondence checks (§3.2) |
| …priority/urgency defaults… | `ObjectiveDefinition::priorityDefault` / `urgencyDefault` fields (D8: no per-type default tables yet) |
| …persistence policy | `enum class ObjectivePersistence` — `kPersistent` (default), `kTransient`; provisional semantics owned by SIM-018 (D7, §3.4) |
| Player-directed and internally generated sources | `ObjectiveSource::{kPlayer, kInternal}`; definitions are source-neutral — the same definition serves both origins (D1) |
| Definitions immutable, separate from instances | Plain value struct: copyable, no identity, no lifecycle, no registry, no store; the instance layer is SIM-018's (§3.5) |
| Five objective types | `ObjectiveType::{kMoveToLocation, kFollow, kStay, kInvestigate, kAvoidArea}` — the two M1 order kinds map 1:1 from `PlayerOrder` (MoveToRoom→kMoveToLocation, StayPut→kStay); follow re-enters here as promised by orders.hpp R2 |
| AC: independent of actions | The header includes only `ids.hpp` and `vec2.hpp`; no action type, id or registry appears anywhere in the objective vocabulary (§3.5) |
| AC: originate from orders or generation | Source enum + source-neutral definitions; SIM-028 rewires `interpretOrder`'s body to create instances of these definitions without touching its signature (SIM-015 §5.1) |
| AC: data-driven | `ObjectiveDefinition` is plain aggregate data; per-kind tuning lives in data (fields and the target-requirement table), never in behaviour (§3.3) |
| AC: extensible without changing the manager's lifecycle | Type is a policy key: adding a kind is one enum value + one array entry + one table entry + one payload + one trait specialisation, with `static_assert`s catching omissions at compile time; nothing downstream switches on an open set (§3.6) |

### 1.3 Decisions on record (design discussion)

None — this proposal is the first design artefact for SIM-017. Every design
choice below is flagged for review in §1.4.

### 1.4 Decisions proposed (flagged for review)

- **D1 — Source is recorded on instances, defined here.** The ticket lists
  source under the `ObjectiveDefinition` bullet, but source is a property of
  *how one particular objective came to exist*, not of the reusable goal
  type: the same move-to-location definition must serve a player order and
  an internally generated "get to safety" alike — that dual service is
  precisely what makes the definition reusable (the ticket's own purpose
  line). Precedent: `CharacterDefinition` carries no spawn-provenance
  field; provenance is instance metadata. This ticket therefore defines
  `ObjectiveSource` (so the vocabulary is complete and SIM-018/020/028 have
  one place to look) and defers *recording* it to `ObjectiveInstance`
  (SIM-018). If the reviewer reads the ticket as source-on-definition, the
  change is one field; the rest of the design is unaffected.
- **D2 — Template model: definitions carry no concrete target.** The ticket
  says "target *requirements*", and SIM-018 says instances "track target" —
  the concrete target (which room, which entity, which point) is runtime
  data supplied by the creator (order interpreter, generator, scenario),
  while the definition declares *what kind* of target the goal needs.
  Reinforcing argument: targets reference mutable world facts (an entity
  that can die, a room that can change), and immutable definitions must not
  embed mutable-world references — the SIM-010 definition/runtime split
  exists for exactly this reason. Instances hold a definition **by value**
  (the struct is a small POD; there is no catalog to reference into — §3.3).
- **D3 — Target correspondence is structural, not conventional.** Type →
  required target kind → payload type is checked three ways: the
  `kObjectiveTargetKinds` table (indexed by type), the
  `ObjectiveTargetTraits<T>::kKind` trait (indexed by payload), and
  `static_assert`s that the two agree for every kind exactly once — the
  `KnowledgeFact`/`kAllKnowledgeFacts` completeness pattern extended to the
  variant. A new kind cannot ship half-wired: the build fails.
- **D4 — Follow targets `EntityId`, not `CharacterId`.** Knowledge is keyed
  by `EntityId` (SIM-014's `known` map), so following is knowledge-driven
  and entity-domain-typed; it also future-proofs SIM-039/043 (threat
  planning and movement reuse the same vocabulary without renaming). That
  the target is an *agent* is a validation concern for instance creation
  (SIM-018: `findAgent` non-null), not a type-level concern — mirroring how
  `MovementState` stores `RoomId`s whose validity the systems enforce.
- **D5 — Investigate targets a point, not an entity.** "Investigate a known
  disturbance" (SIM-020): disturbances are not necessarily entities (a
  sound, a light — M5 territory, SIM-048), and a world-space `Vec2` is the
  most general target that knowledge can already supply (entity positions
  are known positions). Navigation is room-granular, so pursuing a point
  reduces to the room containing it — a SIM-021/025 concern.
- **D6 — Avoid-area targets a circle (`center` + `radius`), not a room.**
  The plan names the kind *avoid-area*, and a named spatial primitive
  matches; evaluation is a distance check with no new world queries, and
  M5 environmental hazards (SIM-057) can author the same shape. The
  room-set alternative ("avoid room R") is representable later by adding a
  kind-table-driven evaluation if circles prove insufficient — but the
  circle is chosen now because "area" ≠ "room" and the glossary's *Room*
  is a boundary-enclosed space, not a general region.
- **D7 — `ObjectivePersistence` ships two provisional values.** The ticket
  requires a persistence *policy* field but fixes no semantics; SIM-018's
  lifecycle is the ticket that defines when objectives end. Proposal:
  `kPersistent` (default — survives plan interruption and replanning; ends
  only on completion, abandonment or invalidation, per SIM-018's stated
  rule) and `kTransient` (abandoned when its plan fails or its target
  becomes unattainable). Both values are grounded in SIM-018's vocabulary
  (its status list includes *abandoned*); the exact semantics are flagged
  there for refinement. If SIM-018 needs different values, the enum is
  append-only and this field is the only consumer.
- **D8 — No validation factory, no per-type default tables, no catalog.**
  `CharacterDefinition`'s precedent: a value that cannot meaningfully be
  invalid gets no ceremony. Priority/urgency are `float`s with `0.0f`
  member initialisers; finiteness and range validation, if SIM-022's
  scoring needs it, lands there (the first consumer), not here. Per-type
  default *values* (if SIM-020/028 want them) are a one-entry table per
  field, added then by the `kFactStaleDurations` pattern — defining them
  now would bake policy nobody has consumed. No `ObjectiveDefinitionCatalog`
  either: there is no authored population of goal types this milestone (the
  five enum kinds cover every creator), and `ids.hpp` deliberately carries
  `ObjectiveId` (instances, SIM-018) but no definition-id domain — a
  catalog would force one. Authored goal libraries arrive with M6 scenarios
  (#59–064), which is the ticket to revisit this in.

### 1.5 Out of scope

- **Objective instances and lifecycle** — `ObjectiveInstance`, statuses
  (active/suspended/completed/abandoned), target-validity rules: **SIM-018**
  (#18). This ticket defines what an instance will be built *from*.
- **Objective manager** — insertion/replacement/suspension rules, primary +
  secondary slots: **SIM-019** (#19).
- **Personal objective generation** — "remain with group, seek safety…":
  **SIM-020** (#20). It consumes this vocabulary; it does not define any
  part of it.
- **Candidate generation, utility scoring, decision selection**: SIM-021/022/
  023. The `priorityDefault`/`urgencyDefault` fields exist for SIM-022;
  this ticket attaches no meaning to their values.
- **Actions and the action registry**: SIM-024. The AC "objectives are
  represented independently of actions" is honoured structurally — the
  objective header never names an action type.
- **GOAP planner, plan management, action execution**: SIM-025/026/027.
- **Rewiring `interpretOrder`** to create instances instead of committing
  movement: **SIM-028** (#28). orders.hpp's promise ("replace this
  translation with objective creation without changing the entry point's
  shape") is kept intact; nothing in this ticket touches orders.hpp.
- **Decision diagnostics**: SIM-029. The enums here are stable, structured
  keys for its records, but it records no diagnostics itself.
- **Objective events** (`ObjectiveStarted`/`Completed`/…): SIM-018, when
  lifecycle transitions exist to emit them. events.hpp's M2 payloads
  (`ActionStarted`/`ActionCompleted`, pre-declared from SIM-005) stay
  action-side; no objective event is declared here.
- **Follow as a `PlayerOrder` kind**: still deferred — follow re-enters M2
  as an objective type (here) and an action (SIM-024); the order layer only
  grows a follow *order* if/when players issue one directly (SIM-015 R2).

## 2. Ground rules inherited

- **Plan principle 3 (definitions separate from runtime state)**: "immutable
  data describes entity/action/objective types; mutable state describes the
  current simulation" — this ticket is the objective-types half, verbatim.
- **Plan principle 6 (objectives, plans and actions are distinct)**: the
  triad's first member. The objective vocabulary must not reach toward
  plans or actions — hence the include list in §3.3.
- **Plan principle 7 (data-driven content)**: objective types, defaults and
  persistence policy are data; behaviour belongs to the systems that come
  with SIM-018+.
- **SIM-010 definition/runtime split**: definitions are immutable value
  types stored by value-reference (id or copy), never mixed with mutable
  state; identity is never a definition field. `ObjectiveDefinition` obeys
  the same shape at smaller scale (no id needed — D8).
- **Closed-enum discipline** (the `ObservationKind`/`KnowledgeFact`/
  `OrderResult` pattern): closed enums, append-only; side tables indexed by
  enum value; `kCount` sentinel + `kAll…` array + `static_assert`
  completeness wherever a table exists.
- **Closed-sum discipline** (the `PlayerOrder` pattern): a `std::variant`
  whose alternatives are pure value data; consumers visit fail-closed (no
  default branch), so a new alternative cannot ship without one.
- **SIM-001 typed ids**: targets use `RoomId`/`EntityId` from `ids.hpp`; no
  new id domain is introduced (D8). `ObjectiveId`/`ActionId` already exist,
  pre-placed for M2 — `ObjectiveId` is SIM-018's instance key, untouched
  here.
- **Determinism (SIM-006/012 rule, plan principle 8)**: all new data is
  `constexpr`/value-initialised; nothing iterates an unordered container;
  no randomness; no world access. The vocabulary is bit-identical by
  construction.

## 3. Design

One new header, `include/barricade/world/objective.hpp`, header-only (every
table is `inline constexpr`, per the `KnowledgeFact` tables in
knowledge.hpp — no `.cpp`, no change to the core library's source list).
Its include list is deliberately tiny: `barricade/core/ids.hpp`,
`barricade/core/vec2.hpp`, `<variant>`, `<cstddef>`, plus three standard
headers the structural checks themselves need — `<type_traits>` (the
immutability asserts), `<utility>` (`std::index_sequence`, the generative
checks' fold bound) and `<iterator>` (`std::size`, spelled explicitly
rather than via a transitive include). No `WorldState`, no events, no
orders, no actions — the AC "independently of actions" is structural at
the include level.

### 3.1 `ObjectiveType`: the five kinds

```cpp
enum class ObjectiveType {
  kMoveToLocation, ///< Reach a room (M1: the MoveToRoom order).
  kFollow,         ///< Track and stay with an entity (re-enters M2 here).
  kStay,           ///< Hold position (M1: the StayPut order).
  kInvestigate,    ///< Go to a known disturbance and look around.
  kAvoidArea,      ///< Keep out of a known or feared region.
  kCount,          ///< Sentinel: never a real type; keeps the completeness
                   ///< static_asserts compile-checked.
};

inline constexpr ObjectiveType kAllObjectiveTypes[] = {
    ObjectiveType::kMoveToLocation, ObjectiveType::kFollow,
    ObjectiveType::kStay, ObjectiveType::kInvestigate,
    ObjectiveType::kAvoidArea};
```

The plan's five kinds, named as the plan names them. The two M1 order kinds
map 1:1 — orders.hpp already promised this ("the alternatives are pure
value data … which is what maps each kind 1:1 onto a future objective
target type"), and SIM-015 §5.1 recorded it for exactly this ticket.
`follow` re-enters the codebase here, as deferred by SIM-015's scoping
decision R2 ("it re-enters as an objective type and an action").

The enum is a **policy key**, the `KnowledgeFact` pattern: later tickets
look things up by type — target requirements (§3.2), and eventually
generation rules (SIM-020), scoring weights (SIM-022) and diagnostics
labels (SIM-029). It is deliberately *not* a storage key: concrete target
data lives in the payload variant (§3.2), so the key→type link is
structural, not a convention.

### 3.2 Target requirements: kind table + payload variant

Two halves that must agree: *what kind of target each type requires* (the
ticket's "target requirements"), and *what the target data is* (the payload
instances will carry — defined here so the type↔kind↔payload triangle has
one source of truth, D3).

**Requirement kinds and the indexed table:**

```cpp
enum class ObjectiveTargetKind {
  kRoom,  ///< A room to reach or hold (kMoveToLocation).
  kEntity, ///< An agent to follow (kFollow).
  kNone,  ///< No target (kStay).
  kPoint, ///< A world-space point (kInvestigate).
  kArea,  ///< A region to keep out of (kAvoidArea).
};

/// Required target kind per objective type, indexed by enum value.
inline constexpr ObjectiveTargetKind kObjectiveTargetKinds[] = {
    ObjectiveTargetKind::kRoom,   // kMoveToLocation
    ObjectiveTargetKind::kEntity, // kFollow
    ObjectiveTargetKind::kNone,   // kStay
    ObjectiveTargetKind::kPoint,  // kInvestigate
    ObjectiveTargetKind::kArea};  // kAvoidArea
```

One entry per type, indexed by the enum — the `kFactStaleDurations`
precedent, with the same `static_assert` pair (array size vs `kCount`; and
a new assert that every kind appears in the table exactly once, so the
type↔kind relation is a bijection). SIM-018's instance creation checks a
supplied target against `kObjectiveTargetKinds[definition.type]`; that is
the requirement's only consumer, and it arrives next ticket.

**Payloads and the closed sum:**

```cpp
struct RoomTarget { RoomId room; };        ///< kMoveToLocation.
struct EntityTarget { EntityId entity; };  ///< kFollow (D4).
struct StayTarget {};                      ///< kStay — the StayPut{} precedent.
struct PointTarget { Vec2 point; };        ///< kInvestigate (D5).
struct AreaTarget { Vec2 center; float radius; }; ///< kAvoidArea (D6).

using ObjectiveTarget =
    std::variant<RoomTarget, EntityTarget, StayTarget, PointTarget,
                 AreaTarget>;
```

Payload names describe *what the target is* (room/entity/point/area), not
the kind of goal — they stay orthogonal to `ObjectiveType` so the triangle
type → kind → payload is legible at a glance. `ObjectiveTarget` is a
`PlayerOrder`-style closed sum: pure value data, fail-closed visits, one
alternative per target kind.

**Compile-time correspondence (D3):** a trait maps each payload to its
kind, a second trait maps each type to its payload, and asserts close the
loop —

```cpp
template <typename T> struct ObjectiveTargetTraits; // T → ObjectiveTargetKind
template <ObjectiveType Type> struct ObjectiveTargetOf; // Type → payload
// both primary templates deliberately undefined (fail-closed);
// specialisations wire the five shipped kinds in both directions
```

The asserts are **generative** — folds over every type/alternative, not
hand-written per type (implementation-round revision; see §7): (a) every
`ObjectiveType` appears in `kAllObjectiveTypes` exactly once, in declaration
order; (b) every type's registered payload carries exactly the kind its
`kObjectiveTargetKinds` entry requires; (c) the variant's alternative order
aligns with `ObjectiveType` declaration order (index `i` is type `i`'s
payload); (d) `kObjectivePayloadKinds` never drifts from the traits; (e) the
kind↔payload relation is a bijection; plus the three size asserts. Because
the folds instantiate `ObjectiveTargetOf` per type, adding a type without
its specialisation fails the build *at the add site* rather than failing
closed later at a consumer's use. The extensibility AC becomes a
compile-time guarantee rather than a code-review habit — and, being
generative, it covers kinds added *after* this ticket too.

No runtime validation lives here: whether an `EntityTarget` is a live
agent, whether an `AreaTarget`'s radius is sane, whether a `PointTarget`
lies in a known room — all instance-creation concerns for SIM-018/021
(the `spawnCharacter` validate-first posture), because only there does a
`WorldState` exist to validate against.

### 3.3 `ObjectiveDefinition`

```cpp
struct ObjectiveDefinition {
  ObjectiveType type;
  float priorityDefault = 0.0f;
  float urgencyDefault = 0.0f;
  ObjectivePersistence persistence = ObjectivePersistence::kPersistent;
};
```

An immutable **value**: copyable, no identity, no behaviour, no
`WorldState`. The definition/instance split (D2) puts the concrete target
on the instance side; what remains on the definition side is exactly the
ticket's list — type, priority/urgency defaults, persistence policy.

- **Immutability is structural**: the type is a plain aggregate with no
  mutator anywhere in the codebase; "immutable" here means the same thing
  it means for `CharacterDefinition` — no API exposes mutation, and
  instances hold their own copy (SIM-018), so runtime drift is impossible.
- **No `tryCreate`** (D8, the `CharacterDefinition` precedent): a type and
  two floats cannot be invalid in any way that matters before a consumer
  exists; when SIM-022 first scores them, it can demand finite values or
  introduce validated construction — the first-consumer rule.
- **Held by value, not by id** (D2/D8): instances copy the definition;
  there is no catalog, no definition-id domain, no synchronisation
  obligation. The struct is four small fields; copying is cheaper than
  indirection, and it keeps SIM-018 free of a store it would only read.
- **Member initialisers, not tables** (D8): `0.0f`/`kPersistent` are the
  single place a "default default" is spelled; per-type default *values*
  are SIM-020/022's tuning data when they consume these fields, added then
  as indexed tables if wanted.

### 3.4 Source and persistence

```cpp
enum class ObjectiveSource {
  kPlayer,   ///< Created from a player order (SIM-028's interpreter).
  kInternal, ///< Generated by the agent itself (SIM-020).
};

enum class ObjectivePersistence {
  kPersistent, ///< Survives plan interruption and replanning; ends only on
               ///< completion, abandonment or invalidation (SIM-018's rule).
  kTransient,  ///< Abandoned when its plan fails or its target becomes
               ///< unattainable (provisional — D7).
};
```

Neither enum is a policy key yet (no side tables), so neither carries a
`kCount` sentinel — sentinels exist to make indexed tables
compile-checked, and adding one without a table is noise. Both are
append-only: M6 scenarios may add `kScenario` (source), SIM-018 may refine
persistence (D7). `ObjectiveSource` is defined here and **recorded by
SIM-018 on instances** (D1) — the definition stays source-neutral, which is
what lets one definition serve the player and the agent alike.

### 3.5 What this ticket deliberately does not build

Worth stating as plainly as the gaps above, because the absence is the
design:

- **No instances, no status, no lifecycle.** `ObjectiveInstance` is SIM-018;
  nothing here tracks progress, validity or transitions.
- **No manager, no slots, no priorities between objectives.** SIM-019.
- **No generation, no candidates, no scoring, no selection.** SIM-020–023.
  The default fields exist for them; this ticket attaches no semantics.
- **No actions, no planner, no execution.** SIM-024–027. The include list
  (§3) makes "objectives are represented independently of actions"
  structural: `objective.hpp` cannot even name an action.
- **No events.** Lifecycle events belong to SIM-018, when there are
  transitions to emit. (events.hpp's pre-declared M2 payloads are
  action-side and stay untouched.)
- **No catalog, no store, no id domain.** D8. `ObjectiveId` in `ids.hpp`
  remains SIM-018's instance key.
- **No `WorldState` interaction of any kind.** The header compiles without
  world.hpp; determinism is vacuous because there is nothing to randomise
  or order.

### 3.6 Extensibility: adding a kind, end to end

The AC "objective types can be extended without changing the objective
manager's core lifecycle" is answered by the policy-key + structural-check
design. Adding, say, a `flee-threat` kind is:

1. one `ObjectiveType` enum value (append before `kCount`),
2. one entry in `kAllObjectiveTypes` (static_assert enforces — membership
   *and* order, generatively),
3. one entry in `kObjectiveTargetKinds` (static_asserts enforce),
4. one payload struct + one `ObjectiveTarget` alternative (order-aligned
   with the enum) + one `ObjectiveTargetTraits` specialisation + one
   `ObjectiveTargetOf` specialisation + one `kObjectivePayloadKinds` entry
   (the generative folds enforce all of them at the add site),
5. consumer-side handling where behaviour demands it (SIM-018 validity
   rules, SIM-020 generation, SIM-022 scoring) — each fail-closed by its
   own visit/assert pattern, so none can silently ignore the new kind.

The *manager* (SIM-019) needs no change: it stores instances keyed by
`ObjectiveId` and reads `definition.type` as an opaque policy key — the
same contract `ObjectiveManager` will have as the `KnowledgeBase` has to
`KnowledgeFact`. That is the property the AC asks for, made structural.

### 3.7 Determinism

Everything in the header is `constexpr` tables or value-initialised PODs:
no randomness, no iteration order, no world access, no allocation. The
vocabulary is bit-identical across runs by construction; determinism tests
for this ticket are the compile-time asserts plus trivial value tests
(§6). Real determinism questions (instance creation order, manager
iteration) arrive with SIM-018/019.

### 3.8 Guarantees

- Every `ObjectiveType` has exactly one required target kind, and every
  kind exactly one payload — enforced at compile time (D3).
- An `ObjectiveDefinition` is immutable by construction: plain data, no
  mutator, copied by value into instances; runtime drift is impossible.
- The objective vocabulary is independent of actions, orders, events and
  world state *structurally* (include-level), not by convention.
- Adding a kind fails the build if any part of the triangle is missing.
- No simulation state is created, read or modified; no event fires; nothing
  installs. The ticket's side-effect surface is empty.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/objective.hpp` | **New.** The whole vocabulary: §3.1–3.4. Header-only (inline constexpr tables); include list limited to `ids.hpp`, `vec2.hpp`, `<variant>`, `<cstddef>`, `<type_traits>`, `<utility>`, `<iterator>` (§3 — the last three serve the structural checks). |
| `tests/test_objective_definitions.cpp` | **New.** The vocabulary suite (§6). Named after the `test_room_definitions.cpp` precedent (SIM-008's ticket is the same shape: definitions-only). |
| `tests/CMakeLists.txt` | One line in the `barricade_tests` source list (after `test_orders.cpp`, keeping the ticket-order shape of the list). No new target, no new link. |
| `CONTEXT.md` | New **Objective** glossary term (§4.1 draft). |
| `docs/systems/objectives.md` | **Shipped** (revises this table: originally deferred to SIM-018 — the implementation round asked for the concepts documented, and a vocabulary page with a "deliberately absent" section is honest about what the layer is *and is not*). SIM-018 extends it with behaviour. |
| Core `CMakeLists.txt` | **Unchanged** — header-only, no new source file. |
| `orders.hpp`, `events.hpp`, `ids.hpp` | **Unchanged.** orders.hpp's forward references ("SIM-018/019 … replace this translation with objective creation") remain accurate; `ObjectiveId` stays SIM-018's. |

No existing file's behaviour changes; the diff is additive except the
glossary, one CMake line and the new systems page (§4 table).

### 4.1 `CONTEXT.md` addition (draft)

New section after **Orders**, matching the existing format:

> ### Objectives
>
> **Objective**:
> An agent's intended state of affairs — reaching a room, holding
> position, following, investigating, avoiding. An objective is the
> agent's durable *why*: it is independent of any plan or action
> pursuing it, survives their interruption, and ends only when
> completed, abandoned, or invalidated. Objectives originate from
> player orders or from the agent's own generation.
> _Avoid_: intent, mission, task

(The triad's other two members — *plan*, *action* — get their entries
when SIM-026/024 land and can define them against real behaviour; defining
all three now would freeze terminology ahead of the systems.)

### 4.2 New API surface at a glance

| Name | Kind | Role |
|---|---|---|
| `ObjectiveType` | enum class | The five objective kinds; closed, append-only; policy key |
| `kAllObjectiveTypes` | `inline constexpr` array | Every kind in declaration order; completeness asserts |
| `kObjectiveTypeCount` | `inline constexpr` | `kCount` as `std::size_t` — the generative checks' bound |
| `ObjectiveTargetKind` | enum class | What a target *is*: room / entity / none / point / area |
| `kObjectiveTargetKinds` | `inline constexpr` array | Required target kind per type, indexed by `ObjectiveType` |
| `RoomTarget`, `EntityTarget`, `StayTarget`, `PointTarget`, `AreaTarget` | structs | Target payloads — pure value data |
| `ObjectiveTarget` | `std::variant` | The closed sum of payloads; fail-closed visits; order-aligned with `ObjectiveType` |
| `ObjectiveTargetTraits<T>` | trait | Payload → required kind; primary template undefined (fail-closed) |
| `ObjectiveTargetOf<Type>` | trait | Type → payload; primary template undefined (fail-closed); generative folds instantiate it per type |
| `kObjectivePayloadKinds` | `inline constexpr` array | The kind of each variant alternative, in variant order — the derived join key |
| `kObjectiveKindsBijective` | `constexpr` bool | The kind↔payload bijection check (also: the generative fold helpers, header-internal) |
| `ObjectiveSource` | enum class | `kPlayer` / `kInternal` — recorded on instances (SIM-018, D1) |
| `ObjectivePersistence` | enum class | `kPersistent` (default) / `kTransient` — provisional (D7) |
| `ObjectiveDefinition` | struct | `{type, priorityDefault, urgencyDefault, persistence}` — immutable value |

No functions, no free helpers, no overloads: the surface is entirely
types and tables. (If SIM-020/028 want a `defaultObjectiveDefinition(type)`
helper later, it is one inline function over new indexed tables — the
`kFactStaleDurations` shape.)

## 5. Resolved questions

- **Why not put the concrete target on the definition?** D2 — "target
  requirements" vs instance-tracked target; immutable definitions must not
  embed mutable-world references; the SIM-010 split.
- **Why a separate `ObjectiveTargetKind` when the payload variant already
  discriminates?** The kind is the *requirement* side of the ticket
  ("represent target requirements") and the join key between type and
  payload; the variant index is the *value* side. SIM-018 validates a
  supplied target against the requirement without constructing one first.
- **Why five named enums instead of one variant-only model (the
  `PlayerOrder` shape)?** Orders are a closed instruction set with one
  translation site; objective types are a policy key with a growing set of
  indexed side tables (requirements now; generation, scoring, diagnostics
  later). The `KnowledgeFact` precedent — enum + indexed tables — fits the
  second shape; the `PlayerOrder` precedent fits the first. Both patterns
  still appear here: the enum/key side for types, the variant/sum side for
  targets.
- **Why no `ObjectiveDefinitionId`/catalog when characters have
  `AgentCatalog`?** D8 — no authored population this milestone; the five
  enum kinds are the whole library; `ids.hpp` pre-placed `ObjectiveId`
  (instances) and deliberately no definition domain. Revisit at M6
  scenarios, where authored goal libraries are the content.
- **Does this ticket amend the ticket text (as SIM-015 did)?** No. The
  shipped scope tracks the ticket text exactly; the only interpretive
  choices (D1 source-on-instance, D2 template model) are flagged for
  review rather than silently applied, and neither drops a requirement:
  source is defined, target requirements are represented.

### 5.1 Notes for downstream tickets

- **SIM-018 (instances):** an instance is expected to be `{definition (by
  value), ObjectiveTarget, status, progress, source, timestamps}` — the
  vocabulary here anticipates each piece. Instance creation validates the
  supplied target against `kObjectiveTargetKinds[definition.type]` and the
  payload's `ObjectiveTargetTraits` kind (D3 gives both halves); target
  validity rules (entity destroyed, room changed) consume the target.
  Lifecycle events (`ObjectiveStarted`/`Completed`/`Abandoned`/…) are
  declared then, in events.hpp, following the `ActionStarted`
  pre-declaration pattern.
- **SIM-019 (manager):** store instances keyed by the pre-placed
  `ObjectiveId`; `definition.type` is an opaque policy key — the
  extensibility contract (§3.6) is what keeps the manager's lifecycle
  stable as kinds are added.
- **SIM-020 (generation):** builds definitions + targets from
  `KnowledgeBase` only (plan principle 5); "avoid a known danger" mints
  `kAvoidArea` + `AreaTarget` from known entity positions; dedup rules
  compare `(type, target)` pairs — the payload structs are value types, so
  comparison is `operator==`-free only if fields lack it; adding
  `operator==` to the payloads is a trivial follow-up there if needed.
- **SIM-022 (utility):** consumes `priorityDefault`/`urgencyDefault`; if
  it demands finite values or per-type defaults, that is the first-consumer
  moment for validation and indexed default tables (D8) — not before.
- **SIM-024/025 (actions/planner):** goal conditions reference
  `ObjectiveType`; the objective header never names an action (AC1 is
  structural). The planner's "no-plan vs invalid-context" distinction
  consumes target validity, which is instance-side (SIM-018).
- **SIM-028 (integration):** `interpretOrder`'s body switches from
  movement commit to instance creation; its *signature* survives
  (SIM-015 §5.1). `MoveToRoom`→`kMoveToLocation`+`RoomTarget`,
  `StayPut`→`kStay`+`StayTarget` are the 1:1 mappings; a future follow
  order kind maps to `kFollow`+`EntityTarget`. The SIM-015 §5.1 open
  question (does the M1 direct-translation fast path stay?) is untouched
  by this ticket either way — it is an SIM-028 decision about bodies, not
  vocabulary.
- **SIM-029 (diagnostics):** type, source and persistence are stable
  structured keys for records; no free-form strings needed.
- **M6 scenarios (#59–064):** the ticket to revisit D8 — authored goal
  libraries are the case where a definition catalog (and
  `ObjectiveDefinitionId`) would earn its keep.

## 6. Verification

`tests/test_objective_definitions.cpp` (tagged `"[objective]"` like the
other core suites; named after `test_room_definitions.cpp`), `TEST_CASE`s
prefixed `"Objectives: …"`, following the orders/characters suite style —
no `SimHarness` needed: there is no world interaction to harness. The
suite pins the vocabulary and the triangle; behavioural verification
(instance creation, validity, lifecycle) belongs to SIM-018.

1. **Kind table completeness** — `kAllObjectiveTypes` holds the five kinds
   in declaration order (runtime `REQUIRE`s for all five; the header's
   generative fold enforces membership *and* order at compile time);
   `kObjectiveTargetKinds` maps each type to the expected
   `ObjectiveTargetKind` (runtime `REQUIRE`s for all five); every kind
   appears exactly once (bijection, asserted statically and by a runtime
   pairwise count over the table).
2. **Payload↔kind correspondence** — for each `ObjectiveTarget`
   alternative, `ObjectiveTargetTraits<T>::kKind` equals the table entry
   of the type requiring that kind (five `REQUIRE`s + the header's
   generative `static_assert`s); `kObjectivePayloadKinds` is pinned entry
   by entry (it had no coverage before the review round); the variant
   constructs, holds and visits each payload (fail-closed `std::visit`
   exercised — a missing alternative is a compile error, which is the
   point).
3. **Definition shape** — aggregate construction for each of the five
   types; member defaults (`0.0f`, `0.0f`, `kPersistent`) on
   default-initialised fields; copy semantics (a copied definition equals
   its source field-for-field; mutating the copy — including
   `urgencyDefault` — touches nothing else; value semantics, the
   immutability guarantee, pinned by the header's `is_trivially_copyable_v`
   and `is_aggregate_v` asserts); the struct is a pure aggregate, every
   field supplied by the creator or defaulted to a documented value — there
   is no "empty" definition to guard against (contrast the id domains,
   whose invalid sentinel exists precisely because ids *are* minted).
4. **Source and persistence vocabularies** — `kPlayer`/`kInternal` and
   `kPersistent`/`kTransient` are distinct values; the enums are
   `enum class` (no implicit int conversion — a `static_assert` or two).
5. **Independence (AC1)** — compile-level: `objective.hpp` includes only
   `ids.hpp`/`vec2.hpp` plus the standard headers §3 lists (asserted by
   the build itself — the test file includes `objective.hpp` and nothing
   else from the project); no action type is nameable from this header.
   Documented rather than runtime-asserted, since include hygiene is a
   build property.
6. **Determinism triviality** — the tables are `constexpr` and identical
   across two evaluations (`REQUIRE(kObjectiveTargetKinds[0] ==
   ObjectiveTargetKind::kRoom)` style spot checks); no state, so no seed.

The header's `static_assert`s are themselves tests — the compile failing
*is* the regression signal for a half-wired kind — and the suite above
pins the runtime-observable remainder. Expect the suite to be small and
fast; that is the correct shape for a vocabulary ticket (plan §6.1: the
test effort follows the behaviour, and the behaviour is SIM-018's).

## 7. Implementation record

Shipped as designed (§1–§6), with one structural revision and two
documentation additions made during the implementation/review round.

### 7.1 Files

- `include/barricade/world/objective.hpp` — new, header-only, as §3.
- `tests/test_objective_definitions.cpp` — new; 4 `TEST_CASE`s tagged
  `"[objective]"`.
- `tests/CMakeLists.txt` — one line after `test_orders.cpp`.
- `CONTEXT.md` — the **Objective** glossary term, verbatim per §4.1.
- `docs/systems/objectives.md` — new (revises §4: originally deferred to
  SIM-018; the implementation round asked for the concepts documented —
  a vocabulary page with a "deliberately absent" section is honest about
  what the layer is *and is not*). SIM-018 extends it with behaviour.
- Proposal — status line + §3.2/§3.6/§4.2/§6 reconciled with the shipped
  form (this section).

### 7.2 Deviations from the proposal text

1. **Generative structural checks replace hand-written per-type asserts**
   (§3.2 as amended). The proposal's asserts were sketched per type; both
   reviewers independently showed hand-written asserts do not survive the
   extensibility story: a *new* kind with a missing or mis-registered
   `ObjectiveTargetOf` compiled green, the variant-order alignment claim
   and the `kObjectivePayloadKinds` table had no enforcement at all, and
   `kAllObjectiveTypes` membership/order was claimed but only size-checked.
   The shipped checks are folds over every type/alternative
   (`kObjectiveTypesInOrder`, `kObjectiveTriangleAgrees`,
   `kObjectiveVariantAligned`, `kObjectivePayloadKindsAligned`, plus the
   bijection and size asserts), so they cover kinds added *after* this
   ticket and fail a half-wired kind at the add site. All six demonstrated
   mutants are now rejected (§7.4); the claim "structural, not
   conventional" is finally true of the whole triangle, not just its
   shipped slice.
2. **`docs/systems/objectives.md` ships now** (see §7.1).
3. **API surface grew by four names** beyond the original §4.2 table —
   `ObjectiveTargetOf`, `kObjectivePayloadKinds`, `kObjectiveKindsBijective`,
   `kObjectiveTypeCount` — all in service of deviation 1; the amended
   §4.2 table lists them. D3's "exact form is an implementation detail —
   the property is what matters" covers the choice; the properties are now
   stronger than proposed.
4. **Include list**: `<array>` dropped (unused); `<type_traits>`,
   `<utility>`, `<iterator>` added (the structural checks and `std::size`
   spelled explicitly). §3/§4 reconciled.

### 7.3 Review rounds

Two independent sub-agent reviews ran against the first implementation:

- **Code review** (verdict *Ready-with-minors*): no blockers/majors;
  confirmed the vocabulary matches the proposal/ticket verbatim, all §5.1
  downstream expectations are supported, and the suite is green. Findings
  all fixed: doc comments claiming two enforcements that did not exist
  (variant order, "every omission"); unused `<array>` + three-way include
  inconsistency; missing `"[objective]"` tag (house convention — every
  core suite tags); an unfalsifiable `urgencyDefault` check (now the copy
  mutates that field too); missing `AreaTarget::center.y` check; a
  `SUCCEED` filler (removed); `is_aggregate_v` assert added (§6.3).
- **Bug hunt** (verdict *Needs-work* → resolved): four majors, all the
  same root cause — structural checks hand-wired for the five types that
  existed at authoring time. Demonstrated with six header mutants (a
  sixth kind `kFlee` wired with and without `ObjectiveTargetOf`, wrong
  payload registration, swapped `kAllObjectiveTypes` entries, duplicated
  entry, reordered variant, permuted `kObjectivePayloadKinds`); two were
  invisible to asserts *and* tests. Fixed by deviation 1; every mutant is
  now rejected, and the bug hunt's own independent assert file passes on
  the fixed header. Its minor findings: `kAllObjectiveTypes` count-only
  assert (hardened — in-order fold); `<array>`/`<iterator>` include
  hygiene (fixed); thin fourth test case (SUCCEED removed); value-init
  note (documented in the header: value-initialisation yields a seemingly
  valid `kMoveToLocation` definition — instance validation is the gate).
  Its MINOR-2 (source-on-instance, D1) needs no code change: AC2
  ("originate from player orders or internal generation") is representable
  today and becomes behaviourally observable when SIM-018 records source
  on instances — recorded here so the gap is on file.

No finding was dismissed without a fix or a recorded reason.

### 7.4 Verification

- Full suite: **247 cases / 253,723 assertions, all passing** (baseline
  before SIM-017: 243 / 253,641 — delta is exactly the new suite).
- `[objective]` suite in isolation: **4 cases / 82 assertions**.
- Header under `-std=c++20 -Wall -Wextra -Werror`: clean.
- Mutation battery (each applied to a copy of the shipped header, compiled
  `-Werror`): all **6/6 rejected** — swapped/duplicated `kAllObjectiveTypes`
  (in-order fold), reordered variant (order-alignment fold), missing
  `ObjectiveTargetOf` (undefined-template instantiation at the add site),
  mis-registered `ObjectiveTargetOf` (triangle fold), permuted
  `kObjectivePayloadKinds` (alignment fold). Negative controls (tampered
  traits on shipped kinds) also rejected; unmutated header compiles.
- CMake edit verified by a real `cmake --build` of `barricade_tests`.