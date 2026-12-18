// SIM-004: Scheduler tests.
//
// Covers the ticket's acceptance criteria: simulation time advances
// predictably, system update ordering is explicit and testable, scheduled
// events execute at the intended simulation time, and tests demonstrate
// repeatable update sequences. See
// docs/proposals/sim-004-clock-scheduler.md §9.

#include "barricade/world/scheduler.hpp"

#include <catch.hpp>

#include <string>
#include <vector>

using namespace barricade;

namespace {

/// Builds a SimTask that records a label into a shared trace.
SimTask recorder(std::vector<std::string> &trace, std::string label) {
  return [&trace, label](WorldState &) { trace.push_back(label); };
}

} // namespace

// ---------------------------------------------------------------------------
// Predictable time advancement (criterion 1)
// ---------------------------------------------------------------------------

TEST_CASE("Scheduler: time advances predictably by the fixed step",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler; // default: one-second step
  REQUIRE(scheduler.stepSize() == SimDuration{1});

  std::vector<long long> observed;
  scheduler.addSystem([&](WorldState &w) {
    observed.push_back(w.now().time_since_epoch().count());
  });

  for (int i = 1; i <= 3; ++i) {
    REQUIRE(scheduler.step(world) == Status::kOk);
    REQUIRE(world.now() == SimTimePoint{} + SimDuration{i});
  }
  // Every system observed the post-advance time of its own step.
  REQUIRE(observed == std::vector<long long>({1, 2, 3}));
}

TEST_CASE("Scheduler: custom step size is honoured", "[scheduler]") {
  WorldState world;
  Scheduler scheduler(SimDuration{3});
  REQUIRE(scheduler.stepSize() == SimDuration{3});

  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration{3});
  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration{6});
}

TEST_CASE("Scheduler: non-positive step size fails before any phase runs",
          "[scheduler]") {
  for (const SimDuration bad : {SimDuration{0}, SimDuration{-1}}) {
    WorldState world;
    Scheduler scheduler(bad);
    std::vector<std::string> trace;
    scheduler.addSystem(recorder(trace, "system"));
    scheduler.schedule(SimTimePoint{}, recorder(trace, "task"));

    REQUIRE(scheduler.step(world) == Status::kFailure);
    REQUIRE(world.now() == SimTimePoint{}); // time untouched
    REQUIRE(trace.empty());                 // no phase ran
  }
}

TEST_CASE("Scheduler: overflow-range step propagates the world's rejection",
          "[scheduler]") {
  // Fresh world advanced to the duration limit; the next advance would
  // overflow, so the world rejects it and the step fails before phases
  // 3-5 run.
  WorldState world;
  REQUIRE(world.advance(SimDuration::max()) == Status::kOk);

  Scheduler scheduler;
  std::vector<std::string> trace;
  scheduler.addSystem(recorder(trace, "system"));
  scheduler.schedule(SimTimePoint{} + SimDuration{1},
                     recorder(trace, "task")); // already due — must NOT run

  REQUIRE(scheduler.step(world) == Status::kFailure);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration::max()); // unchanged
  REQUIRE(trace.empty());
}

// ---------------------------------------------------------------------------
// Explicit, testable system ordering (criterion 2)
// ---------------------------------------------------------------------------

TEST_CASE("Scheduler: systems run every step in registration order",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;
  scheduler.addSystem(recorder(trace, "A"));
  scheduler.addSystem(recorder(trace, "B"));
  scheduler.addSystem(recorder(trace, "C"));

  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"A", "B", "C"}));

  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"A", "B", "C", "A", "B", "C"}));

  // Re-registration appends to the list: the function now runs twice.
  scheduler.addSystem(recorder(trace, "A"));
  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"A", "B", "C", "A", "B", "C",
                                             "A", "B", "C", "A"}));
}

