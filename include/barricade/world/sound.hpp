#pragma once

/// \file
/// \brief Sound propagation: position-based noise and noise-arrival hearing
/// (SIM-048).
///
/// \par What this is
/// The acoustic model's public surface: the \c SoundCategory vocabulary, the
/// \c SoundEvent record, the \c SoundSpec emitter input, the single write
/// site (\c emitSound), the pure door-penalty and footstep-range helpers, and
/// the gameplay constants. SIM-048's owner ruling replaced the entity-radius
/// hearing rule with this model: hearing **is** noise-arrival detection, and
/// \c detectHearing (the shipped same-room radius rule, SIM-040) is retired —
/// \c kHearing becomes a module-published kind (the SIM-047 \c kMessage
/// precedent): the perception system no longer samples it, \c emitSound
/// publishes its records.
///
/// \par The model: a budget of metres
/// A sound carries \c range metres of audibility. Every metre traversed
/// consumes the budget: distance within a room (Euclidean, no line-of-sight
/// test — hearing's shipped no-LOS posture, inherited verbatim) and door
/// crossings through connected spaces (the door's live \c DoorStatus sets the
/// crossing penalty). A listener hears the sound iff the budget remaining on
/// the cheapest route to them is non-negative, where their budget is scaled by
/// their **sensitivity** — \c Senses::rangeFor(kHearing) over \c
/// kDefaultHearingRange, the neutral anchor (SIM-036's theorem applied to
/// hearing: a listener whose authored radius equals the anchor hears exactly
/// \c range). Walls block: rooms connect acoustically exactly where the
/// navigation graph connects them — through doors. A shared wall without a
/// doorway carries no edge, so no sound crosses it.
///
/// \par Emission-driven: no system, no store
/// Sounds are instantaneous facts, not pending state. \c emitSound propagates
/// and publishes at the emission call — there is no sound store, no sweep and
/// no twelfth system (SIM-016's canonical order is untouched). The v1
/// emitters are the movement system's footsteps, the action executor's door
/// transitions and attack resolutions, and the communication pass's voice.
/// Propagation is instantaneous (Q-C ruling: the simulation does not model
/// distances where the speed of sound is a factor) — a sound is heard in the
/// turn it is emitted.
///
/// \par Records
/// Delivery rides the shipped \c ObservationMade channel with reason \c
/// kHearing, so the whole consumer chain (\c recentHearings → \c
/// kInvestigateDisturbance → \c kInvestigate → the decision loop) works with
/// zero threat-side code. The record's \c room and \c position are the
/// **sound's** (where it came from — the deliberate schema extension
/// perception.hpp anticipated); \c observed is the sound's source entity, or
/// the invalid sentinel for entity-less sounds (the knowledge handler's
/// documented tolerance keys a slot for a never-existed token that staleness
/// prunes — no handler change). \c confidence is held flat at \c
/// kDefaultObservationConfidence in v1 (D5's sanctioned fallback; arrival-
/// strength grading is a recorded refinement).
///
/// \par Behaviour
/// State types are inert data. All entry points are free functions taking \c
/// WorldState& (the SIM-003 access contract). \c emitSound changes no agent
/// state, consumes no randomness and never throws (the only escape is \c
/// bad_alloc). Listeners are exactly the entities holding \c Senses with \c
/// kHearing and a usable radius (fail-closed — no default-wide ear), walked in
/// ascending token order. The emitter never hears its own sound.
///
/// \par Scope boundaries
/// v1 ships four categories (doors, impacts, footsteps, voice) and three
/// emission sites plus the share pass. Deliberately out (docs/proposals/
/// sim-048-sound-propagation.md §1.3): continuous body noise (still agents are
/// silent — D9's recorded sub-ruling), awareness → sensitivity, concealment →
/// noise muffling, wall transmission without a doorway, travel-time delay,
/// per-weapon intensity authoring (SIM-053), sound → fear. See
/// docs/systems/sound.md.

#include "barricade/core/ids.hpp"
#include "barricade/core/time.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/door.hpp"

#include <cstddef>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// Sound categories: the closed vocabulary
// ---------------------------------------------------------------------------

