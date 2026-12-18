# Implementation Proposal — SIM-032: Implement physical condition

| | |
|---|---|
| **Ticket** | [#32 — SIM-032](https://github.com/ajare/barricade/issues/32) |
| **Milestone** | M3 — Character attributes and psychology |
| **Status** | Implemented. |
| **Depends on** | SIM-010 (#10, character runtime state) ✅, SIM-024 (#24, action definitions) ✅ — the ticket's whole blocked-by list, both satisfied. SIM-030 (#30, committed `57d285b`) and SIM-031 (#31, committed `28bba67`) shipped on the same milestone branch. |
| **Blocks** | SIM-033 (#33, individual fear), SIM-037 (#37, psychological decision modifiers), SIM-044 (#44, attacks) and SIM-051 (#51, injuries and medical) list this ticket as a direct dependency. SIM-069 (#72, condition-driven objective selection — an ad-hoc addition beyond the staged plan) is blocked by it too. |

## 0. At a glance

The whole ticket in five lines:

1. Every character carries **two numbers**: health (starts at 100) and fatigue (starts at 0).
2. **One rule** says whether the body may attempt an action: too hurt (health below 25) or too tired (fatigue at 90 or above) → physical actions are off the table.
3. **One operation** changes the numbers — clamped, announced by an event, nothing else may write them.
4. **Two call sites**: the planner consults the rule once at plan time; the executor consults the live numbers at every step start. A character injured mid-route finishes the leg they are on, the *next* step fails, the plan is scrapped and re-made — existing machinery.
5. **Actions tire you**: walking adds fatigue, door work adds a little, applied when the action completes.

Everything condition-related lives in **one new module** (`physical_condition.hpp/.cpp`). Shipped files get **four one-line edits** (§3.6). Because the design is expected to change as injuries, attacks and decision-making arrive, §3.8 is the proposal's centre of gravity: a map of every likely future change to the exact place it lands.

## 1. Scope

The ticket's purpose, verbatim:

> Represent current bodily condition and physical limitations.

Its five implementation bullets, verbatim:

> - Implement `PhysicalCondition`.
> - Include health, fatigue and injury-related capability limitations.
> - Define how condition affects action feasibility and costs.
> - Provide controlled operations for condition changes.
> - Keep the model extensible for later detailed injury and medical systems.

Acceptance criteria, verbatim:

> - Physical condition is independent of attributes.
> - Physical limitations can make actions infeasible or more costly.
> - Actions can modify physical condition through defined effects.
> - Condition changes are tested.

### 1.1 Terminology used in this proposal

- **Physical condition** — the two runtime numbers (health, fatigue) and everything derived from them. Runtime state, never authored data.
- **The rule** — `conditionPermitsAction`: the single function answering "may this body attempt this action?". All condition logic for the planner lives here (§3.2).
- **The execution question** — `actionPossibleNow`: the single function answering "can this character do this action right now?". The executor's only condition contact (§3.3).
- **Gated kinds** — the action kinds the rule can refuse: move, openDoor, closeDoor, follow (the physically exerting four). wait and stop are never gated.
- **The mutation path** — `applyConditionDelta`: the one operation that writes the numbers (§3.4).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `PhysicalCondition` | §3.1 — a validated value class, attached as an entt component at spawn |
| Include health, fatigue | §3.1 — the two axes, 0–100 each |
| …and injury-related capability limitations | §3.2 — the rule reads health; *detailed* injuries are SIM-051 and land in the rule's input (§3.8) |
| Define how condition affects action feasibility | §3.2/§3.3/§3.6 — the rule + the two call sites, wired |
| …and costs | §3.9 — **deliberately deferred**: the AC is "infeasible *or* more costly" and infeasibility ships; a cost rule has no consumer yet and would land as one more single function (§3.9 D11) |
| Provide controlled operations for condition changes | §3.4 — `applyConditionDelta`, the only write path |
| Keep the model extensible for injury/medical systems | §3.8 — the change map; the rule takes the whole condition value; the effect table accepts negative deltas (treatment) |
| AC: independent of attributes | §3.2 — the rule's signature takes condition alone; the module names no attribute type; pinned by test T9 |
| AC: infeasible or more costly | §3.2/§3.3 — infeasibility, wired (cost deferred per D11) |
| AC: actions modify condition through defined effects | §3.4 — the per-kind effect table + executor application at completion |
| AC: condition changes are tested | §6 — the full test plan |

### 1.3 Decisions on record (inherited rulings that bind this design)

1. **Condition is runtime state, beside `CharacterState`, not in `CharacterProperties`.** `character.hpp` (SIM-031, current text): *"Physical condition (SIM-032) is current bodily state and lands as runtime state beside `CharacterState`, not here."* This is the third content type in the attributes → personality → condition sequence, and the only one that is *not* authored definition data.
2. **Attach at spawn, always present, never detached.** The `MovementState` (SIM-012 R1), `Senses` (SIM-013 R3) and `KnowledgeBase` (SIM-014) precedent, already in `spawnCharacter`.
3. **Controlled operations are free functions taking `WorldState&`; queries are fail-safe null-returning** (the `findCharacter`/`findMovement` posture: never throws, never UB, null at every step — invalid, stale, foreign, garbage, dead, destroyed).
4. **Validate-once value types are the house lineage** (SIM-030 `AttributeSet`, SIM-031 `PersonalityDefinition`): private state, `tryCreate` all-or-nothing, `neutral()`-style default factory, equality pinned, literal-type discipline (the private default constructor must be `constexpr` — SIM-030's build lesson, pre-empted here).
5. **Closed-enum discipline**: `kCount` sentinel, `kAll*` array, size and order `static_assert`s.
6. **The planner is pure** (SIM-025): reads the world exactly once at entry, writes nothing, deterministic under the `(cost, steps)` total order. Condition enters it as a **snapshot** — this proposal adds no `PlanningContext` field and no `SimState` member.
7. **The executor re-checks preconditions against authoritative state at every step start** (SIM-027): failure after the satisfaction check is `ActionFailed{reason}` + `failPlan(kExecutionFailed)` — no silent retries.
8. **The executor never cancels a movement it does not provably own** (SIM-027 D8 ownership rule; the ownership-token recipe was a flagged alternative, never taken). This binds the mid-route ruling (§3.7).
9. **The persistence differential** (SIM-026, on `PlanFailed`): a transient objective is abandoned; a persistent one survives to the next reconciliation and is re-planned. This is the shipped answer to "re-plan or continue?" (§3.7).
10. **First-consumer rule** (SIM-021 D7): no wiring ahead of a consuming ticket. This rule ships *because* SIM-025/027 are the consumers (they must consult the rule); cost pricing, decision-layer influence, injury types and collapse all have later tickets and stay out (§1.5).
11. **SIM-010's definition-level `tryCreate` revisit is closed** (SIM-030 §5 Q2, exercised and declined again by SIM-031 §5 Q4). Condition does not reopen it: condition is not definition data, so there is nothing to revisit.
12. **SIM-024 D7's reserved shape — "resource requirements are predicate preconditions, arriving with SIM-032/052" — is honoured for items, and deviated from for capability, on purpose.** Item/resource predicates remain unbuilt for SIM-052. Capability does **not** become a predicate: it is a direct function call at two sites (D12, §3.9), per the design direction recorded in §5 Q7. Nothing consumes capability through the predicate vocabulary today (objective goals are room/door propositions), and predicates are append-only if that ever changes.

### 1.4 Decisions proposed (flagged for review)

| # | Decision | Detail |
|---|---|---|
| D1 | One new module owns everything condition-related | `physical_condition.hpp/.cpp`: the component, the rule, the mutation path, the query. Shipped files get one-line edits only (§3.6) |
| D2 | Two unsigned 0–100 axes | health (100 = unhurt), fatigue (0 = fresh); `ConditionValue = std::int32_t`; unsigned because these are magnitudes of bodily state, not dispositions (contrast personality's signed scale) |
| D3 | `PhysicalDimension` closed enum | `kHealth`, `kFatigue`, `kCount` + completeness asserts |
| D4 | **The rule** — `conditionPermitsAction(condition, kind)` | The single GOAP-side function; refuses gated kinds when health < 25 or fatigue ≥ 90; thresholds are named constants (Q3) |
| D5 | **The execution question** — `actionPossibleNow(world, agent, kind)` | Reads the live component (fail-closed: absent → false), delegates to the rule; the executor's only condition contact |
| D6 | **The mutation path** — `applyConditionDelta` | Validate-first, clamped, atomic; the only write path; emits the event |
| D7 | The query — `findPhysicalCondition(world, EntityId)` | Fail-safe battery; `EntityId` parameter per the `findAgent` precedent (threats resolve through the same signature, SIM-039) |
| D8 | One event — `PhysicalConditionChanged` | `{agent, dimension, before, after}`, one per successful delta |
| D9 | Wiring = four one-line edits | Spawn attaches healthy; planner snapshot + expansion check; executor start check; executor completion applies effects |
| D10 | **Mid-route ruling** | Finish the leg in flight; the plan breaks at the next step boundary; the persistence differential re-plans or abandons (§3.7) |
| D11 | Cost pricing deferred | No consumer exists; the AC's "or" is satisfied by infeasibility; a future cost rule lands as one more single function at the planner's step-cost site |
| D12 | The gate is a direct call, not a predicate | Trade-off recorded (§3.9); predicate route remains available append-only |

### 1.5 Out of scope

- **Injury types, severity, body parts, treatment actions, recovery policy** — SIM-051. The change map (§3.8) is where this design meets that ticket.
- **Cost pricing** (condition-adjusted action costs in the planner) — deferred, D11.
- **Condition → objective choice / decision context** — SIM-069 (#72) and SIM-037. This ticket ships the data and the two action-layer call sites; it does not touch utility scoring or selection (which stay stateless by construction, per SIM-022).
- **Attribute-driven exertion** (strength modifying feasibility) — SIM-036.
- **Threat condition** — SIM-039. Recorded note: the rule is fail-closed, so threats must either receive the component or an explicit exemption before threat planning (SIM-043) relies on gated kinds.
- **Collapse mid-route** (health reaching 0 during a walk stops the walk) — SIM-044, the first ticket that *produces* mid-route degradation. Recorded note in §5.1.
- **Authored starting condition** (a "Wounded" character type) — no ticket. `CharacterProperties` gains no member (inherited decision 1); scenario authors call `applyConditionDelta` after spawn — the seam exists.
- **Death at health 0** — a later ticket's ruling; health 0 means incapacitated (the rule already refuses exertion), not dead.
- **Travel duration effects** (a fatigued character walks slower) — condition affects what the planner *prices*, never how fast the movement system runs.

## 2. Ground rules inherited

Unchanged from SIM-030/031 and the systems docs: determinism (no RNG, no clock reads, ordered iteration, fixed check orders — first failure wins); validate-once invariants make invalid data unconstructable; definitions are immutable authored data, runtime state stores identity by value; free functions take `WorldState&`, queries never throw; strict-header discipline (each header compiles standalone under `-Wall -Wextra -Wpedantic`); tests are tagged Catch2 files registered in `tests/CMakeLists.txt`; prose in docs uses U+2212 for math minus, ASCII inside code fences.

## 3. Design

### 3.1 `PhysicalCondition` — the component and its value (D1, D2, D3)

A validate-once value class in the SIM-030/031 lineage, attached as an entt component at spawn:

```cpp
enum class PhysicalDimension { kHealth, kFatigue, kCount };
inline constexpr PhysicalDimension kAllPhysicalDimensions[] = {
    PhysicalDimension::kHealth, PhysicalDimension::kFatigue};
// + size and order static_asserts (the PersonalityTraitKind pattern)

using ConditionValue = std::int32_t;   // 0…100
inline constexpr ConditionValue kMinConditionValue = 0;
inline constexpr ConditionValue kMaxConditionValue = 100;

class PhysicalCondition {
public:
  static constexpr std::optional<PhysicalCondition>
  tryCreate(ConditionValue health, ConditionValue fatigue) noexcept;
  static constexpr PhysicalCondition healthy() noexcept;  // {100, 0}
  constexpr ConditionValue get(PhysicalDimension) const noexcept;
  /// The clamped value rule: a delta over the cap lands at 100, under the
  /// floor at 0. Pure — writes nothing, emits nothing.
  constexpr PhysicalCondition withDelta(PhysicalDimension, ConditionValue delta) const noexcept;
  friend constexpr bool operator==(PhysicalCondition, PhysicalCondition) = default;
private:
  std::array<ConditionValue, kPhysicalDimensionCount> values_{};
  constexpr PhysicalCondition() = default;  // constexpr: the SIM-030 lesson
};
```

- **Health**: 0–100, 100 = unhurt, 0 = incapacitated (not dead — §1.5).
- **Fatigue**: 0–100, 0 = fresh, 100 = exhausted.
- `tryCreate` is all-or-nothing: any out-of-range axis yields `nullopt`, the pair is rejected together (the `AttributeSet`/`PersonalityDefinition` battery).
- `healthy()` is the spawn default and the `neutral()` analogue: *"an uninjured, fresh character."*
- The component is attached in `spawnCharacter` alongside `MovementState`/`Senses`/`KnowledgeBase` — always present, never detached. Because the class has a private default constructor, the attach is an explicit `emplace<PhysicalCondition>(entity, PhysicalCondition::healthy())`.
- `physical_condition.hpp` includes `action.hpp` (for `ActionKind` — the rule is keyed by kind). The direction is one-way: `action.hpp` is **not** modified; nothing it declares mentions condition.

### 3.2 The rule — `conditionPermitsAction` (D4): the single GOAP home

```cpp
/// THE rule. All condition logic for the planner lives here, nowhere else.
/// Refuses a gated kind when the body is too hurt or too tired; every
/// ungated kind is always permitted.
bool conditionPermitsAction(PhysicalCondition condition,
                            ActionKind kind) noexcept;

/// Call-site convenience: a missing component answers false (fail-closed,
/// the house posture). nullptr is never dereferenced.
bool conditionPermitsAction(const PhysicalCondition *condition,
                            ActionKind kind) noexcept;
```

The per-kind gate table lives **in this module**, completeness-asserted:

```cpp
inline constexpr bool kActionConditionGated[] = {
    /* kMove      */ true,
    /* kOpenDoor  */ true,
    /* kCloseDoor */ true,
    /* kWait      */ false,
    /* kFollow    */ true,
    /* kStop      */ false};
```

Gated kinds are the physically exerting four; `kWait` is the timing sink and `kStop` a synchronous cancel — no exertion, never refused (Q2).

The rule body is two named constants and one comparison (Q3 — gameplay values, flagged):

```cpp
inline constexpr ConditionValue kMinHealthForAction = 25;  // below → refused
inline constexpr ConditionValue kMaxFatigueForAction = 90; // at/above → refused

// refuses a gated kind iff health < kMinHealthForAction
//                              or fatigue >= kMaxFatigueForAction
```

Properties that matter for the design's future changes:

- **The signature takes the condition value alone.** No attributes, no personality, no world. Independence from attributes (the ticket's first AC) is a signature fact, and the rule is trivially testable in isolation.
- **It is the only place the thresholds live.** Changing the design later — different thresholds, injury modifiers from SIM-051, per-kind nuance — edits this function and its table; the call sites do not change (§3.8).
- **Planner and executor agree by construction**: both ultimately call this function (D5 delegates to it), so no disagreement is representable.
- Fail-closed: a missing component answers false through the nullable overload. In M3 every character is spawned with the component, so this is unreachable; it exists for SIM-039's threats and for garbage tokens.

### 3.3 The execution question — `actionPossibleNow` (D5)

```cpp
/// THE execution question. Resolves the agent's live component
/// (fail-closed: absent → false) and delegates to the rule.
bool actionPossibleNow(const WorldState &world, EntityId agent,
                       ActionKind kind) noexcept;
```

One function, one call site (the executor's start pipeline, §3.6). It reads through `findPhysicalCondition` — the same fail-safe resolution chain as every other query — so invalid, stale, foreign, dead or component-less agents answer false without throwing. The executor maps a false answer to `ActionFailed{ActionFailureReason::kPreconditionFailed}` — the existing reason (Q8: it does not identify *which* precondition; adding a reason member is append-only and not done here).

### 3.4 The mutation path (D6, D8)

**The primitive operation** — the only write path into the component:

```cpp
/// Validate-first (live character, component present), clamp via
/// withDelta, atomic (invalid input → kFailure, no change, no event),
/// and on success publish PhysicalConditionChanged.
Status applyConditionDelta(WorldState &world, CharacterId id,
                           PhysicalDimension dimension,
                           ConditionValue delta);
```

Clamping is the semantics: a −500 health delta on a character at 30 lands at 0, never negative; a +500 fatigue delta lands at 100. There is no "reject the overflow" mode — runtime condition drifts to the boundary, and the *rule* decides what the boundary means.

**The action-completion wrapper** — how *actions* change condition (the ticket's third AC):

```cpp
/// Applies the per-kind effect table for one successfully completed
/// action. Empty table entries → no-op, no event.
Status applyActionConditionEffects(WorldState &world, CharacterId id,
                                   ActionKind kind);
```

The table lives in this module, completeness-asserted, values are placeholders (Q3, the SIM-024 D5 precedent):

```cpp
struct ConditionEffect { PhysicalDimension dimension; ConditionValue delta; };
inline constexpr std::span<const ConditionEffect> kActionConditionEffects[] = {
    /* kMove      */ {{kFatigue, +3}},   // walking tires
    /* kOpenDoor  */ {{kFatigue, +1}},
    /* kCloseDoor */ {{kFatigue, +1}},
    /* kWait      */ {},                 // recovery is SIM-051's (Q4)
    /* kFollow    */ {{kFatigue, +3}},   // it walks too
    /* kStop      */ {}};                // instantaneous cancel
```

Negative deltas are the reserved recovery channel: SIM-051's medical actions and any later rest mechanics express treatment as negative deltas through the same operation — no new mechanism.

**The event** — `events.hpp` gains one payload (the catalog's additive rules: payload struct + `AnyEvent` alternative + `kIsAnyEventAlternative` specialisation):

```cpp
struct PhysicalConditionChanged {
  EntityId agent;            ///< Whose condition changed.
  PhysicalDimension dimension; ///< Which axis moved.
  ConditionValue before;     ///< The value pre-delta (clamped).
  ConditionValue after;      ///< The value post-delta (clamped).
};
```

One event per successful delta (a two-axis change fires two). The event is cause-agnostic: it does not know whether an action, an attack (SIM-044) or a scenario author caused the change — the executor knows, and diagnostics can read the bus.

### 3.5 The query — `findPhysicalCondition` (D7)

```cpp
/// The agent's live physical condition, or nullptr.
const PhysicalCondition *findPhysicalCondition(const WorldState &world,
                                               EntityId id) noexcept;
```

The `findMovement` shape (runtime component resolution), not the `findAttributeSet` shape (definition resolution) — condition is runtime state. Null at every step: invalid, stale, foreign or garbage tokens; dead entities; live entities without a `CharacterState`; (in M3, unreachable) characters without the component. The `EntityId` parameter follows the `findAgent` precedent: `CharacterId` upcasts implicitly; SIM-039's threats resolve through the same signature once they exist — no signature change.

### 3.6 Wiring — four one-line edits (D9)

All shipped-file changes, in evaluation order:

1. **Spawn** (`character.cpp`): `spawnCharacter` attaches `PhysicalCondition::healthy()` — one `emplace` line beside the existing three, doc comment updated.
2. **Planner, snapshot** (`goap_planner.cpp`, `runSearch`): one line at search setup — `const PhysicalCondition *condition = findPhysicalCondition(ctx.world, ctx.planner);` stored in `Search`. The world is read once at entry (inherited decision 6); the snapshot is constant for the whole search, so determinism is untouched. No `PlanningContext` field, no `SimState` member.
3. **Planner, expansion check** (`goap_planner.cpp`, expansion loop): inside the per-definition loop, immediately after `const ActionKind kind = def.kind;` — `if (!conditionPermitsAction(condition, kind)) continue;`. A refused kind produces **zero candidate steps**: `tryStep` is never called, and for `kMove` the per-expansion Dijkstra (`routeDistances`) is skipped too — the gate precedes all candidate work. This is the "single function which runs at every point of GOAP": the expansion loop is the one point where the planner asks a feasibility question per action, and the rule is its only condition contact. **No predicate, no grounding, no lens-table change** — `holdsSim`, `preconditionsHold` and the whole predicate vocabulary are untouched.
4. **Executor** (`action_executor.cpp`): two lines —
   - *Start pipeline*: after the declared-precondition loop, before route resolution, `if (!actionPossibleNow(world, character, kind)) → ActionFailed{kPreconditionFailed}` (+ the existing `failPlan` bridge). Fixed check order, first failure wins — determinism preserved. A false answer here is the mid-route bite (§3.7).
   - *Completion*: on **successful** completion of a kind — timed kinds when elapsed ≥ duration, delegated kinds (move/follow) when the movement-outcome stamp is consumed (the uniform one-turn lag, SIM-027 D8), `kStop` immediately — `applyActionConditionEffects(world, character, kind)`, applied **after** the kind's completion operation succeeds (a rejected door transition is a failure → no effect). Failed and interrupted steps apply **nothing**.

Nothing else in shipped code changes: `action.hpp`, `predicate_eval.hpp/.cpp`, `plan.hpp`, the plan manager, the decision loop and the movement system are all untouched.

### 3.7 Mid-route: finish the leg, break at the boundary (D10)

The case the ticket forces a ruling on: *a character's health changes mid-route — does it re-plan or continue?*

**The ruling: the leg in flight runs to completion; the plan breaks at the next step boundary; the shipped persistence differential re-plans (persistent objective) or abandons (transient).**

- The executor re-checks at **every step start** (§3.6 edit 4). A character whose condition crossed the threshold between steps does not continue the route: the next gated step fails to start, the plan is scrapped (`failPlan(kExecutionFailed)`), and the decision layer re-decides — the fresh plan is built from the *current* condition. Re-plan-vs-continue is therefore not a new SIM-032 policy; it is the shipped SIM-026/027/028 machinery fed by the new check.
- The in-flight leg itself is not interrupted, for three reasons: (1) the **ownership rule** (inherited decision 8) — the executor never cancels movement it does not provably own, and the movement system has no condition awareness and gains none here; (2) **nothing in this ticket degrades condition mid-step** — effects apply at completion, so the only mid-plan drift sources are a previous step's own effect (caught precisely because it lands at a boundary, before the next start-check) or an external `applyConditionDelta` caller (which does not exist until SIM-044); (3) **physical coherence** — finishing the leg you are on while wounded is sensible; what fails is the *next* attempt.
- Consequence, stated plainly: a character can finish **one** leg past the point where their condition should have stopped them. The check is a property of the step start, and the step start runs once per step.
- **Collapse mid-route** (health 0 during a walk stops the walk) is deliberately **not** this ticket's ruling — it would require either a new `MovementInterruptReason` plus a condition-aware check inside the movement system, or an executor-side cancel crossing the ownership boundary. The first ticket that produces mid-route degradation is SIM-044 (attacks: "damage modifies physical condition"); it owns the collapse semantics with real damage data in hand. Recorded note in §5.1.

### 3.8 The change map — where future changes land

The design is expected to change; this section is where that is planned, not feared. Every likely future change has exactly one landing zone, and almost all of them land in the one new module:

| Future change | Where it lands | What it must not touch |
|---|---|---|
| Different thresholds; injury effects on feasibility (SIM-051) | `conditionPermitsAction` + `kActionConditionGated` — one function, one table | The call sites; the planner; the executor |
| How much actions tire you (tuning) | `kActionConditionEffects` — one array | Everything else |
| A new system asking "can they act?" (SIM-037/069 decision context) | It calls `actionPossibleNow` (or `conditionPermitsAction` when it has a value) | This module's internals |
| A new source of damage (SIM-044 attacks) | It calls `applyConditionDelta` | The rule; the effect table |
| Treatment / recovery (SIM-051 medical) | Negative deltas through `applyConditionDelta`; injury state enriches the rule's input | The event shape; the query |
| Per-action capability nuance ("climbing needs more health") | A per-kind refinement inside `conditionPermitsAction` (the table is already per-kind) | The call sites |
| Condition pricing in plans (if a consumer ever demands it) | One new function at the planner's step-cost sites (D11's deferred home) | The rule; the executor |
| Collapse mid-route (SIM-044, if ruled in) | Movement system + a new `MovementInterruptReason` member — append-only enums absorb it | This module |
| Item/resource predicates (SIM-052) | The predicate vocabulary — SIM-024 D7's reservation, untouched by this ticket | This module |

The invariant the map protects: **the planner and the executor contain no condition logic — one contact with the rule each (plus the module's query and effect calls) — so any redesign of the logic propagates to both sides automatically.**

### 3.9 What this ticket deliberately does not build

- **Cost pricing** (D11). The ticket says "feasibility and costs"; the AC says "infeasible **or** more costly". Infeasibility ships wired; a condition cost factor has no consumer (nothing compares plans by condition-adjusted price yet), so it is deferred per the first-consumer rule. When it returns, it is one more single function at the planner's step-cost sites — the change map row above.
- **A predicate for the gate** (D12). SIM-024 reserved *predicate preconditions* for resource requirements; capability takes the simpler direct-call route instead. Trade-off, recorded: the gate is invisible to anything that speaks in predicates (objective goals, future planner lenses). Nothing consumes that today — goals are room/door propositions — and `PredicateKind` is append-only, so the predicate route remains available if a consumer appears. The direct-call route was chosen for understandability: two call sites, one function, no vocabulary machinery.
- **Recovery mechanics** (Q4): `kWait` ships with an empty effect. Restoration is a gameplay policy (rest? medical? time?) with no ticket yet; the table accepts negative deltas when one arrives.
- **Threat condition** (SIM-039), **collapse** (SIM-044), **authored starting condition**, **death**, **travel-duration effects** — all §1.5.

### 3.10 Guarantees

- **Determinism**: the rule is a pure function; the planner reads condition once at entry; the executor's checks run in fixed order; effects apply at deterministic completion points (the uniform one-turn lag for delegated kinds). Same setup + same operation journal → identical state and event stream.
- **Agreement by construction**: planner and executor both call `conditionPermitsAction`; disagreement is unrepresentable.
- **No invalid state**: out-of-range values are unconstructable (`tryCreate`); the component only moves through clamped deltas; a missing component answers false everywhere.
- **Independence**: the module names no attribute or personality type; the rule takes condition alone (pinned by T9).
- **Backward behaviour**: every character spawns healthy, the rule permits everything a healthy body does, and effects only fire at completions — so healthy short scenarios plan and execute exactly as before (the regression plan in §6.2 names the two places where the new feature *is* observable: event streams and long-run fatigue accumulation).

## 4. Files

### 4.1 Files

| File | Change |
|---|---|
| `include/barricade/world/physical_condition.hpp` | **New** — D2–D4 vocabulary, value class, the rule, the tables; full Doxygen |
| `src/world/physical_condition.cpp` | **New** — the world operations: query, mutation path, completion wrapper, execution question |
| `src/world/character.cpp` | Spawn attaches `healthy()` (one `emplace` + doc) |
| `src/world/goap_planner.cpp` | Snapshot line + expansion check line (§3.6 edits 2–3) |
| `src/world/action_executor.cpp` | Start check + completion application (§3.6 edit 4) |
| `include/barricade/world/events.hpp` | `PhysicalConditionChanged` + `AnyEvent` alternative + trait |
| `tests/test_physical_condition.cpp`, `tests/CMakeLists.txt` | **New/modified** — tag `[physical-condition]` |
| `tests/test_objective_selection.cpp` | The `AnyEvent` size pin 26 → 27 (the counted three-place change) |
| `CMakeLists.txt` | Source registration |
| `docs/proposals/sim-032-physical-condition.md` | This document |
| `docs/systems/physical-condition.md` | **New** system doc (written at implementation) |
| `docs/systems/characters.md` | SIM-032 obligation discharged; boundaries; cross-links |
| `docs/systems/attributes.md`, `docs/systems/personality.md` | The "lands as runtime state beside CharacterState" notes become actual; separation triangle completed |
| `docs/systems/actions.md` | Boundary note updated: capability is a direct call, **not** a predicate; item/resource predicates remain SIM-052's (SIM-024 D7) |
| `docs/systems/planning.md` | The expansion-check seam recorded; lens table untouched (no new predicate) |
| `docs/systems/action-execution.md` | Start-check (pipeline step 5) and completion-effect seams recorded (events-section amendment; the per-kind table untouched) |
| `docs/systems/event-system.md` | The event catalog paragraph gains `PhysicalConditionChanged` |
| `CONTEXT.md` | New **Physical Condition** section (§4.3 draft) |

Untouched, deliberately: `action.hpp`, `predicate_eval.hpp/.cpp`, `plan.hpp`, `plan_manager`, `decision_loop`, `movement.hpp`, the editor.

### 4.2 New API surface at a glance

```cpp
// physical_condition.hpp
enum class PhysicalDimension { kHealth, kFatigue, kCount };
using ConditionValue = std::int32_t;                    // 0…100
class PhysicalCondition { … };                          // §3.1
bool conditionPermitsAction(PhysicalCondition, ActionKind) noexcept;
bool conditionPermitsAction(const PhysicalCondition *, ActionKind) noexcept;

// physical_condition.cpp (declared in the header)
const PhysicalCondition *findPhysicalCondition(const WorldState &, EntityId) noexcept;
Status applyConditionDelta(WorldState &, CharacterId, PhysicalDimension, ConditionValue);
Status applyActionConditionEffects(WorldState &, CharacterId, ActionKind);
bool actionPossibleNow(const WorldState &, EntityId, ActionKind) noexcept;

// events.hpp
struct PhysicalConditionChanged { EntityId agent; PhysicalDimension dimension;
                                  ConditionValue before; ConditionValue after; };
```

### 4.3 `CONTEXT.md` — draft entries

New **Physical Condition** section, placed between Personality and the next milestone section:

> ### Physical Condition
>
> **Physical Condition**:
> An agent's *current* bodily state — health and fatigue (SIM-032). Runtime
> state: attached at spawn beside `CharacterState`, changed only through
> controlled operations; never authored data, never part of the character
> definition. Physical condition says how the body *currently allows* the
> agent to act; attributes say what it *can* do, and personality says how it
> *tends to* behave.
> _Avoid_: attribute, personality, injury
>
> **Health**:
> The uninjured axis of physical condition (SIM-032): 0–100, 100 unhurt,
> 0 incapacitated. Damaged by attacks (SIM-044); low health makes physical
> actions infeasible.
> _Avoid_: hit points, life, stat
>
> **Fatigue**:
> The exertion axis of physical condition (SIM-032): 0–100, 0 fresh, 100
> exhausted. Raised by physical actions; high fatigue makes physical actions
> infeasible.
> _Avoid_: energy, stamina

## 5. Questions flagged for review

- **Q1 — Scale and defaults.** Two unsigned 0–100 axes; health starts 100, fatigue 0. Spec v0.2 is still absent from the repo — the plan text is the authority (the SIM-031 D3 position).
- **Q2 — Gated kinds.** move, openDoor, closeDoor, follow gated; wait, stop never. (Alternative: move-only — but door work is physical exertion too; follow walks.)
- **Q3 — Gameplay constants.** Thresholds 25/90; effect deltas +3 (move/follow), +1 (doors). All placeholders in the SIM-024 D5 sense — tuning values, not structural; the change map isolates them.
- **Q4 — Recovery.** `kWait` ships empty; restoration is SIM-051's territory. (Alternative: a provisional −1 on wait — rejected: recovery policy has no ticket, and the table accepts negative deltas whenever one arrives.)
- **Q5 — Health 0 semantics.** Incapacitated, not dead; the rule already refuses exertion below 25, so health 0 is simply deep in the refused zone. Death/elimination is a later ticket's ruling.
- **Q6 — Collapse mid-route.** Left with SIM-044 (recommended, §3.7). Pulling it into SIM-032 means crossing the ownership boundary (executor cancels in-flight delegated movement when the gate flips) — implementable, but it grows scope and touches the movement system for a case nothing in this ticket can produce.
- **Q7 — Direct call vs predicate** (D12). The direct-call route was chosen for understandability and is the design direction on record; the predicate route stays available append-only if a consumer appears. Recorded here so the deviation from SIM-024 D7's reserved shape is visible, not silent.
- **Q8 — Failure-reason granularity.** A capability refusal surfaces as the existing `kPreconditionFailed` — which does not identify *which* precondition (the same granularity every other precondition has). A dedicated reason member is append-only and arrives only if diagnostics demand it (SIM-029/044).

### 5.1 Notes for downstream tickets

- **SIM-033 (fear)**: the plan lists this ticket as a dependency; fear systems read condition through `findPhysicalCondition` + the rule when they need it — no new seam.
- **SIM-037 / SIM-069 (decisions)**: condition enters the decision context as an *input* read through this module's query and rule; SIM-069 (#72) is blocked by this ticket and owns the objective-selection half.
- **SIM-039 (threats)**: threats are entities without the component until their ticket says otherwise; the rule is fail-closed, so threat planning that relies on gated kinds needs either an attached component or an explicit exemption ruling. The query's `EntityId` signature needs no change.
- **SIM-044 (attacks)**: the first *producer* of mid-route degradation — damage flows through `applyConditionDelta`; the collapse ruling (Q6) is theirs; attack effects may want negative-free deltas only (damage does not tire — fatigue is exertion's channel; that split is SIM-044's call).
- **SIM-051 (injuries and medical)**: injury state enriches the rule's input (the change map's first row); treatment is negative deltas through the same operation; the ticket's "injury definitions separate from per-character injury state" re-runs the definition/runtime split this module already follows (authored injury definitions would live in a catalog, runtime injury state in components — this module's shape is the precedent).
- **SIM-052 (inventory)**: SIM-024 D7's item/resource predicate reservation is untouched by this ticket — capability took the direct-call route; items still arrive as predicates.

## 6. Verification

### 6.1 New tests — `tests/test_physical_condition.cpp`, tag `[physical-condition]`

| # | Case | Covers |
|---|---|---|
| T1 | Vocabulary completeness: dimension enum, gate table, effect table sizes/order (compile asserts + runtime counts) | D3/D4/D6 discipline |
| T2 | Round-trip: `healthy()` defaults (100/0), `get` on both axes, custom `tryCreate` values | D2 |
| T3 | `tryCreate` battery: 0/50/100 accepted; −1, 101, `numeric_limits` extremes rejected; all-or-nothing | validate-once |
| T4 | Clamped deltas: `withDelta` over-cap → 100, under-floor → 0, mixed signs, monotonicity | D2/D6 |
| T5 | The rule at thresholds: health 24/25 and fatigue 89/90/100 boundaries; healthy → all four gated kinds permitted; wait/stop never refused; wounded/exhausted → gated kinds refused | D4, AC 2 |
| T6 | Spawn attaches healthy; `findPhysicalCondition` fail-safe battery (invalid/sentinel/garbage/foreign/dead/destroyed → nullptr) — the SIM-030/031 T7 template | D1/D7 |
| T7 | `actionPossibleNow`: agrees with the rule on a live component; fail-closed for an entity without the component; never throws | D5 |
| T8 | `applyConditionDelta`: success → component updated + `PhysicalConditionChanged` with correct before/after; invalid token → `kFailure`, no change, no event; clamping through the world op; two dimensions → two events | D6/D8, AC 4 |
| T9 | Independence: identical attribute sets with different conditions → different rule answers; the rule's signature takes condition alone | AC 1 |
| T10 | Integration: (a) planner — an exhausted agent (fatigue at the boundary, 90) with a move goal gets `kNoPlan`; a healthy agent plans the same route; (b) executor — a completed move raises fatigue by the table amount + event (and a completed kOpenDoor through the timed path); a step whose capability check fails (condition pushed to the threshold between plan and start) → `ActionFailed{kPreconditionFailed}` + `failPlan`; failed/interrupted steps apply no effects | D9/D10, AC 2/3 |

T10(a)/(b) use the existing action-execution fixture pattern (`tests/test_action_execution.cpp`'s rooms and spawn path) so the integration runs through the real planner and executor, not mocks.

### 6.2 Regression

- **Full suite green**: baseline at `28bba67` is 437 cases / 262,325 assertions; expect the new file's cases added on top and **no behavioural change** for healthy characters (the rule permits everything a healthy body does; §3.10).
- **Event streams**: every successful move/follow/door completion now publishes `PhysicalConditionChanged` — tests that pin exact event streams (action execution, decision loop, sim session, editor turns) gain entries at completion points. These updates are *expected feature visibility*, enumerated and updated deliberately, not regressions.
- **Long-run fatigue accumulation**: condition persists for a world's lifetime and nothing recovers it yet (Q4) — a test that moves a character 30+ times crosses fatigue 90 and the gate starts biting. That is the model working; affected expectations are updated per test, and recovery arrives with SIM-051/scenarios.
- **Planner bit-identity**: healthy snapshot → rule permits all kinds → plans and costs byte-identical to pre-SIM-032 for every existing planner test.
- **Sanitizers and gates**: ASan+UBSan preset green; strict-header gate clean on `physical_condition.hpp` (and the amended `events.hpp`); editor `sim_session.cpp` syntax-check clean (the `[editor]` runtime suite remains unverifiable in this container — environmental, recorded in prior proposals).

### 6.3 Commands

```
cmake --build build --target barricade_tests -j"$(nproc)"
./build/tests/barricade_tests "[physical-condition]"
./build/tests/barricade_tests
cmake --preset asan && cmake --build build/asan --target barricade_tests -j"$(nproc)" \
  && ./build/asan/tests/barricade_tests
clang++-19 -std=c++20 -Wall -Wextra -Wpedantic -fsyntax-only -Iinclude \
  -x c++ include/barricade/world/physical_condition.hpp
clang++-19 -std=c++20 -Wall -Wextra -fsyntax-only -Iinclude \
  -Itools/blueprint_editor/include -Ithird_party/entt -Ithird_party/nlohmann \
  -Ithird_party/imgui tools/blueprint_editor/src/sim_session.cpp
```

Review: two sub-agent rounds as in SIM-030/031 — an adversarial code review (validate-once unbypassable, clamping, fail-safe battery, call-site placement, determinism, the four one-line edits under mutation) and a docs-consistency review (the change map against the plan's M3–M5 ticket texts).
## 7. Implementation record

Implemented on the milestone branch, uncommitted for the user's review
(the house posture — the user commits SIM tickets). This section records
what shipped, where it deviated from the plan above, and the verification
numbers.

### 7.1 What shipped

| Area | File(s) | Content |
|---|---|---|
| The module | `include/barricade/world/physical_condition.hpp` (new), `src/world/physical_condition.cpp` (new) | `PhysicalDimension` + `kAllPhysicalDimensions` + size assert; `ConditionValue` (int32, 0–100) + bounds; `PhysicalCondition` (validate-once: `tryCreate(health, fatigue)`, `healthy()`, `get`, overflow-safe clamped `withDelta`, defaulted `operator==`, private constexpr default ctor, enum-keyed array storage); the constants `kMinHealthForAction = 25` / `kMaxFatigueForAction = 90`; `kActionConditionGated` (completeness-asserted); `conditionPermitsAction` (value + nullable overloads); `ConditionEffect` + `kActionConditionEffects` (completeness-asserted); `findPhysicalCondition`, `applyConditionDelta`, `applyActionConditionEffects`, `actionPossibleNow`. |
| The event | `include/barricade/world/events.hpp` | `PhysicalConditionChanged {agent, dimension, before, after}` — the three-place change (payload + variant arm + trait specialisation), appended after `PlanReplanned`. |
| Spawn attach | `src/world/character.cpp` | `spawnCharacter` attaches `PhysicalCondition::healthy()` after the `KnowledgeBase` attach — the runtime-state family, never detached. |
| Planner | `src/world/goap_planner.cpp` | `Search::condition` snapshot member; set once at `runSearch` entry (the world-read-once posture); the expansion loop refuses kinds the rule rejects **before** the kind's candidate work (move's Dijkstra included). `SimState`, `preconditionsHold`, `holdsSim` and the lens table untouched. |
| Executor | `src/world/action_executor.cpp` | Start pipeline check (4b): `!actionPossibleNow` → `ActionFailed{kPreconditionFailed}` + `failPlan(kExecutionFailed)` (after the precondition loop, before the route). `finishComplete`: `kind` copied before `records_.erase`, `applyActionConditionEffects` after `ActionCompleted` and before the plan bridge. The inline `kStop` completion path applies effects too (empty table today — uniformity). |
| Tests | `tests/test_physical_condition.cpp` (new, tag `[physical-condition]`), `tests/CMakeLists.txt`, `CMakeLists.txt` | 14 cases covering T1–T10 (§6.1) plus the boundary/event-semantics pins below. |
| Catalog pin | `tests/test_objective_selection.cpp` | The structural `std::variant_size_v<AnyEvent>` pin 26 → 27 (the counted three-place change). |
| Docs | `docs/systems/physical-condition.md` (new); `CONTEXT.md` (Physical Condition / Health / Fatigue entries); `characters.md`, `attributes.md`, `personality.md`, `actions.md`, `planning.md`, `action-execution.md`, `event-system.md` (SIM-032 obligations discharged / seams recorded) | — |

### 7.2 Deviations and refinements from the plan above

1. **Event semantics refined: "one event per real change", not "one per
   successful delta" (§3.4).** The proposal's operation sketch said
   "on success publish `PhysicalConditionChanged`". The implementation
   publishes **only when the value actually moved**: a delta clamped at a
   boundary the character already sits at (health 100, +5) applies,
   returns `kOk` and publishes nothing. Rationale: the event's name is a
   promise that something changed — `before == after` would be a lie on
   the bus; diagnostics reading the stream would see noise events that
   claim nothing. Pinned by `test_physical_condition.cpp` T8 (the cap
   no-op, the floor no-op, and the real-change cases). The clamping
   semantics themselves are unchanged (§3.4's first paragraph ships as
   written).
2. **T10(b) initially pinned completion through `kOpenDoor` only; the
   review round added the real `kMove` case.** The first implementation ran
   the completion-effect case through `kOpenDoor` (the timed path) and
   recorded the substitution here — both completions funnel through the
   same `ActionExecutor::finishComplete` call site. The code review flagged
   the missing delegated-arrival assertion (the `[action-execution]` suite
   covers `kMove` *movement* but never asserts condition), and the shipped
   suite now pins **both** completion paths — `kMove` through real movement
   (+3 at arrival) and `kOpenDoor` (+1, timed) — plus the interrupted-step
   case (an abandoned pursuit applies nothing) and the empty-table `kWait`
   case. §6.1's T10(b) row now reads true as written.
3. **Cross-world token tests follow the SIM-031 T7 posture, not a
   naive "foreign token" shape.** EntityRegistry tokens store entt's
   packed 32-bit handle, so a raw value from one registry can alias a
   live entity in another; a "stranger character from world B queried in
   world A" test is ill-defined under that model (it can alias world A's
   hero). The shipped tests query **the other world** with **this world's
   token**, where the aliasing entity is component-less — pinning
   per-registry liveness + the kind guard, exactly as
   `test_personality.cpp` T7 does.
4. **The §6.2 event-stream regression did not materialise.** The
   prediction was that stream-pinning tests (action execution, decision
   loop, sim session, editor turns) would gain `PhysicalConditionChanged`
   entries at completions. They did not: the suites passed unchanged —
   `renderLifecycle`-style pins filter to the event types they name, and
   the rest use targeted assertions. The long-run fatigue accumulation
   risk also did not bite (no existing test drives 30+ completions for
   one character). The **only** test change beyond the new file was the
   deliberate variant-size pin (26 → 27) in `test_objective_selection.cpp`.
5. **The `Search` struct's snapshot member uses a `///` Doxygen comment
   in a `.cpp`** — consistent with the file's existing house style
   (the planner's internal comments are Doxygen-flavoured throughout).

### 7.3 Verification

Baseline at `28bba67`: 437 cases / 262,325 assertions.

| Gate | Result |
|---|---|
| `cmake --build build --target barricade_tests` | green, no warnings (clang++-19) |
| `./build/tests/barricade_tests "[physical-condition]"` | 14 cases / 327 assertions green |
| `./build/tests/barricade_tests` (full) | **451 cases / 262,652 assertions** green (+14 cases, +327 assertions vs baseline — all inside the new file) |
| ASan+UBSan preset, full suite | green (451 / 262,652) |
| Strict-header gate: `physical_condition.hpp`, `events.hpp` | clean (`-Wall -Wextra -Wpedantic -fsyntax-only`; the expected "pragma once in main file" warning aside) |
| Editor `sim_session.cpp` syntax-check | clean |
| `[editor]` runtime suite | not buildable in this container (`BARRICADE_BUILD_TOOLS=OFF`) — the recorded environmental limitation, unchanged from SIM-030/031 |

### 7.4 Review dispositions

Two sub-agent rounds as in SIM-030/031: an adversarial code review and a
docs-consistency review. Both returned **ship-after-fixes** with zero
CRITICAL and zero MAJOR findings; every MINOR and nearly every NIT was
fixed, and the fixes were re-verified (§7.3's numbers are post-fix).

**Code review** (0 CRITICAL / 0 MAJOR / 3 MINOR / 5 NIT):

- **MINOR-1 — vacuous T9 assertion** (`conditionPermitsAction(healthy,
  kind) == conditionPermitsAction(healthy, kind)` is X == X). **Fixed**:
  replaced with a non-vacuous pin — healthy permits every kind; the tired
  condition refuses exactly the gated kinds. (The docs review's
  OBSERVATION-1 flagged the same line.)
- **MINOR-2 — T10(b)'s `kOpenDoor` substitution left the delegated-arrival
  path unasserted.** **Fixed**: a real `kMove` completion case was added
  (real movement, arrival → consume → +3 + event). See §7.2 item 2.
- **MINOR-3 — no interrupted-step pin.** **Fixed**: an interruption case
  was added (`interruptAction` on a running move → no effect, no event —
  D9's unowned movement never consumes an arrival).
- **NIT-4 — `events.hpp` include order.** **Fixed**: `physical_condition.hpp`
  moved to its alphabetical slot (between `perception.hpp` and
  `plan.hpp`).
- **NIT-5 — transitive `action_executor.hpp` include in the test.**
  **Fixed**: direct include added.
- **NIT-6 — redundant sentinel coverage in T6** (`EntityId{}` and
  `EntityId(EntityId::kInvalidRaw)` are the same token). **Fixed**: the
  duplicate REQUIRE removed; the comment made accurate.
- **NIT-7a — the header said the snapshot is "taken at `plan()` entry";
  it is read at `runSearch`'s first step.** **Fixed**: the header Doxygen
  now says "the search's single entry point (`runSearch`'s first step)".
- **NIT-7b — action-execution.md's "its own failure class" could be
  misread as promising a dedicated reason code.** **Fixed**: step 5 now
  states the refusal fails closed through the same bridge **and reason**
  (`kPreconditionFailed`; Q8 defers a dedicated member).
- **NIT-8 — pipeline numbering divergence** (code's "(4b)" vs the doc's
  step 5). **Fixed**: a cross-reference note in action-execution.md.

**Docs review** (0 CRITICAL / 0 MAJOR / 3 MINOR / 3 NIT / 3 OBSERVATION):

- **MINOR-1 — proposal §4.1's file inventory drifted from the shipped
  changeset.** **Fixed**: rows added for `docs/systems/event-system.md`
  (catalog paragraph) and `tests/test_objective_selection.cpp` (the
  `AnyEvent` size pin); the action-execution.md row reworded (events-section
  amendment; the per-kind table untouched); the characters.md "boundaries"
  claim made true — a parallel Boundaries bullet was added (the reviewer's
  preferred option).
- **MINOR-2 — stale resource-actions dating** (action-execution.md still
  said "SIM-032+"). **Fixed**: "SIM-039 / SIM-052 and friends".
- **MINOR-3 — §6.1's T10(b) row didn't match the shipped test.**
  **Fixed by implementation**: the row now reads true as written (the
  `kMove` completion and interruption cases landed — code review
  MINOR-2/3).
- **NIT-1 — §6.1's threshold numbers were stale** (89/90/91; fatigue 91).
  **Fixed**: updated to the shipped values (89/90/100; fatigue at the
  boundary, 90).
- **NIT-2 — "one call each" undercounts the module's call sites** (the
  planner makes two calls; the executor three). **Fixed**: reworded in
  physical-condition.md (×2), `physical_condition.hpp` and §3.8 — "one
  contact with the rule each, plus the module's query and effect calls".
- **NIT-3 — SIM-069 ownership stated unconditionally.** **Fixed**: the
  hedge from issue #72 is recorded ("whichever ticket lands first owns the
  decision-context seam").
- **OBSERVATION-1** — the vacuous T9 assertion (same as code review
  MINOR-1). **Fixed**.
- **OBSERVATION-2** — §0 "At a glance" is not in the SIM-030/031 template.
  **No action** (reviewer: benign, arguably an improvement).
- **OBSERVATION-3** — §6.2's predicted event-stream updates were not
  needed. **No action needed**; already recorded in §7.2 item 4.

The docs review additionally verified and cleared: accuracy vs code
(thresholds, effect values, gated set, signatures, ordering claims,
integration claims), all cross-links, the CONTEXT.md entries against §4.3's
draft (byte-diff clean), the Q1–Q8 references, the plan cross-check
(SIM-033/037/039/044/051/052 texts and issue #72 coherent with what
shipped), terminology (avoid-lists honoured), the staleness sweep, and the
verification numbers.
