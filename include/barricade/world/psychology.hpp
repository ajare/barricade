#pragma once

/// \file
/// \brief Psychology: an agent's current emotional state — fear first
/// (SIM-033).
///
/// \par What this is
/// The runtime emotional state of an agent — starting with one validated
/// number, **fear** (0–100, 0 = calm, 100 = overwhelmed) — plus everything
/// the simulation asks of it. The module is deliberately the **single
/// home** of all psychology logic (SIM-033 proposal §3), in the SIM-032
/// shape:
///
/// - \c PsychologyState — the validate-once value, attached as an entt
///   component at spawn and changed only through \c applyPsychologyDelta;
/// - \c accumulateFear — **the accumulation channel**: the rule-modulated
///   write through which a perceived danger raises fear (bravery damps,
///   never to zero; emotional stability signs the damping);
/// - \c fearRecoveryPerTurn — **the recovery rule**: one pure function,
///   accelerated by stability and bravery, with constant ranges that make
///   eventual recovery structural;
/// - \c updateFear — **the system**: the canonical per-turn recovery tick,
///   sixth of nine;
/// - \c updateGroupFear — **the group system** (SIM-034): the per-turn social
///   layer — nearby characters' fear propagates and bravery reassures, in one
///   frozen-snapshot pass that grants update order no advantage;
/// - \c applyPsychologyDelta — **the mutation path**: the only writes,
///   clamped, announced by \c PsychologyChanged;
/// - \c findPsychologyState / \c fearFraction — the query pair: runtime
///   component resolution, and the decision seam's fail-closed resolver.
///
/// The planner, the executor and the manager contain **no** psychology
/// logic — fear never gates, forces or removes an objective (the ticket's
/// "input to decision evaluation rather than directly forcing an
/// action"); its one decision-side contact is the scorer's risk damping,
/// fed through \c EvaluationContext (SIM-022's seam; proposal §3.5).
///
/// \par Psychology, attributes, personality, condition
/// Psychology is the fourth content type in the M3 sequence and the second
/// that is **runtime state**: attributes (SIM-030) and personality (SIM-031)
/// are authored definition data; physical condition (SIM-032) and psychology
/// are the character's *current* state, attached beside \c CharacterState
/// at spawn (the \c MovementState/\c Senses/\c KnowledgeBase/
/// \c PhysicalCondition family — always present, never detached) and
/// drifting over the scenario. Psychology says how the agent currently
/// *feels*; the rules below read the other layers' **fractions as values**
/// (bravery through \c findAttributeSet, stability through
/// \c findPersonalityDefinition) — no code path derives one layer from
/// another, and the independence is structural.
///
/// \par The producer question
/// Fear producers arrive across M3. SIM-033 shipped the channel
/// (\c accumulateFear) with scenario authors and tests as its drivers.
/// SIM-034 added the first automatic producer: \c updateGroupFear's social
/// layer (group propagation and reassurance, below). SIM-040 gave
/// \c ThreatDetected its emitter — the recognition event fires on every
/// threat-to-character detection — and shipped the first production danger
/// classification. SIM-044 wired the second automatic producer (attacks:
/// the damage feed at the resolution site). SIM-107 (split off SIM-046)
/// closed the detection feed SIM-040 D9 deferred: \c installFearProducers
/// subscribes \c ThreatDetected and routes it through \c accumulateFear
/// on the spotted character, at the ruled magnitude
/// (\c kThreatDetectedFearSignal — a flagged placeholder, SIM-063's to
/// tune). This is the first-consumer rule applied exactly as SIM-032
/// applied it to authored starting condition.
///
/// \par The decision seam
/// \c fearFraction resolves the component's value to a [0, 1] fraction
/// (fail-closed 0.0f where the component cannot be resolved); the traced
/// selection chain (SIM-029) passes it into the scorer as an
/// \c EvaluationContext, which damps the **risk** factor's raw by
/// \c kFearRiskDamping — a frightened agent weighs risk-attractive goals
/// lower relative to safe ones. Fear 0 reproduces today's scores
/// bit-identically (multiply-by-1.0f is exact); a seventh "fear" factor
/// would be decision-inert (a per-agent constant cannot move any pairwise
/// difference), which is why the modulation rides risk alone.
///
/// \par Boundaries
/// The perception→fear wiring landed with SIM-107 (SIM-046 Q5-A's ruling,
/// closing SIM-040 D9): \c installFearProducers feeds \c accumulateFear
/// from \c ThreatDetected at the flagged magnitude
/// (\c kThreatDetectedFearSignal) — the fear rises on the SPOTTED
/// character, the event's \c observer. Group effects ship as
/// SIM-034's \c updateGroupFear (below); the system stays distinct from
/// leadership (\c kLeadership, SIM-035/050) and relationships (SIM-035) — it
/// reads neither. No fear in generation rules, planning or execution (SIM-037
/// composes; the evaluative-not-directive posture is proposal guarantee 5).
/// No fear-level diagnostics records (the damped risk raw is already in the
/// existing breakdowns; SIM-037 owns the context record — Q6). No
/// incapacitation at fear 100 — like condition's health-0 posture, the
/// scale's top means the rule bites hardest, not that anything ends. No
/// randomised fear: every rule here is deterministic; a stochastic model
/// would need the \c RandomService and no ticket asks for one today.
///
/// \par Determinism
/// The state is integer and the rules are pure functions of their value
/// inputs; \c updateFear walks in ascending token order and writes only the
/// processed agent's component, and \c updateGroupFear computes every
/// influence from a frozen snapshot before writing one aggregated delta per
/// agent — token order cannot leak an advantage (SIM-034). Same setup +
/// same operation journal ⇒ identical psychology state and identical event
/// stream.
///
/// See docs/proposals/sim-033-individual-fear.md,
/// docs/proposals/sim-034-group-fear-influence.md and
/// docs/systems/psychology.md.

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>

