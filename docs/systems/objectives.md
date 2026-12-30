# Objectives

SIM-017 (M2 — Objectives and decision-making) adds the objective layer's
type vocabulary: the reusable types of goals agents pursue (see
[CONTEXT.md](../../CONTEXT.md) for the Objective term). SIM-018 adds the
runtime half: objective **instances** — one agent's live pursual of one
goal — with an explicit lifecycle, live-world validity rules and the
events that make objective state observable. SIM-019 adds the **manager**:
the per-agent holdings (one primary plus up to two secondary slots), the
`ObjectiveId` issuance authority, and the insertion / replacement /
suspension / removal rules that govern them. Navigation answers
*which rooms can be reached* ([navigation.md](navigation.md)); movement
answers *how an agent gets there* ([movement.md](movement.md)); orders
answer *what the player wants* ([orders.md](orders.md)); objectives answer
*what an agent wants, durably* — the thing an order or a self-generated
impulse mints, and the foundation every M2 consumer (instances, the
manager, generation, scoring, planning, execution) builds on.

## The idea

The plan's principle 6 states the triad this layer lives in:

> an objective describes **what** an agent wants to achieve, a plan
> describes a **proposed sequence**, and actions are **concrete
> operations**.

This ticket is the objective half only — and deliberately so: what ships
is an immutable, data-driven **vocabulary** with no behaviour, no state and
no events. M1's orders are spent the moment they land (`interpretOrder`
validates, routes and commits movement in one call, and no order object
survives); M2 needs a durable thing to recover *for*. Objective definitions
are that thing's type layer. The definition/instance split is the SIM-010
discipline at objective scale:

- a **definition** is the reusable *type* of an objective — which kind of
  goal it is, what target that kind requires, and its priority/urgency
  defaults and persistence policy;
- an **instance** (SIM-018) is one agent's live pursual — a definition held
  **by value**, plus the concrete target, lifecycle status and progress.

Instances copy definitions; nothing mutates a definition; there is no
catalog and no definition-id domain (a definition is four small fields —
copying is cheaper than indirection, and `ids.hpp`'s `ObjectiveId` is
reserved for instances).

## The vocabulary

`include/barricade/world/objective.hpp`, header-only.

| Objective type | Required target | Payload | Meaning |
|---|---|---|---|
| `kMoveToLocation` | `kRoom` | `RoomTarget { RoomId room }` | reach a room (M1: the `MoveToRoom` order) |
| `kFollow` | `kEntity` | `EntityTarget { EntityId entity }` | track and stay with an agent |
| `kStay` | `kNone` | `StayTarget {}` | hold position (M1: the `StayPut` order) |
| `kInvestigate` | `kPoint` | `PointTarget { Vec2 point }` | go to a known disturbance and look around |
| `kAvoidArea` | `kArea` | `AreaTarget { Vec2 center; float radius }` | keep out of a known or feared region |
| `kAttack` | `kEntity` | `AttackTarget { EntityId entity }` | strike a known entity in the same room (SIM-044) |
| `kRetreat` | `kEntity` | `RetreatTarget { EntityId entity }` | withdraw from a just-attacked entity (SIM-044) |
| `kHide` | `kNone` | `HideTarget {}` | conceal oneself — the acting agent's own concealment state is the goal (SIM-045) |
| `kSearchArea` | `kPoint` | `SearchAreaTarget { Vec2 point }` | search a position for concealed agents — the payload is the last-known position the rule grounds on (SIM-045) |

