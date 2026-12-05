#pragma once

/// \file
/// \brief Fixed-step simulation clock and system scheduler (SIM-004).
///
/// \par What this is
/// \c Scheduler provides predictable time advancement and a defined system
/// update lifecycle. It is a **driver, not a state holder**: it owns
/// behaviour (the ordered system list and the one-shot scheduled-task
/// queue) and never owns simulation state. Every entry point takes
/// \c WorldState& as a parameter, per the SIM-003 access contract — there
/// are no globals, no singletons and no stored world references.
///
/// \par The clock
/// The scheduler carries one fixed \c SimDuration step size (default: one
/// second, matching the SIM-001 seconds-resolution decision). Time moves
/// only when \c step() is called explicitly: there is no run loop, no
/// thread and no wall-clock coupling anywhere. Every successful step
/// advances the world's time by exactly one step size, so simulation time
/// advances predictably by construction.
///
/// \par The step lifecycle
/// One \c step() call runs these phases, in this order:
/// 1. **Snapshot preparation** — no-op extension point. Defined so
///    SIM-065 (replay) has a documented place to capture pre-step state;
///    systems always observe a consistent state at the step boundary.
/// 2. **Time advancement** — \c WorldState::advance(stepSize()). Failure
///    (e.g. the overflow guard) propagates as \c Status::kFailure and no
///    later phase runs.
/// 3. **Scheduled work** — every task whose due time has been reached runs,
///    in (due time, insertion order), then is discarded (one-shot).
/// 4. **System update** — every registered system runs, in registration
///    order.
/// 5. **Event resolution** — deliver every queued typed event to its
///    subscribers via \c EventBus::resolve() (SIM-005). Events published
///    during phases 1–4 (and anything left over from a previously failed
///    step) resolve here; events published *during* this phase resolve in
///    the next step (the recursion guard).
///
/// Phase 1 is deliberately empty: the ticket required the phases to be
/// *defined*, and defining them as ordered, documented slots is the
/// deliverable. Snapshot machinery would be speculative until SIM-065
/// lands. Phase 5 was filled by SIM-005 (event system).
///
/// \par Ordering rules (explicit and testable)
/// - Systems run every step in registration order. No priorities, no
///   dependency resolution: the order is whatever the caller registered.
/// - Scheduled tasks run before the systems of the same step, so a task's
///   effect is visible to that step's systems; systems that want to defer
///   work schedule it for a future time.
/// - Tasks due at the same instant run in the order they were scheduled.
/// - The set of tasks to run is fixed when phase 3 begins: a task
///   scheduled *during* phases 3–4 (even with an already-reached due
///   time) runs on the next step. This rules out unbounded dispatch
///   cascades inside one step. The same rule applies to systems added
///   during a step: they start running on the next step.
///
/// \par Scheduled tasks vs events (two orthogonal mechanisms)
/// "Scheduled events" in this ticket means **time-based one-shot work**: a
/// callback with a due time, owned by the code that scheduled it, always
/// run. Typed event publication/subscription (\c EntityCreated,
/// \c ThreatDetected, …) is the SIM-005 \c EventBus: a notification
/// carrying data, published by one system and delivered by type to
/// subscribers it never references. The practical test: *"at time T, do
/// this"* → scheduled task; *"X happened and several systems might care"*
/// → event. The two compose freely — a task may publish events, and the
/// scheduler merely hosts the resolution point (phase 5) where the bus
/// delivers them. The full discussion lives in \c event_bus.hpp and
/// docs/systems/event-system.md; the two must not be conflated.
///
/// \par Deliberate limits
/// No task cancellation or handles (a scheduled task always runs); no
/// recurring tasks (per-step work belongs to \c addSystem); the queue
/// belongs to one scheduler and dies with it. Callers must not schedule
/// the same unbounded work repeatedly — growth is caller discipline, not
/// policed here.
///
/// \par Exceptions and reentrancy
/// Tasks and systems follow the repo-wide status-code convention and are
/// expected not to throw. The scheduler does not catch: a throwing
/// callback aborts the step, and the remainder of its due batch is lost
/// (the batch was detached from the queue before execution). An empty
/// \c SimTask (default-constructed \c std::function) throws
/// \c std::bad_function_call when due — callers must pass a valid
/// callable.
///
/// \c step() is not reentrant: invoking it from inside a task or system
/// is unsupported. It is memory-safe under the current implementation,
/// but the resulting step interleaving is caller-defined.