namespace barricade {

class WorldState; ///< The operations below take it by reference only.

// ---------------------------------------------------------------------------
// The scale
// ---------------------------------------------------------------------------

/// \brief One psychology value: an integer on the 0–100 scale.
///
/// Unsigned because fear is a **magnitude of emotional state**, not a
/// disposition — there is no meaningful "zero direction" the way
/// personality's signed scale has one (SIM-031 D3's contrast; the same
/// reading as condition's \c ConditionValue). Exact validation (no
/// NaN/epsilon cases), trivial determinism, `constexpr` factories — the
/// SIM-030 authoring discipline.
using PsychologyValue = std::int32_t;

/// \brief The scale's lower bound (inclusive): 0 — calm.
inline constexpr PsychologyValue kMinPsychologyValue = 0;

/// \brief The scale's upper bound (inclusive): 100 — overwhelmed.
inline constexpr PsychologyValue kMaxPsychologyValue = 100;

// ---------------------------------------------------------------------------
// The dimensions
// ---------------------------------------------------------------------------

/// \brief The axes of psychology.
///
/// Closed and append-only, with the \c PhysicalDimension completeness
/// discipline: \c kCount is a sentinel, \c kAllPsychologyDimensions lists
/// every dimension in declaration order, and the \c static_assert catches
/// any omission at compile time. Fear is the axis the ticket names; SIM-034's
/// group influence moves it (it needs no new axis), and a future ticket
/// that authors a second emotion is a one-line enum change with automatic
/// table and test coverage (the array-sized loops iterate the enum).
enum class PsychologyDimension : std::uint8_t {
  kFear, ///< The fear axis: 0 calm, 100 overwhelmed. Accumulated through
         ///< \c accumulateFear, recovered by \c updateFear.
  kCount, ///< Sentinel: never a real dimension; keeps the completeness
          ///< static_assert compile-checked.
};

/// \brief Every psychology dimension, in enum declaration order.
inline constexpr PsychologyDimension kAllPsychologyDimensions[] = {
    PsychologyDimension::kFear};

/// \brief The number of psychology dimensions (\c kCount as \c std::size_t) —
/// the bound of \c PsychologyState's storage and of the test battery.
inline constexpr std::size_t kPsychologyDimensionCount =
    static_cast<std::size_t>(PsychologyDimension::kCount);

static_assert(std::size(kAllPsychologyDimensions) == kPsychologyDimensionCount,
              "every PsychologyDimension must appear in "
              "kAllPsychologyDimensions, in enum declaration order");

// ---------------------------------------------------------------------------
// PsychologyState
// ---------------------------------------------------------------------------

/// \brief An agent's current emotional state: fear.
///
/// Validate-once value (the \c PhysicalCondition / \c AttributeSet posture):
/// the only construction paths are \c tryCreate (all-or-nothing) and
/// \c calm(), and every instance holds one in-range value — consumers may
/// trust the invariant without re-validating. The runtime form of that
/// invariant is \c applyPsychologyDelta: the component only moves through
/// clamped \c withDelta results, so no write path can produce an
/// out-of-range value.
///
/// Storage is the enum-keyed array, not a named field: the validation loop
/// and the test battery iterate the array sized by
/// \c kPsychologyDimensionCount, and an added dimension is a one-line enum
/// change with automatic coverage (the \c PhysicalCondition shape).
class PsychologyState {
public:
  /// \brief Validate and construct from an explicit fear value.
  ///
  /// All-or-nothing: a value outside [0, 100] rejects the whole state (the
  /// \c AttributeSet::tryCreate posture). Out-of-range input is rejected,
  /// never repaired — clamping here would hide authoring bugs and invent a
  /// second scale rule; runtime drift clamps through \c withDelta, which is
  /// a different operation with different semantics.
  ///
  /// \return the validated state, or \c std::nullopt when the value is
  ///   outside [\c kMinPsychologyValue, \c kMaxPsychologyValue].
  static constexpr std::optional<PsychologyState>
  tryCreate(PsychologyValue fear) noexcept {
    if (fear < kMinPsychologyValue || fear > kMaxPsychologyValue) {
      return std::nullopt;
    }
    PsychologyState state;
    state.values_[static_cast<std::size_t>(PsychologyDimension::kFear)] = fear;
    return state;
  }

