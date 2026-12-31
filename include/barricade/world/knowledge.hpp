#pragma once

/// \file
/// \brief Character knowledge base: what agents believe they have observed
/// (SIM-014).
///
/// \par What this is
/// The knowledge system's public surface: the \c KnowledgeBase component
/// (one per agent, attached at spawn), the \c KnownEntity fact-belief
/// record, the \c KnowledgeFact policy enum with its per-kind staleness
/// window table, the install/prune entry points (\c installKnowledge, \c
/// updateKnowledge) and the read-side queries. Knowledge is the simulation's
/// belief layer: perception publishes \c ObservationMade events (SIM-013),
/// and this is the first durable consumer — the subscriber that converts
/// what an agent's senses admitted into what the agent *knows*.
///
/// \par Belief versus truth
/// A \c KnowledgeBase is per-agent and never authoritative: it stores
/// snapshots of observations, not the world. Nothing here reads
/// \c AgentState or any other authoritative state to answer a belief
/// question, and no belief operation ever writes world state — the two
/// layers meet only at the observation record, which is a snapshot, never
/// a live reference (perception.hpp). "Where is B?" has two answers —
/// \c findAgent for the truth, \c findKnownEntity for what a given agent
/// believes — and no code path mixes the two questions.
///
/// \par The update path
/// \c installKnowledge subscribes one handler to the world's bus (call it
/// once per world, before the first resolve). Each delivered \c
/// ObservationMade appends to the observer's log and upserts the observed
/// entity's slot in the observer's own \c KnowledgeBase — whole-record,
/// last-wins, guarded against older records (the bus delivers in
/// publication order and simulation time never runs backwards, so the
/// guard is a fail-safe against seam-injected records, not a routine
/// case). Agents never subscribe individually: the bus has no unsubscribe
/// API, delivery is by type, and one routing handler keeps the
/// non-omniscience boundary structural — events become belief through
/// exactly one code path, and only into the component the record names.
///
/// Records are treated as data, never content-filtered (the R4
/// payload-only posture): a record naming its own observer as observed —
/// which the perception rules never produce — creates a self-belief slot,
/// and the \c observed token is validated only as a map key, never against
/// the registry: a record naming a dead or never-existed entity creates a
/// slot keyed by that token. The guarantee that entries exist only for
/// observed entities holds through the pipeline (perception never names
/// destroyed or invalid targets), and such slots self-heal — staleness
/// prunes them after one window. A future ticket hardening the seam may
/// add target validation.
///
/// \par Staleness: derived, never stored
/// Every fact-belief carries one timestamp — the instant the snapshot was
/// true. A fact is stale when the age exceeds that fact kind's staleness
/// window (\c kFactStaleDurations, every kind defaulting to \c
/// kKnowledgeStaleDuration): staleness is computed at query and prune time
/// from \c (lastObserved, window, now) and never written back. Windows are
/// per fact *kind* policy, not per record: \c Observation carries no TTL
/// (staleness is a relationship between a record and now, not a property
/// of it), and per-fact windows over the one shared timestamp give custom
/// ageing without ever tearing a snapshot — the facts in an entry were
/// jointly true at one instant. \c updateKnowledge prunes entries whose
/// every fact is stale; partial staleness (position aged, room fresh) is a
/// legitimate state consumers may act on.
///
/// \par Determinism
/// Handler execution follows publication order; the prune task walks
/// holders in ascending token order (the SIM-012 rule — explicit sort,
/// never entt's create/destroy-dependent iteration); \c std::map/\c std::set
/// iterate in id order; no randomness is consumed. The same world setup and
/// the same operation sequence yield bit-identical knowledge state.
///
/// \par Behaviour
/// State types are inert data. All entry points are free functions taking
/// \c WorldState& (the SIM-003 access contract); \c updateKnowledge is an
/// ordinary \c SimTask the caller registers with the \c Scheduler — its
/// ordering beside perception and movement is SIM-016's. The handler
/// publishes nothing. Queries are fail-safe: invalid, stale, foreign or
/// garbage tokens answer null/false, never throwing.
///
/// \par Scope boundaries
/// M1: last-wins belief (no revision beyond the newest observation), one
/// belief slot per entity (two fact kinds: position, room), no cross-agent
/// knowledge sharing or merging (SIM-047), constant confidence until
/// SIM-030 gives it graded semantics, \c knownRooms cumulative and never
/// aged, observation log unbounded. See docs/systems/knowledge.md and
/// docs/proposals/sim-014-character-knowledge.md.
///
/// \par SIM-041 (threat knowledge)
/// The component, the handler and the staleness policy above are
/// agent-level and kind-agnostic; SIM-041 builds on them, not beside them
/// (SIM-014 §5.1's ruling): threats' \c KnowledgeBase rides the same
/// spawn attach and the same one handler, and the ticket's new surface is
/// read-side only — \c recentHearings, the heard-disturbance query over
/// the log (no new storage, no new container, no per-definition memory
/// policy; decisions D1–D6 of
/// docs/proposals/sim-041-threat-knowledge.md).

