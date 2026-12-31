#pragma once

/// \file
/// \brief Communication: the two channels — information and requests
/// (SIM-047).
///
/// \par What this is
/// The ticket where agents first exchange anything. The design splits
/// communication into two channels, and the split is structural because
/// the codebase already ships exactly two "influence without commanding"
/// patterns, and the channels are one apiece:
///
/// - **Information** is a knowledge transfer. The share pass (D2) is a
///   snapshot system in SIM-034's shape: once per turn, after belief
///   installation and before generation, over every live character in
///   ascending token order. Per sender it walks the fresh shareable
///   beliefs, evaluates a **per-recipient gate** (D3) over each nearby
///   agent, and publishes the admitted contents as message-derived
///   observation records (D5) — which install into the receivers'
///   \c KnowledgeBase through the one existing install path. Information
///   is never an objective, never an action, and never commands the
///   receiver: the receiver's own pipeline decides what to do.
/// - **Requests** are proposals for consideration. A character whose own
///   state justifies it publishes a \c RequestProposal (D7 —
///   \c kRequestHelp only in v1, broadcast to all nearby, with no
///   sender-side objective); the pending proposals enter SIM-021's
///   collection as live proposals (D8), where consideration is scoring,
///   acceptance is selection, refusal is a lost comparison with a
///   recorded reason, and the lifetime is the premise check.
///
/// \par The cardinal constraints
/// - **Communication never commands.** The only world effects are belief
///   installation (information), a bounded fear nudge (D6), and the
///   proposal store (requests). No objective is forced, no plan rewritten.
/// - **A sender can only say what it believes or feels.** Every content
///   kind carries a sender premise gate (D4): \c kSighting/\c kDanger
///   require a fresh belief about the subject; \c kCondition reflects the
///   sender's actual physical state.
/// - **Trust shapes who speaks, not how much is believed.** The gate reads
///   the relationship (D3); the installed belief is unconditional in v1
///   (confidence 1.0, the source recorded — D5).
///
/// \par The content vocabulary (D4)
/// A closed enum, append-only, each kind with a sender premise gate:
/// \c kSighting ("I saw X there"), \c kDanger ("X is dangerous" — the
/// warning proper; the sender's fear is the v1 grounding of the
/// assessment), \c kCondition ("I'm hurt / exhausted"). Questions,
/// rumour, deception and environment facts are out of scope (proposal
/// §1.3); each is an append-only extension.
///
/// \par The share pass (D2)
/// \c updateCommunication is one turn system, registered between the
/// group-fear pass and generation (simulation.cpp). Phase A freezes the
/// live characters (id, room, position, fear fraction, condition);
/// phase B computes every gate/novelty decision from the frozen reads;
/// phase C applies — publishes the admitted message records (reason
/// \c ObservationKind::kMessage, source = sender), records every
/// evaluation in decision diagnostics (shares **and** withholds — the
/// why-log, owner ruling Q3), applies the \c kDanger fear nudge (D6) and
/// publishes justified requests (D7). The pass resolves its own
/// \c ObservationMade deliveries mid-phase-4 (the bus's documented
/// mid-phase \c resolveType), so message-derived beliefs install before
/// generation reads them in the same turn — the D2 cascade bound: one
/// pass per turn, no cascade.
///
/// \par Anti-noise: the novelty gate and the publication ride
/// Continuous perception re-stamps beliefs every turn and a hurt sender
/// stays hurt; without a bound the pass would re-share everything every
/// turn. Two stateless bounds end the loops (no per-agent communication
/// state exists): entity beliefs share only when the receiver's belief
/// about the subject does not already carry the sender's content — a
/// different room or position (\c noveltyAdmitsEntity): a stationary
/// subject shares once, a moved subject re-shares because a new position
/// IS new information. The \c kCondition report rides the request's
/// publication turn — once per need episode, together with the proposal
/// that asks for help (the information-channel companion of the request,
/// not a per-turn broadcast). The novelty reads are the system's
/// (proposal §8 records the reading); the character-level decision stays
/// the gate's.
///
/// \par Determinism
/// Inherited discipline, applied: ascending token order for the character
/// walk, \c std::map key order for belief walks, the frozen snapshot for
/// the compute phase, no randomness consumed. Two identical worlds plus
/// the same operation sequence yield bit-identical belief, diagnostics
/// and event state — the SIM-034/SIM-042 two-run pattern.
///
/// \par Scope boundaries
/// Characters only in v1 (D10 — the M1/M2 scoping precedent; threats
/// communicate acoustically via SIM-048 alone). Same-room reach (D9 —
/// "nearby" is one room-id compare; the acoustic model is the seam
/// SIM-048 widens). Delivery modes (speaking/shouting/whispering) are
/// SIM-048's (owner ruling Q-C — the house refuses dormant stubs). State
/// types are inert data; entry points are free functions taking
/// \c WorldState& (the SIM-003 access contract).

