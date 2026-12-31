#pragma once

/// \file
/// \brief Physical condition: the current bodily state and the two
/// capability questions (SIM-032).
///
/// \par What this is
/// The runtime bodily state of an agent — two validated numbers,
/// **health** (0–100, 100 = unhurt) and **fatigue** (0–100, 0 = fresh) —
/// plus everything the simulation asks of them. The module is deliberately
/// the **single home** of all condition logic (SIM-032 proposal §3):
///
/// - \c PhysicalCondition — the validate-once value, attached as an entt
///   component at spawn and changed only through \c applyConditionDelta;
/// - \c conditionPermitsAction — **the rule**: the single function that
///   says whether a body may attempt an action. All condition logic for
///   the planner lives here and nowhere else;
/// - \c actionPossibleNow — **the execution question**: the executor's
///   single contact with condition at step start;
/// - \c applyConditionDelta / \c applyActionConditionEffects — **the
///   mutation path**: the only writes, clamped, announced by
///   \c PhysicalConditionChanged.
///
/// The planner and the executor contain **no** condition logic — one
/// contact with the rule each, plus this module's query and effect calls —
/// so any redesign of the logic propagates to both sides automatically
/// (the change map: proposal §3.8).
///
/// \par Condition, attributes, personality
/// Physical condition is the third content type in the M3 sequence and the
/// only one that is **runtime state**: attributes (SIM-030) and personality
/// (SIM-031) are authored definition data, immutable and shared by every
/// instance; condition is the character's *current* bodily state, attached
/// beside \c CharacterState at spawn (the \c MovementState/\c Senses/
/// \c KnowledgeBase family — always present, never detached) and drifting
/// over the scenario. The separation is structural: no code path derives
/// one from another, and \c conditionPermitsAction's signature takes the
/// condition value alone — independence from attributes is a type fact,
/// not a convention. SIM-036's one contact is the exertion side: \c
/// applyActionConditionEffects scales the positive (exertion) deltas by
/// the agent's strength (\c exertionScale), while the rule keeps its
/// condition-only signature — feasibility follows indirectly (weaker
/// agents tire into the same gate sooner), and recovery deltas pass
/// unscaled. Condition says how the body *currently allows* the
/// agent to act.
///
/// \par The rule and the two questions
/// The rule is a threshold over the two axes: a **gated** kind (the
/// physically exerting four — move, openDoor, closeDoor, follow; the table
/// \c kActionConditionGated is the declaration) is refused when the body is
/// too hurt (health below \c kMinHealthForAction) or too tired (fatigue at
/// or above \c kMaxFatigueForAction). Ungated kinds (wait, stop) are never
/// refused. The planner consults the rule once per expansion, from a
/// snapshot read once at the search's single entry point (\c runSearch's
/// first step — the planner writes nothing, so the value is constant for
/// the whole search); the executor consults
/// \c actionPossibleNow at every step start — the same rule through the
/// live component — so a plan made while healthy and executed while
/// exhausted fails at the next step boundary and the persistence
/// differential re-plans. **Mid-route ruling** (proposal §3.7): the leg in
/// flight runs to completion; the plan breaks at the next boundary; nothing
/// cancels a movement the executor does not provably own (SIM-027 D8).
///
/// \par Actions tire you
/// \c kActionConditionEffects is the per-kind table of what a successfully
/// completed action does to the body (walking tires; door work tires a
/// little; wait and stop are empty). The executor applies it at completion
/// — failed and interrupted steps apply nothing. Negative deltas are the
/// reserved recovery channel: SIM-051's medical actions and any later rest
/// mechanics express treatment through the same operation.
///
/// \par Boundaries
/// No cost pricing: the ticket's "feasibility and costs" ships the
/// feasibility half; a condition cost factor has no consumer yet and would
/// land as one more single function at the planner's step-cost sites
/// (proposal D11). No recovery policy (Q4 — \c kWait ships empty;
/// restoration is SIM-051's territory). The gate is a **direct call, not a
/// predicate** (proposal D12/Q7): SIM-024 D7's predicate reservation is
/// honoured for items (SIM-052); capability took the simpler route because
/// nothing consumes it through the predicate vocabulary today. No collapse
/// mid-route mechanism — SIM-044 D9 rules the gate **is** the semantics (the
/// leg in flight runs to completion per §3.7; the next boundary refuses
/// exertion), so the movement system gains no condition awareness. No
/// authored starting condition (scenario authors call
/// \c applyConditionDelta after spawn). No death at health 0 — 0 means
/// incapacitated, and the rule already refuses exertion far above it.
///
/// \par Determinism
/// The rule is a pure function of the value; the planner reads condition
/// once at entry (the snapshot posture); the executor's checks run in fixed
/// order; effects apply at deterministic completion points. Same setup +
/// same operation journal → identical state and event stream.

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/world/action.hpp"
#include "barricade/world/attribute.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>

