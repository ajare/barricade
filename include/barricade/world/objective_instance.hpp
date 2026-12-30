#pragma once

/// \file
/// \brief Objective instances: one agent's live pursual of one goal
/// (SIM-018).
///
/// \par What this is
/// The runtime half of the objective layer. SIM-017 shipped the
/// vocabulary — the reusable \c ObjectiveDefinition and its
/// type↔kind↔payload triangle; this header adds the **instance**: a
/// definition held by value plus the concrete target, a lifecycle
/// status, progress and runtime context, with an explicit, total
/// transition relation, a live-world validity query and the events that
/// make objective state observable. See
/// docs/proposals/sim-018-objective-instances.md and
/// docs/systems/objectives.md.
///
/// \par The lifecycle (the transition table is the spec)
/// \code
/// operation                 from            to            published event
/// startObjective            — (creates)     kActive       ObjectiveStarted
/// suspendObjective          kActive         kSuspended    ObjectiveSuspended
/// resumeObjective           kSuspended      kActive       ObjectiveResumed
/// completeObjective         kActive         kCompleted    ObjectiveCompleted
/// abandonObjective(reason)  kActive,
///                           kSuspended      kAbandoned    ObjectiveAbandoned
/// \endcode
/// Every transition from a terminal status (\c kCompleted, \c kAbandoned)
/// is \c kWrongStatus — terminals absorb. Rejections are caller-side
/// result values; the world never sees a rejected transition (no event).
///
/// \par The creation contract (enforced, not documented)
/// \c startObjective is the **only** way an instance comes into
/// existence: it validates the owner (a live agent — SIM-042 widened the
/// owner domain from characters to agents), the id (not the
/// invalid sentinel), the target kind (the definition's type's required
/// payload — the runtime face of SIM-017's triangle) and the target's
/// semantics against the live world, then populates the instance active
/// and publishes \c ObjectiveStarted. A default-constructed instance is
/// rejected by every transition with \c kInvalidInstance: the id guard
/// comes first, because \c kActive is the status enum's zero value and a
/// garbage instance must never read as active.
///
/// \par Validity: identification, separate from ending
/// \c checkObjectiveValidity is a const query against the **live
/// world** — never knowledge, never cached on the instance: a room must
/// exist in the blueprint, a followed target must resolve as a live
/// **agent** (SIM-017 D4's delegation), geometry must be finite with a
/// positive radius, \c kStay is never invalid. Target **movement never
/// invalidates** — an entity that moved is still the entity the goal is
/// about; where it is now is knowledge (SIM-021's territory), not
/// identity. An invalid objective is ended via the normal
/// \c abandonObjective(\c kTargetInvalid) transition — the holder
/// composes query → abandon; nothing here auto-terminates, so an
/// interruption cycle (suspend → resume) is never a hidden destruction
/// path.
///
/// \par Persistence is carried here; the differential is applied upstream
/// The definition's \c ObjectivePersistence rides along on every
/// instance, read by nobody here. The differential semantics (a
/// \c kTransient objective ending when its plan fails) landed with
/// SIM-026: \c PlanManager::failPlan reads the policy and ends a
/// transient objective through \c ObjectiveAbandonReason::kPlanFailed.
/// What this layer fixes: suspension never ends an objective under
/// either policy, and invalidity ends it under either policy.
///
/// \par Scope boundaries
/// No storage, no id minting, no manager, no per-tick update, no
/// sweeping: the instance exists, transitions and can be inspected —
/// who holds it, mints its id and when they sweep are SIM-019/021's.
/// The include list (\c ids.hpp, \c time.hpp, \c objective.hpp,
/// \c <type_traits>, \c <variant>) is the independence argument made
/// structural: no
/// movement, order, plan or action header is included, so the instance
/// struct cannot hold an action or a plan, and no movement, order or
/// event type is nameable from this header (ticket AC4; \c ActionId
/// alone stays nameable via \c ids.hpp, which defines every id domain
/// in one place — nothing in this layer references it). Events are *taken* by the implementation TU — this
/// header never includes the event catalog; the catalog depends on this
/// header (one way only, acyclic).
///
/// \par Determinism
/// Transitions are pure functions of \c (instance, world): same status
/// in → same status out, same event or same rejection. The start
/// validation order is fixed (owner → id → kind → semantics), so the
/// same invalid input always yields the same result. No randomness, no
/// clock reads except \c startObjective's \c startedAt (the world's own
/// deterministic clock). Instances are plain values: two runs with the
/// same inputs produce bit-identical state.