/// \brief A kind of sound event.
///
/// Closed enum, appended to only — the \c ObservationKind / \c KnowledgeFact
/// pattern. The category classifies the acoustic event for readers and future
/// per-category tuning; propagation and hearing are category-agnostic (a
/// sound is a budget of metres whatever made it). v1 ships exactly the
/// categories the v1 emitters use — no dormant members (the house's stub
/// rule): \c kImpact is kind-neutral, so later weapons (SIM-053) and object
/// interactions (SIM-055) reuse it. A member with no emitter is a compile-
/// visible gap via the completeness static_assert, never a silent no-op.
enum class SoundCategory {
  kDoor,     ///< A door transition succeeded (the executor's completion
             ///< block) — the simulation's first acoustic source.
  kImpact,   ///< An attack resolved (hit **or** miss — the swing is audible
             ///< whether or not it lands). Kind-neutral: weapons and object
             ///< interactions reuse it.
  kFootstep, ///< An agent moved this step (one per moved agent per step, at
             ///< its post-consumption position) — stealth-modulated range.
  kVoice,    ///< A character communicated (the share pass, one per sender per
             ///< pass whose gate admitted content) — volume is the dial.
  kCount,    ///< Sentinel: never a real category. Keeps the completeness
             ///< static_assert below compile-checked.
};

/// \brief Every sound category, in enum declaration order.
///
/// The static_assert makes a forgotten entry a compile error, not a silent
/// no-op. Appending a category (before \c kCount) is the only way to add one.
inline constexpr SoundCategory kAllSoundCategories[] = {
    SoundCategory::kDoor, SoundCategory::kImpact, SoundCategory::kFootstep,
    SoundCategory::kVoice};

static_assert(
    std::size(kAllSoundCategories) ==
        static_cast<std::size_t>(SoundCategory::kCount),
    "every SoundCategory must appear in kAllSoundCategories, in enum "
    "declaration order");

// ---------------------------------------------------------------------------
// Constants (gameplay placeholders — SIM-063's tuning surface)
// ---------------------------------------------------------------------------
//
// Every value below is a flagged gameplay placeholder (the SIM-032 Q3 /
// SIM-036 precedent): one isolated constant each, editable in one place, and
// SIM-063's tuning pass owns the whole set. None is a structural truth.

/// \brief The sensitivity anchor: the neutral authored hearing radius.
///
/// A listener's \c sensitivity is \c rangeFor(kHearing) / this constant — the
/// SIM-036 neutral-anchor theorem applied to hearing: a listener whose authored
/// radius equals the anchor has sensitivity 1 and hears exactly \c range; a
/// 2×-radius listener hears 2× farther. Room-scale (the fixture rooms are
/// 10×10 m), matching \c kPerceptionRange's scale.
inline constexpr float kDefaultHearingRange = 10.0f;

/// \brief Metres of audibility consumed crossing an opening (open/broken/
/// destroyed door).
inline constexpr float kDoorPenaltyOpen = 2.0f;

/// \brief Metres of audibility consumed crossing a sealed door (closed or
/// locked). A locked door is acoustically a closed door — the lock is a
/// traversal concept, not an acoustic one (D3's recorded ruling).
inline constexpr float kDoorPenaltyClosed = 8.0f;

/// \brief The \c kDoor emitter's base intensity (metres of audibility).
inline constexpr float kDoorSoundRange = 8.0f;

/// \brief The \c kImpact emitter's base intensity (metres of audibility).
inline constexpr float kImpactSoundRange = 20.0f;

/// \brief The \c kFootstep emitter's base intensity (metres of audibility),
/// before the stealth term.
inline constexpr float kFootstepSoundRange = 6.0f;

/// \brief The \c kVoice emitter's base volume (metres of audibility) — the
/// single dial (D10). "Dialled down to make it inaudible" is an edit here (or
/// a per-emission \c SoundSpec.range for the day sender state chooses volume).
inline constexpr float kVoiceSoundRange = 10.0f;

/// \brief How much an emitter's stealth shrinks/widens its footstep range.
///
/// The centred noise weight (SIM-036's \c kStealthVisibilityWeight's acoustic
/// counterpart): \c footstepSoundRange's term is \c (1 − (s − 0.5) × 2 ×
/// this) — neutral (50) is \c × 1.0f exactly, stealth 100 shrinks the range by
/// 30%, stealth 0 widens it by 30%. Its own isolated constant: SIM-063 may
/// diverge it from the visibility weight.
inline constexpr float kStealthNoiseWeight = 0.3f;