#include "barricade/world/world_state.hpp"

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace barricade {

/// \brief A unit of work the scheduler performs: a function of the world.
///
/// The same shape as a registered system (SIM-003 access contract: state
/// passed in, never owned). Scheduled tasks are one-shot; systems run
/// every step.
using SimTask = std::function<void(WorldState &)>;

/// \brief Fixed-step simulation clock and system scheduler.
///
/// Owns behaviour only — the ordered system list and the one-shot
/// scheduled-task queue — and never simulation state; see the file-level
/// documentation for the step lifecycle and ordering rules. Copyable by
/// default, but copying duplicates the queues (two schedulers then drive
/// independently); treat a scheduler as belonging to one simulation run.
class Scheduler {
public:
  /// \brief Construct a scheduler with the given fixed step size.
  ///
  /// \param step Length of one simulation step in simulation time. Must
  /// be positive; a non-positive step is rejected with \c Status::kFailure
  /// from every \c step() call (defensive, consistent with
  /// \c WorldState::advance()). Default: one second.
  explicit Scheduler(SimDuration step = SimDuration{1});

  /// \brief Register a system to run in the update phase of every step.
  ///
  /// Execution order is registration order, every step. Re-registering
  /// the same function runs it twice (the list is not a set). A system
  /// added during a step — by a scheduled task or by another system —
  /// starts running on the next step.
  void addSystem(SimTask system);

  /// \brief Schedule one-shot work at a simulation time.
  ///
  /// The task runs on the first step whose time advancement brings
  /// \c world.now() to \c >= when, in (due time, insertion order) among
  /// tasks due at the same instant, then is discarded. Scheduling with
  /// \c when already reached (including during a step) is legal: the task
  /// runs on the next step, never retroactively inside the current one.
  ///
  /// There is no cancellation: once scheduled, a task always runs.
  void schedule(SimTimePoint when, SimTask task);

  /// \brief Run one fixed simulation step.
  ///
  /// Phases, in order: snapshot preparation (no-op), time advancement,
  /// due scheduled tasks, system updates, event resolution (bus drain).
  /// See the file-level documentation.
  ///
  /// \return \c Status::kOk on a completed step; \c Status::kFailure with
  /// no side effects if the step size is non-positive, or (from phase 2)
  /// if the world's time advancement fails — in which case no scheduled
  /// task and no system runs.
  Status step(WorldState &world);

  /// \brief The fixed step size this scheduler advances time by.
  SimDuration stepSize() const noexcept;

private:
  /// One scheduled task, kept in (due time, insertion order).
  struct Entry {
    SimTimePoint when; ///< Due time; runs on the first step reaching it.
    std::uint64_t seq; ///< Insertion counter; breaks same-time ties.
    SimTask task;      ///< The work.
  };

  /// Insert \c entry into \c due_ keeping it sorted by (when, seq).
  void insertEntry(Entry entry);

  SimDuration step_;            ///< Fixed step length; validated positive at every step().
  std::vector<SimTask> systems_; ///< Registration order.
  std::vector<Entry> due_;       ///< Sorted by (when, seq).
  std::uint64_t nextSeq_ = 0;    ///< Monotonic task insertion counter. Wraps
                                 ///< after 2^64 schedules — practically
                                 ///< unreachable; only post-wrap same-time
                                 ///< tie-breaks could mis-order.
};

} // namespace barricade