#include "barricade/core/ids.hpp"
#include "barricade/core/time.hpp"
#include "barricade/world/objective.hpp"

#include <type_traits>
#include <variant>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// Lifecycle status
// ---------------------------------------------------------------------------

/// \brief Where an objective instance stands in its lifecycle.
///
/// Closed enum, appended to only. \c kActive and \c kSuspended are
/// non-terminal; \c kCompleted and \c kAbandoned are terminal and
/// absorb every further transition (\c kWrongStatus). There is
/// deliberately **no invalid status**: invalidity is a *query* result
/// (\c ObjectiveValidity), and an invalid objective is ended through
/// the normal \c abandonObjective(\c kTargetInvalid) path — one
/// terminal abandon path, not two. No \c kCount sentinel: no side
/// table is indexed by this enum, and a sentinel without a table is
/// noise (the \c ObjectiveSource/\c ObjectivePersistence precedent).
enum class ObjectiveStatus {
  kActive,    ///< Pursued: the holder may plan/execute for it.
  kSuspended, ///< Temporarily set aside; preserved intact.
  kCompleted, ///< Terminal: achieved.
  kAbandoned, ///< Terminal: ended without achievement (reason on event).
};

/// \brief The outcome of a guarded lifecycle transition.
///
/// The \c OrderResult/\c PathResult precedent: an explicit closed enum,
/// success-first, carrying the diagnostic the caller needs. A rejection
/// never changes state and never publishes.
enum class ObjectiveTransitionResult {
  kApplied,         ///< Status changed; the transition's event published.
  kWrongStatus,     ///< The transition is not defined from the current status.
  kInvalidInstance, ///< id is the invalid sentinel: not a made instance.
};

/// \brief The outcome of \c startObjective.
///
/// Success-first closed enum. The four rejection classes mirror the
/// validation order's failure modes; the first failing check wins
/// (owner → id → kind → semantics), so the same bad input always
/// reports the same value.
enum class ObjectiveStartResult {
  kStarted,            ///< Instance created, activated; event published.
  kInvalidOwner,       ///< owner does not resolve to a live agent (SIM-042:
                       ///< character or threat — \c findAgent).
  kInvalidId,          ///< id is the invalid sentinel.
  kTargetKindMismatch, ///< target's alternative is not the type's payload.
  kTargetInvalid,      ///< target fails its kind's validity rules.
};

/// \brief Why an objective was abandoned.
///
/// Closed enum, appended to only — SIM-026 landed its reserved append
/// (\c kPlanFailed, SIM-026 D9); SIM-027 may append further *inputs* to
/// the same signal but not a second plan-failure value. \c kSuperseded is
/// SIM-019's replacement rule's value (SIM-018 D7's reservation, kept as
/// promised). The reason rides on the \c ObjectiveAbandoned event and is
/// stored nowhere else: the instance is live state, the event is the
/// record channel, and a terminal instance is typically removed by its
/// holder.
enum class ObjectiveAbandonReason {
  kExplicit,      ///< The holder ended it deliberately (cancellation).
  kTargetInvalid, ///< The validity query failed; the composed end path.
  kSuperseded,    ///< A replacement displaced it (SIM-019's rule).
  kPlanFailed,    ///< Its plan failed under the persistence differential
                  ///< (SIM-026 D9): the objective's definition is
                  ///< \c kTransient, so a failed plan ends it. The plan-
                  ///< layer cause (why the plan failed) rides the
                  ///< \c PlanFailed event, published before this one.
};

// ---------------------------------------------------------------------------
// The instance
// ---------------------------------------------------------------------------

