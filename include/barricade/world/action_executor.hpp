#pragma once

/// \file
/// \brief Action execution: running planned actions over simulation time
/// (SIM-027).
///
/// \par What this is
/// The M2 decision chain's last mile. SIM-025 turns a committed objective
/// into a \c Plan; SIM-026 gives the plan a lifecycle (\c ManagedPlan);
/// this header is where a plan step stops being a ledger entry and becomes
/// a **world operation**: the executor reads each agent's committed
/// pursuit, validates the next step against authoritative state, runs the
/// kind's mapped operation, tracks its progress and duration, applies the
/// kind's effects at their recorded resolution points, and reports every
/// lifecycle fact as an event. See
/// docs/proposals/sim-027-action-execution.md and
/// docs/systems/action-execution.md.
///
/// The triad (plan principle 6) completes here: the objective is the
/// durable *why* (SIM-018/019), the plan the proposed sequence (SIM-025/026),
/// the action the concrete operation — and the action is what **moves**.
///
/// \par The two surfaces the ticket names
/// - \c ActionExecutor — a manager held **by value** inside \c WorldState
///   (the \c ObjectiveManager/\c PlanManager precedent), reached through
///   \c WorldState::executions(). It owns the in-flight records (one slot
///   per agent), issues no ids (the agent token is the key), and
///   exposes const \c find plus the one caller-facing operation
///   \c interruptAction. The handler-facing stamp entry points are private
///   (friend: \c installActionExecutor) — the record is the executor's own
///   state, never consumer-written.
/// - \c updateActions(WorldState&) — the free-function \c SimTask that is
///   the ticket's "ActionSystem" (movement.hpp's precedent verbatim:
///   \c updateMovement is the ticket's "MovementSystem"). Registered second
///   in phase 4, directly after \c updateMovement, so execution consumes
///   **finalized** movement facts.
///
/// \par Which plan runs (D3)
/// Per turn, per agent: the **primary** slot of the objective holding →
/// the objective is \c kActive → its managed plan is \c kEngaged with steps
/// remaining. That plan's step at \c currentStep is the agent's current
/// step. Secondaries **never execute** (the slot semantics are the ruling —
/// commitment is the permission to pursue); the executor does not even read
/// them. No primary / suspended / no plan / interrupted / failed /
/// completed → the agent does nothing this turn.
///
/// \par The per-turn shape (D4, D5)
/// \c updateActions processes every live agent in ascending token order
/// (explicit sort — the SIM-012 rule; SIM-043: characters and threats
/// merge into one sorted walk), at most **one transition per
/// agent per turn** (start **or** consume **or** clear — never two). An
/// agent with an in-flight record consumes it (timed kinds by elapsed
/// duration; delegated kinds by the movement-outcome stamp); an
/// agent without one runs the start pipeline on its current step: satisfaction
/// check (skip = \c advanceStep, no action events) → registry → door
/// resolution → preconditions against **authoritative** state → route
/// (delegated kinds) → commit (\c ActionStarted). Any failure after the
/// satisfaction check is \c ActionFailed{reason} + \c failPlan(kExecutionFailed)
/// — the world changed under the plan and the sequence broke; there are no
/// silent retries.
///
/// \par The per-kind contract (D7, wired from SIM-024 §3.7; SIM-044
/// appends the \c kAttack row; SIM-045 appends the \c kHide/\c kSearch
/// rows)
/// \code
/// kind        satisfaction (skip if)     start op            completion
/// kMove       already in destination     findPath+startMove  arrival stamp
/// kOpenDoor   door already passable      record, wait        elapsed ≥ dur → openDoor
/// kCloseDoor  door already blocked       record, wait        elapsed ≥ dur → closeDoor
/// kWait       never                      record, wait        elapsed ≥ dur
/// kFollow     in target's known room     findPath+startMove  arrival stamp
/// kStop       not moving                 cancelMovement      immediate (duration 0)
/// kAttack     never (achieved by         record, wait        elapsed ≥ dur →
///              resolution, not a held     (SIM-044 D2)        resolve (D2)
///              state predicate)
/// kHide       already hidden             record, wait        elapsed ≥ dur →
///              (no re-hide runs;          (SIM-045)           set ConcealmentState
///              the skip carries no        no domain event     (state write first)
///              action events)
/// kSearch     never (achieved by         record, wait        elapsed ≥ dur →
///              resolution, not a held     (SIM-045)           resolveSearch — the
///              state predicate)                                    seeded contest
/// \endcode
/// Effects are applied **through the mapped operations, never through a
/// predicate store** (there is no predicate store — predicates are
/// vocabulary, not truth): \c startMovement, the door transitions,
/// \c cancelMovement, the movement system's own room flip, and SIM-045's
/// \c ConcealmentState write. SIM-044's \c kAttack resolution is the only
/// kind-aware site **the ticket adds** — and the only one reading
/// kind-specific **threat content** (the config read
/// \c findThreatDefinition, the record write \c
/// ThreatState.retreatFrom). SIM-045's \c kSearch resolution is the
/// second kind-aware block (the resolveAttack template): the seeded
/// detection contest against concealed agents — it reads no threat
/// content. The executor's pre-existing kind-aware sites (satisfaction,
/// door completion, delegated routing) are untouched and read no threat
/// content (SIM-043's purity, preserved outside the resolutions).
///
/// \par Movement-outcome detection (D8)
/// Delegated kinds (move, follow) hand their duration to the movement
/// system, and the **plan bridge depends on the ending reason**: give-up
/// (\c kNoRoute/\c kPathInvalid) routes to plan failure; external takeover
/// (\c kCancelled/\c kSuperseded) routes to interruption with the plan
/// untouched. \c installActionExecutor subscribes \c MovementCompleted,
/// \c MovementInterrupted and \c PlanReplanned (once per world, before the
/// first resolve — the \c installKnowledge precondition) and stamps the
/// record; \c updateActions consumes the stamps the next turn. The one-turn
/// visibility lag is deterministic and documented.
///
/// \par Determinism
/// Ascending token order; fixed check orders (first failure wins); ordered
/// \c std::map storage keyed by \c AgentId; no clock reads
/// beyond the world's simulation time; handler stamps are order-independent;
/// the one-turn lag is uniform. SIM-044's \c kAttack resolution adds the
/// codebase's first production RNG draw — the seeded hit check from the
/// executor's own stream (\c kAttackStreamKey, the SIM-006
/// stream-independence property: the attack's draws never affect any other
/// stream). SIM-045's \c kSearch resolution adds the second — the seeded
/// contest roll from \c kSearchStreamKey, drawn once per resolution and
/// only when a concealed contender exists (a stream's draws depend on the
/// draw count; an empty room draws nothing). The same setup plus the same
/// operation journal (and the same master seed) yields identical state and
/// an identical event stream.
///
/// \par Scope boundaries
/// No objective-status transitions (the executor writes only the sanctioned
/// \c progress field — D13; objective endings are the caller's composition,
/// and the failure bridge's abandon runs inside \c failPlan, SIM-026 D9).
/// No self-invoked policy (no auto-replan, no auto-suspend;
/// \c interruptAction is caller-driven). No \c ActionInstanceId (one slot
/// per agent makes \c (ActionId, AgentId) unambiguous — D2, extended to the
/// agent domain in SIM-043). Full follow-tracking and resource actions are
/// dated to SIM-028/032+ (§3.16's recipes); threat execution landed with
/// SIM-043 (the chain's domain completion). The header includes no
/// \c events.hpp, no planner, no \c world_state.hpp (the include discipline
/// is \c plan_manager.hpp's: vocabulary in the header, the catalog and the
/// evaluation surface in the \c .cpp, \c WorldState forward-declared).

