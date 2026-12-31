#pragma once

/// \file
/// \brief Basic perception: the non-omniscient observation pipeline
/// (SIM-013).
///
/// \par What this is
/// The perception system's public surface: the \c ObservationKind capability
/// enum, the \c Observation record, the per-agent \c Senses component, the
/// observables seam (\c findObservables), the detection rules
/// (\c detectSameRoom, \c detectHearing) and the per-step system entry point
/// (\c updatePerception). Perception is the simulation's first step away
/// from omniscience: agents never read world state through it — they
/// receive \c Observation records, snapshots of what their senses admitted.
///
/// \par Observation kinds are capabilities
/// One closed enum (\c ObservationKind) serves three roles at once: the
/// capability an agent possesses (held in its \c Senses component), the
/// detection rule that implements it (one free function per kind, dispatched
/// fail-closed), and the \c reason recorded in the observation it produces
/// (proposal R2). M1 ships one kind, \c kSameRoom: same-room vision with a
/// range limit and wall line-of-sight; SIM-040 adds \c kHearing: same-room
/// acoustic detection by radius, no sightline. Adding a kind is a two-place
/// change (enum member + \c kAllObservationKinds entry) plus its rule
/// function; declaration order in the array is evaluation order, and R6
/// makes that order the priority order (first kind wins per target per
/// step — vision claims a target before hearing does).
///
/// \par The pipeline
/// \c updatePerception walks every entity that has \c Senses (observers are
/// those who have senses, not "characters" by type check), and for each
/// observer evaluates the rules of its capabilities in enum order. Each rule
/// is a pure, read-only, fail-safe function over \c WorldState returning
/// candidate observations (geometry fields filled; the system stamps time,
/// confidence and reason before publishing — R5). Detection produces
/// \c ObservationMade events and **nothing else**: perception stores no
/// knowledge (that is SIM-014's \c KnowledgeBase, the first subscriber) and
/// grants no agent world-state access.
///
/// \par Same-room detection
/// The M1 rule admits a target iff: it resolves through the observables
/// seam (\c findAgent today), it is not the observer, it shares the
/// observer's room, it is not concealed (SIM-045 — the binary hidden
/// state, \c ConcealmentState; the gate lives in this rule, and hearing
/// stays untouched — no noise model exists yet, SIM-048's orbit), it lies
/// within \c kPerceptionRange, and the sightline is not blocked by the
/// room's walls (\c hasLineOfSight — concave rooms make same-room ≠
/// visible). Doors play no part: detection never crosses rooms, so no
/// rule ever asks whether a door is open.
///
/// \par Determinism
/// Observers and targets are processed in ascending token order (explicit
/// sort — never entt's create/destroy-dependent iteration order, the
/// SIM-012 rule); kinds run in enum declaration order; float arithmetic is
/// fixed-order; the system consumes no randomness. The same world setup and
/// the same operation sequence yield bit-identical observation streams.
///
/// \par Behaviour
/// State types are inert data. All entry points are free functions taking
/// \c WorldState& (the SIM-003 access contract); \c updatePerception is an
/// ordinary \c SimTask the caller registers with the \c Scheduler — the
/// update sequence across systems is SIM-016's. Perception samples every
/// step it runs, time advancement or not (it consumes no simulation time);
/// it mutates no agent state.
///
/// \par Scope boundaries
/// M1: one observation kind, agents-only observables in practice, constant
/// confidence, no knowledge storage, no cross-room sight. SIM-040 added
/// definition-authored senses: \c kHearing (same-room, radius-only) and the
/// \c Senses range table (a per-kind authored base range — vision's
/// \c kSameRoom gate reads it, defaulting to \c kPerceptionRange). Still
/// out: cross-room detection of any kind, sound propagation and attenuation
/// (SIM-048), lighting (SIM-054), graded confidence (SIM-030+). The
/// observables seam (R1) and the kind-enum shape are the interfaces both
/// waves reuse. See docs/systems/perception.md,
/// docs/proposals/sim-013-basic-perception.md and
/// docs/proposals/sim-040-threat-perception.md.

#include "barricade/core/ids.hpp"
#include "barricade/core/time.hpp"
#include "barricade/core/vec2.hpp"

#include <cmath>
#include <iterator>
#include <map>
#include <vector>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// Observation kinds: the capability enum (R2)
// ---------------------------------------------------------------------------

