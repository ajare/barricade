#pragma once

/// \file
/// \brief Relationships: the directed social state one agent holds toward
/// another (SIM-035).
///
/// \par What this is
/// The social layer of an agent — \c Relationship (five independent
/// validated dimensions: friendship, trust, loyalty, hostility,
/// dependency), \c RelationshipMap (the per-agent component mapping the
/// other agent to what **this** agent feels), and everything the
/// simulation asks of them. The module is deliberately the **single home**
/// of all relationship logic (SIM-035 proposal §3.1), in the SIM-032/033
/// shape:
///
/// - \c Relationship — the validate-once value (the \c PsychologyState
///   shape, five axes instead of one);
/// - \c RelationshipMap — the storage: an entt component attached at spawn,
///   an \c EntityId-ordered map of target → relationship, lazily populated;
/// - \c applyRelationshipDelta — **the mutation path**: the only writes,
///   clamped, announced by \c RelationshipChanged only when a value
///   actually moved;
/// - \c findRelationshipMap / \c findRelationship — the query pair:
///   runtime component resolution, and the fail-closed pair query with the
///   target-liveness re-check;
/// - \c installRelationships — **the event-driven surface**: the
///   \c EntityDestroyed cleanup handler (the knowledge proposal D1
///   precedent — registry integrity, not gameplay).
///
/// The planner and the executor contain **no** relationship logic; the
/// scorer reads them through \c EvaluationContext — SIM-037's affinity
/// arithmetic (\c relationshipAffinityPull modulates the benefit raw; a
/// neutral relationship pulls 0, so every fail-safe miss stays inert).
/// SIM-049's cooperation and SIM-050's cohesion read them through the
/// query pair.
///
/// \par Relationships, attributes, personality, condition, psychology
/// Relationships are the fifth content type in the M3 sequence and the
/// first that is **not one agent's own state**: attributes (SIM-030) and
/// personality (SIM-031) are authored definition data; physical condition
/// (SIM-032) and psychology (SIM-033/034) are the agent's *current* state.
/// Relationships are state **between** agents — what A feels toward B.
/// Like condition and psychology they are runtime state: attached beside
/// \c CharacterState at spawn (the \c MovementState/\c Senses/
/// \c KnowledgeBase/\c PhysicalCondition/\c PsychologyState family —
/// always present, never detached), never authored data, never part of the
/// character definition (two characters spawned from one definition share
/// nothing social — the SIM-010 split inherited structurally). No layer
/// derives from another: relationships read no attribute and no trait, and
/// no authored value derives from a relationship.
///
/// \par Directed and asymmetric
/// "A's relationship toward B" is \c A.map[B] — A's own state, in A's own
/// component. B's relationship toward A lives in B's map; nothing
/// synchronises the two because nothing is shared. Asymmetry is
/// **structural**: the write path never touches the target's map, so no
/// operation can accidentally make a relationship mutual (the ticket's
/// "allow A's relationship toward B to differ from B's relationship toward
/// A").
///
/// \par The producer question
/// No automatic producer exists yet: nothing in the simulation moves a
/// relationship on its own. The channel's drivers are **scenario authors
/// and tests** (the SIM-033 Q1 posture applied to relationships); the
/// automatic ones land where they belong — SIM-044's attacks (hostility at
/// the resolution point), SIM-049's cooperation (trust/friendship from
/// shared episodes) — through the same single write path. The
/// event-driven mechanism ships: \c installRelationships' handler mutates
/// the maps from a bus event, and every producer drives
/// \c applyRelationshipDelta from a handler or a system the same way. No
/// dynamics system exists: a per-turn drift or accumulation rule would
/// need a rule no ticket specifies and a consumer that does not exist
/// yet; when one lands it registers as a new canonical system with
/// SIM-034's snapshot discipline (the change map: SIM-035 proposal §3.9).
///
/// \par Boundaries
/// The decision seam ships with SIM-036 (owner ruling 13): \c
/// EvaluationContext carries \c towardTarget, resolved per candidate at
/// the chain tier through \c findRelationship (an \c EntityTarget's agent,
/// neutral for every other target payload and every fail-safe miss).
/// SIM-037 discharged the seam: the affinity arithmetic reads the value
/// (the first-consumer rule governed the plumbing until then). No
/// personality or attribute read: there is no dynamics to modulate, and the layer-independence
/// ruling extends. No threat relationships: the write path validates both
/// endpoints as live characters (the ticket's scope is "between individual
/// characters"); the \c EntityId parameters mean SIM-039 can widen the
/// target without a signature change. No relationship ids: pairs are
/// addressed by (holder, target) — the "no trait-level Id domain"
/// reasoning. No randomisation: every operation is deterministic; a
/// stochastic model would need the \c RandomService and no ticket asks for
/// one today.
///
/// \par Determinism
/// The state is integer (the module has no floats), the map is ordered by
/// \c EntityId, the cleanup handler runs in phase 5's resolve, and the
/// write path is a single-holder operation. Same setup + same operation
/// journal ⇒ identical maps and identical event stream.
///
/// See docs/proposals/sim-035-relationships-and-trust.md and
/// docs/systems/relationships.md.

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>