#include "barricade/core/ids.hpp"
#include "barricade/world/action.hpp"
#include "barricade/world/movement.hpp"

#include "barricade/core/time.hpp"

#include <cstddef>
#include <map>
#include <type_traits>

namespace barricade {

class WorldState; ///< Methods below take it by reference only.

// ---------------------------------------------------------------------------
// The in-flight record (D1, D2)
// ---------------------------------------------------------------------------

/// \brief One action being run by one agent: the executor's in-flight
/// record.
///
/// A plain aggregate (the \c ManagedPlan precedent, \c is_aggregate
/// asserted): the action id, the objective id and step index being run, the
/// kind (the dispatch-key snapshot), the grounded parameter (copy — the
/// step's binding), \c startedAt (a \c SimTimePoint from the world's
/// clock), the duration (timed kinds; the estimate for delegated kinds,
/// unused — their movement-outcome stamp decides), the delegation marker,
/// and the **movement-outcome stamp** for delegated kinds. The agent is
/// the storage key (\c std::map<AgentId, ActionInstance> — SIM-043 widened
/// the key from the character domain), so the record
/// carries no actor field — one slot per agent (D2), and
/// \c (ActionId, AgentId) is unambiguous (no \c ActionInstanceId — D2's
/// ruling).
///
/// The stamp fields are written only by \c installActionExecutor's
/// subscriptions (the handlers) and consumed only by \c updateActions; all
/// judgement stays in \c updateActions (D8). \c arrived and \c ended are
/// meaningful for delegated records only; a non-delegated record's movement
/// events are ignored (e.g. an order-driven movement's arrival while a
/// \c kWait runs).
struct ActionInstance {
  ActionId action{};              ///< The action's definition id (the
                                  ///< registry identity; SIM-024 D1 — a
                                  ///< definition, not an instance).
  ObjectiveId objective{};        ///< The objective whose plan the step
                                  ///< belongs to (the plan-bridge key).
  std::size_t stepIndex = 0;      ///< The plan step index being run (the
                                  ///< \c ManagedPlan::currentStep at start).
  ActionKind kind = ActionKind::kCount; ///< The dispatch-key snapshot (the
                                  ///< definition's kind at start).
  ActionParameter parameter;      ///< The step's grounded binding, by value.
  SimTimePoint startedAt{};       ///< When the action was committed (the
                                  ///< world's clock — the duration baseline).
  SimDuration duration = SimDuration::zero(); ///< The timed kinds' duration
                                  ///< (the definition's estimate); delegated
                                  ///< and immediate kinds carry it but their
                                  ///< stamp / immediacy decides, not it.
  bool delegated = false;         ///< True for movement-delegated kinds
                                  ///< (kMove, kFollow): the movement system
                                  ///< runs the duration, the stamp decides.
  // --- Movement-outcome stamp (D8; delegated records only) ---
  bool arrived = false;           ///< \c MovementCompleted observed.
  bool ended = false;             ///< \c MovementInterrupted observed.
  MovementInterruptReason endingReason{}; ///< Why the movement ended
                                  ///< (meaningful iff \c ended): the plan
                                  ///< bridge routes on it (give-up → failure;
                                  ///< takeover → interruption).
  bool planReplaced = false;      ///< \c PlanReplanned observed for this
                                  ///< record's objective (the plan the step
                                  ///< belonged to is gone).
};

static_assert(std::is_aggregate_v<ActionInstance>,
              "ActionInstance must be a pure aggregate: every field is data, "
              "supplied by the executor's operations — no constructor, no "
              "behaviour");

static_assert(std::is_trivially_copyable_v<ActionInstance>,
              "ActionInstance must be a plain value: the executor stores it "
              "by value in an ordered map and copies must be independent");

// ---------------------------------------------------------------------------
// Result enum (closed, success-first)
// ---------------------------------------------------------------------------

/// \brief The outcome of \c ActionExecutor::interruptAction.
///
/// The fixed check order (agent → record → policy), success-first; the
/// rejections change nothing and publish nothing (the house posture). \c
/// kWrongPolicy is the \c ActionInterruptionPolicy enforcement SIM-026 D6
/// assigned here: an uninterruptible action is committed once begun, so an
/// explicit interruption is rejected — nothing happens.
enum class ActionInterruptResult {
  kInterrupted,      ///< The action was interrupted;
                      ///< \c ActionInterrupted{kExplicit} published, the
                      ///< record cleared. A delegated movement is **not**
                      ///< cancelled (D9's flagged ruling — it runs to its
                      ///< natural end; its arrival stamp finds no record).
  kUnknownCharacter, ///< The agent does not resolve to a live agent (the
                      ///< \c interpretOrder / \c insertObjective
                      ///< precedent; SIM-043 widened the guard from
                      ///< characters to agents — the member keeps its
                      ///< character-era name, the enum being append-only).
  kNoAction,         ///< The agent has no in-flight action.
  kWrongPolicy,      ///< The action's \c ActionInterruptionPolicy is
                      ///< \c kUninterruptible — committed once begun.
};

// ---------------------------------------------------------------------------
// The manager (D1)
// ---------------------------------------------------------------------------

/// \brief Per-world action execution: the in-flight records, the one
/// caller-facing control, and the handler-facing stamp surface.
///
/// Held by value inside \c WorldState (one owner per state category —
/// SIM-019's pattern); reached through \c WorldState::executions(). Non-copyable
/// and non-movable (all four special members deleted, the
/// \c WorldState/\c ObjectiveManager/\c PlanManager precedent — a copied
/// executor would duplicate the record authority). Default construction
/// yields the empty state.
///
/// \par Method posture
/// \c find is a const query (pointer-stable until the record clears — the
/// \c PlanManager::find contract mirrored; **no mutable form**, the record
/// is the executor's own state, never consumer-written). \c interruptAction
/// is the one caller-facing operation. The stamp entry points are private
/// (\c installActionExecutor is the friend) — the handlers are declared with
/// the manager, and all judgement stays in \c updateActions. No ids are
/// issued; the agent token is the key (D2; SIM-043 widened the domain).
///
/// \par What the executor never does
/// No objective-status transitions (only the sanctioned \c progress writes —
/// D13); no self-invoked policy (no auto-replan, no auto-suspend); no silent
/// record removal (every ending publishes a lifecycle event — reasoned
/// removal, the plan manager's rule extended).
class ActionExecutor {
public:
  /// \brief Default construction: the empty state.
  ///
  /// Explicitly defaulted — deleting the copy/move operations below
  /// suppresses the implicit default constructor, and the executor is held
  /// by value inside \c WorldState (which default-constructs its members).
  ActionExecutor() = default;

