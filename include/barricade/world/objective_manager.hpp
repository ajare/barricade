#pragma once

/// \file
/// \brief ObjectiveManager: per-agent objective holdings and their rules
/// (SIM-019).
///
/// \par What this is
/// The holder half of the objective layer. SIM-017 shipped the vocabulary
/// (the reusable \c ObjectiveDefinition); SIM-018 shipped the instance
/// (the runtime half: lifecycle, transitions, validity). This header adds
/// the **manager**: the unit that stores accepted objectives per agent,
/// mints their \c ObjectiveIds, and enforces the ticket's four rule
/// families — insertion, replacement, suspension and removal — plus the
/// queries for an agent's current and eligible objectives. See
/// docs/proposals/sim-019-objective-manager.md and
/// docs/systems/objectives.md.
///
/// \par Ownership
/// The manager is held **by value** inside \c WorldState (one owner per
/// state category, the WorldState ownership contract), reached through
/// \c WorldState::objectives(). It holds no world reference of its own:
/// every method takes \c WorldState& (or \c const WorldState& for the
/// read-only queries) as a parameter — the access contract, like
/// everywhere. Storage is a \c std::map keyed by \c AgentId (SIM-042:
/// the owner domain widened from characters to agents — threats hold
/// objectives through the same manager); each
/// agent's \c ObjectiveSet is one primary slot plus two secondary slots
/// (hard capacity three), entries stored **by value** (SIM-018's
/// trivially-copyable guarantee is what makes this cheap and copy-safe).
///
/// \par Id issuance
/// The manager is the \c ObjectiveId authority: a per-world monotonic
/// counter starting at 1 (the \c AgentCatalog shape exactly — never
/// issues the invalid sentinel, exhaustion is a checked result). Ids
/// consumed by a *failed* start are not reused (a documented, harmless
/// gap: ids are opaque, ordering is the only thing raw values carry).
///
/// \par The four rule families (the ticket's own list)
/// - **Insertion** (\c insertObjective): a fixed check order (owner →
///   capacity → priority → issuance → \c startObjective → auto-
///   placement). A full set is a rejection (\c kSlotsFull), never an
///   implicit eviction — replacement is a separate rule the caller
///   chooses explicitly.
/// - **Replacement** (\c replaceObjective): id-addressed and
///   **make-before-break** — the new instance is created, validated and
///   published *before* the displaced is ended, so a failed replacement
///   cannot corrupt any holding (the ticket's AC3, unreachable by
///   construction). The displaced is abandoned with the reserved
///   \c ObjectiveAbandonReason::kSuperseded.
/// - **Suspension** (\c suspendObjective / \c resumeObjective): locate
///   + delegate to the instance layer; the slot keeps its occupant
///   (capacity is three *held* intentions) and a suspended objective is
///   not eligible. Suspend never cascades; resume enforces the primary
///   invariant (below).
/// - **Removal** (\c completeObjective / \c abandonObjective /
///   \c purgeAgent): terminal wrappers are *delegate + erase* as one
///   unit, followed by the **auto-promotion cascade** — a postcondition
///   of every state-changing operation that can empty the primary slot
///   (suspend is the one exception: it retains the slot, so it can never
///   falsify the cascade's antecedent — see \c suspendObjective): after
///   any such operation, if the primary slot is empty and an eligible
///   holding exists, the best eligible secondary is promoted (highest
///   priority; ties break to the lowest id). \c purgeAgent reclaims an
///   agent's entries (the editor's \c removeAgent path is the recorded
///   consumer), abandoning each held objective with \c kExplicit.
///
/// \par Priority: committed importance, not a score
/// Every holding carries an explicit \c float priority the caller passes
/// at insertion/replacement (a required parameter — there is no silent
/// default; the manager never reads \c
/// ObjectiveDefinition::priorityDefault, which stays a seed for the
/// first scorer, SIM-022). Non-finite priorities are rejected at the
/// boundary: the cascade's "highest priority, tie → lowest id" is a
/// total order only over finite values. Priority orders *decisions*
/// (the cascade's promotion rule), never *layout* (secondaries stay in
/// insertion order).
///
/// \par Storage separate from scoring — the ticket's fourth detail
/// Three structural guarantees: the API has no scoring surface (no
/// score/weight/utility concept is nameable from this header); the
/// manager is **not** a candidate pool (it holds accepted objectives
/// only — SIM-021's candidate set is assembled from \c findSet plus the
/// generator's own unaccepted candidates); and priority is committed
/// importance used by the manager's own rules, never a per-candidate
/// evaluation (SIM-022's territory — neither reads the other's numbers).
///
/// \par Dead = invisible (owner liveness)
/// \c insertObjective validates the owner directly; the id-addressed
/// operations inherit the check through the queries' dead-owner
/// filtering — a dead owner's holdings are invisible, so they are
/// \c kUnknownObjective (there is no separate dead-owner rejection,
/// which is why \c ObjectiveReplaceResult and \c ObjectiveHoldResult
/// carry no \c kInvalidOwner). \c purgeAgent is the one documented
/// exception: reclaiming a *dead* owner's entries is its primary job.
/// Correctness does not depend on cleanup timing: the registry's
/// generational tokens make a destroyed agent's id unresolvable, so
/// a dead agent's stale entry can never be inherited by a live
/// agent; stale entries cost memory only, reclaimed by
/// \c purgeAgent or by the world being rebuilt.
///
/// \par Scope boundaries
/// No scoring, no candidate generation, no plan or action type: the
/// include list (\c ids.hpp, \c objective_instance.hpp, \c <array>,
/// \c <cstddef>, \c <cstdint>, \c <map>, \c <optional>, \c
/// <type_traits>) is the independence argument made structural — no
/// scoring, candidate, plan or action header is includable. No validity
/// sweeping (SIM-021 composes \c checkObjectiveValidity around the
/// wrappers), no per-tick update. \c promoteObjective landed with SIM-023
/// (the reservation's anticipated first consumer — the selector's
/// held-challenger path needs a slot move without abandoning); a
/// **demote** method still does not exist (the swap inside promotion
/// covers the only shape selection needs, and the first-consumer rule
/// exports nothing without a consumer). SIM-023 owns every *switching*
/// decision. No new events (slot movement is queryable state, not a
/// lifecycle transition — the manager publishes nothing itself; every
/// event it causes is published by the instance layer; SIM-023's
/// decision record is \c ObjectiveSelected, published by the commit
/// composition above the manager, not here).
///
/// \par Determinism
/// Issuance is a per-world monotonic counter; check orders are fixed, so
/// the same invalid input always yields the same result value with the
/// same (non-)effects; the cascade's winner is a function of the stored
/// state (finite priorities × unique ids = a total order), never of
/// iteration or allocation order; secondaries are in insertion order and
/// \c std::map iteration is ordered by token; no randomness, no clock
/// reads. Every operation is a pure function of (manager state, world
/// state at call time, arguments) — same inputs, bit-identical state and
/// the same event stream.