#include "barricade/core/ids.hpp"
#include "barricade/core/time.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/relationship.hpp"

#include <cstddef>
#include <deque>
#include <iterator>
#include <utility>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// The information channel: content vocabulary (D4)
// ---------------------------------------------------------------------------

/// \brief What a message carries — the information channel's closed
/// vocabulary.
///
/// Closed enum, appended to only (the \c ObservationKind pattern). Each
/// kind carries a sender premise gate (checked at pass time, D4): a
/// sender cannot share what it does not hold. The receiver-side record is
/// uniform (the belief schema carries position/room, not the kind — the
/// kind drives the sender's gate and the fear nudge; proposal §8 records
/// the schema limit); the \c ShareRecord diagnostics entry carries the
/// kind for the why-log.
enum class ContentKind {
  kSighting, ///< "I saw X there" — the sender's fresh belief about a live
             ///< agent. Premise: a fresh belief about the subject exists.
  kDanger,   ///< "X is dangerous" — the warning proper. Premise: the
             ///< sender's fear is above \c kDangerFearFloor (the v1
             ///< grounding — the attack producer's fear/hostility writes
             ///< are the sender's assessment) and a fresh belief about the
             ///< subject exists.
  kCondition, ///< "I'm hurt / exhausted" — the sender's own state.
              ///< Premise: health below \c kMinHealthForAction or fatigue
              ///< at or above \c kMaxFatigueForAction (the shipped
              ///< action-feasibility thresholds — reused, not reauthored).
              ///< Rides the request's publication turn — once per need
              ///< episode, not every turn (the anti-noise bound; the
              ///< report carries the sender's location belief — the body
              ///< state itself has no belief-schema home until SIM-049).
  kCount,     ///< Sentinel: never a real kind; keeps the completeness
              ///< static_asserts below compile-checked.
};

/// \brief Every content kind, in enum declaration order.
inline constexpr ContentKind kAllContentKinds[] = {
    ContentKind::kSighting, ContentKind::kDanger, ContentKind::kCondition};

static_assert(
    std::size(kAllContentKinds) ==
        static_cast<std::size_t>(ContentKind::kCount),
    "every ContentKind must appear in kAllContentKinds, in enum declaration "
    "order");

template <std::size_t... Is>
constexpr bool kContentKindsMatchOrder(std::index_sequence<Is...>) {
  return ((kAllContentKinds[Is] == static_cast<ContentKind>(Is)) && ...);
}

static_assert(
    kContentKindsMatchOrder(
        std::index_sequence_for<ContentKind[]>{}),
    "kAllContentKinds must hold every ContentKind exactly once, in enum "
    "declaration order");

// ---------------------------------------------------------------------------
// The share gate (D3) — the sender's per-recipient decision
// ---------------------------------------------------------------------------

/// \brief Why a share was withheld — closed, one value per gate outcome.
///
/// \c kNone is the admit answer (the share happened). The withhold values
/// are the gate's recorded reasons — the diagnostics entry the owner
/// ruling Q3 makes traceable. Fail-closed: an unreadable input withholds
/// (\c kUnreadable) — the gate never shares on error.
enum class ShareWithholdReason {
  kNone,       ///< Admitted — the gate passed.
  kHostile,    ///< The sender→receiver hostility is at or above
               ///< \c kShareHostilityCeiling: "may not like another
               ///< character, and not want to tell them something".
  kPanicked,   ///< Bad-news content (kDanger/kCondition) and the sender's
               ///< fear fraction is above \c kBadNewsFearCeiling: "may not
               ///< want to give another character bad news" — a panicked
               ///< sender withholds chaos, a calm one shares.
  kUnreadable, ///< The sender's relationship component did not resolve —
               ///< fail-closed withhold (proposal §4.4).
};

/// \brief The gate's authored thresholds — the data-driven predicate's
/// whole data (D3).
///
/// Gameplay placeholders, isolated and flagged (the \c kAwarenessRangeWeight
/// precedent): one number per term, editable in one place. The hostility
/// ceiling reads the sender→receiver relationship (SIM-035 — an absent
/// pair is the neutral zero, which passes); the fear ceiling gates bad
/// news only.
inline constexpr RelationshipValue kShareHostilityCeiling = 50;
inline constexpr float kBadNewsFearCeiling = 0.7f;

