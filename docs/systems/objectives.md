# Objectives

SIM-017 (M2 — Objectives and decision-making) adds the objective layer's
type vocabulary: the reusable types of goals agents pursue (see
[CONTEXT.md](../../CONTEXT.md) for the Objective term). Navigation answers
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
side tables compile-checked, and one without a table is noise.

## What is deliberately absent

No instances, no lifecycle, no manager, no generation, no scoring, no
selection, no actions, no planner, no execution, no events, no
`WorldState` interaction — all later M2 tickets (SIM-018–029). The header's
include list (`ids.hpp`, `vec2.hpp`, `<variant>`, `<cstddef>`,
`<type_traits>`, `<utility>`, `<iterator>`) makes the absence structural.
SIM-028 will rewire `interpretOrder`'s body to create instances of these
definitions without touching its signature (SIM-015 §5.1).

## Determinism

Every table is `inline constexpr` and every value type value-initialisable:
no randomness, no iteration order, no allocation, no world access. The
vocabulary is bit-identical across runs by construction; the real
determinism questions (instance creation order, manager iteration) arrive
with SIM-018/019.

## Boundaries

- **Definitions vs instances**: definitions are immutable reusable types;
  instances (SIM-018) hold one by value plus target and lifecycle state.
- **Requirements vs targets**: the type's required target *kind* is
  vocabulary here; whether a supplied target is *valid* (a live agent, a
  sane radius, a known room) is instance-creation validation, because only
  there does a `WorldState` exist to validate against.
- **Source vs definition**: source is instance metadata (SIM-018 records
  it), never a definition field — a source-tagged definition could not serve
  both origins.
- **Policy vs behaviour**: this layer decides *what exists and what must
  agree*; every *what-happens-next* question belongs to SIM-018 onward.

## References

- Proposal: [sim-017-objective-definitions.md](../proposals/sim-017-objective-definitions.md)
- Ticket: [SIM-017 — #17](https://github.com/ajare/barricade/issues/17)
- Plan: `docs/survival_simulation_implementation_plan.md` §M2
- Header: `include/barricade/world/objective.hpp`
- Tests: `tests/test_objective_definitions.cpp`