#include "barricade/core/ids.hpp"
#include "barricade/world/objective_instance.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <type_traits>

namespace barricade {

class WorldState; ///< Methods take it by reference only (SIM-018 pattern).

// ---------------------------------------------------------------------------
// Storage shapes
// ---------------------------------------------------------------------------

/// \brief The number of secondary slots per agent (hard capacity: one
/// primary + two secondaries = three held intentions).
inline constexpr std::size_t kObjectiveSecondarySlotCount = 2;

/// \brief Where a held objective stands in its agent's set.
///
/// Standing is queryable state (the \c ObjectiveEntry::slot field), not
/// a lifecycle transition: slot movement publishes no event (the manager
/// publishes nothing itself). Promotion (a secondary becoming primary)
/// and placement (where an insertion lands) set this field; nothing else
/// reads it as a decision input — priority orders decisions, this field
/// records standing.
enum class ObjectiveSlot {
  kPrimary,   ///< The committed objective the agent pursues.
  kSecondary, ///< Held but not currently committed.
};

/// \brief One held objective: the instance plus its manager-side facts.
///
/// A pure aggregate, asserted trivially copyable and aggregate (the
/// SIM-017/018 structural asserts continue) — holders store entries
/// **by value**, and query pointers hand out storage, never copies that
/// could drift. The instance's id, owner, status and progress are the
/// instance layer's; \c priority and \c slot are the manager's (D3/D2).
struct ObjectiveEntry {
  ObjectiveInstance instance;   ///< The held instance, by value.
  float priority = 0.0f;        ///< Explicit committed importance (D3);
                                ///< set by the manager, never derived.
  ObjectiveSlot slot = ObjectiveSlot::kPrimary; ///< Where it sits (always
                                ///< set explicitly at placement/promotion).
};

static_assert(std::is_trivially_copyable_v<ObjectiveEntry>,
              "ObjectiveEntry must be a plain value: the manager stores it "
              "by value and copies must be independent");

static_assert(std::is_aggregate_v<ObjectiveEntry>,
              "ObjectiveEntry must be a pure aggregate: every field is "
              "data, supplied at placement — no constructor, no behaviour");

/// \brief One agent's holdings: one primary slot plus two secondary
/// slots.
///
/// A pure aggregate; an empty slot is an empty slot — \c std::optional
/// per slot, no sentinel instance to police. Secondaries are in
/// **insertion order** (the first empty index wins on insert; nothing
/// re-sorts): storage order is a documented determinism fact, not
/// semantics — semantics live in \c priority (decisions) and \c slot
/// (standing). A set exists in storage only while it holds something
/// (erase-on-empty): when an agent's last holding leaves, the manager
/// erases the agent's map entry, so "holds nothing" and "no entry" are
/// one fact (\c findSet's contract follows).
///
/// **The holding invariant** (maintained structurally by the manager):
/// every instance a set holds has a valid id and a **non-terminal**
/// status (\c kActive/\c kSuspended) — entries enter only via a
/// successful \c startObjective (active), and the terminal wrappers
/// erase on \c kApplied. Terminal instances are never held: they are
/// ended events, not state.
struct ObjectiveSet {
  std::optional<ObjectiveEntry> primary; ///< The committed objective, if
                                         ///< any.
  std::array<std::optional<ObjectiveEntry>, kObjectiveSecondarySlotCount>
      secondaries; ///< Held-but-uncommitted objectives, insertion order.