  ActionExecutor(const ActionExecutor &) = delete;
  ActionExecutor &operator=(const ActionExecutor &) = delete;
  ActionExecutor(ActionExecutor &&) = delete;
  ActionExecutor &operator=(ActionExecutor &&) = delete;

  /// \brief The agent's in-flight action record, or \c nullptr.
  ///
  /// Null when no action is in flight for the agent, **or** when the
  /// agent is dead (the dead-owner invisibility every id-addressed
  /// query inherits — a dead agent's record is invisible here and
  /// \c updateActions's reasoned sweep clears it, never silently). Pointer
  /// stability: the returned pointer remains valid until that record is
  /// cleared or replaced (the \c PlanManager::find contract, mirrored).
  ///
  /// \param world the world state — read for the owner-liveness filter,
  ///   nothing else.
  /// \param agent whose in-flight record to locate.
  const ActionInstance *find(const WorldState &world,
                             AgentId agent) const noexcept;

  /// \brief Interrupt an agent's in-flight action — the one
  /// caller-facing control.
  ///
  /// Fixed check order (agent → record → policy; first failure wins;
  /// the rejections change nothing and publish nothing):
  /// 1. **Agent** — \c findAgent resolves a live agent of any kind (SIM-043
  ///    widened the guard from characters), else \c kUnknownCharacter.
  /// 2. **Record** — an in-flight action exists, else \c kNoAction.
  /// 3. **Policy** — the action's \c ActionInterruptionPolicy is honoured:
  ///    \c kUninterruptible → \c kWrongPolicy (committed once begun — the
  ///    enforcement SIM-026 D6 assigned here); else the record clears and
  ///    \c ActionInterrupted{kExplicit} publishes.
  ///
  /// **A delegated movement is not cancelled** (D9's flagged ruling):
  /// cancelling would require knowing the movement belongs to the action
  /// (nothing on \c MovementState says so, and an order-driven movement
  /// must not be collateral damage). The movement runs to its natural end;
  /// its arrival stamp finds no record and is ignored. The plan is
  /// **untouched** — the caller composes the plan-level response (SIM-028).
  ActionInterruptResult interruptAction(WorldState &world,
                                        AgentId agent);

private:
  /// \brief Stamp the agent's record as arrived (the
  /// \c MovementCompleted handler).
  ///
  /// Delegated records only — a non-delegated record's movement events are
  /// ignored (an order-driven movement's arrival while a \c kWait runs), and
  /// no record is a no-op (kStop's own \c cancelMovement event finds no
  /// record — kStop never creates one). First stamp wins (the collision
  /// guard): once the record's movement has ended, a later arrival belongs
  /// to a different movement and is ignored.
  void stampArrived(AgentId agent) noexcept;