TEST_CASE("Scheduler: a system added during a step starts next step",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;

  bool added = false;
  scheduler.addSystem([&](WorldState &) {
    trace.push_back("X");
    if (!added) {
      added = true;
      scheduler.addSystem(recorder(trace, "Y"));
    }
  });

  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"X"})); // Y starts next step
  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"X", "X", "Y"}));
}

TEST_CASE("Scheduler: a system added by a task starts next step",
          "[scheduler]") {
  // Anti-cascade rule covers systems added by TASKS too (phase 3), not
  // just systems added by systems (phase 4) — review finding.
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;

  scheduler.schedule(SimTimePoint{} + SimDuration{1}, [&](WorldState &) {
    trace.push_back("task");
    scheduler.addSystem(recorder(trace, "late"));
  });

  REQUIRE(scheduler.step(world) == Status::kOk); // t = 1s
  REQUIRE(trace == std::vector<std::string>({"task"})); // late starts next step
  REQUIRE(scheduler.step(world) == Status::kOk); // t = 2s
  REQUIRE(trace == std::vector<std::string>({"task", "late"}));
}

TEST_CASE("Scheduler: a task scheduled by a system starts next step",
          "[scheduler]") {
  // Anti-cascade from phase 4 as well: a system that schedules
  // already-due work cannot trigger it inside the same step.
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;

  scheduler.addSystem([&](WorldState &) {
    trace.push_back("system");
    scheduler.schedule(SimTimePoint{}, recorder(trace, "due-now"));
  });

  REQUIRE(scheduler.step(world) == Status::kOk); // t = 1s
  REQUIRE(trace == std::vector<std::string>({"system"}));
  REQUIRE(scheduler.step(world) == Status::kOk); // t = 2s
  REQUIRE(trace == std::vector<std::string>({"system", "due-now", "system"}));
}

TEST_CASE("Scheduler: copying duplicates the queues independently",
          "[scheduler]") {
  WorldState world;
  Scheduler original;
  std::vector<std::string> trace;
  original.addSystem(recorder(trace, "A"));
  original.schedule(SimTimePoint{} + SimDuration{1},
                     recorder(trace, "task"));

  Scheduler copy = original; // copy duplicates both queues
  copy.addSystem(recorder(trace, "B"));

  REQUIRE(original.step(world) == Status::kOk); // t = 1s
  REQUIRE(trace == std::vector<std::string>({"task", "A"}));

  trace.clear();
  REQUIRE(copy.step(world) == Status::kOk); // t = 2s; the copy's own queue
  REQUIRE(trace == std::vector<std::string>({"task", "A", "B"}));

  // The original is unaffected by the copy's additions.
  trace.clear();
  REQUIRE(original.step(world) == Status::kOk); // t = 3s
  REQUIRE(trace == std::vector<std::string>({"A"}));
}

TEST_CASE("Scheduler: two schedulers can drive one world", "[scheduler]") {
  WorldState world;
  Scheduler s1;
  Scheduler s2;
  std::vector<std::string> trace;
  s1.addSystem(recorder(trace, "s1"));
  s2.addSystem(recorder(trace, "s2"));

  REQUIRE(s1.step(world) == Status::kOk);
  REQUIRE(s2.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"s1", "s2"}));
  REQUIRE(world.now() == SimTimePoint{} + SimDuration{2});
}

// ---------------------------------------------------------------------------
// Scheduled work at the intended simulation time (criterion 3)
// ---------------------------------------------------------------------------

TEST_CASE("Scheduler: a scheduled task runs exactly once, at the intended step",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;
  scheduler.schedule(SimTimePoint{} + SimDuration{2},
                     recorder(trace, "task"));

  REQUIRE(scheduler.step(world) == Status::kOk); // t = 1s
  REQUIRE(trace.empty());                        // not due yet
  REQUIRE(scheduler.step(world) == Status::kOk); // t = 2s
  REQUIRE(trace == std::vector<std::string>({"task"}));
  REQUIRE(scheduler.step(world) == Status::kOk); // t = 3s
  REQUIRE(trace == std::vector<std::string>({"task"})); // one-shot
}