namespace barricade {

class WorldState; ///< The operations below take it by reference only.

// ---------------------------------------------------------------------------
// The dimensions
// ---------------------------------------------------------------------------

/// \brief The axes of physical condition.
///
/// Closed and append-only, with the \c PersonalityTraitKind completeness
/// discipline: \c kCount is a sentinel, \c kAllPhysicalDimensions lists
/// every dimension in declaration order, and the \c static_assert catches
/// any omission at compile time. Health and fatigue are the two axes the
/// ticket names; SIM-051's injuries may add dimensions (the table and the
/// rule iterate the array, so coverage follows automatically).
enum class PhysicalDimension : std::uint8_t {
  kHealth,  ///< The uninjured axis: 100 unhurt, 0 incapacitated. Damaged
            ///< by attacks (SIM-044); low health refuses exertion.
  kFatigue, ///< The exertion axis: 0 fresh, 100 exhausted. Raised by
            ///< physical actions; high fatigue refuses exertion.
  kCount,   ///< Sentinel: never a real dimension; keeps the completeness
            ///< static_assert compile-checked.
};

/// \brief Every physical dimension, in enum declaration order.
inline constexpr PhysicalDimension kAllPhysicalDimensions[] = {
    PhysicalDimension::kHealth, PhysicalDimension::kFatigue};

/// \brief The number of physical dimensions (\c kCount as \c std::size_t) —
/// the bound of \c PhysicalCondition's storage and of the test battery.
inline constexpr std::size_t kPhysicalDimensionCount =
    static_cast<std::size_t>(PhysicalDimension::kCount);

static_assert(std::size(kAllPhysicalDimensions) == kPhysicalDimensionCount,
              "every PhysicalDimension must appear in "
              "kAllPhysicalDimensions, in enum declaration order");

// ---------------------------------------------------------------------------
// The scale
// ---------------------------------------------------------------------------

/// \brief One condition value: an integer on the 0–100 scale.
///
/// Unsigned because health and fatigue are **magnitudes of bodily state**,
/// not dispositions — there is no meaningful "zero direction" the way
/// personality's signed scale has one (SIM-031 D3's contrast). Exact
/// validation (no NaN/epsilon cases), trivial determinism, constexpr
/// factories — the SIM-030 authoring discipline.
using ConditionValue = std::int32_t;

/// \brief The scale's lower bound (inclusive): 0 — incapacitated /
///   exhausted.
inline constexpr ConditionValue kMinConditionValue = 0;

/// \brief The scale's upper bound (inclusive): 100 — unhurt / fresh.
inline constexpr ConditionValue kMaxConditionValue = 100;

// ---------------------------------------------------------------------------
// PhysicalCondition
// ---------------------------------------------------------------------------

/// \brief An agent's current bodily state: health and fatigue.
///
/// Validate-once value (the \c AttributeSet / \c PersonalityDefinition
/// posture): the only construction paths are \c tryCreate (all-or-nothing)
/// and \c healthy(), and every instance holds two in-range values —
/// consumers may trust the invariant without re-validating. The runtime
/// form of that invariant is \c applyConditionDelta: the component only
/// moves through clamped \c withDelta results, so no write path can
/// produce an out-of-range value.
///
/// Storage is the enum-keyed array, not two named fields: the validation
/// loop and the test battery iterate the array sized by
/// \c kPhysicalDimensionCount, and an added dimension (SIM-051) is a
/// one-line enum change with automatic coverage.
class PhysicalCondition {
public:
  /// \brief Validate and construct from explicit health and fatigue.
  ///
  /// All-or-nothing: one value outside [0, 100] rejects the whole state
  /// (the \c AttributeSet::tryCreate posture). Out-of-range input is
  /// rejected, never repaired — clamping here would hide authoring bugs
  /// and invent a second scale rule; runtime drift clamps through
  /// \c withDelta, which is a different operation with different
  /// semantics.
  ///
  /// \return the validated condition, or \c std::nullopt when either value
  ///   is outside [\c kMinConditionValue, \c kMaxConditionValue].
  static constexpr std::optional<PhysicalCondition>
  tryCreate(ConditionValue health, ConditionValue fatigue) noexcept {
    if (health < kMinConditionValue || health > kMaxConditionValue ||
        fatigue < kMinConditionValue || fatigue > kMaxConditionValue) {
      return std::nullopt;
    }
    PhysicalCondition condition;
    condition.values_[static_cast<std::size_t>(PhysicalDimension::kHealth)] =
        health;
    condition.values_[static_cast<std::size_t>(PhysicalDimension::kFatigue)] =
        fatigue;
    return condition;
  }