// ---------------------------------------------------------------------------
// The records
// ---------------------------------------------------------------------------

/// \brief A sound that was made: the acoustic fact, by value.
///
/// Immutable snapshot — no identity, no behaviour. \c source is the emitting
/// entity, or the **invalid sentinel** for entity-less sounds (a hazard, an
/// environmental event — SIM-057's territory; the record shape supports them
/// today). \c room and \c position are where the sound **is** (world-space,
/// the origin's frame); \c range is the intensity — metres of audibility.
struct SoundEvent {
  EntityId source;         ///< Who made it (invalid = entity-less).
  SoundCategory category;  ///< What kind of sound.
  RoomId room;             ///< The room the sound came from.
  Vec2 position;           ///< Where the sound is (world-space).
  float range;             ///< Intensity: metres of audibility.
  SimTimePoint time{};     ///< When (the world clock at emission).
};

/// \brief An emitter's input to \c emitSound.
///
/// The pre-publication form: \c emitSound stamps \c time = \c world.now() and
/// runs the propagation pass. \c source is the emitting entity (invalid for
/// entity-less sounds); \c range the intensity. Hand-built specs are valid
/// inputs (the test seam exercises entity-less delivery through them).
struct SoundSpec {
  SoundCategory category; ///< What kind of sound.
  EntityId source;        ///< Who made it (invalid = entity-less).
  RoomId room;            ///< The room the sound comes from.
  Vec2 position;          ///< Where the sound is.
  float range;            ///< Intensity: metres of audibility.
};

// ---------------------------------------------------------------------------
// The write site
// ---------------------------------------------------------------------------

/// \brief Emit a sound: the single write site (SIM-048 D1/D2).
///
/// Validates the spec (fail-closed: a non-finite or negative \c range, a
/// non-finite \c position or an unknown room produces no arrivals and never
/// throws), runs the propagation pass (the acoustic Dijkstra over the
/// navigation graph), and publishes one \c ObservationMade per listener who
/// hears it — reason \c kHearing, \c observed/\c room/\c position/\c source
/// from the sound, \c confidence flat at \c kDefaultObservationConfidence
/// (v1; D5's sanctioned fallback). The listener set is exactly the entities
/// holding \c Senses with \c kHearing and a positive radius, in ascending
/// token order; the emitter never hears its own sound.
///
/// \c emitSound changes no agent state, consumes no randomness and never
/// throws (the only escape is \c bad_alloc). It publishes (enqueues) but never
/// runs handlers — delivery timing is the bus's (the knowledge handler
/// installs the records; the share pass self-resolves its own, D2's cadence).
void emitSound(WorldState &world, const SoundSpec &spec);

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

/// \brief The acoustic penalty of crossing a door in a given state.
///
/// The pure penalty table as its own function (the \c doorCrossingCost
/// precedent: the whole table is testable, including statuses today's API
/// cannot produce):
/// - \c kOpen, \c kBroken, \c kDestroyed → \c kDoorPenaltyOpen — the opening
///   no longer seals the doorway acoustically;
/// - \c kClosed, \c kLocked → \c kDoorPenaltyClosed — a locked door is
///   acoustically a closed door (D3's recorded ruling).
///
/// Unknown-to-be statuses answer the closed penalty (fail-safe).
float doorAcousticPenalty(DoorStatus status) noexcept;

/// \brief A footstep's range at a given stealth fraction (SIM-048 D4).
///
/// The stealth term of \c kFootstepSoundRange — the centred multiplier \c (1 −
/// (s − 0.5) × 2 × kStealthNoiseWeight), the same arithmetic family as \c
/// effectiveRangeFrom's stealth term. The fraction is sanitised through \c
/// attributeFractionNormalised (non-finite → neutral), so the neutral anchor
/// is a theorem: \c footstepSoundRange(0.5f) == \c kFootstepSoundRange
/// bit-for-bit, stealth 100 shrinks the range by 30%, stealth 0 widens it by
/// 30%. Pure and \c noexcept: the single arithmetic site for footstep noise.
float footstepSoundRange(float stealthFraction) noexcept;

} // namespace barricade