  /// \brief How many objectives the set holds, any status.
  std::size_t heldCount() const noexcept {
    std::size_t count = primary.has_value() ? 1 : 0;
    for (const std::optional<ObjectiveEntry> &secondary : secondaries) {
      if (secondary.has_value()) {
        ++count;
      }
    }
    return count;
  }

  /// \brief How many held objectives are **eligible** (status \c
  /// kActive — D9: eligibility is a status filter only; there is no
  /// separate eligibility machinery, and eligibility says nothing about
  /// *validity* — an eligible objective can have a dead target until
  /// the sweep ends it).
  std::size_t eligibleCount() const noexcept {
    std::size_t count = (primary.has_value() &&
                         primary->instance.status == ObjectiveStatus::kActive)
                            ? 1
                            : 0;
    for (const std::optional<ObjectiveEntry> &secondary : secondaries) {
      if (secondary.has_value() &&
          secondary->instance.status == ObjectiveStatus::kActive) {
        ++count;
      }
    }
    return count;
  }
};

static_assert(std::is_aggregate_v<ObjectiveSet>,
              "ObjectiveSet must be a pure aggregate: slots are data, "
              "placed by the manager's rules — no constructor, and the "
              "only member functions are pure slot queries "
              "(heldCount/eligibleCount), not stored behaviour");

// ---------------------------------------------------------------------------
// Result enums (closed, success-first — the OrderResult/PathResult/
// ObjectiveStartResult pattern; every rejection class names a fixed
// check-order step, so the same bad input always reports the same value)
// ---------------------------------------------------------------------------

/// \brief The outcome of \c ObjectiveManager::insertObjective.
///
/// The rejection classes mirror the insertion check order (D5): owner →
/// capacity → priority → issuance → creation. \c kSlotsFull is checked
/// before issuance (a full-set rejection consumes no id); \c kIdExhausted
/// keeps the sentinel unallocatable for every input (practically
/// unreachable); \c kTargetKindMismatch/\c kTargetInvalid pass through
/// from \c startObjective (the issued id is consumed — a documented
/// gap).
enum class ObjectiveInsertResult {
  kInserted,            ///< Instance created and placed; event published.
  kInvalidOwner,        ///< owner does not resolve to a live agent
                        ///< (SIM-042: character or threat — findAgent).
  kSlotsFull,           ///< All three slots occupied (no implicit eviction).
  kInvalidPriority,     ///< priority is not finite (D3's total order).
  kIdExhausted,         ///< The issuance counter reached the sentinel.
  kTargetKindMismatch,  ///< target's alternative is not the type's payload.
  kTargetInvalid,       ///< target fails its kind's validity rules.
};

/// \brief The outcome of \c ObjectiveManager::replaceObjective.
///
/// Mirrors the replacement check order (D6): displaced → priority →
/// issuance → creation. Deliberately carries **no \c kInvalidOwner**:
/// under the dead-owner filtering a displaced that resolves always has
/// a live owner (a dead owner's holding is invisible →
/// \c kUnknownObjective), so there is no separate dead-owner rejection.
enum class ObjectiveReplaceResult {
  kReplaced,            ///< New instance created; displaced abandoned
                        ///< (kSuperseded) and swapped out.
  kUnknownObjective,    ///< displaced is not held (incl. a dead owner's:
                        ///< invisible — nothing changed).
  kInvalidPriority,     ///< priority is not finite.
  kIdExhausted,         ///< The issuance counter reached the sentinel.
  kTargetKindMismatch,  ///< target's alternative is not the type's payload.
  kTargetInvalid,       ///< target fails its kind's validity rules.
};

/// \brief The outcome of the suspension and terminal wrappers.
///
/// \c kApplied maps from the instance layer's \c kApplied; \c
/// kWrongStatus passes the delegate's guard through (and the holding
/// stays — a rejected transition ends nothing, erases nothing); \c
/// kUnknownObjective is the locate miss (not held, or a dead owner's
/// holding: invisible). Deliberately carries **no
/// \c kInvalidInstance**: the holding invariant guarantees a valid id
/// for every stored instance, so the instance layer's \c
/// kInvalidInstance cannot occur — the wrapper's mapping stays total
/// without a value for an unreachable case.
enum class ObjectiveHoldResult {
  kApplied,          ///< Status changed (or, for terminals, the holding
                     ///< ended and was erased); event published.
  kWrongStatus,      ///< The transition is not defined from the current
                     ///< status; the holding stays.
  kUnknownObjective, ///< The id is not held (incl. a dead owner's:
                     ///< invisible). Nothing changed.
};

// ---------------------------------------------------------------------------
// The manager
// ---------------------------------------------------------------------------

/// \brief Per-agent objective holdings: storage, id issuance, and rules.
///
/// Held by value inside \c WorldState (one owner per state category);
/// reached through \c WorldState::objectives(). Non-copyable and
/// non-movable (the \c WorldState/\c EntityRegistry precedent — all
/// four special members deleted, not left implicit): a copied manager
/// would duplicate the issuance counter, and two authorities issuing
/// from one counter family is exactly the identity confusion the typed-id
/// design exists to prevent. Default construction yields the empty
/// state.
///
/// \par Method names mirror the lifecycle
/// \c suspendObjective, \c resumeObjective, \c completeObjective and
/// \c abandonObjective coexist with the instance-layer free functions
/// of the same name by signature and call syntax: every real call site
/// is a member call (\c mgr.suspendObjective(world, id)), never an
/// unqualified free call. The pairing: **a manager wrapper = find +
/// delegate + (erase + cascade)** — the manager adds storage, id
/// issuance, slot standing and the cascade; the instance layer owns the
/// transition, its guard and its event.
class ObjectiveManager {
public:
  /// \brief Default construction: the empty state, counter at 1.
  ///
  /// Explicitly defaulted — deleting the copy/move operations below
  /// suppresses the implicit default constructor, and the manager is
  /// held by value inside \c WorldState (which default-constructs its
  /// members).
  ObjectiveManager() = default;