namespace barricade {

class WorldState; ///< The operations below take it by reference only.

// ---------------------------------------------------------------------------
// The scale
// ---------------------------------------------------------------------------

/// \brief One relationship dimension's value: an integer on the 0–100
///   scale.
///
/// Unsigned because every dimension is a **magnitude of one feeling**, not
/// a disposition — there is no meaningful "zero direction" the way
/// personality's signed scale has one (SIM-031 D3's contrast; the same
/// reading as \c PsychologyValue and \c ConditionValue). Exact validation
/// (no NaN/epsilon cases), trivial determinism, \c constexpr factories —
/// the SIM-030 authoring discipline.
using RelationshipValue = std::int32_t;

/// \brief The scale's lower bound (inclusive): 0 — no feeling on this
///   dimension.
inline constexpr RelationshipValue kMinRelationshipValue = 0;

/// \brief The scale's upper bound (inclusive): 100 — maximal.
inline constexpr RelationshipValue kMaxRelationshipValue = 100;

// ---------------------------------------------------------------------------
// The dimensions
// ---------------------------------------------------------------------------

/// \brief The axes of a relationship.
///
/// Closed and append-only, with the \c PsychologyDimension completeness
/// discipline: \c kCount is a sentinel, \c kAllRelationshipDimensions
/// lists every dimension in declaration order, and the \c static_assert
/// catches any omission at compile time. The five are the ticket's list,
/// verbatim — friendship, trust, loyalty, hostility and dependency as
/// **separate dimensions**: hostility is its own axis, never the negative
/// of friendship (a couple can be hostile and fond at once on different
/// axes; the independence criterion holds structurally because each
/// dimension is its own array slot). A sixth dimension is a one-line enum
/// change with automatic table and test coverage (the array-sized loops
/// iterate the enum).
enum class RelationshipDimension : std::uint8_t {
  kFriendship, ///< Positive attachment: the pull toward the other's company.
  kTrust,      ///< Reliance: the expectation that the other acts
               ///< predictably and safely.
  kLoyalty,    ///< Commitment: standing by the other through difficulty.
  kHostility,  ///< Antagonism: ill will toward the other — its own axis,
               ///< never the negative of friendship.
  kDependency, ///< Need: how much the agent relies on the other (support,
               ///< protection, resources).
  kCount,      ///< Sentinel: never a real dimension; keeps the
               ///< completeness static_assert compile-checked.
};

/// \brief Every relationship dimension, in enum declaration order.
inline constexpr RelationshipDimension kAllRelationshipDimensions[] = {
    RelationshipDimension::kFriendship,
    RelationshipDimension::kTrust,
    RelationshipDimension::kLoyalty,
    RelationshipDimension::kHostility,
    RelationshipDimension::kDependency};

/// \brief The number of relationship dimensions (\c kCount as \c
///   \c std::size_t) — the bound of \c Relationship's storage and of the
///   test battery.
inline constexpr std::size_t kRelationshipDimensionCount =
    static_cast<std::size_t>(RelationshipDimension::kCount);

static_assert(std::size(kAllRelationshipDimensions) == kRelationshipDimensionCount,
              "every RelationshipDimension must appear in "
              "kAllRelationshipDimensions, in enum declaration order");

// ---------------------------------------------------------------------------
// Relationship
// ---------------------------------------------------------------------------

/// \brief One agent's directed social state toward another: the five
///   dimension values.
///
/// Validate-once value (the \c PsychologyState / \c PhysicalCondition
/// posture): the only construction paths are \c tryCreate (all-or-nothing)
/// and \c neutral(), and every instance holds five in-range values —
/// consumers may trust the invariant without re-validating. The runtime
/// form of that invariant is \c applyRelationshipDelta: the map's entries
/// only move through clamped \c withDelta results, so no write path can
/// produce an out-of-range value.
///
/// Storage is the enum-keyed array, not five named fields: the validation
/// loop and the test battery iterate the array sized by
/// \c kRelationshipDimensionCount, and an added dimension is a one-line
/// enum change with automatic coverage (the \c PsychologyState shape).
class Relationship {
public:
  /// \brief Validate and construct from five explicit dimension values,
  ///   in \c kAllRelationshipDimensions order.
  ///
  /// All-or-nothing: any value outside [0, 100] rejects the whole state
  /// (the \c AttributeSet::tryCreate posture). Out-of-range input is
  /// rejected, never repaired — clamping here would hide authoring bugs
  /// and invent a second scale rule; runtime drift clamps through
  /// \c withDelta, which is a different operation with different
  /// semantics.
  ///
  /// \return the validated relationship, or \c std::nullopt when any
  ///   value is outside [\c kMinRelationshipValue, \c kMaxRelationshipValue].
  static constexpr std::optional<Relationship>
  tryCreate(RelationshipValue friendship, RelationshipValue trust,
            RelationshipValue loyalty, RelationshipValue hostility,
            RelationshipValue dependency) noexcept {
    if (friendship < kMinRelationshipValue || friendship > kMaxRelationshipValue ||
        trust < kMinRelationshipValue || trust > kMaxRelationshipValue ||
        loyalty < kMinRelationshipValue || loyalty > kMaxRelationshipValue ||
        hostility < kMinRelationshipValue ||
        hostility > kMaxRelationshipValue ||
        dependency < kMinRelationshipValue ||
        dependency > kMaxRelationshipValue) {
      return std::nullopt;
    }
    Relationship relationship;
    relationship.values_[static_cast<std::size_t>(
        RelationshipDimension::kFriendship)] = friendship;
    relationship.values_[static_cast<std::size_t>(
        RelationshipDimension::kTrust)] = trust;
    relationship.values_[static_cast<std::size_t>(
        RelationshipDimension::kLoyalty)] = loyalty;
    relationship.values_[static_cast<std::size_t>(
        RelationshipDimension::kHostility)] = hostility;
    relationship.values_[static_cast<std::size_t>(
        RelationshipDimension::kDependency)] = dependency;
    return relationship;
  }