  /// \brief The untroubled state: fear 0.
  ///
  /// Valid by construction; the spawn default (\c spawnCharacter attaches
  /// it) and the \c healthy() analogue of the condition module — "a
  /// character untroubled".
  static constexpr PsychologyState calm() noexcept {
    PsychologyState state;
    state.values_[static_cast<std::size_t>(PsychologyDimension::kFear)] =
        kMinPsychologyValue;
    return state;
  }

  /// \brief One dimension's value.
  ///
  /// Invariant: always within [\c kMinPsychologyValue, \c kMaxPsychologyValue]
  /// — no bounds check, because every instance satisfies it by construction
  /// and every dimension below \c kCount indexes the array
  /// (completeness-asserted). \c kCount is a sentinel, never a real
  /// dimension; passing it is a programming error (the same posture as
  /// \c PhysicalDimension's).
  constexpr PsychologyValue get(PsychologyDimension dimension) const noexcept {
    return values_[static_cast<std::size_t>(dimension)];
  }

  /// \brief The clamped value rule: this state with \c delta applied to
  ///   one dimension.
  ///
  /// Pure — writes nothing, emits nothing; the world operation
  /// \c applyPsychologyDelta is the only write path, and it routes through
  /// here so the clamping rule exists exactly once. A delta over the cap
  /// lands at \c kMaxPsychologyValue, under the floor at
  /// \c kMinPsychologyValue: runtime fear drifts to the boundary, and the
  /// consumers decide what the boundary means.
  ///
  /// The clamping is overflow-safe: the comparison is made against the
  /// distance to the bound, never against \c value + delta (which could
  /// overflow for extreme deltas — the test battery pins the extremes).
  ///
  /// Precondition: \c dimension below \c kCount (the sentinel posture).
  constexpr PsychologyState
  withDelta(PsychologyDimension dimension, PsychologyValue delta) const
      noexcept {
    PsychologyState updated = *this;
    PsychologyValue &value =
        updated.values_[static_cast<std::size_t>(dimension)];
    if (delta >= 0) {
      value = (delta >= kMaxPsychologyValue - value) ? kMaxPsychologyValue
                                                     : value + delta;
    } else {
      value = (delta < kMinPsychologyValue - value) ? kMinPsychologyValue
                                                    : value + delta;
    }
    return updated;
  }