  ObjectiveManager(const ObjectiveManager &) = delete;
  ObjectiveManager &operator=(const ObjectiveManager &) = delete;
  ObjectiveManager(ObjectiveManager &&) = delete;
  ObjectiveManager &operator=(ObjectiveManager &&) = delete;

  /// \brief Insert a new objective for \c owner — the insertion rule.
  ///
  /// Fixed check order (D5; first failure wins; nothing is issued,
  /// placed or published before the checks pass):
  /// 1. **Owner** — \c findAgent resolves a live **agent** (SIM-042:
  ///    the check widened from characters to agents — the kind-agnostic
  ///    resolver), else \c kInvalidOwner (a doomed insert consumes no id
  ///    and touches no state; the \c interpretOrder precedent).
  /// 2. **Capacity** — all three slots occupied → \c kSlotsFull, checked
  ///    before issuance (a full-set rejection consumes no id; the next
  ///    successful insert takes the id the rejected one *would* have).
  ///    Insertion into a full set is a rejection, never an implicit
  ///    eviction — replacement is a separate rule the caller chooses.
  /// 3. **Priority** — non-finite → \c kInvalidPriority (D3).
  /// 4. **Issuance** — mint from the per-world counter (D4); exhaustion
  ///    → \c kIdExhausted.
  /// 5. **Creation** — \c startObjective (the only creation path); its
  ///    rejections pass through (\c kTargetKindMismatch, \c
  ///    kTargetInvalid). On failure \c out is untouched, nothing is
  ///    published, and the issued id is consumed (a documented gap).
  /// 6. **Placement** — primary if empty, else the first empty secondary
  ///    (step 2 guarantees one exists); the entry is stored with the
  ///    given priority and \c slot set to where it landed; \c out
  ///    receives the issued id. \c ObjectiveStarted was already
  ///    published by \c startObjective — the manager adds no event.
  ///
  /// \param world the world state (owner validation, creation's
  ///   semantics check, event publication)
  /// \param owner whose agent holds the objective
  /// \param definition the goal's type and seeds (held by value; the
  ///   manager never reads \c priorityDefault)
  /// \param target the concrete target (the variant)
  /// \param source kPlayer / kInternal (SIM-017 D1, recorded on the
  ///   instance)
  /// \param priority explicit committed importance (required — no silent
  ///   default; must be finite)
  /// \param out receives the issued \c ObjectiveId on \c kInserted;
  ///   untouched on every rejection
  ObjectiveInsertResult insertObjective(WorldState &world, AgentId owner,
                                        const ObjectiveDefinition &definition,
                                        const ObjectiveTarget &target,
                                        ObjectiveSource source, float priority,
                                        ObjectiveId &out);

