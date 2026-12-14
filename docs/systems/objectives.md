# Objectives

SIM-017 (M2 — Objectives and decision-making) adds the objective layer's
type vocabulary: the reusable types of goals agents pursue (see
[CONTEXT.md](../../CONTEXT.md) for the Objective term). SIM-018 adds the
runtime half: objective **instances** — one agent's live pursual of one
goal — with an explicit lifecycle, live-world validity rules and the
events that make objective state observable. Navigation answers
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

The five kinds are the plan's M2 list. The two M1 order kinds map 1:1 onto
them (`MoveToRoom` → `kMoveToLocation`, `StayPut` → `kStay` — orders.hpp's
promise); `kFollow` re-enters the codebase here, as SIM-015's scoping
decision R2 deferred it ("it re-enters as an objective type and an
action").

`ObjectiveType` is a closed, append-only enum and a **policy key** (the
`KnowledgeFact` pattern): later tickets look things up by type — target
requirements now, generation rules (SIM-020), scoring weights (SIM-022) and
diagnostic handling (SIM-029) later. It is deliberately not a storage key:
concrete target data lives in the payloads, so the key→type link is
structural, not a convention.

## The type↔kind↔payload triangle

Every objective type requires exactly one kind of target, and every kind has
exactly one payload. The correspondence is **structural, not conventional**,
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
- a constexpr bijection check (`kObjectiveKindsBijective`) guarantees no two
  types share a target kind and every kind some type requires is carried by
  exactly one payload.

A half-wired kind — a type without a payload, a payload without a trait, a
requirement table missing an entry, a missing or mis-registered
`ObjectiveTargetOf` specialisation — **fails the build at the add site**.
That is the ticket's extensibility acceptance criterion made structural:
adding a kind is enum value + table entries + payload + two trait
specialisations, with the generative folds catching every omission;
consumers treat the enum as an opaque policy key, so the objective manager's
core lifecycle (SIM-019) never changes when kinds are added.

`ObjectiveTarget` itself is a `PlayerOrder`-style closed `std::variant`:
pure value data, fail-closed visits, one alternative per target kind, with
the alternative order deliberately aligned with `ObjectiveType` declaration
order (asserted).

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
records the source on instances (below) and refined neither value: the
*differential* persistence semantics need a plan-failure signal that
exists only from SIM-026/027.

## Instances and lifecycle

`include/barricade/world/objective_instance.hpp` (+ its implementation
TU). An **instance** is one agent's live pursual of one goal — the
definition held **by value**, plus the concrete target, lifecycle
status, progress and runtime context:

```cpp
struct ObjectiveInstance {
  ObjectiveId id;                 // supplied by the holder (SIM-019 mints)
  CharacterId owner;              // whose goal this is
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
surviving replanning — arrive with SIM-026/027, where the
plan-failure signal exists.

### Events

Five payloads join the [event catalog](event-system.md) (the
three-place change: payload + trait + `AnyEvent`):
`ObjectiveStarted`, `ObjectiveSuspended`, `ObjectiveResumed`,
`ObjectiveCompleted`, `ObjectiveAbandoned` — each carrying
`{objective, owner}` (the `ActionStarted{action, actor}` shape, so
handlers route per-agent without a lookup), and the abandoned one
carrying its closed `ObjectiveAbandonReason` (`kExplicit`,
`kTargetInvalid`; SIM-019's replacement and plan failure append values
as first consumers demand). The reason rides on the event and is stored
nowhere else: the instance is live state, the event is the record
channel. Invalidation is deliberately **not** a separate event — it is
not a transition, and what the world needs recorded is the ending. The
`ObjectiveId` in a payload is data: no registry stands behind objective
ids yet, and no consumer may assume one "resolves".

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

## What is deliberately absent

From this layer even after SIM-018: no instance **storage**, no id
**minting**, no manager (primary/secondary slots, insertion and
replacement rules), no per-tick update or validity sweep, no generation,
no scoring, no selection, no actions, no planner, no execution — all
later M2 tickets (SIM-019–029). Instances exist, transition and can be
inspected; *who holds them, mints their ids and when they sweep* are
SIM-019/021's questions. The vocabulary header's include list still
makes SIM-017's absence structural, and SIM-028 will rewire
`interpretOrder`'s body to call `startObjective` without touching its
signature (SIM-015 §5.1).

## Determinism

Every table is `inline constexpr` and every value type value-initialisable:
no randomness, no iteration order, no allocation, no world access. The
vocabulary is bit-identical across runs by construction. SIM-018 extends
the guarantee from tables to state: transitions are pure functions of
`(instance, world)` — same status in → same status out, same event or same
rejection — and `startObjective`'s validation order is fixed, so the same
invalid input always reports the same result. The remaining determinism
questions (id issuance order, manager iteration) arrive with SIM-019.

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
- **World vs knowledge**: instance validity reads the world only; belief
  staleness and assumption filtering are SIM-021's half.
- **Policy vs behaviour**: the vocabulary decides *what exists and what
  must agree*; the lifecycle decides *when an objective ends*; every
  *what-happens-next* question (planning, execution, recovery) belongs
  to SIM-025 onward.

## References

- Proposal (SIM-017): [sim-017-objective-definitions.md](../proposals/sim-017-objective-definitions.md)
- Proposal (SIM-018): [sim-018-objective-instances.md](../proposals/sim-018-objective-instances.md)
- Tickets: [SIM-017 — #17](https://github.com/ajare/barricade/issues/17), [SIM-018 — #18](https://github.com/ajare/barricade/issues/18)
- Plan: `docs/survival_simulation_implementation_plan.md` §M2
- Headers: `include/barricade/world/objective.hpp`, `include/barricade/world/objective_instance.hpp`
- Tests: `tests/test_objective_definitions.cpp`, `tests/test_objective_instances.cpp`