TEST_CASE("Scheduler: tasks keep due-time order regardless of insertion order",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;
  scheduler.schedule(SimTimePoint{} + SimDuration{3}, recorder(trace, "late"));
  scheduler.schedule(SimTimePoint{} + SimDuration{1}, recorder(trace, "early"));
  scheduler.schedule(SimTimePoint{} + SimDuration{2},
                     recorder(trace, "middle"));

  REQUIRE(scheduler.step(world) == Status::kOk); // t = 1s
  REQUIRE(trace == std::vector<std::string>({"early"}));
  REQUIRE(scheduler.step(world) == Status::kOk); // t = 2s
  REQUIRE(trace == std::vector<std::string>({"early", "middle"}));
  REQUIRE(scheduler.step(world) == Status::kOk); // t = 3s
  REQUIRE(trace == std::vector<std::string>({"early", "middle", "late"}));
}

TEST_CASE("Scheduler: same-instant tasks run in insertion order",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;
  const SimTimePoint t = SimTimePoint{} + SimDuration{1};
  scheduler.schedule(t, recorder(trace, "first"));
  scheduler.schedule(t, recorder(trace, "second"));
  scheduler.schedule(t, recorder(trace, "third"));

  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"first", "second", "third"}));
}

TEST_CASE("Scheduler: past-due tasks run on the next step, never retroactively",
          "[scheduler]") {
  WorldState world;
  REQUIRE(world.advance(SimDuration{5}) == Status::kOk); // tests advance directly

  Scheduler scheduler;
  std::vector<std::string> trace;
  // Already due when scheduled (t = 5s, due at 2s): runs on the next step.
  scheduler.schedule(SimTimePoint{} + SimDuration{2}, recorder(trace, "past"));

  REQUIRE(scheduler.step(world) == Status::kOk); // t = 6s
  REQUIRE(trace == std::vector<std::string>({"past"}));
}

TEST_CASE("Scheduler: scheduled work runs before the systems of the same step",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;
  std::vector<long long> systemTime;

  scheduler.schedule(SimTimePoint{} + SimDuration{2}, recorder(trace, "task"));
  scheduler.addSystem([&](WorldState &w) {
    trace.push_back("system");
    systemTime.push_back(w.now().time_since_epoch().count());
  });

  REQUIRE(scheduler.step(world) == Status::kOk); // t = 1s: task not due
  REQUIRE(trace == std::vector<std::string>({"system"})); // system runs anyway
  REQUIRE(scheduler.step(world) == Status::kOk); // t = 2s
  REQUIRE(trace == std::vector<std::string>({"system", "task", "system"}));
  REQUIRE(systemTime == std::vector<long long>({1, 2})); // time already advanced
}

TEST_CASE("Scheduler: work scheduled during a step runs on the next step",
          "[scheduler]") {
  // Anti-cascade rule: a task (or system) that schedules already-due work
  // cannot trigger it inside the same step.
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;

  scheduler.schedule(SimTimePoint{} + SimDuration{1}, [&](WorldState &) {
    trace.push_back("T1");
    scheduler.schedule(SimTimePoint{}, recorder(trace, "T2")); // due now
  });

  REQUIRE(scheduler.step(world) == Status::kOk); // t = 1s
  REQUIRE(trace == std::vector<std::string>({"T1"})); // T2 deferred
  REQUIRE(scheduler.step(world) == Status::kOk); // t = 2s
  REQUIRE(trace == std::vector<std::string>({"T1", "T2"}));
}

