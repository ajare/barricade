# Physical Condition

SIM-032 (M3 — Character attributes and psychology) establishes the bodily
state layer of an agent: the current health and fatigue, the one rule that
turns them into a capability question, and the single mutation path that
moves them. The design proposal is
[sim-032-physical-condition.md](../proposals/sim-032-physical-condition.md).
See [CONTEXT.md](../../CONTEXT.md) for the Physical Condition, Health and
Fatigue terms.

## The idea

**Physical condition** is how the body *currently allows* an agent to act:
two numbers — **health** (0–100, 100 unhurt) and **fatigue** (0–100, 0
fresh) — and a threshold rule that refuses exertion when the body is too
hurt or too tired. A character who has forced too many doors stops being
able to; one who has been hurt enough stops being able to walk.

Condition is distinct from its neighbours by construction:
**attributes** ([attributes.md](attributes.md)) say what an agent *can do*
well; **personality** ([personality.md](personality.md)) says how it *tends
to behave*; **psychology** ([psychology.md](psychology.md), SIM-033) says
how it currently *feels*.
Condition says what the body *currently permits* — and the layers never
derive from one another. The rule's signature takes the condition value
**alone** — no attributes, no personality, no world: independence from
attributes is a type fact, not a convention (`test_physical_condition.cpp`
T9 pins it at both the pure-function and runtime level).

Condition is the third M3 content type and the only one that is **runtime
state**: attributes and personality are authored definition data, immutable
and shared by every instance; condition is attached as an entt component at
spawn — beside `CharacterState`, in the `MovementState`/`Senses`/
`KnowledgeBase` family, always present, never detached — and drifts over
the scenario through the mutation path.

The module (`physical_condition.hpp`) is the **single home** of all
condition logic, by design: the rule, the execution question and the
mutation path live in one file pair. Each consumer side holds **one contact
with the rule** — the planner's per-expansion check and the executor's
start check — plus the module's query and effect calls; neither side holds
any condition logic of its own. Any redesign of the logic propagates to
both sides automatically — the change map
([SIM-032 proposal §3.8](../proposals/sim-032-physical-condition.md)) is
the centre of gravity of the ticket.

## The two axes: a closed vocabulary

`PhysicalDimension` is a closed, append-only enum with the
[objectives](objectives.md)/[actions](actions.md)/[attributes](attributes.md)/
[personality](personality.md) completeness discipline: a `kCount` sentinel,
`kAllPhysicalDimensions` listing every dimension in declaration order, and
`static_assert`s catching any omission at compile time. `PhysicalCondition`
stores the values in an enum-keyed `std::array` — not two named fields —
so the validation loop and the test battery iterate the array sized by
`kPhysicalDimensionCount`; an added dimension (SIM-051's injuries) is a
one-line enum change with automatic coverage.

The scale is **unsigned 0–100**, because health and fatigue are *magnitudes
of bodily state*, not dispositions — there is no meaningful "zero
direction" the way personality's signed scale has one (SIM-031 D3's
contrast). `ConditionValue` is `std::int32_t`: exact validation, trivial
determinism, `constexpr` factories — the SIM-030 authoring discipline.