  /// \brief Value comparison (tests, determinism pins).
  friend constexpr bool
  operator==(PsychologyState, PsychologyState) = default;

private:
  /// The values, indexed by \c PsychologyDimension.
  std::array<PsychologyValue, kPsychologyDimensionCount> values_{};

  /// Private: only \c tryCreate and \c calm() construct states, so
  /// every instance satisfies the range invariant. Explicitly \c constexpr
  /// so the class stays a literal type (the defaulted \c operator== above
  /// requires it — SIM-030's build error is the lesson).
  constexpr PsychologyState() = default;
};

// ---------------------------------------------------------------------------
// The modulation constants — the rule's tuning surface
// ---------------------------------------------------------------------------

/// \brief How much bravery damps fear accumulation.
///
/// **Gameplay placeholder** (SIM-033 Q4, flagged): the accumulation
/// damping is \c (1 − braveryFraction × this), so bravery 100 accumulates
/// **25% of any signal, never 0%** — the ticket's "without turning bravery
/// into immunity" is a constant-range fact, pinned by test. The value is
/// tuning, not structure: one number, isolated here, editable in one place
/// (the SIM-032 Q3 precedent).
inline constexpr float kBraveryAccumulationResistance = 0.75f;

/// \brief How much emotional stability signs the accumulation damping.
///
/// **Gameplay placeholder** (SIM-033 Q4): the damping is \c (1 −
/// stabilityFraction × this), and \c stabilityFraction is signed
/// (−1…+1): a composed character (+100) accumulates half, a reactive one
/// (−100) accumulates one and a half. The signed trait does signed work —
/// the axis, not a quality (SIM-031 D3). Bounded below 1 so the factor
/// stays positive across the whole authored range.
inline constexpr float kStabilityAccumulationWeight = 0.5f;

/// \brief The base recovery: fear points decayed per turn before
///   modulation.
///
/// **Gameplay placeholder** (SIM-033 Q4). The constant ranges below are
/// chosen so the modulated recovery stays in [3, 11] for every fear level
/// and every authored bravery/stability — the lower bound is what makes
/// "fear can recover over time" true across the whole space, not just at
/// neutral; the test battery pins it over the full range.
inline constexpr PsychologyValue kBaseRecoveryPerTurn = 5;

/// \brief How much emotional stability accelerates recovery.
///
/// **Gameplay placeholder** (SIM-033 Q4): recovery is \c (1 +
/// stabilityFraction × this) — composure recovers faster, reactivity
/// slower; bounded below 1 so the factor stays positive.
inline constexpr float kStabilityRecoveryWeight = 0.5f;

/// \brief How much bravery accelerates recovery.
///
/// **Gameplay placeholder** (SIM-033 Q4): recovery is \c (1 +
/// braveryFraction × this) — the ticket's "resistance" reads on both
/// sides of the dynamics: bravery damps accumulation (§accumulateFear) and
/// speeds recovery (\c fearRecoveryPerTurn).
inline constexpr float kBraveryRecoveryWeight = 0.5f;

// ---------------------------------------------------------------------------
// The producer magnitude — the signal the detection channel feeds
// ---------------------------------------------------------------------------

/// \brief The fear signal threat detection carries (SIM-107).
///
/// **Gameplay placeholder** (flagged, the SIM-032 Q3 / SIM-044
/// \c kAttackHostilityDelta precedent): one number, isolated here,
/// editable in one place — the signal-magnitude policy SIM-040 D9
/// deferred ("no signal-magnitude policy is ruled yet"). SIM-107 (split
/// off SIM-046) rules it: a flat placeholder, flagged for SIM-063's
/// tuning pass like its siblings. No new authored data, no cross-layer
/// derivation. The channel's existing modulation differentiates
/// characters for free — at signal 30 a neutral character takes ~19 fear
/// per detection turn, a timid/reactive one ~45, a brave/composed one ~4.
inline constexpr PsychologyValue kThreatDetectedFearSignal = 30;

// ---------------------------------------------------------------------------
// The rules — pure, deterministic
// ---------------------------------------------------------------------------

/// \brief THE accumulation rule: the effective fear delta a signal of
///   magnitude \c signal carries for an agent with the given fractions.
///
/// \verbatim
/// effective = round(signal
///     × (1 − braveryFraction   × kBraveryAccumulationResistance)
///     × (1 − stabilityFraction × kStabilityAccumulationWeight))
/// \endverbatim
///
/// Pure: no world, no component — the fractions arrive as values (resolved
/// by the caller through \c findAttributeSet / \c findPersonalityDefinition,
/// fail-closed 0.0f when a definition cannot be resolved). Deterministic:
/// single IEEE-754 multiplies and one \c std::lround (round-half-away-from
/// -zero; the sign is non-negative by construction — see below).
///
/// \param signal the danger signal's magnitude, validated by the caller to
///   [\c kMinPsychologyValue, \c kMaxPsychologyValue] (the channel's
///   contract — \c accumulateFear validates before calling).
/// \param braveryFraction the agent's bravery in [0, 1]
///   (\c attributeFraction's output range).
/// \param stabilityFraction the agent's emotional stability in [−1, 1]
///   (\c tendencyFraction's output range).
///
/// \return the effective delta, ≥ 0: both damping factors are positive
///   across the whole authored range (resistance < 1, |weight| < 1), so a
///   non-negative signal stays non-negative; the result is clamped by the
///   write path's \c withDelta regardless.
inline constexpr float
accumulateFearDelta(PsychologyValue signal, float braveryFraction,
                    float stabilityFraction) noexcept {
  return static_cast<float>(signal) *
         (1.0f - braveryFraction * kBraveryAccumulationResistance) *
         (1.0f - stabilityFraction * kStabilityAccumulationWeight);
}

/// \brief THE recovery rule: the fear points decayed per turn for an agent
///   with the given fractions.
///
/// \verbatim
/// recovery = round(kBaseRecoveryPerTurn
///     × (1 + stabilityFraction × kStabilityRecoveryWeight)
///     × (1 + braveryFraction   × kBraveryRecoveryWeight))
/// \endverbatim
///
/// Pure: no world, no component, no fear level — recovery is a constant
/// decrement per turn (the equilibrium model: a producer that fires every
/// turn holds fear at the accumulation-vs-recovery balance; one that falls
/// silent sees fear decay to calm — proposal Q3's unconditional posture).
/// The constant ranges guarantee **recovery ∈ [3, 11] for every authored
/// bravery/stability** (worst case 5 × 0.5 × 1.0 = 2.5 → 3; best case
/// 5 × 1.5 × 1.5 = 11.25 → 11): eventual recovery is structural, not a
/// floor-hack over a zero.
///
/// \param braveryFraction the agent's bravery in [0, 1].
/// \param stabilityFraction the agent's emotional stability in [−1, 1].
///
/// \return the recovery in fear points per turn (the write path negates
///   it); ≥ 1 across the whole authored range (the battery pins it).
PsychologyValue fearRecoveryPerTurn(float braveryFraction,
                                    float stabilityFraction) noexcept;

// ---------------------------------------------------------------------------
// The world operations
// ---------------------------------------------------------------------------

/// \brief The agent's live psychology state, or \c nullptr.
///
/// The \c findPhysicalCondition shape (runtime component resolution), not
/// the \c findAttributeSet shape (definition resolution) — psychology is
/// runtime state. Null at every step: invalid, stale, foreign or garbage
/// tokens; dead entities; live entities without a \c CharacterState (the
/// kind guard) or without the component (unreachable for spawned
/// characters — SIM-039's threats are the first entity kind that could
/// lack it). Never throws, never UB (the \c findCharacter/\c findAgent
/// safety posture).
///
/// The parameter is \c EntityId per the \c findAgent precedent: a
/// \c CharacterId converts implicitly (SIM-001 upcast), and future agent
/// kinds resolve through the same signature — no signature change.
const PsychologyState *findPsychologyState(const WorldState &world,
                                           EntityId id) noexcept;

/// \brief The agent's fear as a [0, 1] fraction — the decision seam's
///   resolver.
///
/// Resolves the live component through \c findPsychologyState and converts
/// the fear value over the scale's cap. **Fail-closed**: every step where
/// the component cannot be resolved (the query's null battery) answers
/// 0.0f — an agent without psychology modulates nothing, which is exactly
/// the neutral-context behaviour, by construction.
///
/// The value feeds \c EvaluationContext in the traced selection chain
/// (SIM-029's chain tier resolves the world; the scorer still sees values
/// only — SIM-022's boundary is untouched).
float fearFraction(const WorldState &world, EntityId id) noexcept;

/// \brief Apply a signed delta to one psychology dimension — the only
///   write path.
///
/// Validate-first (live character, component present — the
/// \c applyConditionDelta shape, all checks reads, nothing mutated until
/// every check passes), then clamp through \c PsychologyState::withDelta
/// and write atomically. A delta over the cap lands at the cap, under the
/// floor at the floor: clamping is the semantics, never rejection.
///
/// **Event semantics**: \c PsychologyChanged is published only when the
/// value actually moved — a delta clamped at a boundary the character
/// already sits at (calm, −5) applies, returns \c Status::kOk and
/// publishes **nothing** (the event's name is a promise that something
/// changed).
///
/// The event is cause-agnostic: recovery, an accumulation, a scenario
/// author's adjustment and (SIM-034/044) group influence or attack damage
/// are indistinguishable on the bus — the producer knows, and diagnostics
/// read the stream.
///
/// \return \c Status::kOk on success (including a clamped no-op);
///   \c Status::kFailure on any invalid input, with no state change and no
///   event.
Status applyPsychologyDelta(WorldState &world, CharacterId id,
                            PsychologyDimension dimension,
                            PsychologyValue delta);

/// \brief Accumulate fear from a perceived danger — the rule-modulated
///   channel.
///
/// The single write path through which a **perceived danger** raises fear
/// (\c applyPsychologyDelta stays the only raw write): validates the
/// signal, computes the effective delta through \c accumulateFearDelta
/// (the agent's bravery and emotional stability resolved fail-closed), and
/// routes it through the write path — the clamping and event rules are the
/// operation's, not duplicated here.
///
/// **The channel's contract**: the signal is a psychology-scale magnitude
/// in [0, 100]; **negative signals are rejected** (\c Status::kFailure, no
/// write, no event — the channel accumulates; calming goes through the raw
/// write path, which is signed by nature). Out-of-range signals are
/// rejected on the same posture (validate-first, all-or-nothing — the
/// \c tryCreate discipline applied to the input).
///
/// **Producers**: scenario authors and tests drive the channel directly;
/// the automatic ones are SIM-044's attacks (the damage feed at the
/// resolution site) and SIM-107's detection feed (\c installFearProducers
/// — \c ThreatDetected → this channel on the spotted character). See the
/// file header's producer question for the full map.
///
/// \return \c Status::kOk on success (including a zero effective delta —
///   the write path's event-only-on-change rule makes a landed-at-boundary
///   no-op silent); \c Status::kFailure on invalid input or an unresolvable
///   agent, with no state change and no event.
Status accumulateFear(WorldState &world, CharacterId id,
                      PsychologyValue signal);

// ---------------------------------------------------------------------------
// The producers' wiring — the automatic producers (SIM-107)
// ---------------------------------------------------------------------------

/// \brief Install the world's automatic fear producers (SIM-107).
///
/// One world-level subscriber per event-driven channel (the
/// \c installKnowledge pattern — installed once per world, before the
/// first resolve): \c ThreatDetected → \c accumulateFear on the event's
/// \c observer, the SPOTTED character. The semantics are SIM-046 Q5-A's
/// ruling: being detected by a threat is terrifying even before the
/// character has perceived the threat itself — detection must mean
/// something to the character. The magnitude is
/// \c kThreatDetectedFearSignal (the flagged placeholder above).
///
/// Cadence: the emitter re-fires on every detection, every step (SIM-033
/// Q3's "producers falling silent" semantics) — continuous detection
/// holds fear at the accumulation-vs-recovery balance (recovery runs
/// phase-4, before the phase-5 resolve); silence decays it. Determinism:
/// the bus delivers in publication order (perception's observers-
/// ascending sort) and the write targets the event's own observer —
/// own-state-only, token order cannot leak an advantage.
///
/// The handler is a silent drop: \c accumulateFear's validate-first
/// answers a destroyed or component-less character with
/// \c Status::kFailure — no write, no event (the knowledge subscriber's
/// drop posture).
void installFearProducers(WorldState &world);

// ---------------------------------------------------------------------------
// The system
// ---------------------------------------------------------------------------

/// \brief THE recovery tick: decay every live character's fear one turn's
///   recovery (SIM-033's \c FearSystem, the canonical system).
///
/// Walks every live character in **ascending token order** (the SIM-012
/// determinism rule — entt's iteration order depends on create/destroy
/// history, so the walk sorts explicitly) and routes \c −recovery through
/// \c applyPsychologyDelta — the write path's event-only-on-change makes
/// the calm no-op silent. The agent's bravery and emotional stability are
/// resolved fail-closed (0.0f fractions where the definition cannot be
/// resolved — the neutral recovery).
///
/// **Placement**: sixth of nine in the canonical order (registered after
/// \c updateKnowledge, before \c updateGroupFear and generation —
/// simulation.hpp): psychology is
/// agent state refreshed on the turn's finalised facts (positions, doors
/// and beliefs all settled), current before every consumer in the turn.
/// Own-state-only writes: the fairness argument extends unchanged.
///
/// **Unconditional** (Q3): recovery runs every turn whatever any producer
/// did; "danger subsides" is expressed by producers falling silent, and
/// the accumulation-vs-recovery equilibrium is the model's answer to
/// sustained danger.
void updateFear(WorldState &world);

// ---------------------------------------------------------------------------
// Group influence (SIM-034)
// ---------------------------------------------------------------------------

// The social layer: nearby characters influence one another's fear — a
// frightened neighbour's fear propagates, a brave neighbour reassures. It
// moves the same kFear axis through the same write path (no new dimension, no
// new event); the concept discussion lives in docs/systems/psychology.md and
// docs/proposals/sim-034-group-fear-influence.md.

/// \brief The influence radius, in metres.
///
/// **Gameplay placeholder** (SIM-034 Q3, flagged): the distance within which
/// characters influence one another. At the radius the proximity factor is
/// 0.0, so influence fades to nothing at the boundary rather than cutting off.
/// One number, isolated here, editable in one place (the SIM-032 Q3 / SIM-033
/// Q4 precedent).
inline constexpr float kGroupInfluenceRadiusMetres = 5.0f;

/// \brief How strongly a fully frightened neighbour propagates its fear.
///
/// **Gameplay placeholder** (SIM-034 Q3): the propagation signal is
/// \c 100 × sourceFearFraction × this × proximity, so a source at fear 100 at
/// zero separation signals \c 100 × 1.0 × 0.25 × 1.0 = 25 fear points per turn
/// before the receiver's own damping — visible against SIM-033's recovery
/// range [3, 11], not overwhelming.
inline constexpr float kFearPropagationWeight = 0.25f;

/// \brief How strongly a fully brave neighbour reassures.
///
/// **Gameplay placeholder** (SIM-034 Q3): the reassurance is
/// \c 100 × sourceBraveryFraction × this × proximity, so a bravery-100 source
/// at zero separation calms up to 25 fear points per turn.
inline constexpr float kReassuranceWeight = 0.25f;

/// \brief The proximity rule's strength factor: linear decay over the radius.
///
/// \verbatim
/// factor = 1 − distance / radius      (clamped to [0, 1])
/// \endverbatim
///
/// 1.0 at zero separation, 0.0 at \c kGroupInfluenceRadiusMetres and beyond,
/// linear between — continuous, so influence fades rather than cutting off at
/// a cliff. A negative distance (never produced by \c Vec2::distance) clamps
/// to the full factor. Pure: no world, no component.
inline constexpr float
groupInfluenceProximityFactor(float distanceMetres) noexcept {
  if (distanceMetres <= 0.0f) {
    return 1.0f;
  }
  const float ratio = distanceMetres / kGroupInfluenceRadiusMetres;
  if (ratio >= 1.0f) {
    return 0.0f;
  }
  return 1.0f - ratio;
}

/// \brief The propagation signal one frightened source carries to a receiver.
///
/// \verbatim
/// signal = 100 × sourceFearFraction × kFearPropagationWeight × proximityFactor
/// \endverbatim
///
/// The magnitude (in fear points, pre-damping) that a source at
/// \c sourceFearFraction — a [0, 1] fraction, the source's fear over the
/// scale's cap — spreads to a receiver at the given \c proximityFactor. A
/// source at fear 0 signals nothing (calm does not spread). Pure: the
/// receiver's own bravery and stability damp the aggregated signal downstream
/// through \c accumulateFearDelta, not here.
inline constexpr float
fearPropagationSignal(float sourceFearFraction, float proximityFactor) noexcept {
  return static_cast<float>(kMaxPsychologyValue) * sourceFearFraction *
         kFearPropagationWeight * proximityFactor;
}

/// \brief The reassurance one brave source gives a receiver.
///
/// \verbatim
/// reassurance = 100 × sourceBraveryFraction × kReassuranceWeight × proximityFactor
/// \endverbatim
///
/// The calming magnitude (in fear points) that a source at \c
/// sourceBraveryFraction — a [0, 1] attribute fraction — gives a receiver at
/// the given \c proximityFactor. The **source's** bravery drives emission; the
/// system applies the sum as a signed negative delta. A bravery-0 source
/// reassures nothing. Pure.
inline constexpr float
reassuranceAmount(float sourceBraveryFraction, float proximityFactor) noexcept {
  return static_cast<float>(kMaxPsychologyValue) * sourceBraveryFraction *
         kReassuranceWeight * proximityFactor;
}

/// \brief THE group system: nearby characters influence one another's fear
///   (SIM-034's \c GroupPsychologySystem, the canonical system).
///
/// \par The three-phase snapshot pass
/// Over the live characters in **ascending token order** (the SIM-012 rule):
/// - **Collect** freezes every character's fear, bravery fraction, stability
///   fraction, room and position into a per-pass snapshot. Nothing is written.
/// - **Compute** accumulates each ordered pair's influence into the receiver's
///   totals, reading the frozen values only: a source passing the proximity
///   rule (same room and within \c kGroupInfluenceRadiusMetres) contributes
///   \c fearPropagationSignal(source's fear, proximity) and
///   \c reassuranceAmount(source's bravery, proximity).
/// - **Apply** routes **one aggregated, clamped delta per agent** through
///   \c applyPsychologyDelta: the capped propagation signal is damped by the
///   receiver's own bravery and stability via \c accumulateFearDelta (the one
///   accumulation arithmetic site), the reassurance sum is the signed calming
///   term, and the two combine into a single write — at most one
///   \c PsychologyChanged per agent per turn, silent when the net delta is
///   zero.
///
/// \par Why update order grants no advantage
/// Because every influence is computed from the frozen snapshot, a turn's
/// writes can never feed the same turn's reads: fear diffuses **one hop per
/// turn** through a group, and the result is invariant to the order agents are
/// processed in. The ascending walk is a determinism rule for the writes, not
/// a fairness lever. This is the ticket's "update order does not produce
/// unintended cascading advantages", made structural.
///
/// \par Placement
/// **Seventh of nine** in the canonical order (registered after \c updateFear,
/// before generation — simulation.hpp): recovery decays each agent's fear on
/// its own first, then the social layer moves it, and every consumer later in
/// the turn (generation, the decision loop) reads fear that is both recovered
/// and socially updated.
///
/// \par Boundaries
/// The system's only write surface is \c PsychologyState's fear. It reads fear,
/// location, bravery and stability, and nothing else: leadership
/// (\c kLeadership, SIM-035/050) and relationships (SIM-035) are never read,
/// and no objective, plan, action or order surface is touched — "group
/// influence does not imply automatic obedience" holds structurally.
///
/// \par Determinism
/// Integer state, frozen snapshot, ascending-token writes. Each receiver's
/// propagation and reassurance totals are float sums of the pair
/// contributions, accumulated in snapshot (token) order; the cap and the
/// single rounding step absorb any last-bit reordering variation, so the
/// outcome is invariant to the order agents are processed in. Same setup +
/// same operation journal ⇒ identical psychology state and identical event
/// stream; permuted spawn order produces bit-identical results (pinned in
/// \c tests/test_group_psychology.cpp).
void updateGroupFear(WorldState &world);

} // namespace barricade