TEST_CASE("Scheduler: dueTasks peeks at the due batch without draining it",
          "[scheduler]") {
  // The Turn view's phase-3 inspection query: mirrors runScheduledWork's
  // due condition and order, but is read-only — the tasks still run.
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;

  // Insertion order differs from run order: "future" is scheduled first but
  // sorts last (due time dominates). The two t=0 tasks keep insertion order.
  scheduler.schedule(SimTimePoint{} + SimDuration{5},
                     recorder(trace, "future"));
  scheduler.schedule(SimTimePoint{}, recorder(trace, "first"));
  scheduler.schedule(SimTimePoint{}, recorder(trace, "second"));

  // At t=0 the two t=0 tasks are due; the t=5 task is not. Index is the
  // run order in the (due time, insertion) queue.
  REQUIRE(world.now() == SimTimePoint{});
  auto due = scheduler.dueTasks(world.now());
  REQUIRE(due.size() == 2u);
  REQUIRE(due[0].when == SimTimePoint{});
  REQUIRE(due[0].index == 0u); // "first"
  REQUIRE(due[1].when == SimTimePoint{});
  REQUIRE(due[1].index == 1u); // "second"

  // Idempotent: peeking twice sees the same batch — nothing consumed.
  due = scheduler.dueTasks(world.now());
  REQUIRE(due.size() == 2u);
  REQUIRE(due[0].index == 0u);
  REQUIRE(due[1].index == 1u);

  // The peek did not drain: the next step still runs the due batch.
  REQUIRE(scheduler.step(world) == Status::kOk); // t = 1s
  REQUIRE(trace == std::vector<std::string>({"first", "second"}));

  // After the run they are gone; the future task is still not due.
  REQUIRE(scheduler.dueTasks(world.now()).empty());
}

TEST_CASE("Scheduler: dueTasks is a pure function of the clock it is given",
          "[scheduler]") {
  // The scheduler owns no clock — dueTasks(now) tests due times against the
  // caller's `now`, so the batch is inspectable at any instant without
  // stepping the world.
  Scheduler scheduler;
  std::vector<std::string> trace;

  scheduler.schedule(SimTimePoint{} + SimDuration{1}, recorder(trace, "t1"));
  scheduler.schedule(SimTimePoint{} + SimDuration{2}, recorder(trace, "t2"));
  scheduler.schedule(SimTimePoint{} + SimDuration{3}, recorder(trace, "t3"));

  REQUIRE(scheduler.dueTasks(SimTimePoint{}).empty()); // none due at t=0
  {
    const auto due = scheduler.dueTasks(SimTimePoint{} + SimDuration{1});
    REQUIRE(due.size() == 1u);
    REQUIRE(due[0].index == 0u); // t1
  }
  {
    const auto due = scheduler.dueTasks(SimTimePoint{} + SimDuration{2});
    REQUIRE(due.size() == 2u); // t1, t2 in due-time order
    REQUIRE(due[0].index == 0u);
    REQUIRE(due[1].index == 1u);
  }
  {
    const auto due = scheduler.dueTasks(SimTimePoint{} + SimDuration{3});
    REQUIRE(due.size() == 3u); // t1, t2, t3
    REQUIRE(due[2].index == 2u);
  }

  // Inspecting ran nothing.
  REQUIRE(trace.empty());
}

// ---------------------------------------------------------------------------
// Repeatable update sequences (criterion 4)
// ---------------------------------------------------------------------------

