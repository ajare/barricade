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

/// \brief The five phases of one \c Scheduler::step(), in order.
///
/// The step lifecycle made public, so a turn can be driven **phase by
/// phase**: a \c Scheduler::StepCursor runs these in order — one
/// \c StepCursor::runNext() per substep — and \c Scheduler::step() is the
/// cursor run to completion, so the two cannot diverge. Phase 4
/// (\c kSystemUpdate) contributes one cursor substep **per registered
/// system**; \c StepCursor::nextSystemIndex() names the system a substep
/// will run, for callers that step the systems individually (the blueprint
/// editor's expandable system update).
///
/// The numeric order is the execution order; \c kCount is the sentinel
/// (never a real phase).
enum class StepPhase : std::uint8_t {
  kSnapshotPreparation, ///< Phase 1 — no-op extension point (SIM-065's slot).
  kTimeAdvancement,     ///< Phase 2 — advance the clock by one step.
  kScheduledWork,       ///< Phase 3 — run the due one-shot tasks.
  kSystemUpdate,        ///< Phase 4 — run the registered systems, in order.
  kEventResolution,     ///< Phase 5 — resolve the event bus.
  kCount                ///< Sentinel: never a real phase.
};

/// \brief Fixed-step simulation clock and system scheduler.
///
/// Owns behaviour only — the ordered system list and the one-shot
/// scheduled-task queue — and never simulation state; see the file-level
/// documentation for the step lifecycle and ordering rules. Copyable by
/// default, but copying duplicates the queues (two schedulers then drive
/// independently); treat a scheduler as belonging to one simulation run.
class Scheduler {
public:
  class StepCursor; // Defined below; beginStep() returns it by value.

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
  /// This is \c beginStep()'s cursor run to completion — the phase logic
  /// lives in \c StepCursor::runNext(), so \c step() and the phase-by-phase
  /// walk are the same code and cannot diverge.
  ///
  /// \return \c Status::kOk on a completed step; \c Status::kFailure with
  /// no side effects if the step size is non-positive, or (from phase 2)
  /// if the world's time advancement fails — in which case no scheduled
  /// task and no system runs.
  Status step(WorldState &world);

  /// \brief Begin one step, driven phase by phase.
  ///
  /// Returns a \c StepCursor positioned at the step's first substep. The
  /// registered-system count is captured here — the anti-cascade rule: a
  /// system added during the step (by a task or by another system) starts
  /// running on the next one. Drive the cursor with
  /// \c StepCursor::runNext(); \c step() is the cursor run to completion.
  ///
  /// The cursor **borrows this scheduler**: it must not outlive it. A
  /// default-constructed \c StepCursor is spent and detached (safe to
  /// discard); only \c beginStep() produces a live cursor.
  StepCursor beginStep();

  /// \brief The fixed step size this scheduler advances time by.
  SimDuration stepSize() const noexcept;

  /// \brief How many systems are registered (the phase-4 width).
  ///
  /// The systems that will run in the next step's system update, in
  /// registration order. A system added during a step starts on the next
  /// one (the anti-cascade rule), so this is the *current* registration
  /// count; a \c StepCursor captures its own copy at \c beginStep().
  std::size_t systemCount() const noexcept { return systems_.size(); }

  /// \brief A scheduled task's inspectable identity: its due time and its
  /// position in the (due time, insertion order) queue — the run order
  /// phase 3 gives it. The task body is an opaque \c SimTask with no name
  /// to show, so this is all an inspection UI can render per task.
  struct ScheduledTaskInfo {
    SimTimePoint when; ///< Due time; runs on the first step reaching it.
    std::size_t index; ///< Position in the due queue (0 = first to run).
  };

  /// \brief The scheduled tasks due at \c now (due time \c <= now), in the
  /// order phase 3 runs them — a read-only peek at what the next scheduled
  /// work substep would execute. Mirrors \c runScheduledWork's due
  /// condition and order exactly, but **does not drain the queue**: the
  /// tasks still run at the next phase 3. Tasks due in the future are not
  /// included (they are not due yet).
  ///
  /// \param now the simulation clock to test due times against (the
  ///   world's \c now()); the scheduler owns no clock of its own.
  std::vector<ScheduledTaskInfo> dueTasks(SimTimePoint now) const;