/// \brief A named detection capability — and the reason it produces.
///
/// Closed enum, appended to only. Each kind (except the \c kCount sentinel)
/// is implemented by exactly one rule function (R4) and must appear in \c
/// kAllObservationKinds: a kind with no rule warns at the dispatch switch,
/// and a kind missing from the array fails the static_assert below — no
/// capability can be added silently.
enum class ObservationKind {
  kSameRoom, ///< Same-room vision: shared room, within the observer's
             ///< effective vision range, unobstructed line of sight (the
             ///< room's walls block). The base range is the observer's
             ///< \c Senses configuration for this kind, defaulting to \c
             ///< kPerceptionRange (SIM-040 D1/D3).
  kHearing, ///< Same-room hearing (SIM-040 D2): shared room, within the
            ///< observer's authored hearing radius, **no line-of-sight
            ///< requirement** — sound does not need a sightline. No acoustic
            ///< model (cross-room, attenuation and noise are SIM-048's);
            ///< the radius is the pure authored value (no attribute
            ///< modulation — SIM-040 D5).
  kMessage, ///< A communication delivery (SIM-047): the record rode the
             ///< observation channel from another agent, not from a
             ///< detection capability. The one kind with **no rule
             ///< function** — the communication module stamps and publishes
             ///< it (the SIM-045 non-perception-producer precedent,
             ///< generalised: the executor's search discovery already
             ///< published kSameRoom records; a message record is the
             ///< second). No \c Senses configuration ever holds it, so the
             ///< perception system never iterates it, and \c ruleForKind's
             ///< fail-safe null answer covers a hypothetical dispatch.
             ///< \c source carries the sender (the observer is the receiver
             ///< the record installs into).
  kCount,    ///< Sentinel: the number of real kinds. Never possessed, never
             ///< evaluated — keeps kAllObservationKinds' completeness
             ///< compile-checked.
};

/// \brief Every observation kind, in enum declaration order.
///
/// The system's kind-iteration order — and, per R6, the priority order
/// (first kind wins per observer/target pair per step). Adding a kind means
/// adding it here, before \c kCount, in declaration order: appending gives
/// the new kind the lowest priority, and reordering the array is a priority
/// change — a deliberate act, never a side effect of adding a kind. The
/// static_assert makes a forgotten entry a compile error, not a silent
/// no-op.
inline constexpr ObservationKind kAllObservationKinds[] = {
    ObservationKind::kSameRoom, ObservationKind::kHearing,
    ObservationKind::kMessage};

static_assert(
    std::size(kAllObservationKinds) ==
        static_cast<std::size_t>(ObservationKind::kCount),
    "every ObservationKind must appear in kAllObservationKinds, in enum "
    "declaration order");

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

/// \brief Default perception range: metres of sight for same-room vision.
///
/// Room-scale vision (the fixture rooms are 10×10 m: a character sees
/// across a room, not its full diagonal). The named seam SIM-030 attributes
/// were billed to replace — SIM-036 ships the replacement as
/// \c effectivePerceptionRange's neutral baseline: at awareness 50 and
/// stealth 50 the function returns this constant exactly, bit-for-bit, so
/// the constant survives as the neutral anchor rather than disappearing.
/// The range test is inclusive: a target at exactly the effective range is
/// detected.
inline constexpr float kPerceptionRange = 10.0f;

/// \brief How much the observer's awareness widens/narrows the effective
///   range (SIM-036 D6).
///
/// **Gameplay placeholder** (SIM-036 proposal, flagged): the awareness
/// term of \c effectivePerceptionRange is the centred multiplier \c (1 +
/// (a − 0.5) × 2 × this) — neutral (50) is \c × 1.0f exactly, awareness
/// 100 widens the range by 30%, awareness 0 narrows it by 30%. One number,
/// isolated here, editable in one place (the SIM-032 Q3 precedent).
inline constexpr float kAwarenessRangeWeight = 0.3f;

/// \brief How much the observed entity's stealth shrinks the effective
///   range (SIM-036 D6).
///
/// **Gameplay placeholder** (SIM-036 proposal, flagged): the stealth term
/// is \c (1 − (s − 0.5) × 2 × this) — neutral (50) is \c × 1.0f exactly,
/// stealth 100 shrinks the range by 30%, stealth 0 widens it by 30%. The
/// target-side half of the ticket's "stealth modifies … visibility
/// calculations": M1 perception has no noise model (visual, same-room
/// only), so the noise half is a recorded change-map entry for the ticket
/// that introduces noise — never a speculative read here.
inline constexpr float kStealthVisibilityWeight = 0.3f;