  /// \brief Stamp the agent's record with the movement-ending reason
  /// (the \c MovementInterrupted handler).
  ///
  /// Delegated records only; no record is a no-op. The reason rides the
  /// stamp for \c updateActions to route (give-up → failure; takeover →
  /// interruption). First stamp wins (the collision guard): an outcome
  /// already recorded is the in-flight movement's; a later stamp belongs to
  /// a different movement and overwrites neither the stamp nor the reason.
  void stampMovementEnded(AgentId agent,
                          MovementInterruptReason reason) noexcept;

  /// \brief Stamp the record whose objective matches as plan-replaced (the
  /// \c PlanReplanned handler).
  ///
  /// The old plan is gone (\c engage-over-existing and \c replan both
  /// publish this — SIM-026 D8's "every replacement is recorded, whoever
  /// initiated it"). At most one record matches (an objective is held by one
  /// agent and executed as that agent's primary), but the scan stamps every
  /// match defensively. No record is a no-op.
  void stampPlanReplaced(ObjectiveId objective) noexcept;

  // --- Per-turn transition machinery (friend: updateActions) -------------
  //
  // The consume-or-start decision for one agent, and the endings it can
  // reach. All of them mutate \c records_ (erase / emplace) and publish, so
  // they are private; \c updateActions is the friend that drives them. The
  // pure read-side helpers (satisfaction, route, current-step resolution,
  // progress) live in the \c .cpp's anonymous namespace — they touch no
  // record.