TEST_CASE("Scheduler: identical scripts yield identical update sequences",
          "[scheduler]") {
  auto run = [](WorldState &world, Scheduler &scheduler,
                std::vector<std::string> &trace,
                std::vector<SimTimePoint> &times) {
    // A fixed script: identical registration and scheduling order.
    scheduler.addSystem(recorder(trace, "alpha"));
    scheduler.addSystem(recorder(trace, "beta"));
    scheduler.schedule(SimTimePoint{} + SimDuration{2},
                       recorder(trace, "gamma"));
    scheduler.schedule(SimTimePoint{} + SimDuration{1},
                       recorder(trace, "delta"));

    for (int step = 1; step <= 3; ++step) {
      REQUIRE(scheduler.step(world) == Status::kOk);
      times.push_back(world.now());
    }
  };

  WorldState w1;
  Scheduler s1;
  std::vector<std::string> trace1;
  std::vector<SimTimePoint> times1;
  run(w1, s1, trace1, times1);

  WorldState w2;
  Scheduler s2;
  std::vector<std::string> trace2;
  std::vector<SimTimePoint> times2;
  run(w2, s2, trace2, times2);

  // Same script on two fresh pairs -> byte-identical sequences.
  REQUIRE(trace1 == trace2);
  REQUIRE(times1 == times2);
  REQUIRE(trace1 == std::vector<std::string>({"delta", "alpha", "beta",
                                              "gamma", "alpha", "beta",
                                              "alpha", "beta"}));
  REQUIRE(times1 == std::vector<SimTimePoint>(
                        {SimTimePoint{} + SimDuration{1},
                         SimTimePoint{} + SimDuration{2},
                         SimTimePoint{} + SimDuration{3}}));
}
// ---------------------------------------------------------------------------
// StepCursor: phase-by-phase driving (the editor's turn-mechanics view)
// ---------------------------------------------------------------------------

TEST_CASE("Scheduler: a fully driven cursor is bit-identical to step()",
          "[scheduler]") {
  auto script = [](Scheduler &scheduler, std::vector<std::string> &trace) {
    scheduler.addSystem(recorder(trace, "alpha"));
    scheduler.addSystem(recorder(trace, "beta"));
    scheduler.schedule(SimTimePoint{} + SimDuration{2},
                       recorder(trace, "gamma"));
  };

  WorldState wStep;
  Scheduler sStep;
  std::vector<std::string> traceStep;
  script(sStep, traceStep);
  for (int i = 1; i <= 3; ++i) {
    REQUIRE(sStep.step(wStep) == Status::kOk);
  }

  WorldState wCursor;
  Scheduler sCursor;
  std::vector<std::string> traceCursor;
  script(sCursor, traceCursor);
  for (int i = 1; i <= 3; ++i) {
    Scheduler::StepCursor cursor = sCursor.beginStep();
    while (!cursor.done()) {
      REQUIRE(cursor.runNext(wCursor) == Status::kOk);
    }
  }

  // Same script, one driven by step() and one by a fully driven cursor:
  // byte-identical update sequences and clock.
  REQUIRE(traceCursor == traceStep);
  REQUIRE(wCursor.now() == wStep.now());
}

TEST_CASE("Scheduler: the cursor reports its phase and system index",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;
  scheduler.addSystem(recorder(trace, "a"));
  scheduler.addSystem(recorder(trace, "b"));
  scheduler.schedule(SimTimePoint{}, recorder(trace, "task"));

  Scheduler::StepCursor cursor = scheduler.beginStep();
  REQUIRE(cursor.systemCount() == 2);

  // Substep order: snapshot, time, scheduled, system 0, system 1, resolve.
  REQUIRE(cursor.nextPhase() == StepPhase::kSnapshotPreparation);
  REQUIRE(cursor.runNext(world) == Status::kOk);
  REQUIRE(cursor.nextPhase() == StepPhase::kTimeAdvancement);
  REQUIRE(cursor.runNext(world) == Status::kOk);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration{1}); // time advanced
  REQUIRE(cursor.nextPhase() == StepPhase::kScheduledWork);
  REQUIRE(cursor.runNext(world) == Status::kOk);
  REQUIRE(cursor.nextPhase() == StepPhase::kSystemUpdate);
  REQUIRE(cursor.nextSystemIndex() == 0);
  REQUIRE(cursor.runNext(world) == Status::kOk);
  REQUIRE(cursor.nextSystemIndex() == 1);
  REQUIRE(cursor.runNext(world) == Status::kOk);
  REQUIRE(cursor.nextPhase() == StepPhase::kEventResolution);
  REQUIRE(cursor.nextSystemIndex() == 2); // sentinel: no system pending
  REQUIRE(cursor.runNext(world) == Status::kOk);
  REQUIRE(cursor.done());
  REQUIRE(cursor.nextPhase() == StepPhase::kCount);
  REQUIRE(cursor.nextSystemIndex() == 2); // sentinel

  // The due task (phase 3) ran before the systems (phase 4).
  REQUIRE(trace == std::vector<std::string>({"task", "a", "b"}));
}