  /// \brief Replace one of an agent's holdings — the replacement rule.
  ///
  /// One agent supersedes one of its holdings: the new objective always
  /// belongs to the displaced entry's **owner** (replacement is the
  /// agent changing its mind, not a transfer between agents).
  /// **Make-before-break** (D6): the new instance is created, validated
  /// and published (\c ObjectiveStarted) *before* the displaced is
  /// ended — every failure mode (unknown id incl. a dead owner's
  /// invisible holding, bad priority, kind mismatch, invalid target,
  /// exhaustion) occurs while the displaced and every other holding are
  /// still exactly as they were, so AC3 ("replacing one objective does
  /// not corrupt unrelated objectives") is unreachable by construction,
  /// not tested into existence. On success the displaced is abandoned
  /// with \c ObjectiveAbandonReason::kSuperseded (the value SIM-018's
  /// D7 reserved) and the new entry takes the displaced's slot — then
  /// the cascade postcondition applies: if the primary slot was empty
  /// (the sanctioned all-suspended state), the new active entry is
  /// promoted into it. Event order is deterministic: \c ObjectiveStarted
  /// (new) then \c ObjectiveAbandoned{displaced, kSuperseded} (old) —
  /// the successor exists before the predecessor formally ends.
  ///
  /// Check order: displaced (locate, else \c kUnknownObjective — no
  /// slots check: the displaced slot is about to be vacated) → priority
  /// (finite) → issuance → creation. A failed replacement changes
  /// **nothing**; \c out is untouched on every rejection.
  ///
  /// \param world the world state
  /// \param displaced the held objective being superseded
  /// \param definition the new goal's type and seeds
  /// \param target the new concrete target
  /// \param source the new objective's source
  /// \param priority the new objective's explicit priority (finite)
  /// \param out receives the new \c ObjectiveId on \c kReplaced;
  ///   untouched on every rejection
  ObjectiveReplaceResult replaceObjective(WorldState &world,
                                          ObjectiveId displaced,
                                          const ObjectiveDefinition &definition,
                                          const ObjectiveTarget &target,
                                          ObjectiveSource source,
                                          float priority, ObjectiveId &out);