/// \brief The shared detection-range calculation (SIM-036 D6, parameterised
/// by SIM-040 D4).
///
/// One function, two attribute inputs, one authored base — the ticket's
/// "shared evaluation functions rather than scattered unrelated bonuses"
/// taken literally for the detection domain: detection stays **one** range
/// calculation with two inputs (observer awareness, observed stealth) over
/// a base range, never a stack of per-attribute bonuses. SIM-040 made the
/// base a parameter so the authored \c ThreatSenses ranges feed the same
/// calculation (\c detectSameRoom passes \c Senses::rangeFor's answer); the
/// arithmetic order is unchanged, so the neutral case is preserved
/// bit-for-bit at every base. Each fraction is sanitised through
/// \c attributeFractionNormalised (non-finite → neutral: a NaN range
/// would fail the gate **open** — \c separation > NaN is false for every
/// target — so the normaliser's fail-closed branch matters here);
/// finite out-of-range clamps to the bound.
///
/// Pure and \c noexcept: no world, no geometry, no agent. At neutral/neutral
/// the result is \c baseRange exactly (both terms \c × 1.0f), so the neutral
/// anchor is a theorem about this function at any base. The caller owns the
/// gate's shape: the range test stays inclusive, and the non-finite-
/// separation fail-closed gate is unchanged.
float effectiveRangeFrom(float baseRange, float awarenessFraction,
                         float stealthFraction) noexcept;

/// \brief The shared detection-range calculation at the default base
/// (SIM-036 D6).
///
/// A thin delegation to \c effectiveRangeFrom with \c kPerceptionRange as
/// the base — bit-identical to the pre-SIM-040 function (the arithmetic
/// order is preserved), so every SIM-036 pin rides on unchanged and the
/// neutral/neutral → \c kPerceptionRange guarantee is the base's. The
/// vision rule reads its base through \c Senses::rangeFor (D1/D3); this
/// name stays for the default-base callers and the pins that name the M1
/// constant.
float effectivePerceptionRange(float awarenessFraction,
                               float stealthFraction) noexcept;

/// \brief The confidence stamped on every M1 observation.
///
/// The ticket's confidence/quality field, held constant until
/// attribute-driven perception gives it graded semantics (SIM-030+). The
/// field exists now so records never change shape; the value does the
/// "uniform reliability of plain vision" job until then.
inline constexpr float kDefaultObservationConfidence = 1.0f;

// ---------------------------------------------------------------------------
// The record and the capability component
// ---------------------------------------------------------------------------

/// \brief What an agent's perception produced: a detection snapshot.
///
/// Immutable, by-value data — no identity, no behaviour. A **snapshot, never
/// a live reference** (the event-payload posture, events.hpp): if the
/// observed entity moves or is destroyed afterwards, the record still says
/// where and when it *was*, which is what makes SIM-014's staleness
/// meaningful. \c room is the room the detection happened in; M1 detection
/// is same-room-only, so observer and observed always share it (cross-room
/// detection, if it ever arrives, needs a deliberate schema extension — not
/// a reinterpretation of this field).
///
/// Candidate records (rule output, R4) fill the geometry fields; the system
/// stamps \c time, \c confidence and \c reason before publishing (R5), so a
/// published record is always fully stamped. The field defaults below exist
/// only to keep candidates well-formed.
struct Observation {
  EntityId observer; ///< Who detected (EntityId, not CharacterId: R1 —
                     ///< the record shape survives threats and world
                     ///< objects without change).
  EntityId observed; ///< What was detected.
  RoomId room;       ///< The room the detection happened in (shared by
                     ///< observer and observed in M1).
  Vec2 position;     ///< The observed entity's position at detection
                     ///< (world-space snapshot; feeds SIM-014's
                     ///< last-known positions).
  SimTimePoint time{}; ///< When: \c world.now() at generation (R5).
  float confidence = kDefaultObservationConfidence; ///< Quality (R5; 1.0f
                                                    ///< in M1, D3).
  ObservationKind reason{}; ///< Which capability admitted it (R2; stamped
                            ///< by the system, R5).
  EntityId source{}; ///< Who the record came from (SIM-047): the sender
                     ///< for message-derived records (reason \c kMessage);
                     ///< the observer itself for perception-derived records
                     ///< (the perception and executor paths stamp it). An
                     ///< unstamped default (hand-built records in tests)
                     ///< installs as the invalid token — the field is
                     ///< informational provenance, never a gate.
};