| Construction | Rule |
|---|---|
| `PhysicalCondition::tryCreate(health, fatigue)` | Rejects any value outside [0, 100] with `std::nullopt` — all-or-nothing; one bad axis rejects the whole state. Out-of-range input is rejected, never repaired: clamping here would hide authoring bugs and invent a second scale rule. |
| `PhysicalCondition::healthy()` | Health 100, fatigue 0 — valid by construction; the spawn default. Note the two axes have **different** defaults (unlike personality's uniform neutral): full health and zero fatigue. |
| default constructor | **Private** — and explicitly `constexpr`, because the defaulted `operator==` requires a literal type (SIM-030's build error is the lesson). Only the two paths above construct conditions. |

The runtime form of the same invariant is `applyConditionDelta`: the
component only moves through clamped `withDelta` results, so no write path
can produce an out-of-range value.

## The rule: the single GOAP home

```cpp
constexpr bool conditionPermitsAction(PhysicalCondition condition,
                                      ActionKind kind) noexcept;
```

**All** condition logic for the planner lives here, nowhere else. A
non-gated kind is always permitted; a gated kind is permitted exactly when
the body is neither too hurt (health below `kMinHealthForAction`) nor too
tired (fatigue at or above `kMaxFatigueForAction`):

| Axis | Refuses when | Permits at the boundary |
|---|---|---|
| Health | `health < 25` (`kMinHealthForAction`) | 25 — the first permitted value |
| Fatigue | `fatigue >= 90` (`kMaxFatigueForAction`) | 89 — the last permitted value |

Both constants are **gameplay placeholders** (SIM-032 Q3, flagged): tuning,
not structure — the change map isolates them, and SIM-051's injuries may
enrich the rule around them.

`kActionConditionGated` is the declaration of **which actions the rule can
refuse**, indexed by `ActionKind` (completeness-asserted): the physically
exerting five — move, openDoor, closeDoor, follow, attack (SIM-044 D1
extends the exerting set with the strike) — are gated; wait (the
timing sink) and stop (a synchronous cancel) involve no exertion and are
never refused (SIM-032 Q2). The table lives with the rule that reads it, so
the planner and the executor hold no kind lists of their own.

The nullable overload — `conditionPermitsAction(const PhysicalCondition*,
ActionKind)` — answers false for a missing component (the house
fail-closed posture). Both agent kinds are spawned with the component — every
character in M3, and every threat since SIM-043 (Q1-A: `spawnThreat` attaches
`PhysicalCondition::healthy()`); the overload exists for garbage tokens and
the general fail-closed answer for an absent component.

## What actions do to the body: the effect table

`kActionConditionEffects` is the per-kind table of what a **successfully
completed** action does to the body (indexed by `ActionKind`,
completeness-asserted):

| Kind | Effect | Rationale |
|---|---|---|
| `kMove` | fatigue +3 | walking tires |
| `kOpenDoor` | fatigue +1 | forcing a door tires |
| `kCloseDoor` | fatigue +1 | forcing a door back tires |
| `kWait` | — | recovery policy has no ticket (Q4) |
| `kFollow` | fatigue +3 | it walks too — the same exertion as move |
| `kStop` | — | an instantaneous cancel is no exertion |
| `kAttack` | fatigue +3 | swinging tires (SIM-044 — the same weight as move/follow; placeholder, flagged for SIM-063). SIM-032's recorded split lands here: *damage does not tire — fatigue is the exertion channel*; the target's damage is the resolution's (SIM-044 D2), on a different agent and axis, not this table's |

**Placeholders** (SIM-032 Q3, the SIM-024 D5 precedent): there are no
existing constants to derive them from, and tuning is gameplay's call.
Failed and interrupted steps apply **nothing** — the table lands at
completion only. Negative deltas are the **reserved recovery channel**:
SIM-051's medical actions and any later rest mechanics express treatment
through the same operation.

**Strength scales the exertion deltas** (SIM-036 D8): at the mutation
path, each positive (exertion) delta is multiplied by
`exertionScale(strengthFraction)` — `1 − (f − 0.5) × 2 × 0.5`, so strength
100 halves the delta and strength 0 raises it by half — rounded with
`lround` (half away from zero; the neutral scale is exact, `delta × 1.0 ⇒
lround(delta) ⇒ the shipped delta`). Negative (recovery) deltas pass
unscaled: recovery is treatment, not strength-governed exertion. The table
itself is untouched — the scale is one multiplier at the single place the
table lands.

## The mutation path: `applyConditionDelta`

```cpp
Status applyConditionDelta(WorldState &world, AgentId id,
                           PhysicalDimension dimension,
                           ConditionValue delta);
```

The **only write path**. Validate-first (live agent of any kind, component
present — the `setLocation` shape: nothing is mutated until every check
passes), then clamp through `PhysicalCondition::withDelta` and write
atomically. A
delta over the cap lands at the cap, under the floor at the floor:
clamping is the semantics, never rejection. The clamping is
overflow-safe — the comparison is against the distance to the bound, never
against `value + delta`.

**Event semantics**: `PhysicalConditionChanged` is published only when the
value actually moved. A delta clamped at a boundary the agent already
sits at (health 100, +5) applies, returns `Status::kOk` and publishes
**nothing** — the event's name is a promise that something changed. A
two-axis change is two operations, two events. The payload is
**cause-agnostic**: an action's exertion, an attack's damage (SIM-044) and
a scenario author's adjustment are indistinguishable on the bus — the
producer knows, and diagnostics read the stream.

**SIM-044 landed the first external damaging caller** — the negative-channel
reservation SIM-032 recorded ("SIM-044 wants a damaging delta — that is the
negative channel this module reserves for recovery") spent: the attack
resolution calls `applyConditionDelta(world, target, kHealth, −damage)`
(the single write path, verbatim). The damage is clamped ≥ 0 at the
resolution's arithmetic site — **an attack never heals**; the signed channel
stays SIM-051's reserved recovery channel. The write path's rules apply
unchanged: clamp to [0, 100], event-only-on-change — a hit on an
incapacitated target at health 0 lands at the floor: **silent** (no death —
the clamp is the semantics, SIM-032's boundary; recovery is SIM-051).

`applyActionConditionEffects(world, id, kind)` reads the effect table and
routes each entry through the operation — the clamping and event rules are
`applyConditionDelta`'s, not duplicated. The executor calls it at
successful completion only. Since SIM-036 the path scales positive
(exertion) deltas by the agent's own `exertionScale` (the definition
resolves through `attributeFractionsOf` — fail-closed to the neutral set,
which is `× 1.0` exactly); the executor's two call sites needed no change,
because they already route here. The gate (`conditionPermitsAction`) keeps
its condition-only signature — feasibility follows *indirectly*: weaker
agents tire into the same gate sooner. See
[attribute-modifiers.md](attribute-modifiers.md) (D8).

## The query: `findPhysicalCondition`

```cpp
const PhysicalCondition *findPhysicalCondition(const WorldState &world,
                                               EntityId id) noexcept;
```

The `findMovement` shape (runtime component resolution), not the
`findAttributeSet` shape (definition resolution) — condition is runtime
state. Null at every step: invalid, stale, foreign or garbage tokens, dead
entities, live entities that are not agents (the `findAgent` guard — widened
from `CharacterState` in SIM-043) or agents without the component. Threats
resolve their healthy condition (SIM-043 Q1-A — `spawnThreat` attaches it).
The parameter is `EntityId` per the `findAgent`
precedent: a `CharacterId` or `ThreatId` converts implicitly, and future
agent kinds resolve through the same signature — no signature change.

## The integration: one contact with the rule per side

The planner and the executor contain no condition logic — one contact with
the rule each, plus the module's query and effect calls:

- **Planner** ([planning.md](planning.md)): a snapshot pointer, read once
  at `plan()` entry (the world-read-once posture — the search writes
  nothing, so the value is constant), consulted per expansion **before**
  the kind's candidate work (a refused move skips its Dijkstra too).
  Condition is not a `SimState` member: it is a fixed input, not simulated
  state. The predicate vocabulary is untouched (SIM-032 D12).
- **Executor** ([action-execution.md](action-execution.md)):
  `actionPossibleNow(world, agent, kind)` at every step start — the
  executor's single contact with condition. A refusal fails the step closed
  through the existing bridge (`ActionFailed{kPreconditionFailed}` +
  `PlanFailed{kExecutionFailed}`): the same granularity every other
  precondition has. At completion, `finishComplete` applies the effect
  table — after `ActionCompleted` (the completion is recorded, then its
  bodily consequence), before the plan bridge.

**Mid-route ruling** (SIM-032 D10): the leg in flight runs to completion;
the plan breaks at the next step boundary; nothing cancels a movement the
executor does not provably own (SIM-027 D8). The persistence differential
then does its shipped work — a persistent objective re-plans (and finds
the goal unreachable while the body refuses), a transient one is abandoned.

## The condition posture — what this is not

- **No cost pricing.** The ticket's "feasibility and costs" ships the
  feasibility half: a condition cost factor has no consumer yet and would
  land as one more single function at the planner's step-cost sites
  (SIM-032 D11). The AC is "infeasible *or* more costly" — the refusal
  half is the load-bearing one today. SIM-037 shipped the *preference*
  half at the objective-scoring layer — the effort raw of exerting goal
  types is damped by `conditionStrain` (the body's worst limitation;
  direction corrected by SIM-069) — while this module's gates stay the
  feasibility authority, untouched.
- **No strength in the gate.** SIM-036's one contact with this module is
  the exertion scale at the mutation path; `conditionPermitsAction` keeps
  its condition-only signature (SIM-032's type fact survives — a test
  pins it). Strength reaches feasibility indirectly, through the fatigue
  the scaled exertion accumulates into the existing threshold.
- **No recovery policy.** `kWait` ships empty; restoration is SIM-051's
  territory (Q4). The rule decides what the boundaries mean; nothing yet
  moves a body back across them.
- **Not a predicate.** The gate is a direct call, not a `PredicateKind`
  (SIM-032 D12/Q7 — a deviation from SIM-024 D7's reserved predicate
  shape, recorded): nothing consumes capability through the predicate
  vocabulary today, and the reservation stays honoured for **items**
  (SIM-052).
- **No collapse mid-route — the gate IS the semantics** (SIM-044 D9, the
  SIM-032 Q6 collapse ruling resolved): **no collapse mechanism ships.** A
  leg in flight runs to completion (SIM-032 §3.7's mid-route ruling —
  *"finishing the leg you are on while wounded makes sense; what fails is
  the next attempt"*); the next boundary refuses exertion (health < 25 →
  gated kinds refused — the rule is shipped, untouched), and the movement
  system gains no condition awareness (no new `MovementInterruptReason`).
  The overrule path (ship collapse — a condition-aware movement check) is
  recorded in the SIM-044 proposal; it would cross the ownership boundary
  SIM-032 deliberately avoided. Health 0 means incapacitated (no death —
  the clamp is the semantics); the owner-death lifecycle bridge is SIM-068.
- **No authored starting condition.** Scenario authors who want a hurt
  or tired character call `applyConditionDelta` after spawn; the
  definition side stays clean (condition is not `CharacterProperties`
  content — [personality.md](personality.md) §The definition-side home
  recorded the reservation).
- **No condition in the search state.** The snapshot is a fixed input;
  the search never simulates condition changing (a plan's steps' own
  exertion is not predicted — the planner plans from the current body).
- **No editor change.** Surfacing condition in the blueprint editor is a
  follow-up needing no core change.

## Determinism

The rule is a pure function of the value; the planner reads condition once
at entry (the snapshot posture); the executor's checks run in fixed order
(preconditions, then capability — first failure wins); effects apply at
deterministic completion points. Same setup + same operation journal →
identical state and event stream. No RNG, no clock.

## Boundaries

- **SIM-039/043 (threats)**: resolved by SIM-043 Q1-A — `spawnThreat`
  attaches a healthy `PhysicalCondition` at spawn, and the resolver /
  write-path guards widened to `findAgent`, so a threat tires from moving
  under the **same one rule** (no exemption branch; the rule and its
  thresholds are untouched). SIM-044 made threats damageable through the
  condition channel (the attack's fatigue effect tires the attacker; the
  gate refuses attacks from a hurt body) — with the condition already
  shipped; the character-family producers stay character-side: fear writes
  `PsychologyState` (character-only), and SIM-103 widened the relationship
  write path's target guard, so the attack's hostility/trust deltas fire.
- **SIM-044 (attacks)**: landed — the first damage producer: attacks route
  through `applyConditionDelta` (the damaging delta, above), the gate table
  gains the `kAttack` row (true — the exerting set extended), the effect
  table gains its +3 fatigue row, and **D9 ruled the gate IS the semantics:
  no collapse mechanism ships** (the ruling SIM-032 Q6 deferred here — see
  *The condition posture* above).
- **SIM-051 (injuries/treatment)**: injuries enrich the rule's input
  (more dimensions or richer predicates); treatment is the first consumer
  of the reserved negative-delta channel.
- **SIM-052 (items)**: the item-predicate reservation is untouched — the
  capability gate is a direct call, items keep SIM-024 D7's predicate
  shape.
- **SIM-069 (#72 — condition-driven objective selection)**: the decision
  side consumes condition to choose objectives worth having (an exhausted
  agent rests instead of pursuing). SIM-037 landed first and shipped the
  decision-context condition path — the effort strain on exerting goal
  types (the preference half; feasibility stays the gates'). Issue #72
  records that whichever ticket lands first owns the seam. Owner ruling
  recorded: the seam stays as shipped; SIM-069 corrects the strain's
  direction (damping, not raising — see
  [objectives.md](objectives.md)) and records the future shape — today's
  two axes are a placeholder, and a richer set of physiological values
  needing custom logic will replace the strain helper's internals; the
  context field, its resolution, and the scorer's arithmetic site are
  permanent.
- **No definition serialisation** — the codebase has none; condition is
  runtime state and never was definition data.

## References

- Proposal:
  [sim-032-physical-condition.md](../proposals/sim-032-physical-condition.md),
  [sim-036-attribute-modifiers.md](../proposals/sim-036-attribute-modifiers.md)
  (the exertion scale, D8),
  [sim-044-threat-attacks.md](../proposals/sim-044-threat-attacks.md)
  (the damaging caller, D9's collapse ruling)
- Ticket: [#32 — SIM-032](https://github.com/ajare/barricade/issues/32)
- Code: `include/barricade/world/physical_condition.hpp`,
  `src/world/physical_condition.cpp`, `src/world/character.cpp` (spawn
  attach), `src/world/goap_planner.cpp` + `src/world/action_executor.cpp`
  (the two integration calls), `include/barricade/world/events.hpp`
  (`PhysicalConditionChanged`)
- Tests: `tests/test_physical_condition.cpp` (tag `[physical-condition]`),
  `tests/test_attribute_modifiers.cpp` (the exertion scaling)
- Related: [characters.md](characters.md) (the definition/runtime split and
  the spawn attach family), [attributes.md](attributes.md) (SIM-030's
  capability layer), [personality.md](personality.md) (SIM-031's tendency
  layer and the `CharacterProperties` reservation this discharges)
- Precedents: [personality.md](personality.md) (the validate-once posture
  and the M3 data-module shape), [actions.md](actions.md) (the per-kind
  table discipline), [planning.md](planning.md) +
  [action-execution.md](action-execution.md) (the integration seams)