  /// \brief A cursor over one step, driven phase by phase.
  ///
  /// Created by \c beginStep(); it walks the step's substeps in order —
  /// phase 1, 2 and 3 (one substep each), then phase 4 (one substep **per
  /// registered system**), then phase 5 — one \c runNext() per substep,
  /// with \c step()'s exact semantics: the system count is captured at
  /// \c beginStep() (the anti-cascade rule), the due-task batch is fixed
  /// when phase 3 runs, and a phase-2 failure spends the cursor (no later
  /// substep runs). Because \c step() is this cursor run to completion, a
  /// fully driven cursor is bit-identical to \c step().
  ///
  /// The cursor borrows its scheduler and must not outlive it; it holds no
  /// simulation state of its own.
  class StepCursor {
  public:
    /// \brief A spent, unattached cursor. \c runNext() is a no-op failure
    /// and \c nextPhase() is \c StepPhase::kCount until \c beginStep()
    /// reinitialises it.
    StepCursor() = default;

    /// \brief Run the next substep of the step.
    ///
    /// Phases 1 and 3–5 run exactly as \c step() runs them; phase 4 runs
    /// exactly one registered system — the one \c nextSystemIndex() names.
    /// A phase-2 failure spends the cursor and returns the world's status.
    ///
    /// \return \c Status::kOk when a substep ran; the phase-2 failure
    /// status when the clock rejected the advance (the cursor is then
    /// spent); \c Status::kFailure when the cursor is already spent (no
    /// substep runs — the walk cannot rewind).
    Status runNext(WorldState &world);

    /// \brief The phase of the next substep, or \c StepPhase::kCount when
    /// the cursor is spent.
    StepPhase nextPhase() const noexcept;

    /// \brief The registration-order index of the next system substep
    /// (phase 4), or \c systemCount() when no system substep is pending
    /// (the cursor is before, past, or done with the systems). Meaningful
    /// only while \c nextPhase() is \c StepPhase::kSystemUpdate.
    std::size_t nextSystemIndex() const noexcept;

    /// \brief The phase-4 width captured at \c beginStep() — the number of
    /// systems that will run in this step's system update.
    std::size_t systemCount() const noexcept { return systemCount_; }

    /// \brief True when every substep has run (or a phase-2 failure spent
    /// the cursor). A spent cursor never rewinds.
    bool done() const noexcept { return done_; }

  private:
    friend class Scheduler;

    Scheduler *scheduler_ = nullptr;         ///< The owning scheduler; never
                                             ///< null while \c !done(). The
                                             ///< cursor borrows it and drains
                                             ///< its due queue, so it is not
                                             ///< const.
    std::size_t systemCount_ = 0;          ///< Captured at beginStep().
    std::size_t substep_ = 0;              ///< Flat position: 0 = snapshot,
                                           ///< 1 = time, 2 = scheduled,
                                           ///< 3 .. 3+systemCount_-1 = the
                                           ///< systems, 3+systemCount_ =
                                           ///< resolve.
    bool done_ = true;                     ///< Default-constructed = spent.
  };

private:
  /// One scheduled task, kept in (due time, insertion order).
  struct Entry {
    SimTimePoint when; ///< Due time; runs on the first step reaching it.
    std::uint64_t seq; ///< Insertion counter; breaks same-time ties.
    SimTask task;      ///< The work.
  };

  /// Insert \c entry into \c due_ keeping it sorted by (when, seq).
  void insertEntry(Entry entry);

  /// Run phase 3: the scheduled work whose due time \c world.now() has
  /// reached, in (due time, insertion order), then discard it (one-shot).
  /// The run set is fixed when this is called: tasks scheduled during
  /// phases 3–4 run on the next step. Shared by \c step() (via the cursor)
  /// so the batch semantics live in one place.
  void runScheduledWork(WorldState &world);

  SimDuration step_;            ///< Fixed step length; validated positive at every step().
  std::vector<SimTask> systems_; ///< Registration order.
  std::vector<Entry> due_;       ///< Sorted by (when, seq).
  std::uint64_t nextSeq_ = 0;    ///< Monotonic task insertion counter. Wraps
                                 ///< after 2^64 schedules — practically
                                 ///< unreachable; only post-wrap same-time
                                 ///< tie-breaks could mis-order.
};

} // namespace barricade