/// \brief An agent's perception capabilities (R3).
///
/// The runtime component attached by \c spawnCharacter with
/// \c { kSameRoom } for every character — the \c MovementState precedent
/// (always present, never detached) — and by \c spawnThreat with the
/// runtime senses mapped from the definition's authored \c ThreatSenses
/// (SIM-040 D6; a threat that authors no senses gets the component with
/// empty kinds — attached, never detached, and it detects nothing). The
/// system's observer set is exactly "entities that have \c Senses":
/// observers are those who have senses, not characters by type check.
struct Senses {
  /// The kinds this agent can observe with. Iteration order is never
  /// significant: the system walks \c kAllObservationKinds and asks \c has.
  std::vector<ObservationKind> kinds;

  /// The authored base range per kind, in metres (SIM-040 D3). One entry
  /// per kind whose range is authored; absent kinds take \c rangeFor's
  /// per-kind default. Characters attach no entries (default vision
  /// range); threats attach the authored \c ThreatSenses ranges at spawn.
  /// Closed-key: the key domain is \c ObservationKind, so adding a kind
  /// with an authored radius is a data change, not a struct change.
  std::map<ObservationKind, float> ranges;

  /// \brief True iff \c kind is among the possessed capabilities.
  bool has(ObservationKind kind) const noexcept {
    for (const ObservationKind k : kinds) {
      if (k == kind) {
        return true;
      }
    }
    return false;
  }

  /// \brief The base range this agent's \c kind gate uses, fail-closed
  /// (SIM-040 D3).
  ///
  /// The one lookup the range gates read, and the fail-closed policy in one
  /// place:
  ///
  /// - **absent entry** → the per-kind default: \c kSameRoom → \c
  ///   kPerceptionRange (characters keep the M1 gate bit-for-bit); any
  ///   other kind → 0.0f (a kind with no authored radius detects nothing —
  ///   a default-wide ear would not be fail-closed);
  /// - **present, finite** → the value, used as-is;
  /// - **present, non-finite** → 0.0f. The range gate is \c separation >
  ///   effectiveRange → skip; a non-finite effective range makes every
  ///   comparison false and fails the gate **open** — garbage senses would
  ///   detect everything. The sanitisation here keeps the gate shut no
  ///   matter what the seam injected (the spawn mapping is the primary
  ///   boundary; this is the second belt).
  float rangeFor(ObservationKind kind) const noexcept {
    const auto it = ranges.find(kind);
    if (it == ranges.end()) {
      return kind == ObservationKind::kSameRoom ? kPerceptionRange : 0.0f;
    }
    return std::isfinite(it->second) ? it->second : 0.0f;
  }
};

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

/// \brief The entity's \c Senses, or \c nullptr.
///
/// Null for invalid, stale, foreign or garbage tokens (same fail-safe
/// posture as \c findCharacter — never throws, never UB) and for live
/// entities without senses (non-agents in M1).
const Senses *findSenses(const WorldState &world, EntityId id) noexcept;

/// \brief The world's observable entities, in ascending token order.
///
/// The **observables seam** (R1): the single place detection learns what
/// exists to be seen. M1 resolves it through the same two paths \c findAgent
/// reads — entities composing \c AgentState inside a \c CharacterState
/// (characters), and future agent kinds carrying a standalone \c AgentState —
/// deduplicated and sorted by token. Later observable kinds extend this one
/// function; no rule changes.
std::vector<EntityId> findObservables(const WorldState &world);

/// \brief True iff the segment \c from → \c to has unobstructed line of
/// sight inside \c room.
///
/// The segment is tested against every wall of the room's boundary
/// (\c RoomRuntime wall indices → \c WallRuntime segments, via \c
/// segmentsIntersect): any intersection — touching included — means the
/// sightline leaves the room and is blocked. Why the room's own ring
/// suffices: \c from and \c to are strictly-interior points (the SIM-010
/// invariant) of a simple polygon, so a segment between them can only leave
/// the interior by crossing that room's boundary; strict-interior also
/// keeps every endpoint away from the walls, so the touching cases are pure
/// geometry, not epsilon edge cases at the endpoints.
///
/// Fail-safe: a room with no compiled runtime, or a wall index outside the
/// compiled wall list, answers **false** (no room runtime, no sight) — the
/// "no door, no passage" posture. Never throws.
bool hasLineOfSight(const WorldState &world, RoomId room, const Vec2 &from,
                    const Vec2 &to) noexcept;

// ---------------------------------------------------------------------------
// Detection rules (R4: one function per ObservationKind)
// ---------------------------------------------------------------------------