  /// \brief The uninjured, fresh condition: health 100, fatigue 0.
  ///
  /// Valid by construction; the spawn default (\c spawnCharacter attaches
  /// it) and the \c neutral() analogue of the authored types — "a character
  /// in good shape". The two axes have **different** defaults (unlike
  /// personality's uniform neutral): full health and zero fatigue.
  static constexpr PhysicalCondition healthy() noexcept {
    PhysicalCondition condition;
    condition.values_[static_cast<std::size_t>(PhysicalDimension::kHealth)] =
        kMaxConditionValue;
    condition.values_[static_cast<std::size_t>(PhysicalDimension::kFatigue)] =
        kMinConditionValue;
    return condition;
  }

  /// \brief One dimension's value.
  ///
  /// Invariant: always within [\c kMinConditionValue, \c kMaxConditionValue]
  /// — no bounds check, because every instance satisfies it by construction
  /// and every dimension below \c kCount indexes the array
  /// (completeness-asserted). \c kCount is a sentinel, never a real
  /// dimension; passing it is a programming error (the same posture as
  /// \c AttributeKind's sentinel).
  constexpr ConditionValue get(PhysicalDimension dimension) const noexcept {
    return values_[static_cast<std::size_t>(dimension)];
  }

  /// \brief The clamped value rule: this condition with \c delta applied to
  ///   one dimension.
  ///
  /// Pure — writes nothing, emits nothing; the world operation
  /// \c applyConditionDelta is the only write path, and it routes through
  /// here so the clamping rule exists exactly once. A delta over the cap
  /// lands at \c kMaxConditionValue, under the floor at
  /// \c kMinConditionValue: runtime condition drifts to the boundary, and
  /// the rule (\c conditionPermitsAction) decides what the boundary means.
  ///
  /// The clamping is overflow-safe: the comparison is made against the
  /// distance to the bound, never against \c value + delta (which could
  /// overflow for extreme deltas — the test battery pins the extremes).
  ///
  /// Precondition: \c dimension below \c kCount (the sentinel posture).
  constexpr PhysicalCondition
  withDelta(PhysicalDimension dimension, ConditionValue delta) const
      noexcept {
    PhysicalCondition updated = *this;
    ConditionValue &value =
        updated.values_[static_cast<std::size_t>(dimension)];
    if (delta >= 0) {
      value = (delta >= kMaxConditionValue - value) ? kMaxConditionValue
                                                    : value + delta;
    } else {
      value = (delta < kMinConditionValue - value) ? kMinConditionValue
                                                    : value + delta;
    }
    return updated;
  }

  /// \brief Value comparison (tests, determinism pins).
  friend constexpr bool
  operator==(PhysicalCondition, PhysicalCondition) = default;

private:
  /// The two values, indexed by \c PhysicalDimension.
  std::array<ConditionValue, kPhysicalDimensionCount> values_{};