/// \brief The panic term's stability floor: a sender whose emotional
/// stability fraction is **below** this (the negative, unstable half of
/// [−1, 1]) and whose fear is over the ceiling withholds bad news; a
/// stable or neutral sender stays calm enough to share ("a panicked
/// sender withholds chaos, a calm one shares" — D3).
///
/// Gameplay placeholder (flagged): one number, isolated here.
inline constexpr float kShareStabilityFloor = 0.0f;

/// \brief The gate's frozen inputs — a pure value, unit-testable without
/// a world.
struct ShareGateInput {
  bool readable = false; ///< The sender's \c RelationshipMap resolved.
  bool badNews = false;  ///< The content kind is bad news (kDanger or
                         ///< kCondition).
  RelationshipValue hostility = 0; ///< The sender→receiver hostility
                                   ///< (neutral when the pair is absent —
                                   ///< the lazy-entry rule).
  float senderFearFraction = 0.0f; ///< The sender's fear as a [0,1]
                                   ///< fraction (sanitised upstream).
  float senderStabilityFraction =
      0.0f; ///< The sender's emotional stability as a [−1,1] fraction
            ///< (sanitised upstream); the panic term's second input (D3:
            ///< bad news is gated on stability **and** fear).
};

/// \brief Evaluate the share gate — pure, \c noexcept, no world.
///
/// The check order is the documented one: readability first (fail-closed),
/// then the relationship term (all kinds), then the panic term (bad news
/// only: fear over the ceiling **and** stability below the floor — a
/// stable sender shares even when afraid). \c kNone is the admit answer.
///
/// D3's friendship term ("low friendship toward the receiver → withhold")
/// is vacuous on SIM-035's shipped scale: relationship values are
/// [0, 100] and neutral — the absent pair — is 0, the scale's floor, so
/// no "low friendship" exists below which to withhold. The hostility term
/// carries the relationship clause; the friendship term becomes expressible
/// only if the scale gains a negative range (a SIM-035 change, not this
/// ticket's to make).
constexpr ShareWithholdReason
evaluateShareGate(const ShareGateInput &input) noexcept {
  if (!input.readable) {
    return ShareWithholdReason::kUnreadable;
  }
  if (input.hostility >= kShareHostilityCeiling) {
    return ShareWithholdReason::kHostile;
  }
  if (input.badNews && input.senderFearFraction > kBadNewsFearCeiling &&
      input.senderStabilityFraction < kShareStabilityFloor) {
    return ShareWithholdReason::kPanicked;
  }
  return ShareWithholdReason::kNone;
}

/// \brief True iff the content kind is bad news (the gate's bad-news
/// term) — kDanger and kCondition.
constexpr bool isBadNewsContent(ContentKind kind) noexcept {
  return kind == ContentKind::kDanger || kind == ContentKind::kCondition;
}

// ---------------------------------------------------------------------------
// The novelty gate — the anti-noise bound (stateless)
// ---------------------------------------------------------------------------

/// \brief Entity-belief novelty (kSighting/kDanger): admit when the
/// receiver holds no belief about the subject, or the sender's belief
/// places the subject **somewhere the receiver's belief does not** (a
/// different room or a different position).
///
/// Content novelty, not time novelty: continuous perception re-stamps
/// the sender's belief every turn, so comparing observation instants
/// would re-share every belief every turn forever (the receiver that
/// cannot see the subject never catches up). Comparing the belief's
/// **content** ends the loop for a stationary subject — shared once, not
/// re-shared while it stays put — while a moved subject re-shares,
/// because a new position IS new information.
///
/// The receiver-belief read is the system's anti-noise term (proposal
/// §8): the character-level decision stays the gate's; the novelty bound
/// is what keeps continuous perception from re-sharing everything every
/// turn.
inline bool noveltyAdmitsEntity(const KnownEntity *receiverBelief,
                                RoomId senderRoom,
                                const Vec2 &senderPosition) noexcept {
  if (receiverBelief == nullptr) {
    return true; // No belief: nothing is up to date.
  }
  return receiverBelief->lastKnownRoom != senderRoom ||
         receiverBelief->lastKnownPosition.x != senderPosition.x ||
         receiverBelief->lastKnownPosition.y != senderPosition.y;
}

// ---------------------------------------------------------------------------
// The fear nudge (D6)
// ---------------------------------------------------------------------------

/// \brief The fear signal a \c kDanger share carries (D6).
///
/// A gameplay placeholder (flagged, the \c kAwarenessRangeWeight
/// precedent): the signal the receiver's own damping
/// (\c accumulateFearDelta — bravery damps, emotional stability signs)
/// scales before the single write path (\c applyPsychologyDelta) applies
/// it. One number, isolated here.
inline constexpr std::int32_t kDangerFearNudge = 15;