  /// \brief Suspend a held objective — the suspension rule.
  ///
  /// Locate + delegate to the instance layer (\c kActive → \c
  /// kSuspended, \c ObjectiveSuspended published there). The slot keeps
  /// its occupant (priority included — capacity is three *held*
  /// intentions, and a suspended objective is still that agent's
  /// intention; freeing its slot would orphan it), and a suspended
  /// objective is **not eligible** (D9). Suspending the primary triggers
  /// **no** cascade: suspension is "set aside", not "gone" — promoting a
  /// secondary here would make an interruption cycle an implicit
  /// decision (SIM-018's AC2 fear reads here too: never a hidden
  /// *promotion* path either). Suspension never re-checks target
  /// validity (SIM-018 D4).
  ///
  /// \param world the world state (the delegate publishes the event)
  /// \param id the held objective (a dead owner's holding is invisible →
  ///   \c kUnknownObjective)
  ObjectiveHoldResult suspendObjective(WorldState &world, ObjectiveId id);

  /// \brief Resume a held objective — \c kSuspended → \c kActive.
  ///
  /// The mirror of \c suspendObjective (progress is **not** reset — the
  /// instance layer's contract, inherited); it never re-checks target
  /// validity (the holder composes \c checkObjectiveValidity →
  /// \c abandonObjective around its own resume policy). Resume is **not**
  /// cascade-free: resuming while the primary slot is empty (the
  /// sanctioned all-suspended state) activates an eligible holding with
  /// nothing committed, so resume runs the auto-promotion cascade as a
  /// postcondition — under the maintained invariant the resumed entry
  /// is the only eligible holding when the cascade fires, so it promotes
  /// itself, but the rule is stated as the same cascade so it stays
  /// total. The interruption cycle (suspend-all → primary ends →
  /// resume-all) lands on a consistent set.
  ///
  /// \param world the world state
  /// \param id the held objective
  ObjectiveHoldResult resumeObjective(WorldState &world, ObjectiveId id);

  /// \brief Complete a held objective — the terminal wrapper.
  ///
  /// Locate + delegate (\c kActive → \c kCompleted, \c
  /// ObjectiveCompleted published there — completion is defined **only**
  /// from \c kActive: a suspended objective is not being pursued). On
  /// \c kApplied the holding is **erased** (a rejected transition ends
  /// nothing and erases nothing — completing a suspended holding is
  /// \c kWrongStatus and the holding stays), the agent's map entry is
  /// erased if that was the last holding (erase-on-empty), and the
  /// cascade postcondition runs. The manager publishes nothing itself.
  ///
  /// \param world the world state
  /// \param id the held objective
  ObjectiveHoldResult completeObjective(WorldState &world, ObjectiveId id);

  /// \brief Abandon a held objective — the terminal wrapper.
  ///
  /// As \c completeObjective, but the delegate is \c abandonObjective
  /// (defined from **both** non-terminals — a suspended holding can be
  /// abandoned) with the caller's \c reason, published on the
  /// \c ObjectiveAbandoned event. Erase + erase-on-empty + cascade on
  /// \c kApplied, exactly as the complete wrapper.
  ///
  /// \param world the world state
  /// \param id the held objective
  /// \param reason why it was abandoned (rides the event; stored nowhere
  ///   else — a terminal instance is typically removed by its holder,
  ///   which here is this wrapper)
  ObjectiveHoldResult abandonObjective(WorldState &world, ObjectiveId id,
                                       ObjectiveAbandonReason reason);

  // -----------------------------------------------------------------------
  // Promotion (SIM-023): the slot movement — SIM-019's deferred
  // promote/demote question, decided. SIM-023 is its first consumer
  // (the header's scope-boundaries note): the selector's held-
  // challenger commit path (kPromoteHeld) calls this — a slot move
  // without abandoning.
  // -----------------------------------------------------------------------