/// \brief One agent's live pursual of one goal.
///
/// A pure aggregate — the SIM-017 structural asserts continued: every
/// field is data, copies are independent, and the whole thing is
/// trivially copyable (holders store instances **by value**; SIM-019).
/// Creation is exclusively via \c startObjective (the file-level
/// creation contract): a default-constructed instance has an invalid
/// id, an invalid owner and a zero-init status that reads as \c
/// kActive — which is exactly why every transition checks the id first.
/// \c progress and \c startedAt carry the only member initialisers
/// (the definition-defaults precedent, inverted: a definition may
/// default, an instance must be *made*).
///
/// \par Tracked runtime context
/// \c owner (whose goal), \c source (from where — SIM-017 D1 recorded
/// on instances at last) and \c startedAt (since when). Deliberately
/// not tracked: suspend/resume history, a validity cache and the
/// abandonment reason — each waits for its first consumer (SIM-019's
/// suspension accounting, SIM-021's sweep, SIM-029's diagnostics).
struct ObjectiveInstance {
  ObjectiveId id;                 ///< Identity, supplied by the holder.
  AgentId owner;                  ///< Whose goal this is — any live agent
                                  ///< (SIM-042: characters and threats).
  ObjectiveDefinition definition; ///< The type, by value (SIM-017 D2).
  ObjectiveTarget target;         ///< The concrete target (the variant).
  ObjectiveStatus status;         ///< Lifecycle position.
  float progress = 0.0f;          ///< [0, 1]; consumer-written, never auto-completing.
  ObjectiveSource source;         ///< kPlayer / kInternal (SIM-017 D1).
  SimTimePoint startedAt{};       ///< When \c startObjective activated it.
};

static_assert(std::is_trivially_copyable_v<ObjectiveInstance>,
              "ObjectiveInstance must be a plain value: holders store it "
              "by value and copies must be independent");

static_assert(std::is_aggregate_v<ObjectiveInstance>,
              "ObjectiveInstance must be a pure aggregate: every field "
              "is data, supplied by startObjective — no constructor, no "
              "behaviour");

// ---------------------------------------------------------------------------
// Creation
// ---------------------------------------------------------------------------

/// \brief Create and activate an objective instance — the only creation path.
///
/// Validation order is fixed and documented (determinism; first failure
/// wins, \c out is untouched, nothing is published):
/// 1. **Owner** — \c findAgent resolves a live **agent** (SIM-042: the
///    owner domain widened from characters to agents — the kind-agnostic
///    resolver whose contract reserved exactly this, so characters and
///    threats validate through one check and future agent kinds need no
///    change; world-object tokens stay rejected — they carry no \c
///    AgentState).
/// 2. **Id** — not the invalid sentinel. The holder mints ids (SIM-019);
///    this function checks, it does not mint.
/// 3. **Kind** — the target variant holds exactly the payload the
///    definition's type requires (the runtime face of SIM-017's
///    type↔kind↔payload triangle: the requirement table and the
///    alternative-order table are the join keys). A \c kCount or garbage
///    type enumerator is not a real type and fails here.
/// 4. **Semantics** — the target passes its kind's live-world validity
///    rules (\c checkObjectiveValidity's table).
///
/// On \c kStarted, atomically: \c out is fully populated (id/owner/
/// source as given, the definition and target copied, \c status = \c
/// kActive, \c progress = 0.0f, \c startedAt = \c world.now()), then
/// \c ObjectiveStarted{objective, owner} is published — after
/// population, so a delivered event always describes a made instance.
///
/// Deliberately **not** checked: duplicate ids (no registry, no
/// storage here — the holder's monotonic issuance makes them impossible,
/// SIM-019), definition field sanity (validation lands with the first
/// consumer that scores them — SIM-022) and owner-objective
/// compatibility (no consumer yet — the manager's insertion rules are
/// type-blind, SIM-019).
ObjectiveStartResult startObjective(WorldState &world, ObjectiveInstance &out,
                                    AgentId owner, ObjectiveId id,
                                    const ObjectiveDefinition &definition,
                                    const ObjectiveTarget &target,
                                    ObjectiveSource source);

// ---------------------------------------------------------------------------
// Transitions
// ---------------------------------------------------------------------------

/// \brief Suspend an active objective: \c kActive → \c kSuspended.
///
/// Mechanical and preserving: every tracked field — definition, target,
/// progress, context — survives intact; a suspended objective is set
/// aside, not diminished. Publishes \c ObjectiveSuspended. Rejected
/// (\c kInvalidInstance / \c kWrongStatus) from any other status, with
/// no state change and no event.
ObjectiveTransitionResult suspendObjective(WorldState &world,
                                           ObjectiveInstance &instance);