#include "barricade/core/ids.hpp"
#include "barricade/core/time.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/perception.hpp"

#include <cstddef>
#include <map>
#include <set>
#include <vector>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

/// \brief The default staleness window: how long a fact stays fresh.
///
/// A placeholder for M1 (proposal D2): long enough that same-step
/// re-observations and short harness runs never age by accident, short
/// enough that staleness is observable within a few steps of movement. A
/// named constant — the seam SIM-030 attributes replace. SIM-036 shipped
/// the other two seams (\c kPerceptionRange, \c kDefaultMovementSpeed) as
/// neutral anchors of attribute-scaled functions but **deferred this one**
/// (SIM-036 proposal D10): a fact's staleness window is memory retention —
/// downstream of detection — and the ticket's awareness domain is
/// "perception and detection calculations". Awareness → per-agent windows
/// stays a future ruling; this note records the deferral so the reservation
/// does not rot silently. Every fact kind in \c kFactStaleDurations
/// defaults to it.
inline constexpr SimDuration kKnowledgeStaleDuration{30};

// ---------------------------------------------------------------------------
// The fact policy enum
// ---------------------------------------------------------------------------

/// \brief A kind of fact an agent holds about another entity.
///
/// Closed enum, appended to only — the \c ObservationKind pattern. The
/// enum is a **policy key**: what to look a staleness window up by. It is
/// deliberately not a storage key — facts live in typed \c KnownEntity
/// fields, so the key→type link is structural, not a convention.
enum class KnowledgeFact {
  kPosition, ///< The last-known position.
  kRoom,     ///< The last-known room.
  kCount,    ///< Sentinel: never a real fact; keeps the completeness
             ///< static_asserts below compile-checked.
};

/// \brief Every fact kind, in enum declaration order.
inline constexpr KnowledgeFact kAllKnowledgeFacts[] = {
    KnowledgeFact::kPosition, KnowledgeFact::kRoom};

/// \brief The staleness window per fact kind, indexed by enum value.
///
/// The "custom per fact" seam (proposal R5): customising a fact's window
/// is a one-entry change here. M1: every kind defaults to \c
/// kKnowledgeStaleDuration.
inline constexpr SimDuration kFactStaleDurations[] = {
    kKnowledgeStaleDuration, // kPosition
    kKnowledgeStaleDuration  // kRoom
};

static_assert(
    std::size(kAllKnowledgeFacts) ==
        static_cast<std::size_t>(KnowledgeFact::kCount),
    "every KnowledgeFact must appear in kAllKnowledgeFacts, in enum "
    "declaration order");

static_assert(
    std::size(kFactStaleDurations) ==
        static_cast<std::size_t>(KnowledgeFact::kCount),
    "every KnowledgeFact must have a staleness window in "
    "kFactStaleDurations");

// ---------------------------------------------------------------------------
// The records
// ---------------------------------------------------------------------------

/// \brief One fact-belief about one entity: the latest snapshot observation
/// of it.
///
/// Inert data, overwritten as a whole record — the belief slot in a
/// \c KnowledgeBase. The fields mirror the \c Observation that produced
/// the current belief (position, room, time, confidence); \c lastObserved
/// is the single timestamp every staleness window is measured from.
struct KnownEntity {
  Vec2 lastKnownPosition;   ///< World-space position from the observation.
  RoomId lastKnownRoom;     ///< The room the observation placed them in.
  SimTimePoint lastObserved; ///< The observation's time: the snapshot instant.
  float confidence = kDefaultObservationConfidence; ///< From the latest observation (1.0f in M1).
  EntityId source{}; ///< Who the belief came from (SIM-047): copied from
                     ///< the record's \c Observation::source — the sender
                     ///< for message-derived beliefs, the observer for
                     ///< perception-derived ones. The invalid default marks
                     ///< an unstamped hand-built record; provenance is
                     ///< informational, never a gate (SIM-047 D5: trust
                     ///< shapes who speaks, not how much is believed).
};