  /// \brief The neutral state: every dimension at 0 — "no particular
  ///   feeling toward this agent".
  ///
  /// Valid by construction; the value an absent pair *is* (the lazy-entry
  /// rule: the map stores no entry until the first real move, and every
  /// query answers as if the neutral were stored). The \c
  /// PersonalityDefinition::neutral() analogue ("no leaning"), not the
  /// \c calm() / \c healthy() flavour names — those describe a pole of
  /// one axis; neutral here describes the absence of all five.
  static constexpr Relationship neutral() noexcept {
    Relationship relationship;
    for (const RelationshipDimension dimension : kAllRelationshipDimensions) {
      relationship.values_[static_cast<std::size_t>(dimension)] =
          kMinRelationshipValue;
    }
    return relationship;
  }

  /// \brief One dimension's value.
  ///
  /// Invariant: always within [\c kMinRelationshipValue,
  /// \c kMaxRelationshipValue] — no bounds check, because every instance
  /// satisfies it by construction and every dimension below \c kCount
  /// indexes the array (completeness-asserted). \c kCount is a sentinel,
  /// never a real dimension; passing it is a programming error (the same
  /// posture as \c PsychologyDimension's).
  constexpr RelationshipValue get(RelationshipDimension dimension) const
      noexcept {
    return values_[static_cast<std::size_t>(dimension)];
  }