/// \brief The \c kSameRoom rule: candidates detected by same-room vision.
///
/// Pure and read-only: takes the world state, never mutates it, never
/// publishes. Fail-safe throughout: invalid/stale/destroyed observer or
/// targets yield empty results — it never throws for invalid input (the
/// only escape is \c bad_alloc, as for every allocating operation here).
/// The observer must resolve through
/// \c findAgent; targets come from \c findObservables in ascending token
/// order. A target is a candidate iff it is not the observer, shares the
/// observer's room, is not concealed (SIM-045 — \c findConcealment
/// resolves and \c hidden → not a candidate; a missing component answers
/// NOT hidden, so the shipped behaviour stays bit-identical — only the
/// entt seam can inject one), lies within the observer's effective vision
/// range (inclusive — \c Senses::rangeFor's base through \c
/// effectiveRangeFrom; SIM-040 D1/D4), and the sightline is unobstructed
/// (\c hasLineOfSight). Non-finite separations — reachable only by
/// injecting positions through the entt seam, every public write path
/// rejecting them — fail the range gate **closed**.
///
/// Output: candidate records with the geometry fields filled; \c time,
/// \c confidence and \c reason carry their defaults until the system stamps
/// them (R5).
std::vector<Observation> detectSameRoom(const WorldState &world,
                                        EntityId observer);

/// \brief The \c kHearing rule: candidates detected by same-room hearing
/// (SIM-040 D2).
///
/// The acoustic hook, in R4's shape: pure, read-only, fail-safe, candidate
/// records out. The observer must resolve through \c findAgent; its radius
/// is \c Senses::rangeFor's answer for \c kHearing — the pure authored
/// value, no attribute modulation (D5) — and a missing component, an
/// absent/zero/non-finite radius answers **empty** (fail-closed: there is
/// no default-wide ear). Targets come from \c findObservables in ascending
/// token order. A target is a candidate iff it is not the observer, shares
/// the observer's room, and lies within the radius (inclusive). **No line
/// of sight test** — sound does not need a sightline; a wall around a
/// corner does not muffle a room. No acoustic model (cross-room,
/// attenuation, noise are SIM-048's). **Concealment does not gate hearing
/// this ticket** (SIM-045): no noise model exists to gate (SIM-048's
/// orbit), and the radius stays the pure authored value (SIM-040 D5).
/// Non-finite separations fail the gate **closed**, as everywhere.
///
/// Output: candidate records with the geometry fields filled; \c time,
/// \c confidence and \c reason carry their defaults until the system stamps
/// them (R5).
std::vector<Observation> detectHearing(const WorldState &world,
                                       EntityId observer);

// ---------------------------------------------------------------------------
// The system
// ---------------------------------------------------------------------------

/// \brief The per-step perception system: the ticket's "PerceptionSystem".
///
/// A \c SimTask (\c void(WorldState&)) the caller registers with the
/// \c Scheduler; the update sequence across systems is SIM-016's. Per run,
/// every entity with \c Senses is processed in ascending token order (the
/// SIM-012 determinism rule); for each observer, its possessed kinds are
/// evaluated in \c kAllObservationKinds order, and each rule's candidates
/// that no earlier kind already claimed for that target (R6: first kind
/// wins, one observation per observer/target pair per step) are stamped
/// (R5) and published as \c ObservationMade.
///
/// **Recognition (SIM-040 D8)**: after each published \c ObservationMade,
/// the system classifies the pair — when the observer resolves through
/// \c ThreatState and the target through \c CharacterState, it also
/// publishes \c ThreatDetected (the event's first real emitter; the kind
/// checks are what justify the \c EntityId → \c ThreatId/\c CharacterId
/// downcasts). The classification gates an **extra** event, never a
/// detection: the observer set stays component-driven (R3), and the rules'
/// target set stays the observables seam (D11). Cadence: every detection,
/// every step — repeated sightings re-emit, matching the fear model's
/// documented "producers falling silent" semantics (SIM-033 Q3). The fear
/// wiring (\c accumulateFear) is deferred with a recorded rationale (SIM-040
/// D9).
///
/// The system **only reads** world state and publishes: it stores no
/// knowledge (SIM-014's job), mutates no agent state, and consumes no
/// randomness. It runs on every invocation regardless of time advancement
/// (perception samples; it does not consume time — D4), so calling it twice
/// without advancing time emits the same observations twice. It publishes
/// (enqueues) but never runs handlers; it is not reentrant, matching the
/// scheduler's documented posture.
void updatePerception(WorldState &world);

} // namespace barricade