/// \brief One agent's knowledge: an entt component attached at spawn,
/// always present, never detached (the \c Senses / \c MovementState
/// precedent).
///
/// Three containers, three jobs: \c known is the **belief index** — one
/// slot per observed entity, ordered by \c EntityId for deterministic
/// iteration; \c observations is the **channel history** — every \c
/// Observation delivered to this component, in delivery order, append-only
/// and never pruned (the evidence behind any belief; SIM-065 replay wants
/// exactly this by-value record); \c knownRooms is the cumulative record
/// of rooms ever observed through (M1: no window, never pruned — it is not
/// a per-entity belief).
struct KnowledgeBase {
  std::map<EntityId, KnownEntity> known;     ///< Belief index, one slot per entity.
  std::vector<Observation> observations;     ///< Append-only channel history.
  std::set<RoomId> knownRooms;               ///< Rooms ever observed.
};

// ---------------------------------------------------------------------------
// Install and the systems
// ---------------------------------------------------------------------------

/// \brief Install the knowledge subscriber on the world's bus.
///
/// Call **once per world, before the first resolve** (the bus has no
/// unsubscribe API — event_bus.hpp). Subscribes the \c ObservationMade
/// handler that converts deliveries into belief (and, per proposal D1,
/// the \c EntityDestroyed handler that drops entries for destroyed
/// entities — a registry-integrity measure, not perception). Without the
/// install, \c ObservationMade events resolve to nobody and evaporate: the
/// bus keeps no history.
///
/// Double-install is wasteful, not wrong: the belief upsert is idempotent,
/// so the only degradation is duplicate entries in the log (the log
/// records what the channel delivered; delivered twice is recorded twice).
void installKnowledge(WorldState &world);

/// \brief The per-turn belief-installation system: deliver this turn's
/// \c ObservationMade events so \c installKnowledge's handler turns them
/// into belief **before** generation and the decision loop read them.
///
/// A \c SimTask (\c void(WorldState&)) registered between perception and
/// the knowledge prune (SIM-016's canonical order). It resolves **only**
/// \c ObservationMade (event_bus.hpp's \c resolveType): the other event
/// classes — the action executor's stamps, the decision loop's discards —
/// stay queued for phase 5, so their delivery timing is unchanged. Belief
/// still exists only after every perception run of the turn has finished
/// (perception publishes, then this resolves), so beliefs still cannot feed
/// perception within a turn (the fairness argument, point 3). The former
/// one-turn belief lag is gone: generation and the decision loop now act on
/// the turn's own perceptions.
///
/// Fail-safe and idempotent: resolving an empty queue is a no-op, and a
/// duplicate delivery is absorbed by the belief upsert's monotonicity guard.
void resolveObservations(WorldState &world);

/// \brief The per-step knowledge system: prune fully-stale belief entries.
///
/// A \c SimTask (\c void(WorldState&)) the caller registers with the
/// \c Scheduler; its ordering beside perception and movement is SIM-016's.
/// Per run, every entity with a \c KnowledgeBase is processed in ascending
/// token order (the SIM-012 determinism rule) and every entry whose facts
/// are **all** stale (\c entryIsStale against \c world.now()) is erased.
/// An entry with one fresh fact is still useful knowledge and stays. The
/// log and \c knownRooms are never touched; no authoritative state is
/// written. Query-time staleness (\c factIsStale) is the passive half of
/// the same policy; this is the active half.
void updateKnowledge(WorldState &world);

// ---------------------------------------------------------------------------
// Queries (fail-safe; belief only, never authoritative state)
// ---------------------------------------------------------------------------

/// \brief The observer's \c KnowledgeBase, or \c nullptr.
///
/// Null for invalid, stale, foreign or garbage tokens (the \c findSenses
/// fail-safe posture — never throws, never UB) and for live entities
/// without the component. After \c destroy the component is gone and this
/// answers null; no dangling.
const KnowledgeBase *findKnowledge(const WorldState &world,
                                   EntityId observer) noexcept;

/// \brief What \c observer believes about \c target, or \c nullptr.
///
/// Null when the observer is unknown/component-less, or holds no belief
/// about \c target — including a target it never observed (characters do
/// not automatically know about undetected entities). The answer is a
/// snapshot: it says where the belief holds the entity *was*, never where
/// the entity is (that is \c findAgent's question, in another component).
const KnownEntity *findKnownEntity(const WorldState &world, EntityId observer,
                                   EntityId target) noexcept;

/// \brief True iff \c observer has ever observed through \c room.
///
/// Cumulative and never aged in M1: rooms the agent has seen something in,
/// not a belief about the room's current state. False for unknown or
/// component-less observers.
bool knowsRoom(const WorldState &world, EntityId observer, RoomId room) noexcept;