  /// Private: only \c tryCreate and \c healthy() construct conditions, so
  /// every instance satisfies the range invariant. Explicitly \c constexpr
  /// so the class stays a literal type (the defaulted \c operator== above
  /// requires it — SIM-030's build error is the lesson).
  constexpr PhysicalCondition() = default;
};

// ---------------------------------------------------------------------------
// The rule — the single GOAP home
// ---------------------------------------------------------------------------

/// \brief The health below which a gated kind is refused.
///
/// **Gameplay placeholder** (SIM-032 Q3, flagged): a body under this
/// health cannot attempt exertion. The value is tuning, not structure —
/// the change map (proposal §3.8) isolates it here, and SIM-051's injuries
/// may enrich the rule around it.
inline constexpr ConditionValue kMinHealthForAction = 25;

/// \brief The fatigue at or above which a gated kind is refused.
///
/// **Gameplay placeholder** (SIM-032 Q3, flagged): a body at this fatigue
/// or above cannot attempt exertion. Same isolation as
/// \c kMinHealthForAction.
inline constexpr ConditionValue kMaxFatigueForAction = 90;

/// \brief How strongly strength scales exertion (SIM-036 D8).
///
/// **Gameplay placeholder** (SIM-036 proposal, flagged): \c exertionScale
/// is the inverted centred multiplier \c (1 − (f − 0.5) × 2 × this) —
/// neutral (50) is \c × 1.0f exactly; strength 100 halves the exertion
/// delta, strength 0 raises it by half. One number, isolated here,
/// editable in one place (the SIM-032 Q3 precedent).
inline constexpr float kStrengthExertionWeight = 0.5f;

/// \brief The exertion scale from an agent's strength fraction (SIM-036 D8).
///
/// Stronger agents tire less from the same physical action: the scale is
/// applied to the positive (exertion) deltas of \c kActionConditionEffects
/// at the module's single mutation path (\c applyActionConditionEffects).
/// **Feasibility follows through the existing gate, deliberately** —
/// \c conditionPermitsAction keeps its condition-only signature (SIM-032's
/// "independence from attributes is a type fact" survives): a weak agent
/// exhausts sooner and is refused by the *same* gate sooner, so the
/// ticket's "feasibility and exertion" arrive with one mechanism and no
/// duplicated gate. Negative (recovery) deltas pass unscaled — recovery is
/// the reserved treatment channel (SIM-051), not strength-governed
/// exertion. The fraction is sanitised through
/// \c attributeFractionNormalised; pure and \c constexpr: no world, no
/// agent.
constexpr float exertionScale(float strengthFraction) noexcept {
  const float strength = attributeFractionNormalised(strengthFraction);
  return 1.0f - (strength - 0.5f) * 2.0f * kStrengthExertionWeight;
}

/// \brief Whether each action kind is gated by physical condition, indexed
///   by \c ActionKind (completeness-asserted).
///
/// The declaration of **which actions the rule can refuse**: the physically
/// exerting kinds — move, openDoor, closeDoor, follow, attack (SIM-044
/// D1), and SIM-045's hide/search, which declare fatigue costs like every
/// exerting kind — are gated; \c kWait (the timing sink) and \c kStop (a
/// synchronous cancel) involve no exertion and are never refused (SIM-032
/// Q2). The table lives here — with the rule that reads it — so the
/// planner and the executor hold no kind lists of their own.
inline constexpr bool kActionConditionGated[] = {
    /* kMove      */ true,
    /* kOpenDoor  */ true,
    /* kCloseDoor */ true,
    /* kWait      */ false,
    /* kFollow    */ true,
    /* kStop      */ false,
    /* kAttack    */ true,
    /* kHide      */ true,
    /* kSearch    */ true};

static_assert(std::size(kActionConditionGated) == kActionKindCount,
              "every ActionKind must have exactly one entry in "
              "kActionConditionGated");

/// \brief THE rule: may this body attempt this action?
///
/// All condition logic for the planner lives here, nowhere else. A
/// non-gated kind is always permitted; a gated kind is permitted exactly
/// when the body is neither too hurt (health below
/// \c kMinHealthForAction) nor too tired (fatigue at or above
/// \c kMaxFatigueForAction). The signature takes the condition value
/// **alone** — no attributes, no personality, no world: independence from
/// attributes is a type fact, and the function is trivially testable in
/// isolation.
///
/// The planner and the executor both ultimately call this function (the
/// executor through \c actionPossibleNow), so the two sides cannot
/// disagree — agreement is by construction, not by convention.
///
/// Precondition: \c kind below \c ActionKind::kCount (the registry only
/// ever holds valid kinds; the sentinel posture).
constexpr bool
conditionPermitsAction(PhysicalCondition condition,
                       ActionKind kind) noexcept {
  if (!kActionConditionGated[static_cast<std::size_t>(kind)]) {
    return true;
  }
  return condition.get(PhysicalDimension::kHealth) >= kMinHealthForAction &&
         condition.get(PhysicalDimension::kFatigue) < kMaxFatigueForAction;
}

/// \brief The rule over a possibly-absent component: fail-closed.
///
/// A missing component answers false (the house posture — an agent whose
/// condition cannot be resolved cannot be proven able). Both agent kinds
/// are spawned with the component since SIM-043 (Q1-A), so this overload
/// exists for garbage/invalid tokens and for hypothetical agent kinds
/// spawned without it.
constexpr bool conditionPermitsAction(const PhysicalCondition *condition,
                                      ActionKind kind) noexcept {
  return condition != nullptr && conditionPermitsAction(*condition, kind);
}

/// \brief True iff the condition indicates the body is **in need**
/// (SIM-047's v1 premise): health below \c kMinHealthForAction or fatigue
/// at or above \c kMaxFatigueForAction — the action-feasibility rule's
/// own terms, read kind-agnostically.
///
/// The premise behind a character's \c kCondition share item and its
/// \c kRequestHelp proposal (communication.hpp): the same two numbers
/// \c conditionPermitsAction gates on, stated as "the body is below the
/// feasibility thresholds" rather than per action kind. Fail-closed on a
/// missing component (a body that cannot be resolved cannot be proven
/// able — the house posture).
constexpr bool
conditionIndicatesNeed(const PhysicalCondition *condition) noexcept {
  return condition != nullptr &&
         (condition->get(PhysicalDimension::kHealth) < kMinHealthForAction ||
          condition->get(PhysicalDimension::kFatigue) >= kMaxFatigueForAction);
}

// ---------------------------------------------------------------------------
// The per-kind effect table — what actions do to the body
// ---------------------------------------------------------------------------

/// \brief One declared condition effect: a dimension and a delta.
///
/// The \c ActionEffect shape for the condition channel: an ungrounded,
/// kind-keyed declaration. Deltas are applied **clamped** at completion
/// (the \c withDelta rule); negative deltas are the reserved recovery
/// channel (SIM-051's treatment, any later rest mechanics).
struct ConditionEffect {
  PhysicalDimension dimension; ///< Which axis moves.
  ConditionValue delta;        ///< The signed amount (clamped at apply).
};

// Per-kind declaration lists. Empty sets (wait, stop) are spelled with the
// dispatch spans' empty form below — zero-length arrays are not standard
// C++ (the SIM-024 tables' posture).

/// \brief kMove's effects: walking tires.
inline constexpr ConditionEffect kMoveConditionEffects[] = {
    {PhysicalDimension::kFatigue, 3}};

/// \brief kOpenDoor's effects: forcing a door tires.
inline constexpr ConditionEffect kOpenDoorConditionEffects[] = {
    {PhysicalDimension::kFatigue, 1}};

/// \brief kCloseDoor's effects: forcing a door back tires.
inline constexpr ConditionEffect kCloseDoorConditionEffects[] = {
    {PhysicalDimension::kFatigue, 1}};

/// \brief kFollow's effects: it walks too — the same exertion as move
///   (SIM-032 Q2's consistency ruling; the planner-level follow is
///   provisional, SIM-024 §3.4, and the divergence note stays there).
inline constexpr ConditionEffect kFollowConditionEffects[] = {
    {PhysicalDimension::kFatigue, 3}};

/// \brief kAttack's effects: swinging tires (SIM-044 D1).
///
/// The attacker's exertion — the same weight as move/follow (placeholder,
/// flagged for SIM-063). SIM-032's recorded split lands here: *damage does
/// not tire — fatigue is the exertion channel*; the target's damage is the
/// resolution's (SIM-044 D2), on a different agent and axis, not this
/// table's.
inline constexpr ConditionEffect kAttackConditionEffects[] = {
    {PhysicalDimension::kFatigue, 3}};

/// \brief kHide's effects: settling into cover tires a little (SIM-045).
///
/// Placeholder, flagged for SIM-063's archetype tuning (the
/// kAttackConditionEffects precedent): the concealment crouch strains
/// differently from the strike — the value is tuning, not structure.
inline constexpr ConditionEffect kHideConditionEffects[] = {
    {PhysicalDimension::kFatigue, 1}};

/// \brief kSearch's effects: hunting eyes tires more (SIM-045).
///
/// Placeholder, flagged for SIM-063 (the same posture): actively scanning
/// a room for concealed agents costs more than settling into cover, less
/// than swinging.
inline constexpr ConditionEffect kSearchConditionEffects[] = {
    {PhysicalDimension::kFatigue, 2}};

/// \brief Effects per action kind, indexed by \c ActionKind
///   (completeness-asserted).
///
/// **Placeholders** (SIM-032 Q3, the SIM-024 D5 precedent): there are no
/// existing constants to derive them from, and tuning is gameplay's call.
/// \c kWait and \c kStop declare nothing: recovery policy has no ticket
///   (Q4 — restoration is SIM-051's territory), and an instantaneous
///   cancel is no exertion. SIM-045's \c kHide / \c kSearch declare the
///   concealment exertion (SIM-063 tunes). The executor applies this
///   table at successful completion only; failed and interrupted steps
///   apply nothing.
inline constexpr std::span<const ConditionEffect> kActionConditionEffects[] = {
    /* kMove      */ kMoveConditionEffects,
    /* kOpenDoor  */ kOpenDoorConditionEffects,
    /* kCloseDoor */ kCloseDoorConditionEffects,
    /* kWait      */ {},
    /* kFollow    */ kFollowConditionEffects,
    /* kStop      */ {},
    /* kAttack    */ kAttackConditionEffects,
    /* kHide      */ kHideConditionEffects,
    /* kSearch    */ kSearchConditionEffects};

static_assert(std::size(kActionConditionEffects) == kActionKindCount,
              "every ActionKind must have exactly one effect set");

// ---------------------------------------------------------------------------
// The world operations
// ---------------------------------------------------------------------------

/// \brief The agent's live physical condition, or \c nullptr.
///
/// The \c findMovement shape (runtime component resolution), not the
/// \c findAttributeSet shape (definition resolution) — condition is
/// runtime state. Null at every step: invalid, stale, foreign or garbage
/// tokens; dead entities; live entities without an \c AgentState (the
/// agent-shape kind guard — findAgent resolves characters' composed and
/// threats' standalone \c AgentState alike, SIM-043) or without the
/// component (unreachable for spawned agents since SIM-043 Q1-A attaches
/// a healthy condition at both spawn paths). Never throws, never UB (the
/// \c findCharacter/\c findAgent safety posture).
///
/// The parameter is \c EntityId per the \c findAgent precedent: every id
/// type converts implicitly (SIM-001 upcast) — no signature change across
/// agent kinds.
const PhysicalCondition *findPhysicalCondition(const WorldState &world,
                                               EntityId id) noexcept;

/// \brief Apply a signed delta to one condition dimension — the only write
///   path.
///
/// Validate-first (live agent of any kind — SIM-043 Q1-A widened the
/// guard from characters to agents —, component present; the
/// \c setLocation shape, all checks reads, nothing mutated until every
/// check passes), then clamp through \c PhysicalCondition::withDelta and
/// write atomically. A delta over the cap lands at the cap, under the
/// floor at the floor: clamping is the semantics, never rejection.
///
/// **Event semantics**: \c PhysicalConditionChanged is published only when
/// the value actually moved — a delta clamped at a boundary the agent
/// already sits at (health 100, +5) applies, returns \c Status::kOk and
/// publishes **nothing** (the event's name is a promise that something
/// changed). A two-axis change is two operations, two events.
///
/// The event is cause-agnostic: an action's exertion, an attack's damage
/// (SIM-044) and a scenario author's adjustment are indistinguishable on
/// the bus — the producer knows, and diagnostics read the stream.
///
/// \return \c Status::kOk on success (including a clamped no-op);
///   \c Status::kFailure on any invalid input, with no state change and no
///   event.
Status applyConditionDelta(WorldState &world, AgentId id,
                           PhysicalDimension dimension,
                           ConditionValue delta);

/// \brief Apply one successfully completed action's condition effects.
///
/// Reads \c kActionConditionEffects for \c kind and routes each entry
/// through \c applyConditionDelta (the clamping and event rules are the
/// operation's, not duplicated here). An empty table entry is a no-op
/// returning \c Status::kOk. The executor calls this at successful
/// completion only — failed and interrupted steps apply nothing.
///
/// \return \c Status::kOk unless a delta's validation fails (unreachable
///   for a live agent with the component — the record the executor
///   completes from guarantees both).
Status applyActionConditionEffects(WorldState &world, AgentId id,
                                   ActionKind kind);

/// \brief THE execution question: can this agent do this action right
///   now?
///
/// The executor's single contact with condition at step start. Resolves
/// the live component through \c findPhysicalCondition and delegates to
/// the rule — fail-closed: a missing component answers false (the
/// nullable overload), so an agent whose condition cannot be resolved
/// cannot be proven able. Since SIM-043 Q1-A every spawned agent kind
/// carries the component, so the rule — not the exemption — decides for
/// characters and threats alike. The executor maps a false answer to
/// \c ActionFailed{ActionFailureReason::kPreconditionFailed} — the
/// existing reason, which does not identify *which* precondition (the
/// same granularity every other precondition has; a dedicated member is
/// append-only and arrives only if diagnostics demand it — SIM-032 Q8).
bool actionPossibleNow(const WorldState &world, EntityId agent,
                       ActionKind kind) noexcept;

} // namespace barricade