// ---------------------------------------------------------------------------
// The request channel (D7)
// ---------------------------------------------------------------------------

/// \brief What a request asks for — the request channel's closed
/// vocabulary, \c kRequestHelp only in v1 (owner ruling Q4).
///
/// Closed enum, appended to only. Further kinds (\c kRequestFollow,
/// \c kRequestFlee) are append-only when their objective mappings exist
/// (SIM-049's territory).
enum class RequestKind {
  kRequestHelp, ///< "I need help" — the sender's condition is below the
                ///< action-feasibility thresholds (the v1 premise).
  kCount,       ///< Sentinel: never a real kind.
};

/// \brief Every request kind, in enum declaration order.
inline constexpr RequestKind kAllRequestKinds[] = {
    RequestKind::kRequestHelp};

static_assert(
    std::size(kAllRequestKinds) ==
        static_cast<std::size_t>(RequestKind::kCount),
    "every RequestKind must appear in kAllRequestKinds, in enum declaration "
    "order");

template <std::size_t... Is>
constexpr bool kRequestKindsMatchOrder(std::index_sequence<Is...>) {
  return ((kAllRequestKinds[Is] == static_cast<RequestKind>(Is)) && ...);
}

static_assert(
    kRequestKindsMatchOrder(
        std::index_sequence_for<RequestKind[]>{}),
    "kAllRequestKinds must hold every RequestKind exactly once, in enum "
    "declaration order");

/// \brief One request kind's data row: identity, the objective definition
/// acceptance grounds, and the committed priority.
///
/// The generation-rule row's shape (SIM-020's \c GenerationRule), scoped
/// to the request surface — the request kinds are **not** generation-rule
/// rows (owner ruling Q1: the sender side is a proposal surface, not a
/// rule-table row), so the rows live here. v1 grounds \c kRequestHelp as
/// \c kFollow on the requester (proposal §8: the shipped type closest to
/// assistance — "go to them and stay with them"; SIM-049 replaces it with
/// a proper assistance objective/action).
struct RequestRule {
  RequestKind id;             ///< Which kind this row is.
  ObjectiveDefinition definition; ///< The goal kind acceptance grounds.
  float priority = 0.0f;      ///< The explicit committed priority (the
                              ///< M2-style placeholder scale — tuning is a
                              ///< table edit).
};

/// \brief Every request row, in \c RequestKind order.
inline constexpr RequestRule kRequestRules[] = {
    {RequestKind::kRequestHelp,
     ObjectiveDefinition{ObjectiveType::kFollow, 0.0f, 0.0f,
                         ObjectivePersistence::kPersistent},
     0.6f},
};

static_assert(
    std::size(kRequestRules) ==
        static_cast<std::size_t>(RequestKind::kCount),
    "every RequestKind must have exactly one row in kRequestRules, in enum "
    "declaration order");

/// \brief The table row for \c kind — the bounds-safe read.
///
/// The enum is closed and the pass only ever appends valid kinds, but the
/// store is world state and a corrupted entry must not read out of bounds
/// (the house fail-safe posture: garbage answers a safe value, never UB).
/// An out-of-range kind answers the first row — the only row v1 has.
inline constexpr const RequestRule &
requestRuleFor(RequestKind kind) noexcept {
  const std::size_t index = static_cast<std::size_t>(kind);
  return kRequestRules[index < std::size(kRequestRules) ? index : 0];
}

/// \brief One pending request proposal — a request broadcast to the
/// nearby, awaiting consideration.
///
/// Inert data: the requester, the kind, and the publication time (the
/// premise check reads the requester's **current** state at collection
/// time — the proposal carries no frozen premise data, so a premise that
/// resolves drops the request with no new lifecycle machinery, D8).
struct RequestProposal {
  EntityId requester;   ///< Who needs help (the proposal's owner).
  RequestKind kind{};   ///< What it asks for.
  SimTimePoint time{};  ///< When it was published.
};

/// \brief The pending-store bound: world-level, fixed (the record cap's
/// pattern — the cap, not a toggle, is the bound).
inline constexpr std::size_t kMaxPendingRequests = 128;

/// \brief The world's bounded pending-proposal store (D8).
///
/// World-owned, bounded, append-order, write-only with respect to the
/// decision pipeline (the \c DiagnosticsStore posture — the collection
/// reads it; nothing else does). FIFO eviction at the cap: the oldest
/// proposal leaves when the store is full (a bounded world-level store —
/// the per-agent cap's world-scale analogue).
class PendingRequestStore {
public:
  PendingRequestStore() = default;