  /// \brief Clear the records of agents that are no longer live.
  ///
  /// Phase A of \c updateActions: a dead owner's record is invisible to
  /// \c find and would otherwise linger, so the reasoned sweep clears it —
  /// \c ActionInterrupted{kObjectiveEnded}, never a silent removal. Iterates
  /// the ordered map; the erase uses the returned iterator (safe).
  void sweepDeadRecords(WorldState &world);

  /// \brief One agent's single transition this turn: consume the
  /// in-flight record, or start the current step.
  ///
  /// Runs the completed-plan progress housekeeping first (an empty plan that
  /// completed at engage — D13's \c 1.0 write), then consume (a record
  /// exists) or start (none). At most one transition (D4's one-per-turn
  /// rule): starting never chains into another start, and consuming never
  /// starts a replacement in the same turn.
  void transitionAgent(WorldState &world, AgentId agent);

  /// \brief Consume the agent's in-flight record (§3.4's matrix).
  void consumeRecord(WorldState &world, AgentId agent);

  /// \brief Run the start pipeline on the agent's current step (§3.4).
  void startNext(WorldState &world, AgentId agent);

  /// \brief A timed record's completion check: elapsed ≥ duration applies
  /// the kind's door transition (door kinds) and completes or fails.
  ///
  /// \param bridgeToPlan whether the plan layer is still this record's to
  ///   touch: \c true advances (\c advanceStep + progress) on completion and
  ///   bridges a door-transition rejection to \c failPlan; \c false (the
  ///   plan was replaced — the record's plan is gone) does neither.
  void tryCompleteTimed(WorldState &world, AgentId agent,
                        const ActionInstance &record, bool bridgeToPlan);

  /// \brief The completion ending: clear the record, publish
  /// \c ActionCompleted, then (iff \c bridgeToPlan) \c advanceStep + the
  /// progress write — the action event always precedes the plan-layer event.
  void finishComplete(WorldState &world, AgentId agent,
                      const ActionInstance &record, bool bridgeToPlan);