  /// \brief The clamped value rule: this relationship with \c delta
  ///   applied to one dimension.
  ///
  /// Pure — writes nothing, emits nothing; the world operation
  /// \c applyRelationshipDelta is the only write path, and it routes
  /// through here so the clamping rule exists exactly once. A delta over
  /// the cap lands at \c kMaxRelationshipValue, under the floor at
  /// \c kMinRelationshipValue: a relationship drifts to the boundary, and
  /// the consumers decide what the boundary means.
  ///
  /// The clamping is overflow-safe: the comparison is made against the
  /// distance to the bound, never against \c value + delta (which could
  /// overflow for extreme deltas — the test battery pins the extremes).
  ///
  /// Precondition: \c dimension below \c kCount (the sentinel posture).
  constexpr Relationship
  withDelta(RelationshipDimension dimension, RelationshipValue delta) const
      noexcept {
    Relationship updated = *this;
    RelationshipValue &value =
        updated.values_[static_cast<std::size_t>(dimension)];
    if (delta >= 0) {
      value = (delta >= kMaxRelationshipValue - value) ? kMaxRelationshipValue
                                                       : value + delta;
    } else {
      value = (delta < kMinRelationshipValue - value) ? kMinRelationshipValue
                                                      : value + delta;
    }
    return updated;
  }

  /// \brief Value comparison (tests, determinism pins).
  friend constexpr bool operator==(Relationship, Relationship) = default;

private:
  /// The values, indexed by \c RelationshipDimension.
  std::array<RelationshipValue, kRelationshipDimensionCount> values_{};