/// \brief Resume a suspended objective: \c kSuspended → \c kActive.
///
/// The mirror of \c suspendObjective; progress is **not** reset.
/// Mechanical per the identify/terminate separation: resume does **not**
/// re-check target validity and never auto-terminates an objective
/// whose target died during suspension — the holder composes
/// \c checkObjectiveValidity → \c abandonObjective(\c kTargetInvalid)
/// around its own resume policy. Publishes \c ObjectiveResumed.
ObjectiveTransitionResult resumeObjective(WorldState &world,
                                          ObjectiveInstance &instance);

/// \brief Complete an active objective: \c kActive → \c kCompleted.
///
/// Completion is the outcome of *pursuit*, so it is defined **only**
/// from \c kActive: a suspended objective is not being pursued and has
/// nothing to complete (abandon it instead — abandon is defined from
/// both non-terminals). \c progress reaching 1.0 does not auto-complete
/// anything: *what counts as done* is a planner/executor judgement
/// (SIM-027's), and this transition is its explicit report. Publishes
/// \c ObjectiveCompleted.
ObjectiveTransitionResult completeObjective(WorldState &world,
                                            ObjectiveInstance &instance);

/// \brief Abandon an objective: \c kActive or \c kSuspended → \c
/// \c kAbandoned.
///
/// The general exit — explicit cancellation (\c kExplicit), invalidation
/// via the composed query→abandon path (\c kTargetInvalid), replacement
/// (\c kSuperseded — SIM-019's replacement rule ends the displaced
/// holding this way). The reason rides on the \c ObjectiveAbandoned
/// event and is stored nowhere else. Publishes \c
/// ObjectiveAbandoned{objective, owner, reason}.
ObjectiveTransitionResult abandonObjective(WorldState &world,
                                           ObjectiveInstance &instance,
                                           ObjectiveAbandonReason reason);

// ---------------------------------------------------------------------------
// Validity
// ---------------------------------------------------------------------------

/// \brief The live-world validity verdict for an instance's target.
///
/// Closed enum: one value per invalidity class of the per-kind rule
/// table (see \c checkObjectiveValidity). \c kValid is the only
/// non-invalid value.
enum class ObjectiveValidity {
  kValid,               ///< The target satisfies its kind's rules.
  kEntityDestroyed,     ///< kFollow: the entity no longer resolves as an agent.
  kRoomMissing,         ///< kMoveToLocation: the room is not in the blueprint.
  kMalformedGeometry,   ///< kInvestigate/kAvoidArea: non-finite point/centre,
                        ///< or non-finite / non-positive radius.
};

/// \brief The instance's target validity against the live world.
///
/// A const query: never mutates, never publishes, never caches its
/// verdict on the instance (a cache would be a second source of truth).
/// It reads the **world**, not knowledge: an objective cannot be
/// invalidated by what the agent merely stopped believing — belief
/// staleness is candidate filtering (SIM-021), which consumes this
/// query as its world-side half. The per-kind rules:
///
/// | Type             | Valid iff                                            |
/// |------------------|------------------------------------------------------|
/// | \c kMoveToLocation | the room exists in the blueprint (the durable authority; matches the M1 order path) |
/// | \c kFollow         | \c findAgent resolves the entity as a live **agent** (SIM-017 D4) |
/// | \c kStay           | always                                               |
/// | \c kInvestigate    | the point is finite (both coordinates)               |
/// | \c kAvoidArea      | centre finite ∧ radius finite ∧ radius > 0           |
///
/// The rules are implemented per *payload* (the fail-closed visit
/// below), because the query answers about the target the instance
/// **holds**: for instances made by \c startObjective the held payload
/// always agrees with the definition's type (creation's kind check),
/// so the per-type and per-payload readings coincide; a hand-mismatched
/// instance is queried by its held target, which is the honest answer.
///
/// **Target movement never invalidates**: a followed entity that moved
/// is still the entity the goal is about (replanning is SIM-025's);
/// points and areas are values and cannot move. Rooms are never
/// destroyed in M1/M2 (blueprints only grow), so room-loss is only a
/// creation-time case today. The rules are consumed fail-closed via
/// \c std::visit: a new \c ObjectiveTarget alternative without a
/// registered rule fails the build, at the add site.
ObjectiveValidity checkObjectiveValidity(const WorldState &world,
                                         const ObjectiveInstance &instance);

} // namespace barricade