TEST_CASE("Scheduler: a spent cursor never rewinds", "[scheduler]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;
  scheduler.addSystem(recorder(trace, "only"));

  Scheduler::StepCursor cursor = scheduler.beginStep();
  while (!cursor.done()) {
    REQUIRE(cursor.runNext(world) == Status::kOk);
  }
  REQUIRE(cursor.done());

  // Spent: runNext is a no-op failure; nothing runs; the clock is frozen.
  const SimTimePoint frozen = world.now();
  const std::vector<std::string> traceBefore = trace;
  REQUIRE(cursor.runNext(world) == Status::kFailure);
  REQUIRE(world.now() == frozen);
  REQUIRE(trace == traceBefore);
  REQUIRE(cursor.nextPhase() == StepPhase::kCount);
}

TEST_CASE("Scheduler: a cursor phase-2 failure spends the cursor",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler(SimDuration{0}); // non-positive: the phase-2 guard
  std::vector<std::string> trace;
  scheduler.addSystem(recorder(trace, "system"));
  scheduler.schedule(SimTimePoint{}, recorder(trace, "task"));

  Scheduler::StepCursor cursor = scheduler.beginStep();
  REQUIRE(cursor.runNext(world) == Status::kOk); // snapshot no-op
  REQUIRE(cursor.nextPhase() == StepPhase::kTimeAdvancement);
  REQUIRE(cursor.runNext(world) == Status::kFailure); // time guard fires
  REQUIRE(cursor.done());
  REQUIRE(world.now() == SimTimePoint{}); // time untouched
  REQUIRE(trace.empty());                 // no task, no system ran
  REQUIRE(cursor.runNext(world) == Status::kFailure); // still spent
}

TEST_CASE("Scheduler: the cursor captures the system count at beginStep",
          "[scheduler]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;
  bool addedLate = false;
  scheduler.addSystem([&](WorldState &) {
    trace.push_back("base");
    if (!addedLate) {
      addedLate = true;
      scheduler.addSystem(recorder(trace, "late")); // added during the step
    }
  });

  // First cursor: "late" is added during it but must NOT run in it (the
  // count was captured at beginStep — the anti-cascade rule).
  Scheduler::StepCursor cursor = scheduler.beginStep();
  REQUIRE(cursor.systemCount() == 1);
  while (!cursor.done()) {
    REQUIRE(cursor.runNext(world) == Status::kOk);
  }
  REQUIRE(trace == std::vector<std::string>({"base"}));

  // Second cursor: "late" is now registered and runs (base runs again too).
  Scheduler::StepCursor cursor2 = scheduler.beginStep();
  REQUIRE(cursor2.systemCount() == 2);
  while (!cursor2.done()) {
    REQUIRE(cursor2.runNext(world) == Status::kOk);
  }
  REQUIRE(trace == std::vector<std::string>({"base", "base", "late"}));
}

TEST_CASE("Scheduler: a default cursor is spent and detached",
          "[scheduler]") {
  WorldState world;
  Scheduler::StepCursor cursor; // default-constructed
  REQUIRE(cursor.done());
  REQUIRE(cursor.nextPhase() == StepPhase::kCount);
  REQUIRE(cursor.systemCount() == 0);
  REQUIRE(cursor.nextSystemIndex() == 0); // systemCount sentinel
  REQUIRE(cursor.runNext(world) == Status::kFailure); // no-op
}