  /// Private: only \c tryCreate and \c neutral() construct relationships,
  /// so every instance satisfies the range invariant. Explicitly
  /// \c constexpr so the class stays a literal type (the defaulted
  /// \c operator== above requires it — SIM-030's build error is the
  /// lesson).
  constexpr Relationship() = default;
};

// ---------------------------------------------------------------------------
// RelationshipMap — the component
// ---------------------------------------------------------------------------

/// \brief One agent's outgoing relationships: an entt component attached
///   at spawn, always present, never detached (the \c KnowledgeBase
///   family).
///
/// One slot per **target** agent, ordered by \c EntityId for deterministic
/// iteration (the \c KnowledgeBase::known rationale — never entt's
/// create/destroy-dependent order). The direction is **outgoing**: this is
/// what the holder feels toward the targets. Asymmetry is structural —
/// the target's own map is a separate component the write path never
/// touches, so "A trusts B" and "B trusts A" are independent entries that
/// never need synchronising.
///
/// **Lazy entries**: an entry exists from the first delta write that
/// actually moves a value onward; an absent pair *is* the neutral
/// all-zero \c Relationship (every query answers as if it were stored, and
/// the iteration surface — SIM-050's cohesion scan, SIM-049's evaluations
/// — treats absence as neutral). A no-op write materialises nothing: the
/// map never holds an entry that no operation moved.
///
/// Runtime state, never authored data: not a member of
/// \c CharacterProperties/\c CharacterDefinition (the SIM-010
/// definition/runtime split); two characters spawned from one definition
/// share nothing social.
struct RelationshipMap {
  /// The holder's relationships toward its targets, ordered by token.
  std::map<EntityId, Relationship> outgoing;
};

// ---------------------------------------------------------------------------
// The queries
// ---------------------------------------------------------------------------

/// \brief The agent's live \c RelationshipMap, or \c nullptr.
///
/// The \c findPsychologyState shape (runtime component resolution), not a
/// definition resolution — relationships are runtime state. Null at every
/// step: invalid, stale, foreign or garbage tokens; dead entities; live
/// entities without a \c CharacterState (the kind guard) or without the
/// component (unreachable for spawned characters — SIM-039's threats are
/// the first entity kind that could lack it). Never throws, never UB (the
/// \c findCharacter/\c findAgent safety posture).
///
/// The parameter is \c EntityId per the \c findAgent precedent: a
/// \c CharacterId converts implicitly (SIM-001 upcast), and future agent
/// kinds resolve through the same signature — no signature change.
const RelationshipMap *findRelationshipMap(const WorldState &world,
                                           EntityId id) noexcept;

/// \brief The relationship the holder \c from feels toward \c to, or
///   \c nullptr.
///
/// Resolves the holder's \c RelationshipMap through \c findRelationshipMap
/// and looks up the target token. Null at every fail-safe step (the
/// holder battery above), and additionally null for an **absent pair** —
/// absence *is* neutral (the lazy-entry rule), and callers that want the
/// neutral value construct \c Relationship::neutral() rather than have a
/// dangling pointer dressed up as data.
///
/// **Target-liveness re-check** (the knowledge double-safety posture):
/// the target token is re-validated through \c EntityRegistry::valid
/// before answering, so an entry pointing at a destroyed agent is inert
/// even where \c installRelationships was never called — the handler
/// keeps the maps clean, the re-check keeps the queries honest. The packed
/// generational token makes the hazard structural: a reused slot mints a
/// *different* token (the entt version bits differ), so a stale entry can
/// never alias the new occupant.
///
/// The parameter pair is \c EntityId per the \c findAgent precedent:
/// \c CharacterId arguments convert implicitly at the call site.
const Relationship *findRelationship(const WorldState &world, EntityId from,
                                     EntityId to) noexcept;

// ---------------------------------------------------------------------------
// The mutation path
// ---------------------------------------------------------------------------

/// \brief Apply a signed delta to one dimension of one agent's directed
///   relationship — the only write path.
///
/// Validate-first (the \c applyPsychologyDelta shape: all checks are
/// reads, nothing mutates until every check passes), then clamp through
/// \c Relationship::withDelta and write atomically. A delta over the cap
/// lands at the cap, under the floor at the floor: clamping is the
/// semantics, never rejection.
///
/// **Validation battery**: \c from must resolve to a live character with
/// the component (the holder's kind guard — only characters own a
/// \c RelationshipMap); \c to must resolve to a live **agent** (the
/// target's kind guard — SIM-103 widened it from characters to agents via
/// \c findAgent, SIM-039's recorded extension point for authored
/// relationships involving threats; the \c EntityId parameters mean no
/// signature change); \c from != \c to (a self-relationship is a
/// programming error, rejected like any invalid input). Any failure
/// returns \c Status::kFailure with no state change and no event.
///
/// **Lazy entry creation**: the pair's entry is created by the first write
/// that **actually moves a value**. A no-op — a zero delta, or a delta
/// clamped at a boundary the pair already sits at (neutral, −5) — returns
/// \c Status::kOk, publishes nothing, and materialises **no entry**:
/// absence stays neutral rather than becoming a stored zero (the map
/// never holds an entry no operation moved).
///
/// **Event semantics**: \c RelationshipChanged is published only when the
/// value actually moved — the event's name is a promise that something
/// changed. The event is cause-agnostic: a scenario author's adjustment,
/// (SIM-044) attack-driven hostility and (SIM-049) cooperation-driven
/// trust are indistinguishable on the bus — the producer knows, and
/// diagnostics read the stream.
///
/// Precondition: \c dimension below \c kCount (the sentinel posture — the
/// same runtime-trust contract as the psychology/condition write paths).
///
/// \return \c Status::kOk on success (including a silent no-op);
///   \c Status::kFailure on any invalid input, with no state change and
///   no event.
Status applyRelationshipDelta(WorldState &world, EntityId from, EntityId to,
                              RelationshipDimension dimension,
                              RelationshipValue delta);

// ---------------------------------------------------------------------------
// The event-driven surface
// ---------------------------------------------------------------------------

/// \brief Install the relationship cleanup subscriber on the world's bus.
///
/// Call **once per world, before the first resolve** (the bus has no
/// unsubscribe API — the \c installKnowledge precondition). Subscribes
/// the \c EntityDestroyed handler that erases the destroyed token from
/// every holder's \c RelationshipMap (the knowledge proposal D1
/// precedent): a registry-integrity measure rather than gameplay — holders
/// would otherwise keep entries for agents that no longer exist, and the
/// token-recycling hazard (a reused slot mints a different versioned
/// token, so the stale entry never matches a query again) is covered.
///
/// Without the install the maps still hold stale entries, but the queries
/// stay honest: \c findRelationship re-validates the target's liveness, so
/// an uncleaned entry is inert (the knowledge double-safety posture —
/// handler **and** fail-safe query).
///
/// Double-install is wasteful, not wrong: the erase is idempotent, so the
/// only degradation is a repeated no-op scan per destruction.
///
/// Call sites: the editor's sim session (beside \c installKnowledge) and
/// the cleanup tests. No production system calls it — like
/// \c installKnowledge, it is a wiring obligation, not a scheduled step.
/// The handler runs in phase 5's resolve, the delivery \c EntityDestroyed
/// is queued for (\c EntityRegistry::destroy enqueues through the
/// world's lifecycle bridge).
void installRelationships(WorldState &world);

} // namespace barricade