  /// \brief Promote a held objective to the primary slot — fill or swap.
  ///
  /// Check order (the fixed-order discipline): locate → status. Locate
  /// inherits the dead-owner filtering (a dead owner's holding is
  /// invisible → \c kUnknownObjective, as every id-addressed operation).
  /// Status: **\c kActive only** → \c kWrongStatus otherwise — a
  /// suspended entry is not eligible (D9), and promoting it would commit
  /// a goal the agent is not pursuing (the selector never offers one —
  /// the set holds eligible entries only; the guard is the API's
  /// fail-closed net for direct callers).
  ///
  /// Already primary → \c kApplied, **no-op** (the transition "become
  /// primary" from primary is satisfied; idempotent, and the state is
  /// not a status error). Otherwise **fill or swap**: if the primary
  /// slot is empty, the entry moves into it (its vacated secondary slot
  /// stays empty — the cascade's no-shuffling rule, unchanged); if the
  /// primary slot is occupied — by an eligible secondary or by a
  /// **suspended occupant** (the live case) — the two entries exchange
  /// positions: the winner takes the primary slot, the occupant takes
  /// the winner's old slot, both \c slot fields update, and **every
  /// other field of both entries survives** (id, owner, status,
  /// progress, priority, definition, target, startedAt, source). The
  /// occupant is not ended, suspended further or re-ordered: promotion
  /// demotes nothing that abandonment would, and the swap is the
  /// demote-free shape SIM-019's reservation anticipated.
  ///
  /// Publishes **no event** (the slot-movement policy: promotion is
  /// queryable state change, like insertion placement and
  /// auto-promotion — SIM-023's decision record is the \c
  /// ObjectiveSelected event, published by the commit composition above
  /// the manager, not here). The cascade never fires: the primary slot
  /// is filled or exchanged, never emptied, so \c runCascade's
  /// antecedent is unreachable and the invariant "a set with eligible
  /// holdings and an empty primary slot does not exist" is preserved.
  /// No demote method exists (the first-consumer rule — the swap is the
  /// only shape SIM-023's decisions need).
  ///
  /// \param world the world state — read for the owner-liveness filter
  ///   (D12), nothing else
  /// \param id the held objective to promote (a dead owner's holding is
  ///   invisible → \c kUnknownObjective)
  ObjectiveHoldResult promoteObjective(WorldState &world, ObjectiveId id);

  /// \brief Reclaim an agent's holdings — abandonment with \c
  /// kExplicit, then erase the agent's entry.
  ///
  /// Abandons every held objective of \c owner in slot order (primary,
  /// secondary[0], secondary[1] — deterministic), publishing one \c
  /// ObjectiveAbandoned{objective, owner, kExplicit} per held objective
  /// (the record channel stays total), then erases the agent's map
  /// entry. It deliberately does **not** validate owner liveness —
  /// reclaiming a *dead* agent's entry is its primary job (the editor's
  /// \c SimSession::removeAgent already destroys characters inside a
  /// live session; when the editor exposes objectives, removal must
  /// purge). It delegates to the instance-layer \c abandonObjective
  /// **directly, not through the manager's own wrappers**: a
  /// wrapper-driven cascade would promote a secondary into the
  /// emptying primary slot mid-purge (breaking the documented slot
  /// order), and for a dead owner the wrappers could not find the
  /// holdings at all (the dead-owner filtering). \c kExplicit rather
  /// than a dedicated death reason: vocabulary stays minimal until a
  /// real death consumer arrives (the append-only rule). Unknown owner
  /// → no-op (zero events).
  ///
  /// \param world the world state (each ending is published through the
  ///   instance layer; the manager holds no world reference)
  /// \param owner whose holdings to reclaim (live or dead; any agent kind
  ///   — SIM-042)
  void purgeAgent(WorldState &world, AgentId owner);

  // -----------------------------------------------------------------------
  // Queries (D9): current = findSet/find; eligible = held ∧ kActive
  // (ObjectiveSet::eligibleCount; per-entry eligibility is the public
  // status field — the rule is one comparison, and a named predicate
  // would hide it).
  //
  // The one world read is the **owner-liveness filter** (D12: dead =
  // invisible) — a boundary check in the findCharacter/findAgent safety
  // posture, not a validity sweep: queries never consult target
  // validity (an objective can be eligible and invalid; the sweep,
  // SIM-021, ends it through the wrappers), never mutate, never publish.
  // -----------------------------------------------------------------------