/// \brief The observer's hearing observations within the window — the
/// heard-disturbance surface (SIM-041 D2).
///
/// The append-only log already records every \c ObservationMade delivery;
/// this is the query that surfaces the hearing half of it: every record
/// whose \c reason is \c kHearing and whose age (\c now - \c obs.time) is
/// at most \c window, in delivery order, copied by value (the log is
/// append-only, but \c push_back can reallocate its storage — pointers
/// into it would dangle after the next delivery; \c Observation is a
/// small value type, so copies are the safe shape). The window defaults
/// to \c kKnowledgeStaleDuration: a disturbance's retention rides the same
/// default policy as every entity fact (SIM-041 D3 — a dedicated window
/// is SIM-048's ruling if the acoustic model needs one).
///
/// Freshness is the complement of the staleness rule: stale is strictly
/// \emph{past} the window, so an age exactly equal to the window is still
/// recent; a future-dated record (negative age) is returned — the
/// fail-safe direction staleness already takes, belief held longer, never
/// dropped early. No content filtering (the R4 posture — records are
/// data; the \c observed token is never validated here), and no kind
/// check on the observer (the component-based shape of every knowledge
/// query — threats are SIM-041's subject, not the query's boundary). The
/// domain term for what these records are — a \emph{disturbance}
/// (CONTEXT.md) — is the docs' vocabulary; the query is named for the
/// records themselves (SIM-041 D2's naming ruling).
///
/// Fail-safe: invalid, stale, foreign or garbage tokens, a destroyed
/// observer, or a component-less observer answer the empty vector (the \c
/// findKnowledge posture — never throws, never UB).
std::vector<Observation> recentHearings(const WorldState &world,
                                        EntityId observer,
                                        SimTimePoint now) noexcept;

/// \brief The explicit-window variant: the test seam.
///
/// Same contract against a caller-supplied window instead of the default
/// (the \c factIsStale pair's pattern — SIM-041 D3's seam for the day a
/// ruling ages heard points differently from seen ones).
std::vector<Observation> recentHearings(const WorldState &world,
                                        EntityId observer,
                                        SimTimePoint now,
                                        SimDuration window) noexcept;

// ---------------------------------------------------------------------------
// Staleness (pure functions of the record and now; never write)
// ---------------------------------------------------------------------------

/// \brief The staleness window for \c fact.
///
/// Reads \c kFactStaleDurations; the \c kCount sentinel answers the
/// default window (fail-closed, the dispatch pattern's posture — never
/// UB).
constexpr SimDuration staleDurationFor(KnowledgeFact fact) noexcept;

/// \brief True iff \c entry's \c fact is older than its window.
///
/// Stale means **strictly past** the window (\c age > window): an age
/// exactly equal to the window is still fresh — deliberately the other way
/// round from the perception range gate (distance == range is detected).
/// A future-dated record (seam-injected \c time past \c now) yields a
/// negative age and stays fresh until \c now catches up — the fail-safe
/// direction: belief is held longer, never dropped early.
bool factIsStale(const KnownEntity &entry, KnowledgeFact fact,
                 SimTimePoint now) noexcept;

/// \brief The explicit-window variant: the test seam.
///
/// Same comparison against a caller-supplied window instead of the table.
/// M1 windows are \c constexpr, so mechanism tests (per-fact ageing with
/// different windows) vary the window here rather than editing constants.
/// \c fact is retained for query-shape consistency; the explicit window
/// takes precedence over whatever the table holds for it.
bool factIsStale(const KnownEntity &entry, KnowledgeFact fact,
                 SimTimePoint now, SimDuration window) noexcept;

/// \brief True iff **every** fact of \c entry is stale — the prune
/// candidate rule (\c updateKnowledge deletes exactly these).
bool entryIsStale(const KnownEntity &entry, SimTimePoint now) noexcept;

// ---------------------------------------------------------------------------
// Inline definitions (constexpr only; the non-constexpr functions below are
// defined in knowledge.cpp — one definition per program)
// ---------------------------------------------------------------------------

constexpr SimDuration staleDurationFor(KnowledgeFact fact) noexcept {
  switch (fact) {
    case KnowledgeFact::kPosition:
    case KnowledgeFact::kRoom:
      return kFactStaleDurations[static_cast<std::size_t>(fact)];
    case KnowledgeFact::kCount:
      break; // Sentinel: never a real fact; fall through to the default.
  }
  return kKnowledgeStaleDuration; // Unreachable for wired facts; fail-safe.
}

} // namespace barricade