  PendingRequestStore(const PendingRequestStore &) = delete;
  PendingRequestStore &operator=(const PendingRequestStore &) = delete;
  PendingRequestStore(PendingRequestStore &&) = delete;
  PendingRequestStore &operator=(PendingRequestStore &&) = delete;

  /// \brief Append a proposal (FIFO-evicting at the cap).
  void append(RequestProposal proposal) {
    if (proposals_.size() >= kMaxPendingRequests) {
      proposals_.pop_front();
    }
    proposals_.push_back(std::move(proposal));
  }

  /// \brief True iff a pending proposal from \c requester exists — the
  /// publication-side dedup (an injured sender publishes once, not every
  /// turn while the premise holds).
  bool containsRequester(EntityId requester) const noexcept {
    for (const RequestProposal &proposal : proposals_) {
      if (proposal.requester == requester) {
        return true;
      }
    }
    return false;
  }

  /// \brief Drop every pending proposal from \c requester — the sweep's
  /// removal path (the pass drops proposals whose requester died or whose
  /// premise resolved; a recovered sender can re-publish on re-injury,
  /// and the store never holds a zombie the collection would have to
  /// exclude every turn). Dedup makes this at most one entry in practice;
  /// the sweep is robust to more.
  void removeRequester(EntityId requester) {
    for (auto it = proposals_.begin(); it != proposals_.end();) {
      it = (it->requester == requester) ? proposals_.erase(it)
                                        : std::next(it);
    }
  }

  /// \brief The pending proposals, append order. References into the
  /// store's storage — valid until the next append evicts them (the
  /// documented single-threaded read window).
  const std::deque<RequestProposal> &all() const noexcept {
    return proposals_;
  }

  /// \brief The pending count.
  std::size_t size() const noexcept { return proposals_.size(); }

  /// \brief Drop every pending proposal (test isolation).
  void clear() { proposals_.clear(); }

private:
  std::deque<RequestProposal> proposals_;
};

// ---------------------------------------------------------------------------
// The message record (the module's vocabulary type)
// ---------------------------------------------------------------------------

/// \brief One shareable content item, the sender's side of a delivery.
///
/// The pass's vocabulary between the gate and the published record: kind,
/// sender, subject, and the room/position the sender's belief places the
/// subject in (for \c kCondition, the sender's own current room/position
/// and subject = sender). The pass converts each admitted item into the
/// uniform message record (\c Observation with reason \c kMessage and
/// source = sender — D5); the content kind does not ride the record (the
/// belief schema carries no kind field — proposal §8).
///
/// Public at vocabulary level per the proposal's change map; the only
/// consumer is the pass itself (the published record is the uniform
/// \c Observation). Recorded in proposal §8 as the house's dormant-
/// surface exception: the type is the design's "message" vocabulary made
/// concrete, and removing it would move the kind/subject/room/position
/// quadruple back into an unnamed struct.
struct Message {
  ContentKind kind{};
  EntityId sender{};
  EntityId subject{};
  RoomId room{};
  Vec2 position{};
  SimTimePoint time{};
};

// ---------------------------------------------------------------------------
// The fear-nudge grounding constants (D4/D6)
// ---------------------------------------------------------------------------

/// \brief The sender's fear fraction at or above which a \c kDanger
/// item exists (D4's premise).
///
/// Gameplay placeholder (flagged): fear is the v1 grounding of "the
/// sender believes the subject is dangerous" — the attack producer's
/// fear write (SIM-044) is how a sender acquires it. One number, isolated
/// here; SIM-049+ may ground danger in authored threat knowledge instead.
inline constexpr float kDangerFearFloor = 0.3f;

// ---------------------------------------------------------------------------
// The entry points
// ---------------------------------------------------------------------------

/// \brief The communication system: the information share pass and the
/// request publication — one turn system (D2/D7).
///
/// Registered between the group-fear pass and generation
/// (simulation.cpp): it runs after this turn's belief installation
/// (\c resolveObservations) and before generation reads the receivers'
/// refreshed beliefs. Phase A freezes, phase B computes, phase C applies
/// (publish + diagnostics + fear nudge + request publication); the pass
/// resolves its own \c ObservationMade deliveries so message-derived
/// beliefs install before generation reads them (the D2 cascade bound —
/// one pass per turn). Ascending token order throughout; no randomness
/// consumed; fail-safe at every read (a missing component skips the
/// agent, the gate fails closed).
///
/// \param world the world state — mutated only through the published
///   events, the diagnostics store, the psychology write path (the nudge)
///   and the pending-proposal store
void updateCommunication(WorldState &world);

} // namespace barricade