The first five kinds are the plan's M2 list. SIM-044 appended the two
threat kinds — the enum's first additions since its founding: `kAttack`
(**persistent** — the pursuit family's posture: a committed intent to
attack survives plan interruption; the persistence differential handles
the rest) and `kRetreat` (**transient** — the withdrawal beat is transient:
a failed plan abandons it rather than sticking). Both are entity-targeted
like `kFollow`, each with its **own distinct payload** (`AttackTarget` /
`RetreatTarget` — the `ObjectiveTarget` variant keeps one alternative per
*type*, so every `std::get` stays unambiguous). The two M1 order kinds map
1:1 onto them (`MoveToRoom` → `kMoveToLocation`, `StayPut` → `kStay` —
orders.hpp's promise); `kFollow` re-enters the codebase at SIM-017, as
SIM-015's scoping decision R2 deferred it ("it re-enters as an objective
type and an action").

SIM-045 appended the second pair — the concealment beat and the
same-room search. `kHide` is **target-less** (`HideTarget{}` — the
`StayTarget{}` precedent: the acting agent hides **itself**; no entity, no
room, no point) and **transient** (the `kRetreat` precedent — a failed
plan abandons the beat). `kSearchArea` carries a **point**
(`SearchAreaTarget` — `PointTarget`'s shape but a **distinct type**: the
SIM-044 one-alternative-per-type rule; sharing `PointTarget` would make
`std::get` ambiguous) and is **persistent** (the `kSearchLastKnown`
precedent — a committed search intent survives plan interruption). The
triangle extends the SIM-044 sharing further: `kHide` shares `kStay`'s
`kNone` *kind* and `kSearchArea` shares `kInvestigate`'s `kPoint` *kind*,
with the payloads staying distinct. The `Hide` player order (SIM-045,
[orders.md](orders.md)) commits `kHide`; the `kSearchHidden` generation
rule commits `kSearchArea`.

`ObjectiveType` is a closed, append-only enum and a **policy key** (the
`KnowledgeFact` pattern): later tickets look things up by type — target
requirements now, generation rules (SIM-020), scoring weights (SIM-022) and
diagnostic handling (SIM-029) later. It is deliberately not a storage key:
concrete target data lives in the payloads, so the key→type link is
structural, not a convention.

## The type↔kind↔payload triangle

Every objective type requires exactly one kind of target, and every payload
carries exactly one kind. SIM-017 checked the correspondence as a **strict
bijection** (no two types share a kind); SIM-044 relaxed it to a
**coverage check** — a kind may be required by several types (`kEntity` is
now required by `kFollow`, `kAttack` and `kRetreat`; every kind some type
requires is carried by a payload, and every payload kind is required by a
type — no orphan in either direction) — while each type keeps its **own
distinct payload**. SIM-045 extends the sharing further: `kNone` is
required by `kStay` **and `kHide`**, `kPoint` by `kInvestigate` **and
`kSearchArea`** — again the payloads stay distinct types. The
correspondence is **structural, not conventional**,
checked at compile time:

- `kObjectiveTargetKinds` is indexed by `ObjectiveType` — one required kind
  per type (the `kFactStaleDurations` precedent), with completeness asserts;
- `ObjectiveTargetTraits<T>` maps each payload to its kind;
  `ObjectiveTargetOf<Type>` maps each type to its payload — both primary
  templates are deliberately undefined, so an unregistered type or payload
  does not compile (fail-closed);
- **generative** `static_assert` folds — folded over every type, not written
  per type, so they cover kinds added later too — tie everything together:
  every type's registered payload carries exactly its required kind, the
  variant's alternative order aligns with `ObjectiveType` declaration order,
  `kObjectivePayloadKinds` never drifts from the traits, and
  `kAllObjectiveTypes` holds every type exactly once in order;
- a constexpr coverage check (`kObjectiveKindsCovered`) guarantees no
  orphan kind and no orphan payload in either direction (SIM-044's
  relaxation — the strict "no two types share a kind" clause is gone).

A half-wired kind — a type without a payload, a payload without a trait, a
requirement table missing an entry, a missing or mis-registered
`ObjectiveTargetOf` specialisation — **fails the build at the add site**.
That is the ticket's extensibility acceptance criterion made structural:
adding a kind is enum value + table entries + payload + two trait
specialisations, with the generative folds catching every omission;
consumers treat the enum as an opaque policy key, so the objective manager's
core lifecycle (SIM-019) never changes when kinds are added.

`ObjectiveTarget` itself is a `PlayerOrder`-style closed `std::variant`:
pure value data, fail-closed visits, one alternative per `ObjectiveType`
(SIM-044: `kAttack` and `kRetreat` share the `kEntity` *kind* with
`kFollow` but carry distinct payload types, so the alternatives stay
distinct), with the alternative order deliberately aligned with
`ObjectiveType` declaration order (asserted).

## The definition

```cpp
struct ObjectiveDefinition {
  ObjectiveType type;
  float priorityDefault = 0.0f;
  float urgencyDefault = 0.0f;
  ObjectivePersistence persistence = ObjectivePersistence::kPersistent;
};
```

A plain aggregate value: copyable (asserted trivially copyable), no
identity, no behaviour, no `WorldState` — it cannot even name an action, so
"objectives are represented independently of actions" is an include-level
fact. No concrete target lives here (targets reference mutable world facts —
an entity that can die, a room that can change — and immutable definitions
must not embed them); no validation factory either (the `CharacterDefinition`
precedent — validation lands with SIM-022, the first consumer that scores
these fields).

## Source and persistence

- **`ObjectiveSource`** (`kPlayer`, `kInternal`) — where an objective came
  from. Defined here, **recorded on instances** by SIM-018: a definition is
  source-neutral, which is what lets one definition serve a player order and
  an internally generated goal alike. M6 scenarios may append `kScenario`.
- **`ObjectivePersistence`** (`kPersistent` default, `kTransient`) — how an
  objective weathers plan interruptions. Provisional: SIM-018's lifecycle
  is the ticket that defines when objectives end, and may refine the values
  (append-only). `kPersistent` matches SIM-018's stated rule — an objective
  is preserved when its plan is interrupted, unless the objective itself is
  no longer valid.

Neither enum carries a `kCount` sentinel: sentinels exist to make indexed
side tables compile-checked, and one without a table is noise. SIM-018
records the source on instances (below) and refined neither value. The
*differential* persistence semantics — a `kTransient` objective ending when
its *plan* fails — landed with SIM-026's plan-failure signal
(`ObjectiveAbandonReason::kPlanFailed` and `PlanManager::failPlan`).

## Instances and lifecycle

`include/barricade/world/objective_instance.hpp` (+ its implementation
TU). An **instance** is one agent's live pursual of one goal — the
definition held **by value**, plus the concrete target, lifecycle
status, progress and runtime context:

```cpp
struct ObjectiveInstance {
  ObjectiveId id;                 // supplied by the holder (SIM-019 mints)
  AgentId owner;                  // whose goal this is (SIM-042: any agent)
  ObjectiveDefinition definition; // the type, by value
  ObjectiveTarget target;         // the concrete target (the variant)
  ObjectiveStatus status;         // lifecycle position
  float progress = 0.0f;          // [0,1]; consumer-written
  ObjectiveSource source;         // kPlayer / kInternal — SIM-017 D1
  SimTimePoint startedAt{};       // when startObjective activated it
};
```

A pure, trivially-copyable aggregate (asserted): holders store instances
**by value**, and copies are independent. The tracked runtime context is
deliberately minimal — `owner`, `source`, `startedAt` — and every
omitted piece (suspension history, a validity cache, an abandonment
reason field) waits for its first consumer.

### The creation contract

`startObjective` is the **only** way an instance comes into existence.
It validates, in a fixed order — owner (a live character, the
`interpretOrder` precedent) → id (not the invalid sentinel; the holder
mints, this function checks) → target kind (the variant holds exactly
the payload the definition's type requires — the runtime face of the
triangle above) → target semantics (the live-world validity rules
below) — and then populates the instance **active** and publishes
`ObjectiveStarted`. Any rejection leaves the out-parameter untouched
and publishes nothing; rejections are caller-side result values, never
silent.

The contract is *enforced*, not just documented: the four transitions
check `instance.id.valid()` **before** the status guard, because
`kActive` is the status enum's zero value — a default-constructed
(garbage) instance must never read as active. It is rejected by every
transition with `kInvalidInstance`.

### The lifecycle

```cpp
enum class ObjectiveStatus { kActive, kSuspended, kCompleted, kAbandoned };
```

Four values, exactly the ticket's list; `kActive`/`kSuspended` are
non-terminal, `kCompleted`/`kAbandoned` are terminal and absorb every
further transition. There is deliberately **no invalid status**:
invalidity is a *query* result, and an invalid objective is ended
through the normal abandon path — one terminal abandon path, not two.
The complete transition relation is the spec:

| Operation                | From             | To          | Published event      |
|--------------------------|------------------|-------------|----------------------|
| `startObjective`         | — (creates)      | `kActive`   | `ObjectiveStarted`   |
| `suspendObjective`       | `kActive`        | `kSuspended`| `ObjectiveSuspended` |
| `resumeObjective`        | `kSuspended`     | `kActive`   | `ObjectiveResumed`   |
| `completeObjective`      | `kActive`        | `kCompleted`| `ObjectiveCompleted` |
| `abandonObjective(reason)` | `kActive`, `kSuspended` | `kAbandoned` | `ObjectiveAbandoned` |

The semantic edges, each pinned by a test:

- **Suspension preserves everything** — every tracked field survives
  intact; a suspended objective is set aside, not diminished (the
  ticket's "temporary interruption does not automatically destroy an
  objective"). Resume does not reset progress.
- **Complete is defined only from `kActive`**: completion is the
  outcome of *pursuit*, and a suspended objective is not being pursued
  (abandon it instead — abandon is defined from both non-terminals).
- **Terminals absorb**: every transition from a terminal status is
  `kWrongStatus`, silently — no state change, no event.
- **Progress reaching 1.0 auto-completes nothing**: *what counts as
  done* is a planner/executor judgement (SIM-027's); `completeObjective`
  is its explicit report.

### Validity: identification, separate from ending

`checkObjectiveValidity` is a **const query against the live world** —
never knowledge, never cached on the instance. The per-kind rules:

| Type               | Valid iff                                                          |
|--------------------|--------------------------------------------------------------------|
| `kMoveToLocation`  | the room exists in the **blueprint** (the durable authority; matches the M1 order path) |
| `kFollow`          | `findAgent` resolves the entity as a live **agent** (SIM-017 D4's delegation — world objects are entities and are no one's follow target) |
| `kStay`            | always                                                             |
| `kInvestigate`     | the point is finite (both coordinates)                             |
| `kAvoidArea`       | centre finite ∧ radius finite ∧ radius > 0                         |
| `kAttack`          | `findAgent` resolves the entity as a live **agent** (SIM-044 — the `kFollow` arm's rule mirrored exactly; the payloads are distinct, the rule is one) |
| `kRetreat`         | `findAgent` resolves the entity as a live **agent** (SIM-044 — as `kAttack`) |

The rules answer the ticket's "target destruction, target movement or
changed conditions" explicitly:

- **Target destruction invalidates** — a destroyed follow target is the
  one runtime invalidation case (rooms are never destroyed in M1/M2;
  blueprints only grow, so room-loss is creation-time only).
- **Target movement never invalidates** — an entity that moved is
  still the entity the goal is about; where it is now is *knowledge*
  (SIM-021's territory), not identity. Points and areas are values and
  cannot move. This is load-bearing for SIM-025: replanning, not
  invalidation.
- **Knowledge staleness is not world-validity** — the query reads no
  `KnowledgeBase`: an objective cannot be invalidated by what the agent
  merely *stopped believing*; it dies only when the world stopped having
  it. Belief filtering is SIM-021's half of candidate invalidation.

Invalidity is **identified** by the query and **ended** separately: the
holder composes `checkObjectiveValidity` →
`abandonObjective(kTargetInvalid)`. Nothing auto-terminates — resume in
particular never re-checks validity and never destroys — so an
interruption cycle (suspend → resume) is never a hidden destruction
path. The rules are consumed fail-closed via `std::visit`: a new target
alternative without a registered rule fails the build, at the add site.

### Persistence at this layer

The definition's persistence policy rides along on every instance, read
by nobody here. What SIM-018 fixes: **suspension never ends an
objective under either policy**, and **invalidity ends it under either
policy** (via the composed path above). The differential semantics — a
`kTransient` objective ending when its *plan* fails, a `kPersistent` one
surviving replanning — landed with SIM-026: `PlanManager::failPlan` reads
the policy and ends a `kTransient` objective through the `kPlanFailed`
abandon reason (planning.md, *Plan management → The persistence
differential*).

### Events

Five payloads join the [event catalog](event-system.md) (the
three-place change: payload + trait + `AnyEvent`):
`ObjectiveStarted`, `ObjectiveSuspended`, `ObjectiveResumed`,
`ObjectiveCompleted`, `ObjectiveAbandoned` — each carrying
`{objective, owner}` (the `ActionStarted{action, actor}` shape, so
handlers route per-agent without a lookup), and the abandoned one
carrying its closed `ObjectiveAbandonReason` (`kExplicit`,
`kTargetInvalid`, `kSuperseded` — appended by SIM-019's replacement rule,
the value SIM-018's D7 reserved — and `kPlanFailed`, appended by SIM-026's
plan-failure differential). The reason rides on the event and is stored
nowhere else: the instance is live state, the event is the record channel.
Invalidation is deliberately **not** a separate event — it is not a
transition, and what the world needs recorded is the ending. The
`ObjectiveId` in a payload is data: the manager mints ids (below), but no
registry stands behind them and no consumer may assume one "resolves".

### Independence from plans and actions

The ticket's fourth acceptance criterion holds twice over:

- **Structurally**: `objective_instance.hpp` includes only `ids.hpp`,
  `time.hpp`, `objective.hpp` and two standard headers — no movement,
  order, plan or action header. The instance struct cannot hold an
  action or a plan, and no movement, order or event *type* is nameable
  from the header (`ActionId` alone stays nameable via `ids.hpp`, which
  defines every id domain in one place — nothing in this layer
  references it). The dependency on the event
  catalog runs one way only (the catalog includes the instance header
  for the abandon reason; never the reverse), so the graph stays
  acyclic.
- **Behaviourally**: a character with movement executing whose
  objective is suspended keeps moving — the movement runs to completion
  and the objective is untouched. The objective layer neither sees nor
  steers the movement system (pinned by a test).

## The manager: holdings and rules

`include/barricade/world/objective_manager.hpp` (+ its implementation
TU). SIM-018 left three questions open — *who holds the instances, mints
their ids, and when they sweep* — and the manager answers the first two.
It is held **by value** inside `WorldState` (one owner per state
category, the world's ownership contract), reached through
`world.objectives()`; it holds no world reference of its own — every
method takes `WorldState&` as a parameter, the access contract like
everywhere.

### Holdings: slots, not a list

Each agent's holding is an `ObjectiveSet`: **one primary slot plus two
secondary slots** — a hard capacity of three *held* intentions — stored
in a map keyed by `AgentId` (SIM-042 widened the owner domain from
characters to agents; threats hold through the same manager). Every entry
is an `ObjectiveEntry`: the
instance **by value** (SIM-018's trivially-copyable guarantee is what
makes this cheap and copy-safe), plus the two manager-side facts:

```cpp
struct ObjectiveEntry {
  ObjectiveInstance instance; // the held instance, by value
  float priority;             // explicit committed importance (below)
  ObjectiveSlot slot;         // kPrimary / kSecondary — standing
};
```

A set exists in storage **only while it holds something**: when an
agent's last holding leaves, the agent's map entry is erased
(erase-on-empty), so "holds nothing" and "no entry" are one fact. The
holding invariant is maintained structurally: every held instance has a
valid id and a **non-terminal** status — entries enter only through a
successful `startObjective`, and the terminal wrappers erase on success.
Terminal instances are never held; they are ended events, not state.

### Issuance

The manager is the `ObjectiveId` authority: a **per-world monotonic
counter starting at 1** (the `AgentCatalog` shape exactly — it never
issues the invalid sentinel, and exhaustion is a checked result). Ids
consumed by a *failed* start are not reused — a documented, harmless gap
(ids are opaque; ordering is the only thing raw values carry, and
monotonicity survives gaps). Each `WorldState` owns its own manager, so
issuance is per-world by construction.

### The four rule families

The ticket's own list — insertion, replacement, suspension, removal —
plus the queries:

- **Insertion** (`insertObjective`): a fixed check order — owner →
  capacity → priority → issuance → `startObjective` → auto-placement
  (primary if empty, else the first empty secondary). A full set is a
  **rejection** (`kSlotsFull`), never an implicit eviction: the ticket
  names replacement as a separate rule, and evicting on insert would hide
  a loss decision inside a call the caller believes is additive. The
  manager is type-blind — the rules never branch on `ObjectiveType`
  (SIM-017's extensibility criterion pays off here).
- **Replacement** (`replaceObjective`): id-addressed and
  **make-before-break** — the new instance is created, validated and
  published *before* the displaced is ended, so a failed replacement
  cannot corrupt any holding (the ticket's "replacing one objective does
  not corrupt unrelated objectives" is unreachable by construction, not
  tested into existence). The displaced is abandoned with the reserved
  `kSuperseded` reason; the event order is deterministic —
  `ObjectiveStarted` (new) then `ObjectiveAbandoned` (old). The new
  objective always belongs to the displaced's owner: replacement is one
  agent changing its mind, not a transfer.
- **Suspension** (`suspendObjective` / `resumeObjective`): locate +
  delegate to the instance layer. The **slot keeps its occupant**
  (capacity is three *held* intentions — a suspended objective is still
  that agent's intention; freeing its slot would orphan it), and a
  suspended objective is **not eligible**. Suspending never promotes
  anything (an interruption cycle is never a hidden *promotion* path);
  resuming into an empty primary slot does enforce the invariant (below).
  Suspension never re-checks target validity (SIM-018 D4).
- **Removal** (`completeObjective` / `abandonObjective` /
  `purgeAgent`): the terminal wrappers are *delegate + erase* as one
  unit — the instance transition publishes the ending, the erase frees
  the slot (and the agent's entry if that was the last holding).
  `purgeAgent(world, owner)` reclaims an agent's entries — abandoning
  each held objective with `kExplicit` in slot order, then erasing the
  entry — and deliberately works on **dead** owners (reclaiming a dead
  agent's set is its primary job; the blueprint editor's `removeAgent`
  is the recorded consumer).

**Auto-promotion** is part of the removal rules, stated as a
**postcondition of every state-changing operation**: after any
operation, if the primary slot is empty and an eligible holding exists,
the best eligible secondary is promoted — highest priority wins, ties
break to the lowest id (a total order over finite-guarded priorities ×
unique ids). The promoted entry keeps every field and moves to the
primary slot; the promotion publishes **no event** (slot standing is
queryable state, and the ending that triggered it is already recorded).
The manager does not leave "committed to nothing" while holding pursuable
intentions: the invariant it maintains is *"if any eligible holding
exists, the primary slot is occupied"*.

A fifth family arrived with SIM-023 — **promotion**
(`promoteObjective`): the fill-or-swap slot movement SIM-019 deferred to
its first consumer. A `kActive` guard (a suspended entry rejects — it is
not eligible), an idempotent no-op when already primary, no event (slot
movement is queryable state), and the cascade never fires: promotion
never empties the primary slot. Selection calls it when a held secondary
wins; there is no *demote* API (the first-consumer rule — see Selection
below).

### Queries: current and eligible

The ticket's fifth detail. **Current** — `findSet(owner)` (the agent's
whole holding; null iff unknown, dead or holding nothing) and `find(id)`
(const and mutable forms — the mutable one is the sanctioned path for
consumer-owned writes like the executor's `progress`). **Eligible** —
held ∧ `status == kActive`; `ObjectiveSet::eligibleCount()` answers the
count, and per-entry eligibility is the public status field (the rule is
one comparison; a named predicate would hide it). Eligibility says
nothing about *validity*: an eligible objective can have a dead target
until the sweep (SIM-021) ends it through the wrappers — identification
and ending stay separate (SIM-018 D4).

**Dead = invisible**: `insertObjective` validates the owner directly;
the id-addressed operations inherit the check through the queries'
dead-owner filtering — a dead owner's holdings are invisible, so they
are `kUnknownObjective` (there is no separate dead-owner rejection).
`purgeAgent` is the one documented exception. Correctness does not
depend on cleanup timing: the registry's generational tokens make a
destroyed character's id unresolvable, so a dead agent's stale entry can
never be inherited by a live character; stale entries cost memory only.

### Priority: committed importance, not a score

Every holding carries an explicit `float priority` the caller passes at
insertion/replacement — a **required parameter** (there is no silent
default; the manager never reads `definition.priorityDefault`, which
stays the seed it was billed as, for the first scorer, SIM-022).
Non-finite priorities are rejected at the boundary: the promotion rule
is a total order only over finite values. Priority orders *decisions*
(the cascade's promotion rule), never *layout* (secondaries stay in
insertion order — a determinism fact, not semantics). It is **never**
compared across agents: each agent's set is independent, and cross-agent
importance is a group-system question (SIM-034/049), not a storage one.

### Storage separate from scoring

The ticket's fourth detail, as three structural guarantees: the API has
**no scoring surface** (no score/weight/utility concept is nameable from
the header — the include list makes it so); the manager is **not a
candidate pool** (it holds *accepted* objectives only — SIM-021's
candidate set is assembled from `findSet` plus the generator's own
unaccepted candidates, so scoring can weigh candidates the agent does
not hold); and priority is committed importance used by the manager's
own rules, never a per-candidate evaluation (SIM-022's territory —
neither reads the other's numbers).

### The manager publishes no events

Every event a manager operation causes is published by the **instance
layer**, in the documented orders. Slot movement — insertion placement,
replacement swap, auto-promotion — is *not* a lifecycle transition: it
is queryable state (`ObjectiveEntry::slot`), and diagnostics (SIM-029)
diff queries/events rather than needing an `ObjectivePromoted` payload.
Adding events for it would multiply the catalog for a concept the ticket
never asks to be observable.

## Generation: where self-wants come from

SIM-020 adds the pipeline's **first producer**. The decision pipeline
runs in seven stages — generate → collect → score → select → plan →
execute, one ticket each (SIM-020–028, with SIM-021/022 splitting the
middle) — and generation is stage 1, the only stage that *runs in a turn*
today (SIM-021 adds stage 2 — collect — as a callable library; see
Candidates below; the decision chain composes at SIM-023 as a library
— see Selection below). Its
whole job is to turn *available knowledge and state* into candidate
objectives and hand them to the manager under the same contract every
other producer uses: commit when there's room, never overwrite.

### The rule table

`generatePersonalObjectives(WorldState&)` and `generateThreatObjectives(WorldState&)` are phase-4 simulation systems (canonical order **#8** and **#9** — the threat walk runs immediately after the character walk, before the decision loop). Each turn they walk live agents in ascending token order and, for each, consult a constexpr table of **generation rules** — `kGenerationRules[]`, one row per `GenerationRuleId`. Each row is a complete decision: the definition to propose, the priority to commit with, and the rule id that produced it (provenance rides on every `ObjectiveCandidate`). The table is the seam the decision model will be tuned through: changing *what agents want* is a table edit plus a rule body, never a scheduler or manager change.

**SIM-042 widened the table to all agents.** It now holds **nine** rules
under one vocabulary (SIM-044 appended the threat's `kAttackTarget` and
`kRetreatTarget`; SIM-045 the threat's `kSearchHidden` and `kHideSelf`),
but dispatch is **kind-scoped**: the character walk
(`generatePersonalObjectives`, the `CharacterState` view) fires only the
character rule; the threat walk (`generateThreatObjectives`, the
`ThreatState` view) fires only the threat rules. The owner domain is
`AgentId` (SIM-042's widening), so threats hold objectives through the same
manager and the same produce → dedup → commit-or-pool discipline —
`commitGeneratedCandidates`, the shared commit step both walkers compose.
The character rule — `kRemainWithGroup`: *if I freshly believe a live
character is in my room, I want to remain with them* (the lowest-token such
character, as the total order) — outputs a `kFollow` objective. The eight
threat rules are documented under Threat generation below.

A **per-agent overload** — `generatePersonalObjectives(WorldState&, CharacterId)` — runs the same discipline for a single character: the same rule-table consultation over that agent's own state and beliefs, with the run-start pool reset (D3) scoped to that agent's entry, so every other agent's holdings and pooled candidates are untouched. Invalid, dead or foreign owners are no-ops (the D12 liveness boundary). The scheduler registers the world-wide form; the per-agent form is the handle per-agent callers use — the blueprint editor's Generate button runs one character's rules, not everyone's. Step turn's world-wide generation is unaffected. There is deliberately **no per-threat overload** (the first-consumer rule: no threat editor surface exists yet).

Appending a rule is a six-step recipe — one `GenerationRuleId` value, one `kAllGenerationRules` entry, one `kGenerationRules` row, one rule body **in the matching kind's dispatcher** (the character walk's `generateCandidates` or the threat walk's), **one `rulePremiseHolds` premise case** (SIM-021: a missed case silently excludes the rule's candidates — the fail-closed default makes the step load-bearing), and the count pin in the generation test — documented in the SIM-021 proposal (§5.1); the structural invariants (finite priorities, table covers every id, generative id order) are `static_assert`ed so the append cannot quietly break the framework.

### Threat generation (SIM-042; extended by SIM-044/045; retuned by SIM-104)

`generateThreatObjectives(WorldState&)` is the threat half of the producer. Each threat consults the same rule table over its **own** `ThreatDefinition` (the capability gates and preference scales — authored data, reached through `findThreatDefinition`), its own `AgentState` (its room), its own `KnowledgeBase` and (since SIM-044/045) its own `ThreatState` / `ConcealmentState`:

| Rule | Gate | Trigger (the threat's own knowledge) | Output | Priority |
|---|---|---|---|---|
| `kPursueTarget` | — | a fresh belief about a live character believed **here** | `kFollow` on the lowest-token qualifier | 0.7 |
| `kInvestigateDisturbance` | — | a hearing within the retention window | `kInvestigate` at the most recent heard point | 0.6 |
| `kSearchLastKnown` | `canSearch` | a fresh belief about a live character believed **elsewhere** | `kInvestigate` at the last-known position | 0.5 |
| `kGuardLocation` | `canGuard` | **no** fresh belief about any live character | `kStay` — hold position | 0.3 |
| `kAttackTarget` | `canAttack` | a fresh belief about a live character believed **here**, and the believed room still equals the agent's own room | `kAttack` on the lowest-token qualifier | 0.9 |
| `kRetreatTarget` | `canRetreat` | the pending-withdrawal record present (`ThreatState.retreatFrom`, set at each attack resolution) and its target a live character | `kRetreat` on the record's target | 1.0 |
| `kSearchHidden` | `canSearch` | a fresh belief about a live character believed **here**, and the belief's `lastObserved` **older than `kSearchSightGap`** (the unobserved-gap gate — below) | `kSearchArea` at the belief's `lastKnownPosition` (lowest-token qualifier, zero or one) | 0.8 |
| `kHideSelf` | `canHide` | **no** fresh belief about any live character (the guard rule's negative trigger) **and** the threat's own concealment not hidden | `kHide` — lurk (`HideTarget{}`) | 0.35 |

**The pursue-vs-search discriminator is the room** the belief places the character in, not the belief's age: `updateKnowledge` prunes fully-stale entries before generation runs in the same turn, so every surviving belief is fresh, and a belief in another room is what makes search fire while pursue stays silent. `factIsStale` remains the rules' freshness gate, load-bearing when per-fact windows diverge. Investigate is entity-agnostic (it reads the hearing log, so any heard disturbance fires it); pursue, search, guard and attack read the belief index and gate on `findCharacter` — a threat will not pursue, search or attack another threat. Guard is the **negative trigger**: what a threat wants when nothing fresher does (a threat's `kStay` is `kStay` — hold position, not flee; SIM-042 D4).

**SIM-044's two rules continue the signal-freshness ordering** (the two
priorities retuned by SIM-104 — see the composition note below): a fresh
attack target (0.9) beats a fresh pursuit (0.7), and a pending withdrawal
(1.0) ranks above both. The attack rule mirrors `pursueTarget`'s body with
two recorded differences: the output is the `kAttack` definition, and the
**same-room condition is in the premise** — the attack's validity is
position-dependent, so a candidate whose believed room has drifted from the
agent's room is excluded at collection, no churn (pursuit's premise omits
it deliberately: the pursuit goal — the believed room — stays meaningful
across rooms; the objective drives the movement). The retreat rule reads
the threat's **own** `ThreatState` (the drawer's first landing): the
record is present at generation and collection and **consumed only at
commit** — the decision loop's `ObjectiveStarted` subscription clears it
when a `kRetreat` objective commits ([decision-loop.md](decision-loop.md)),
so the premise stays consistent across the pipeline.

**SIM-045's two rules split the hidden case from the visible one.**
`kSearchHidden` mirrors `searchLastKnown`'s body — the same gates
(definition, capability, own knowledge, own state, the self-skip, the
`findCharacter` target gate, the freshness gate, the lowest-token
qualifier, zero-or-one, own knowledge only) — with the room check
**inverted** (believed HERE; `kSearchLastKnown` owns the elsewhere case)
and the trigger extended with the **unobserved-gap gate**: the belief's
`lastObserved` older than `kSearchSightGap` (`SimDuration{2}` —
threat_objectives.hpp:132, an isolated placeholder SIM-063 tunes; the age
comparison mirrors `factIsStale`'s strictly-past posture verbatim) means
the threat has **lost sight** of the target — the search owns the case,
while pursue/attack own the visible case (a target observed within the gap
is pursued or attacked by the fresh-belief rules). The gap re-check runs
at **collection** too (`rulePremiseHolds` — objective_generation.cpp:508+
re-reads the SAME constant: one trigger's two measurement points) and the
`kHideSelf` premise re-measures the same way (the candidate carries no
target data — `HideTarget` is empty — so the premise IS the trigger).
`kHideSelf` mirrors `guardLocation`'s body — the negative trigger (no
fresh character belief) with the `canHide` gate in place of `canGuard`,
plus the **own-concealment gate** (the `retreatFrom` precedent — the rule
reads the threat's OWN state, never another agent's): already concealed →
the premise fails, no churn. Both rules are **belief-only** (the consumer
contract below — `findAgent` never as a target's location); the executor's
search contest re-checks truth at resolution ([threats.md](threats.md),
*Hiding and detection*). Persistence follows the types' policy: the
committed search intent is `kPersistent`, the hide beat `kTransient`.

**SIM-104 resolved the composition tension (SIM-044 Finding 2).** The
retreat mechanism was whole end to end since SIM-044 — the attack
resolution sets the record → the rule fires on `canRetreat` + the record
→ the deterministic destination (the lowest-`RoomId` navigation-adjacent
room of the agent's current room that is **not** the believed target's
room — belief-vs-truth holds: the threat flees from where it *believes*
the target is) → `kMove` execution → the record consumed at commit → the
leaf-room edge (`kNoPlan{kGoalUnsatisfiable}`; the `kTransient`
abandonment resolves the hold) — but SIM-044's shipped six-factor scoring
favored a fresh attack candidate over the retreat every cycle, so the
"hit-and-run" (attack, then withdraw) did NOT compose while the victim
was attackable: the retreat executed only once attack candidates stopped
(belief staleness, or the victim gone). **SIM-104 retunes the arithmetic
— the `kRetreatTarget` priority to 1.0, the `kAttackTarget` priority to
0.9, and the `kRetreat` scoring row to `{1.0, 0.9, 0.7}` (the scoring
rows below) — and the hit-and-run composes.** The binding comparison is
the post-swing shape: at the turn after an attack resolves, the attack
objective is re-committed as PRIMARY (utility 0.67) while the retreat
candidate sits in a SECONDARY slot (utility 0.755); 0.755 > 0.67 + the
0.05 switch margin (SIM-023's hysteresis), so selection promotes the
retreat and the threat withdraws.

**Why the retune is safe — the gating.** A `kRetreat` candidate is
generated ONLY after an attack resolution sets the `ThreatState.retreatFrom`
record (the rule's gate: `canRetreat` + a valid record + a live character
target), and the record is consumed when the `kRetreat` objective commits.
No attack ⇒ no candidate ⇒ the retreat cannot win selection at ANY table
values — the retune cannot make a threat retreat when it has not attacked.

**Why the row is high-valued — the positive-contribution arithmetic.**
Every scoring factor contributes positively (the scorer has no
repulsion/penalty channel), so a "safe and cheap" retreat row (low
benefit/risk/effort) would necessarily score BELOW the attack it must
displace — benefit alone capped at 1.0 cannot reach the bar. The retreat
row must therefore be high-valued: **under attack, withdrawal is the
highest-stakes, most valuable goal.** That is why the row rose even
though retreat is intuitively the "safe" option — the old `{0.3, 0.1, 0.1}`
safety-posture shape (the `kAvoidArea` row's) is exactly what left the
retreat under the attack it had to displace.

**Re-engagement still cycles.** After the withdrawal completes (the
record consumed, the threat in an adjacent room) the attack rule's
same-room premise dies, so attack candidates dry up; if the retreat's plan
fails, or the threat re-acquires the victim, a fresh attack candidate wins
again. The hit-and-run cycles — it is not a one-shot flee.

The same retune also fixes **Finding 3 — the Case-1 selection margin**:
the sim-044 proposal's "0.8 beats 0.7 → `kAttack` commits as incumbent"
was not what SIM-044's shipped terms produced first-pass — the attack's
utility total (0.59) beat pursuit's (0.55), but the 0.04 advantage did not
exceed the 0.05 margin → `kRetainPrimary`, and the attack won the pass
after pursuit's satisfied goal ended it. With the retuned priorities the
fresh attack (0.62) clears the held pursuit primary (0.55) + the 0.05
margin, so the attack commits on the first pass. The retune is arithmetic
on existing factors — no new RNG draws, no new stream keys — and **SIM-063
still owns the final tuning pass**: the rows and priorities remain tunable
values, now with the hit-and-run actually composing.

**SIM-045's priority composition (the D9 decision, recorded).** The two
new rows slot into the shipped signal-freshness ordering, and the
composition was **measured, not assumed**:

- **Attack (0.9) stays ABOVE search (0.8).** An attack-capable threat with
  a fresh belief still attacks the believed (possibly hidden) position —
  a blind swing at the believed position, the seeded hit check: shipped
  SIM-044 semantics, untouched. The unobserved-gap gate is what keeps
  pursue/attack owning the visible case in the common shape.
- **Search beats pursue (0.8 vs 0.7)** so a hidden target triggers
  searching instead of pursuit churn. The six-factor arithmetic does NOT
  carry a 0.05 priority gap on its own: every factor contributes
  positively, and pursue's higher risk/effort row (`kFollow`
  `{0.7, 0.4, 0.4}`) out-scores `kSearchArea`'s lower row `{0.7, 0.3,
  0.3}` — the 0.05 priority gap alone contributes only 0.015 (0.05 ×
  the 0.30 priority weight). The proposal's 0.75 placeholder therefore
  **lost the uncommitted frame by 0.01** (search 0.44 vs pursue 0.45);
  **0.8 wins** (search 0.455 vs pursue 0.450). The promoted value is a
  composition-verification value, not a tuned one — SIM-063 owns the
  final tuning.
- **Retreat (1.0) stays above both** — post-retreat re-engagement rides
  the same ordering (search the unseen, attack the seen).
- **The honest margin finding (committed frame).** In the **committed**
  frame — a pursuit primary already held — search cannot *switch* from it
  at **any** priority (the measured finding; the margin dynamics are the
  SIM-044 §8.3 Finding 3 family — shipped and kind-neutral). The pipeline
  composes via **promote-after-churn** instead: pursuit's 1 s `kFollow`
  completes (the held goal ends), search **promotes** on the next
  selection pass, and the contest resolves within ~2 turns. The ordering
  is real; the switch margin is not the composition mechanism — recorded
  honestly, SIM-063's turf.

**Capability gates degrade silently** ("permissions, never obligations" — SIM-040's posture): a rule whose flag the definition does not set produces nothing. **Preference scales** (`ThreatObjectivePreferences::priorityScale`, one per objective type, threat.hpp) multiply the row priority at production — multiplicative, so the table's relative ordering survives the scale; non-finite entries fail closed to the neutral `1.0` at the arithmetic site (SIM-042 D5). This is the knob SIM-063's archetypes tune.

"Approach detected character" is absorbed by `kPursueTarget` (the same knowledge fact, the same output). Hide **landed with SIM-045**: `canHide`'s consumer is the `kHideSelf` lurk rule (the table above — the house refuses dormant stubs, and the stub's subject — the concealment state — now exists). Retreat **landed whole with SIM-044** (owner ruling Q1-A): its trigger is the attack resolution's pending-withdrawal record, which only exists once attacks exist (SIM-043 Q2's whole-deferral is spent). **SIM-043 wired the threat decision chain**: committed threat objectives are no longer inert — the decision loop, the action executor and the movement system now walk every agent kind (the merged `liveAgents` walk), so a threat's committed objective is collected, scored, selected, planned, executed and reconciled through the same `AgentId`-scoped chain as a character's. The behaviours that compose out of this (pursuit, search, investigate, guard — and since SIM-044, attack and retreat; since SIM-045, search-hidden and lurk) are documented in [threats.md](threats.md) *(Planning and movement; Hiding and detection)*.

### The commit/reject contract

A proposed candidate is deduped against the agent's holdings — one
held objective per *type*, any slot, any status (a suspended follow
still occupies its type) — and then handed to
`ObjectiveManager::insertObjective` with the rule row's priority and
`ObjectiveSource::kInternal`. The manager's answer routes the outcome:

- **inserted** — the objective is held; the instance layer publishes its
  `ObjectiveStarted` like every other start. Generation publishes no
  events of its own.
- **`kSlotsFull`** — the candidate goes to the **candidate pool**
  (`WorldState::candidatePool()`), a per-turn hand-off, *not* a cache:
  every run clears it first. The pool is SIM-021's second candidate
  source (the first is held-but-unfinished objectives), and `findGeneratedCandidates`
  answers queries for it with a liveness filter — dead owners are
  invisible at once and erased at the next run.
- **any other rejection** — dropped. Those paths are unreachable from
  generation (the owner is live, the priority is a finite table value,
  the target kind matches the definition); dropping is the fail-safe,
  not a policy.

Generation never replaces, suspends, evicts or rewrites a holding: a
full set simply yields nothing and pools. Coexistence is the common
case — a player's `kStay` in primary and a generated `kFollow` in a
free secondary sit side by side, distinguishable by `source`.

### What generation may not know

A rule reads **only** the generating agent's own state: its `AgentState`
(own room), its own freshness-gated `KnowledgeBase` (a belief counts
only while its room fact is within the staleness window), its own
holdings (the dedup gate), and — for a threat — its own
`ThreatDefinition` (the authored capability gates and preference scales)
and its own `ThreatState` (SIM-044's pending-withdrawal record — the
threat's own runtime state, never another agent's). It never reads another
agent's beliefs, the authoritative truth about a target's current room, or
anything the agent has not perceived. An entity that exists but was never
observed generates nothing; a target that has since moved is still followed
while the belief is fresh — belief beats truth, by design. This turn's
observations install as belief via `resolveObservations` (system 4), before
generation (system 8) runs, so a turn acts on the turn's own resolution —
the former one-turn belief lag is gone.

### Deliberately absent from generation

No **acting on** objectives (that is planning/execution, SIM-024
onward), no **switching** between held objectives (SIM-023's sole
authority — generation only proposes), no **scoring** (SIM-022), no
randomness (the walk is token-ordered, the table is constexpr — two
identical worlds produce bit-identical holdings, pool and event stream),
and no deferred rule bodies. A generation run is a pure function of
(agent states, beliefs, holdings) at call time.

## Candidates: the evaluation set

SIM-021 adds the pipeline's second stage: **collect**. Generation produces
wants; the manager accepts some of them; and the objectives an agent may
actually *evaluate* are scattered across two places — the holdings it
committed to and the pool generation rejected into. Collection is the
meeting point: `collectObjectiveCandidates` assembles SIM-019 §5.1's pair
into one **evaluation set** — an `ObjectiveCandidateSet`, two typed
vectors: `held` (eligible holdings) and `generated` (live proposals).

SIM-029 adds the collection tier's **detailed variant**,
`collectObjectiveCandidatesDetailed`: the same filters and the same
order, returning the `CollectionResult` — the evaluation set plus the
exclusion lists. Every filtered entry is recorded with its
`CollectionFilterReason` (`kSuspended`, `kTargetInvalid`, `kPremiseFails`)
— held entries additionally carry the per-kind validity verdict when the
target was invalid — so the why-log can answer *why a candidate never
reached scoring*. The plain `collectObjectiveCandidates` delegates to the
detailed variant and returns the set: bit-identical by construction. The
vocabulary lives in this layer (`objective_candidates.hpp`), and the
diagnostics store records these verdicts rather than redefining them
([decision-diagnostics.md](decision-diagnostics.md)).

### The three filters

Each source is filtered before it enters the set:

- **Eligibility** (held): only `kActive` holdings are candidates — SIM-019
  D9's one comparison, deliberately inline rather than behind a named
  predicate. A suspended objective is set aside, not evaluated; the
  holding itself is untouched.
- **World validity** (held): `checkObjectiveValidity` (SIM-018) — an
  objective whose target is no longer valid (a dead followed agent) is
  excluded from the set and *ended* by the sweep, below. Exclusion, not
  marking (D3): the set is data, and the sweep's `ObjectiveAbandoned`
  events are the record channel.
- **Premise** (generated): `rulePremiseHolds` — the generating rule's
  trigger facts must still stand in the agent's knowledge (for
  `kRemainWithGroup`: a fresh room belief for the target) and the target
  must still be live in the world. The query lives in the generation
  layer — the rule layer owns its rules' trigger knowledge and exports the
  answer; the candidate layer composes, never re-derives (D4).

### The held/generated asymmetry

The two halves are filtered differently on purpose. A **committed want
outlives its triggering belief**: SIM-018's doctrine — belief staleness
never invalidates what is held; whether an agent can still *plan* without
fresh knowledge is SIM-025's no-plan, not the candidate layer's business.
An **unaccepted want dies with its premise**: nothing was committed, the
pool is a per-turn hand-off, and a stale-proposal candidate is invisible
next turn anyway — its exclusion is silent by design. The same aging world
therefore empties `generated` while `held` stands; a test pair pins both
directions.

### The sweep: the sanctioned ending composition

`sweepInvalidObjectives` is the ticket's only mutator. It walks the
agent's non-terminal holdings (active *and* suspended — SIM-018 defines
abandon from both, D2), collects the invalid ids in slot order
(deterministic), and ends each through
`ObjectiveManager::abandonObjective`'s `kTargetInvalid` path — the
instance transition, the event, the erase-on-empty and the auto-promotion
cascade all come from the manager's wrappers. This is SIM-019 §5.1's "as
planned" composition and SIM-018's holder-side validity policy made
callable: **nothing auto-terminates**. Collect-then-end (two passes)
makes the sweep cascade-immune; it is idempotent; per-agent entry only —
the world-wide sorted walk is the decision loop's (SIM-028, landed).

### What the set is not

Not a ranking (order is slot/production order), not a score sheet (no
score field exists — scoring is SIM-022's, and the separation is
structural: this header cannot name a scoring type, and collection
computes no utility of its own, only copying priorities that already
exist), not a decision (selection is SIM-023's sole authority), and not
live storage — it is a **value snapshot**: held entries and pool
candidates are copied, so the set outlives the next generation run (which
clears the pool) and never aliases pool storage. "No candidates" is one
of its states, not an absence-of-entry fact.

### Wiring status

Under the ticket's wiring ruling (proposal D1, option A) neither function
is a turn system: `collectObjectiveCandidates` is callable on demand
(diagnostics, the selector — SIM-023), and the sweep's no-op-in-runs
status is a pinned property, not dormant machinery. The decision chain —
collect → score → select — composes at SIM-023's `runDecisionSelection`,
the set's first consumer; the turn wiring landed with SIM-028: the
decision loop ([decision-loop.md](decision-loop.md)) runs
`runDecisionSelection` per live character every turn, seventh in the
canonical order.

## Scoring: the utility evaluation

SIM-022 adds the pipeline's third stage — **score**. It turns an
evaluation set into *scores with breakdowns*: one number per candidate,
between 0 and 1, plus a per-factor accounting of why that number. It is
the issue's `UtilityEvaluator` — kept as the documented concept name —
shipped in the stateless layer's house shape: free functions
(`scoreObjective` overloads, `scoreObjectiveSet`) over value types,
configured by one terms aggregate.

### The six factors and where they come from

The ticket names six factors; each produces one normalised raw in [0, 1]
per candidate. The honest constraint shaping every choice: M2 had no
attributes (`CharacterProperties` stayed empty until SIM-030), no threat
facts (knowledge is `kPosition`/`kRoom` only), no actions or plans — and
the decision context is the set alone (SIM-033 later added the
`EvaluationContext` seam — see below). So the world-dynamic versions of
benefit/risk/effort cannot be computed, and what ships are **type-level
priors**: authored expectations, centralised in the terms table,
replaceable when
the input tickets land.

| Factor | Raw input (M2) | Source |
|---|---|---|
| Priority | the candidate's explicit priority, clamped | held: the committed priority; generated: the rule table's |
| Urgency | `definition.urgencyDefault`, clamped | the definition seed — zero in every authored table today, honestly |
| Expected benefit | the type's benefit prior | `EvaluationTerms::byType`, keyed by `ObjectiveType` |
| Risk | the type's risk prior | same — semantic, never a probability |
| Time/effort | the type's effort prior | same |
| Existing commitment | the standing: primary > secondary > unheld | `ObjectiveEntry::slot`, or unheld for generated |

Two inputs are deliberately **not** read: `priorityDefault` (the
explicit priority is the authoritative channel; reading the seed too
would double-count) and `progress`/`source` (no factor is billed for
them; the executor writes progress, and player intent enters through the
explicit priority channel SIM-028 controls). The scoring API takes no
`WorldState`, no agent, no clock — non-omniscience is structural: the
include list cannot even name them. Consequences recorded: elapsed-time
factors would need a clock the set deliberately does not carry;
distance-based effort would need the agent's position; knowledge reads
belong to collection, whose output scoring trusts unfiltered.

### The decision-context seam (SIM-033; extended SIM-036; completed SIM-037)

SIM-033 adds the decision context's first runtime input. The entry points
gained a third parameter — an `EvaluationContext` aggregate (defaulted to
neutral, so every call site is untouched and every pre-extension score is
bit-identical at neutral context). SIM-036 extends it additively with two
more neutral-defaulted fields — `attributes` (all seven ride in; the
scorer's arithmetic reads exactly two) and `towardTarget` (the per-
candidate relationship value; owner ruling 13). SIM-037 completes the
seam with the last two fields — `personality` (SIM-031's validated
definition) and `condition` (SIM-032's validated state) — and writes the
arithmetic that reads them, so the agent's emotional, dispositional,
social and bodily state all reach the evaluation. Five fields ship; the
struct stays trivially copyable and an aggregate (compile-asserted), and
every default is neutral.

The context modulates exactly three sites — the **risk raw**, the
**benefit raw** and the **effort raw** — each a composition of
neutral-preserving multipliers, every order pinned:

```verbatim
// Risk: fear → bravery → risk preference → caution → clamp
riskRaw = kUnitClamp(kUnitClamp(kUnitClamp(row.risk)
          × (1 − fearFraction × kFearRiskDamping)
          × braveryMod × riskPrefMod × cautionMod))
  braveryMod  = 1 + (braveryFraction − 0.5) × 2 × kBraveryRiskWeight
  riskPrefMod = 1 + riskPreferenceFraction × kRiskPreferenceRiskWeight
  cautionMod  = 1 − cautionFraction × kCautionRiskWeight

// Benefit: leadership → sociability → relationship → clamp
benefitRaw = kIsSocialObjective(type)
               ? kUnitClamp(kUnitClamp(row.benefit)
                            × leadershipMod × sociabilityMod × relationshipMod)
               : kUnitClamp(kUnitClamp(row.benefit) × relationshipMod)
  leadershipMod   = 1 + (leadershipFraction − 0.5) × 2 × kLeadershipSocialBenefitWeight
  sociabilityMod  = 1 + sociabilityFraction × kSociabilitySocialWeight
  relationshipMod = 1 + relationshipAffinityPull(towardTarget)

// Effort: exerting types only, damped by the body's worst limitation
conditionStrain = max(fatigueFraction, 1 − healthFraction)
effortMod       = 1 − conditionStrain × kConditionEffortWeight
effortRaw       = kIsExertingObjective(type)
                    ? kUnitClamp(kUnitClamp(row.effort) × effortMod)
                    : kUnitClamp(row.effort)
```

The semantics are the shipped ones, completed: under the
positive-contribution arithmetic a higher risk raw *raises* the total —
risk reads as appetite (the M2 priors: investigate 0.6, stay 0.1) — so
fear damps the pull toward risk-attractive goals; bravery (SIM-036) and
risk preference (SIM-037) strengthen it; **caution restrains it** — the
restraint mechanism the brave-without-reckless acceptance criterion
requires, structurally independent of bravery (no code path derives one
from the other). The personality traits ride the signed shape:
risk preference and caution scale risk, sociability scales the social
types' benefit beside leadership (capacity) as its disposition half —
the two compose, neither conflates the other. Emotional stability is
inert at the scorer by design (SIM-033's fear dynamics own it).

The relationship arithmetic is one pure helper — `relationshipAffinityPull`
— the affinity of the per-candidate `towardTarget` value: the four
attachment dimensions (friendship 0.15, trust 0.20, loyalty 0.10,
dependency 0.15) raise the benefit, hostility (0.40) lowers it — its own
axis, never the negative of friendship. A neutral relationship pulls 0
(`× 1.0f` exactly), which is why non-agent targets and every fail-safe
miss need no special case at the arithmetic site. The pull applies to
every type — the relationship is with the target, not the type — though
today only `kFollow` candidates carry an agent target in practice.

The effort strain reads the condition's **worst** limitation (the max of
the fatigue fraction and the hurt fraction — one dominant limitation
decides the damping) and applies to the **exerting** goal types only:
the `kExertingObjectiveTypes` table (move/follow/investigate/attack exert
— SIM-044 extended the exerting set with the strike, SIM-045 with the
concealment pair: `kHide`'s fatigue cost and `kSearchArea`'s physical
sweep; stay/avoid/retreat do not) is the objective-level reading of
SIM-032 Q2's
exertion reasoning, and never feeds the planner's action gate. This is
the preference half only — *feasibility* ("can the body attempt the
action?") stays SIM-032's gates', untouched. SIM-069 corrected the
strain's direction: under the positive-contribution arithmetic, a
degraded body deprioritises exertion-heavy goals by *lowering* their
effort raw — the same damping shape fear applies to risk (SIM-033 Q2);
SIM-037 had shipped the multiplier inverted. The two-axis strain is a
replaceable placeholder: richer future physiology grows custom logic
inside the helper, over a permanent seam (the context field and its
chain-tier resolution).

Each neutral input is `× 1.0f` / pull-0 / strain-0 bit-exactly, so the
neutral context reproduces every pre-SIM-037 score bit-identically, and
the modulations are the only arithmetic sites that read the context —
pinned at the test level (per-family domain isolation included). The
scorer stays pure: the context is caller-supplied data, the SIM-021
§5.1 contract verbatim — the traced selection chain
(`runDecisionSelectionTraced`) is the only production caller that fills
it, resolving fear from `fearFraction(world, agent)`, the attribute set
from `findAttributeSet`, the personality from
`findPersonalityDefinition` (neutral on a miss), the condition from
`findPhysicalCondition` (healthy on a miss — scoring is preference, not
permission, so an unresolvable condition modulates nothing while the
executor's permission gate stays fail-closed independently), and
`towardTarget` per candidate from `findRelationship` (an `EntityTarget`'s
agent, neutral otherwise): one contact per input, one read. The chain
captures the resolved context and the per-candidate relationship values
into the pipeline record (`SelectionDiagnostics::context` /
`towardTargets`) — the trace answers "why was risk damped?" from the
record alone ([decision-diagnostics.md](decision-diagnostics.md)). A
seventh "fear" factor was considered and rejected — a constant raw across
a candidate set changes no ranking and no margin, decision-inert
([psychology.md](psychology.md)); the per-candidate `towardTarget` is the
context input that is *not* constant across a set, which is exactly why
SIM-036 ruled the seam plumbing-first and SIM-037's arithmetic gets real
ranking room with it ([attribute-modifiers.md](attribute-modifiers.md)).

The nine SIM-037 weights are gameplay placeholders, flagged as such in
the header (SIM-037 Q6) — one isolated `inline constexpr` per site, the
SIM-032 Q3 / SIM-033 Q4 / SIM-036 D3 precedent: tuning is a header edit.
They are bounded so every multiplier stays positive across the whole
authored range (risk preference / caution / sociability ±0.25; the
relationship pull ∈ [−0.40, +0.60]; the strain weight 0.75) — no extreme
combination can invert a factor's sign before the clamp, pinned by the
constant-range test battery.

### The terms: one table, the whole configuration

Every authored number lives in one `EvaluationTerms` aggregate — six
factor weights (summing to 1.0, compile-checked within tolerance), one
`PerTypeTerms` row per `ObjectiveType` (the policy-key billing:
`objectives.md` always said scoring weights are looked up by type), and
the three commitment values. SIM-044 appended the two threat-type rows —
`kAttack` `{benefit 0.8, risk 0.6, effort 0.5}` (valuable, risky, costly;
unchanged by SIM-104) and `kRetreat` `{1.0, 0.9, 0.7}` (SIM-104's retune:
under attack, withdrawal is the highest-stakes, most valuable goal — every
factor contributes positively, so a "safe and cheap" row would score below
the attack it must displace; *Threat generation* above). SIM-045 appended
the concealment pair — `kHide` `{0.5, 0.1, 0.2}` (concealment is valuable,
low-risk, cheap — a lurk costs little; the upside is survival, not the
strike) and `kSearchArea` `{0.7, 0.3, 0.3}` (searching is valuable,
moderately risky, costly — the physical sweep; the contest may find
nothing) — both M2 placeholders, flagged for SIM-063, and both joined
`kExertingObjectiveTypes` (the exerting-set additions above; neither is
social — `kSocialObjectiveTypes` keeps exactly `kFollow` true). All four
rows are flagged for SIM-063's tuning, which now tunes with the
hit-and-run actually composing; the row-count static_asserts fail the
build at the add site if a row is missed. The single tuning point is
`kDefaultEvaluationTerms`, an `inline constexpr` table — *tuning is a
table edit*, the `kGenerationRules` precedent. The scorers take terms as
a parameter defaulting to it, so future callers (per-character
personalities, an editor inspector) can pass custom terms per call;
runtime-supplied terms bypass the compile-time guards by their nature,
and the normaliser is their fail-closed net — every raw *and* every
weight passes through it at the arithmetic site, so no hand-built terms
value can poison a total.

This ticket also establishes **the [0, 1] scale** SIM-020's D11 note
anticipated ("the scale is established when SIM-022/028 land"): the
rule table's 0.5f placeholder sits mid-scale untouched, and player-order
priorities (SIM-028) have a documented range to author into. Out-of-range
finite values clamp to the bound; non-finite values (NaN, ±inf)
contribute zero to their factor and poison nothing — the fail-closed
posture, exercised as SIM-017's first-consumer fork ("demand finite
values at the scoring boundary") without touching `ObjectiveDefinition`.

### Appending a factor

The enum-growth recipe, mirroring the generation rule table's (the
guards below are what make each step build-visible — proposal §5.1):

1. Add the factor value to `UtilityFactor`, **last**, before `kCount`
   (enum order *is* the summation order — inserting mid-list would change
   every bit-exact total; appending keeps them stable).
2. Add it to `kAllUtilityFactors` in the same position (the generative
   order static_assert fails the build on any mismatch).
3. Add its weight to `kDefaultEvaluationTerms.weights` — strictly
   positive; an omitted entry value-initialises to 0.0f and the
   positive-weight fold fails the build (the silent-omission class the
   review found is closed here).
4. If the factor is per-type, add its column to `PerTypeTerms` and a
   value to every `byType` row (the row-count static_assert catches
   missing rows; the value guard catches out-of-range entries).
5. Add its raw to `scoreFromFactors`' `raws` initialiser list — the
   deduced-size array's size static_assert fails the build on a missing
   entry (the same silent-omission class, closed at the arithmetic site).
6. Update the test pins: case 1's golden table, case 2's independence
   probe, case 9's explainability matrix.

### The breakdown is the explanation

`UtilityScore` carries the total plus, per factor, the raw that entered,
the weight that scaled it, and the contribution it made. *"Why did this
score 0.62?"* answers as arithmetic, not narrative: the six contributions
sum — bit-exactly, in enum order — to the total. The total is the sum of
`raw × weight` in `UtilityFactor` declaration order (float addition is
not associative; fixing the order fixes the result bit-for-bit), and
with the terms' guards holding it is a convex combination of [0, 1]
values: a score between 0 and 1, always. The same inputs always produce
the same score, bit-identically — a pure function of (candidate, terms),
pinned by repeat-scoring and by a world-mutation test (score a collected
set, destroy targets and advance time underneath it, re-score the frozen
set: identical bits).

### What scoring is not

Not a **ranking**: the scored output (`ObjectiveScoreSet`) mirrors the
input set index-for-index, set order preserved verbatim — ordering,
tie-breaks and hysteresis are SIM-023's selection policy (SIM-022 D3;
the earlier "ranking is SIM-022's" wordings were amended when it landed).
Not a **decision** — the selector is the sole switching authority. Not
**stored** anywhere: the set stores no scores (SIM-021 §5.1), the manager
stores none (SIM-019 §3.10), and a score is a returned value; the
committed priority is an *input* here, never an output, and no score ever
becomes a priority (SIM-019 D3). Not an **event publisher**: scoring
changes nothing, so it publishes nothing. The commitment factor is
*standing, not duration* — a scoring-side bias ("what's in hand scores
higher, all else equal"), deliberately distinct from SIM-023's
selector-side hysteresis (switching thresholds).

### The attribute posture

Factors are **semantic quantities, not probabilities**: a risk raw of
0.6 means "pursuing this type is fairly risky", never "60% chance of
failure" — no expectation arithmetic reads them as likelihoods. The terms
seam is the recorded landing zone for the ticket's fifth detail, and
SIM-036 discharges it with the modifier-step shape: attributes influence
the relevant factors' raws inside the scorers — bravery on risk, leadership
on social benefit — without the factor enum, the breakdown or SIM-023's
consumption ever changing. SIM-037 extends the same shape to the other
content types: personality's three read traits (risk preference, caution,
sociability) scale their billed coordinates, the per-candidate relationship
modulates benefit, and the condition damps the exerting types' effort
(SIM-069 corrected the strain's direction) —
the five attributes with no scorer read, and emotional stability, ride
inert in the context by design (their effects live in the responsible
systems —
[attribute-modifiers.md](attribute-modifiers.md),
[personality.md](personality.md)).

### Wiring status

Under the wiring ruling SIM-021 inherited (proposal D7), scoring is a
library: `scoreObjectiveSet` is callable on demand (diagnostics, the
selector — SIM-023), nothing wires it into a turn, and the decision
chain — sweep → collect → score → select → commit — composes at SIM-023's
`runDecisionSelection`, the chain's first consumer (library-only; the
cadence is SIM-028's).

## Selection: the decision

SIM-023 adds the pipeline's fourth stage — **select**. It turns scored
candidates into a *decision*: which candidate an agent pursues (or
keeps), under a margin-threshold switching policy, with a
self-contained record of why. It is the issue's `DecisionSelector` —
kept as the documented concept name — shipped in the stateless layer's
house shape: free functions (`selectObjective`, `commitSelection`,
`runDecisionSelection`) over value types, configured by one terms
aggregate. Selection is the chain's first *consumer*: it reads the set
and the scores, and it is the sole switching authority every earlier
ticket reserved.

### The decision space and the record

The decision is a closed sum of five reasons: `kNoCandidates` (nothing
decidable), `kRetainPrimary` (the incumbent stands), `kCommitNew` (a
generated candidate commits — nothing held a primary),
`kReplacePrimary` (a generated candidate supersedes the incumbent),
`kPromoteHeld` (a held secondary takes the primary slot). The
`SelectionDecision` value carries the reason, the winner's id, the
challenger candidate *copied into the record*, the incumbent's id, the
two compared totals and the margin — self-contained (D8): a decision
made at turn N explains itself at turn N+50 regardless of pool churn.
The decision is published as `ObjectiveSelected { objective; reason; }`
— the event is the record's published face; the value is what
diagnostics (SIM-029) consume.

### The policy: incumbent, challenger, margin

The **incumbent** is the held entry whose `slot` field is `kPrimary` —
keyed by slot, never by position: collection filters suspended entries
out of the set, so `held[0]` may be a secondary, and positional keying
would misname it (the suspended-primary case, pinned). No incumbent
means no stickiness to respect — the challenger wins unconditionally.

The **challenger** is the best candidate that survives same-type
suppression (below): held secondaries first (in index order), then
generated candidates (in production order), first *strict* maximum —
exactly equivalent to (total descending, set index ascending), because
the scan order *is* the concatenated set order. Ties fall to the
earlier entry; a held-vs-generated tie falls to the held one.

The **margin** is the hysteresis mechanism: the challenger wins only if
`challengerTotal > incumbentTotal + margin` — strict `>`, one IEEE-754
addition, the boundary retaining (the default margin 0.05, pinned
bit-exactly). The policy is **stateless**: no switching history is
stored, no per-agent counter exists — stickiness derives from the scores
themselves plus the incumbent's commitment bias. The recorded
consequence (AC1): two objectives within the margin of each other can
never oscillate — the comparison fails in both directions (an iterated
fixed within-margin pair is pinned). The margin's worked examples are the
hit-and-run (SIM-104; *Threat generation* above): the retreat challenger's
0.755 clears the re-committed attack primary's 0.67 + the 0.05 margin, so
selection promotes the retreat — and the fresh attack's 0.62 clears the
held pursuit primary's 0.55 + the margin, committing on the first pass
(Finding 3, resolved by the same retune; under SIM-044's shipped terms the
attack's 0.04 advantage over pursuit fell inside the margin and committed
a pass late).

Two commitment mechanisms stay distinct: SIM-022's `kCommitment` factor
is a *scoring-side bias* ("what's in hand scores higher, all else
equal"); SIM-023's margin is *decision-side stickiness* ("switching
must be worth it"). The issue text conflated them; SIM-022 D3 said not
to, and the code keeps the separation — neither reads the other's
numbers.

### Same-type suppression at selection

A generated candidate whose type matches an *eligible held* type never
wins, however high it scores — SIM-020 D2's one-per-type policy
extended to the selection boundary (SIM-021's deferred call, answered
here: suppression scans *all* held entries, the incumbent included).
The recorded gap: a *suspended* same-type holding is filtered out of
the set, so it cannot suppress — a generated candidate of that type can
commit, and once the holding resumes the pair coexists. Accepted
behaviour, pinned: SIM-020's policy spans generation's own commit path,
not the manager's holdings.

### Commit: applying a decision

`commitSelection` maps each reason onto the manager's rules:
`kCommitNew` → `insertObjective`; `kReplacePrimary` →
`replaceObjective` (make-before-break — the displaced entry's
`kSuperseded` event *is* the switch's record, SIM-019 D6);
`kPromoteHeld` → `promoteObjective`; `kRetainPrimary` → publish the
record only; `kNoCandidates` → nothing. The conversion billing
(SIM-019 D3) is answered: a committed candidate converts the decision
into an explicit priority at insertion — the candidate's *own*
priority, source `kInternal`; no score ever becomes a priority. The
event order is fixed: `ObjectiveStarted` → (on replacement,
`ObjectiveAbandoned { kSuperseded }`) → `ObjectiveSelected`. Failures
fail closed: a full set, a dead or foreign agent, stale ids, a malformed
record — `kFailed`, no event published (a decision that did not happen
is not recorded as having happened). Two asymmetries are recorded: the
retain path consults no manager (a stale retain still publishes — the
record names ids as data), and promoting an already-primary entry is a
satisfied no-op that still commits; both are unreachable inside
`runDecisionSelection` (select and commit are one atomic call), and
both are SIM-028's hazard if it splits them.

### The event and its cadence consequence

`ObjectiveSelected` is the event catalog's eighteenth entry — the
three-place change (payload, variant arm, trait specialisation; the
compile-fail discipline exercised). It publishes once per decision that
selected something — *including retains* (the ticket's "the reason for
switching **or remaining committed**"). The recorded consequence: once
a per-tick cadence exists (SIM-028), every agent publishes at least one
decision event per run — billed, not optimised.

### Wiring status

Under the wiring ruling (proposal D1): selection is a library.
`selectObjective`, `commitSelection` and `runDecisionSelection` (the
chain composition — sweep → collect → score → select → commit) are
callable on demand. The turn wiring landed with SIM-028: the decision
loop ([decision-loop.md](decision-loop.md)) runs the chain per live
character every turn, in ascending token order — the reconsider cadence
and the world-wide sweep walk are the loop's.

## What is deliberately absent

From this layer even after SIM-023: the per-tick **decision chain** is no
longer absent — SIM-028's decision loop
([decision-loop.md](decision-loop.md)) wires selection into every turn
(the reconsider cadence and the world-wide sweep walk are the loop's).
What remains absent from this layer: no **temporal hysteresis**:
the margin is stateless — no switching history is stored, and
stickiness derives from the scores plus the commitment bias alone. No
**demote** API: `promoteObjective` landed with SIM-023 because
selection consumed it; demotion has no consumer yet (the
first-consumer rule). The validity **sweep** still exists (SIM-021) as a
callable composition path, and **scoring** (SIM-022) as callable free
functions over the set. Also absent: attribute modifiers (SIM-030/031/037),
threat-aware risk (SIM-040/041), distance-based effort, progress-aware
scoring, plan or action types (SIM-024 onward). Differential persistence
semantics no longer are — SIM-026's `PlanManager` reads the policy on a
plan failure — but still not *here*: the manager stores and rules;
scoring weighs; selection decides *what an agent pursues* and records
why — the pipeline's job as a whole, and the separations are structural
(the candidates header cannot name a scoring type; scoring takes no
world handle; selection takes no world handle either), not a convention.

## Determinism

Every table is `inline constexpr` and every value type value-initialisable:
no randomness, no iteration order, no allocation, no world access. The
vocabulary is bit-identical across runs by construction. SIM-018 extends
the guarantee from tables to state: transitions are pure functions of
`(instance, world)` — same status in → same status out, same event or same
rejection — and `startObjective`'s validation order is fixed, so the same
invalid input always reports the same result. SIM-019 answers the
remaining questions: **issuance** is a per-world monotonic counter (gaps
after failed starts are deterministic and never reused); **manager
iteration** is ordered (`std::map` keyed by `AgentId`); check orders
are fixed, so the same invalid input always yields the same result value
with the same (non-)effects; the promotion rule is a total order (finite
priorities × unique ids), so the cascade's winner never depends on
iteration or allocation order; secondaries are in insertion order. Every
operation is a pure function of (manager state, world state at call
time, arguments) — same inputs, bit-identical state and the same event
stream (pinned by a two-world determinism test). SIM-020 extends the
guarantee to generation: the rule walk is ascending-token, the rule
table is `constexpr`, candidates carry no timestamps or randomness, and
the pool is rebuilt (never appended to) each run — two identical worlds
produce bit-identical holdings, pool and event digest. SIM-021 extends it
to the candidate layer: collection is a pure function of (the agent's
holdings, pool entry, knowledge and the world's target validity) at call
time — slot order for held entries, production order for generated ones,
no randomness, no timestamps; the sweep's two passes are slot-ordered and
its endings are the wrappers' (deterministic by SIM-019's total order).
Two identical worlds produce bit-identical sets and sweep effects (pinned
by a two-world test). SIM-022 extends it to scoring: the scorers are pure
functions of (candidate, terms) — no world, no clock, no randomness, no
hidden state — enum order is the summation order and every product is a
single IEEE-754 multiply, so the same inputs produce a bit-identical
score (pinned by repeat scoring and by a world-mutation test that varies
the world underneath a frozen set and re-scores it to identical bits).
SIM-023 extends it to selection: `selectObjective` is a pure function of
(the set pair, the terms) — no world, no clock, no stored state — the
scan order is the set's own, and the margin comparison is one IEEE-754
addition and one strict `>`, so the same inputs produce a bit-identical
decision (pinned by repeat selection and by the same world-mutation
posture); the commit's event order is fixed (Started → Abandoned →
Selected), and `runDecisionSelection`'s stages are the pinned ones in
sequence.

## Boundaries

- **Definitions vs instances**: definitions are immutable reusable types;
  instances hold one by value plus target and lifecycle state.
- **Requirements vs targets**: the type's required target *kind* is
  vocabulary; whether a supplied target is *valid* (a live agent, a
  sane radius, a known room) is instance-side — validated at creation by
  `startObjective` and re-queried on demand by `checkObjectiveValidity`,
  because only there does a `WorldState` exist to validate against.
- **Source vs definition**: source is instance metadata (SIM-018 records
  it), never a definition field — a source-tagged definition could not serve
  both origins.
- **Identification vs ending**: validity is a const query; ending is a
  transition. The holder composes them — nothing auto-terminates.
- **World vs knowledge**: instance validity reads the world only; the
  premise filter (SIM-021) reads the agent's knowledge for the trigger
  facts — and the world only to confirm the target is still live. Belief
  staleness never invalidates what is *held*; it only retires unaccepted
  proposals.
- **Storage vs scoring**: the manager holds accepted objectives and their
  committed importance; scoring reads that number as one input among six
  but never writes one back — no score is stored in the set or the
  manager, and a score never becomes a priority (SIM-019 D3: neither
  reads the other's numbers; SIM-022 makes the asymmetry concrete).
- **Scoring vs selection**: scoring weighs candidates with factor
  breakdowns and ships scores, not order — the scored set mirrors the
  evaluation set's order verbatim; ranking, tie-breaks, hysteresis and
  every switching decision belong to SIM-023's selection policy (SIM-022
  D3) — shipped: scores weigh, decisions choose, and the margin gates
  what the commitment bias nudged.
- **Selection vs the manager**: the selector decides, the manager
  executes — every state change a decision commits goes through the
  manager's rules (insert, replace, promote), and the one new rule
  (`promoteObjective`) is the manager's, not the selector's. The
  selector holds no state, touches no storage and publishes nothing
  itself; `commitSelection` is the boundary where a decision becomes
  state.
- **Holdings vs decisions**: the manager maintains the invariant
  (committed-to-something-when-possible) and rejects; every *choice* —
  which candidate to pursue, when to switch, when to drop — belongs to
  SIM-023 and beyond. Auto-promotion is a structural postcondition, not
  a selection decision: it fires on removals/resumes/replacements, never
  on scoring churn, so it cannot oscillate.
- **Policy vs behaviour**: the vocabulary decides *what exists and what
  must agree*; the lifecycle decides *when an objective ends*; the
  manager decides *what an agent may hold*; every *what-happens-next*
  question (planning, execution, recovery) belongs to SIM-025 onward.
- **Generation vs manager**: generation proposes under the manager's
  contract (commit when there's room, never overwrite) and may read only
  the generating agent's own knowledge and state — the owner domain is
  `AgentId`, so this boundary is agent-kind-neutral (a character rule and
  a threat rule read the same way); the manager decides acceptance. The
  pool between them is a hand-off (cleared every run), not shared storage.
- **Candidates vs scoring**: the evaluation set is data — eligible
  holdings and live proposals, filters applied, no score field, no
  ranking; scoring (SIM-022) weighs candidates with factor breakdowns as
  pure functions of the set and the terms table, re-filters nothing
  (collection's output is trusted input) and stores nothing in the set.
  The separation is structural in both directions: the candidates header
  cannot name a scoring type, and the scoring header takes no world
  handle.
- **Collection vs sweep**: collection is the const half — it assembles
  and reports, never mutates and never publishes; the sweep is the
  ticket's only mutator, ending invalid holdings through the manager's
  wrappers. Exclude (the set) vs end (the sweep) is the ticket's recorded
  split (D3).
- **Belief vs truth**: generation acts on what the agent *believes*
  (freshly), never on what *is* — an unobserved entity generates
  nothing, a moved target is still followed while its belief is fresh.
  Authoritative-state readers belong to validity (SIM-021), not to
  wanting.

## References

- Proposal (SIM-017): [sim-017-objective-definitions.md](../proposals/sim-017-objective-definitions.md)
- Proposal (SIM-018): [sim-018-objective-instances.md](../proposals/sim-018-objective-instances.md)
- Proposal (SIM-019): [sim-019-objective-manager.md](../proposals/sim-019-objective-manager.md)
- Proposal (SIM-020): [sim-020-personal-objective-generation.md](../proposals/sim-020-personal-objective-generation.md)
- Proposal (SIM-021): [sim-021-objective-candidate-generation.md](../proposals/sim-021-objective-candidate-generation.md)
- Proposal (SIM-022): [sim-022-objective-utility-evaluation.md](../proposals/sim-022-objective-utility-evaluation.md)
- Proposal (SIM-023): [sim-023-decision-selection.md](../proposals/sim-023-decision-selection.md)
- Proposal (SIM-028 — integration): [sim-028-integration.md](../proposals/sim-028-integration.md)
- Proposal (SIM-042 — threat objectives): [sim-042-threat-objectives.md](../proposals/sim-042-threat-objectives.md)
- Proposal (SIM-044 — attacks): [sim-044-threat-attacks.md](../proposals/sim-044-threat-attacks.md)
- Tickets: [SIM-017 — #17](https://github.com/ajare/barricade/issues/17), [SIM-018 — #18](https://github.com/ajare/barricade/issues/18), [SIM-019 — #19](https://github.com/ajare/barricade/issues/19), [SIM-020 — #20](https://github.com/ajare/barricade/issues/20), [SIM-021 — #21](https://github.com/ajare/barricade/issues/21), [SIM-022 — #22](https://github.com/ajare/barricade/issues/22), [SIM-023 — #23](https://github.com/ajare/barricade/issues/23)
- Plan: `docs/survival_simulation_implementation_plan.md` §M2
- Headers: `include/barricade/world/objective.hpp`, `include/barricade/world/objective_instance.hpp`, `include/barricade/world/objective_manager.hpp`, `include/barricade/world/objective_generation.hpp`, `include/barricade/world/objective_candidates.hpp`, `include/barricade/world/objective_scoring.hpp`, `include/barricade/world/objective_selection.hpp`, `include/barricade/world/threat_objectives.hpp`
- Tests: `tests/test_objective_definitions.cpp`, `tests/test_objective_instances.cpp`, `tests/test_objective_manager.cpp`, `tests/test_objective_generation.cpp`, `tests/test_objective_candidates.cpp`, `tests/test_objective_scoring.cpp`, `tests/test_objective_selection.cpp`, `tests/test_threat_objectives.cpp`, `tests/test_threat_attacks.cpp`