  /// \brief The interruption ending: clear the record and publish
  /// \c ActionInterrupted{reason}. No plan-layer call (an interruption does
  /// not touch the plan — the caller composes the plan-level response).
  void finishInterrupted(WorldState &world, AgentId agent,
                         const ActionInstance &record,
                         ActionInterruptReason reason);

  /// \brief The failure ending: clear the record, publish \c
  /// \c ActionFailed{reason}, then (iff \c bridgeToPlan) bridge to
  /// \c failPlan(kExecutionFailed) — the persistence differential runs
  /// there (SIM-026 D9). \c ActionFailed precedes the plan-layer event.
  void finishFailed(WorldState &world, AgentId agent,
                    const ActionInstance &record, ActionFailureReason reason,
                    bool bridgeToPlan);

  /// \brief The completed-plan progress housekeeping (D13): a primary
  /// objective whose managed plan is \c kCompleted carries \c progress 1.0
  /// — including an empty plan that completed at engage (its \c 0/0 has no
  /// formula, so the observation writes it). Idempotent; never touches the
  /// objective's status (reaching 1.0 auto-completes nothing).
  void syncCompletedProgress(WorldState &world, AgentId agent);

  /// \brief The in-flight records, keyed by agent (D2; SIM-043 widened the
  /// key from the character domain): one slot per agent, ordered by token
  /// for deterministic iteration.
  std::map<AgentId, ActionInstance> records_;

  // The bus-handler installer stamps the records, and the Action system
  // drives the per-turn transition; they are the executor's two friends
  // (the lambdas inside installActionExecutor and the body of updateActions
  // reach the private entry points).
  friend void installActionExecutor(WorldState &world);
  friend void updateActions(WorldState &world);
};

// ---------------------------------------------------------------------------
// The systems (the ticket's "ActionSystem" and the handler installer)
// ---------------------------------------------------------------------------

/// \brief The per-step action-execution system: the ticket's "ActionSystem".
///
/// A \c SimTask (\c void(WorldState&)) the caller registers with the
/// \c Scheduler — \c installSimulationSystems registers it second in phase
/// 4, directly after \c updateMovement (D4: execution consumes **finalized**
/// movement facts, and the executor's own world writes cannot leak into the
/// turn's perception sampling). Per run, every live agent is processed
/// in ascending token order (explicit sort — the SIM-012 rule; SIM-043:
/// characters and threats merge into one sorted walk); per
/// agent, at most one transition (start **or** consume **or** clear).
///
/// An agent with an in-flight record consumes it (§3.4's matrix: timed
/// kinds by elapsed duration, delegated kinds by the movement-outcome
/// stamp, plan-state guards and the interruption/failure paths); an agent
/// without one runs the start pipeline on its current step (satisfaction
/// skip first — the resume reconciliation falls out of it, D10). Records for
/// dead agents are cleared through the reasoned path
/// (\c ActionInterrupted{kObjectiveEnded}), never silently.
///
/// The function publishes (enqueues) but never runs handlers; it is not
/// reentrant, matching the scheduler's documented posture.
void updateActions(WorldState &world);

/// \brief Install the executor's bus handlers on the world's bus.
///
/// Call **once per world, before the first resolve** (the bus has no
/// unsubscribe API — event_bus.hpp; the \c installKnowledge precondition
/// verbatim). Subscribes the three thin handlers that stamp the in-flight
/// records: \c MovementCompleted (arrived), \c MovementInterrupted (the
/// ending reason) and \c PlanReplanned (the plan the step belonged to is
/// gone). All judgement stays in \c updateActions, which consumes the stamps
/// the next turn — the one-turn visibility lag is deterministic and
/// documented (D8).
///
/// Without the install, the delegated kinds' movement outcomes are never
/// stamped and delegated actions never complete (the records wait forever);
/// the non-delegated kinds are unaffected. Double-install is wasteful, not
/// wrong (the stamps are idempotent — the \c installKnowledge posture).
void installActionExecutor(WorldState &world);

} // namespace barricade