  /// \brief The agent's whole holding (primary + secondaries).
  ///
  /// Null iff the agent is unknown, **dead** (the dead-owner filtering)
  /// or **holds nothing** (erase-on-empty makes "holds nothing" and "no
  /// entry" the same fact — a set exists in storage only while it holds
  /// something).
  ///
  /// \param world The world state — read for the owner-liveness filter
  /// (D12), nothing else.
  /// \param owner The agent whose holding to return.
  const ObjectiveSet *findSet(const WorldState &world,
                              AgentId owner) const noexcept;

  /// \brief One held objective by id — const form.
  ///
  /// A scan over the sets (O(agents × 3)): the manager does not
  /// maintain an id→owner index — at M2 scale a scan is honest, and an
  /// index would be a second source of truth to keep consistent. Dead-
  /// owner holdings are invisible (null, consistent with \c findSet).
  /// Pointer stability: the returned pointer remains valid until that
  /// holding is erased, or the agent's entry is erased (erase-on-empty
  /// makes the second follow the first for the last holding).
  ///
  /// \param world The world state — read for the owner-liveness filter
  /// (D12), nothing else.
  /// \param id The held objective to locate.
  const ObjectiveEntry *find(const WorldState &world,
                             ObjectiveId id) const noexcept;

  /// \brief One held objective by id — mutable form.
  ///
  /// The same scan, handing out storage for **consumer-owned writes**:
  /// sanctioned for writes to consumer-owned fields on the stored
  /// instance (SIM-027's \c progress writes — SIM-018 D8: a plain
  /// field, no mutator; the manager adds none). Writes to \c id,
  /// \c owner, \c status, \c slot or \c priority through it, or running
  /// an instance-layer transition directly on a stored instance, are
  /// **out of contract**: they bypass the manager's rules and void its
  /// invariants (SIM-068 records that assumption). The boundary is a
  /// documented contract, not an enforced one.
  ///
  /// \param world The world state — read for the owner-liveness filter
  /// (D12), nothing else.
  /// \param id The held objective to locate.
  ObjectiveEntry *find(const WorldState &world, ObjectiveId id) noexcept;

private:
  /// \brief Internal: where a held objective lives.
  ///
  /// \c slot null means "not found" (or invisible — a dead owner's
  /// holding). The set/slot/owner triple is what the mutators need:
  /// the instance reference for delegation, the slot for erase/assign,
  /// the set for the cascade, the owner for erase-on-empty and
  /// replacement's scope rule.
  struct HoldingRef {
    ObjectiveSet *set = nullptr;
    std::optional<ObjectiveEntry> *slot = nullptr;
    AgentId owner{};
  };

  /// \brief Locate a held objective by id, skipping dead owners' sets
  /// (the dead-owner filtering every id-addressed operation inherits).
  HoldingRef locateHolding(const WorldState &world, ObjectiveId id) noexcept;

  /// \brief The auto-promotion cascade — a postcondition, not a trigger
  /// list (§3.9b): if the primary slot is empty and an eligible holding
  /// exists, promote the best eligible secondary (highest priority;
  /// ties → lowest \c ObjectiveId — a total order over finite-guarded
  /// priorities × unique ids). The winner keeps every field (priority
  /// included) and moves to the primary slot (\c slot updated); its
  /// vacated secondary slot stays empty (no index shuffling — positions
  /// are stable facts). Publishes **no event** (slot standing is
  /// queryable state; the ending that triggered it is already recorded).
  /// If no secondary is eligible, the primary stays empty — an
  /// all-suspended set does not violate the invariant.
  void runCascade(ObjectiveSet &set) noexcept;

  /// \brief Erase a located holding: the slot, then the agent's map
  /// entry if that was the last holding (erase-on-empty), else the
  /// cascade postcondition.
  void eraseHolding(HoldingRef ref) noexcept;

  std::map<AgentId, ObjectiveSet>
      sets_; ///< Per-agent holdings, keyed by owner token (ordered —
             ///< any future iteration is deterministic by token).
  std::uint64_t nextId_ = 1; ///< The issuance counter (D4): starts at 1,
                             ///< never issues the invalid sentinel.
};

} // namespace barricade