#include "barricade/world/scheduler.hpp"

#include <cstddef>

namespace barricade {

Scheduler::Scheduler(SimDuration step) : step_(step) {}

void Scheduler::addSystem(SimTask system) {
  systems_.push_back(std::move(system));
}

void Scheduler::schedule(SimTimePoint when, SimTask task) {
  insertEntry(Entry{when, nextSeq_++, std::move(task)});
}

SimDuration Scheduler::stepSize() const noexcept { return step_; }

void Scheduler::insertEntry(Entry entry) {
  // Keep due_ sorted by (when, seq). seq is unique and increasing, so the
  // new entry goes after every entry with a smaller (when, seq) and before
  // every entry with a larger one; upper_bound with a lexicographic
  // comparator gives that position.
  const auto pos = std::upper_bound(
      due_.begin(), due_.end(), entry, [](const Entry &a, const Entry &b) {
        if (a.when != b.when) {
          return a.when < b.when;
        }
        return a.seq < b.seq;
      });
  due_.insert(pos, std::move(entry));
}

Status Scheduler::step(WorldState &world) {
  // A non-positive step size is a configuration error: fail before any
  // phase runs, consistent with WorldState::advance()'s input rules.
  if (step_.count() <= 0) {
    return Status::kFailure;
  }

  // Captured at step start so the anti-cascade rule holds for systems
  // added during ANY phase: a system added by a task (phase 3) or by
  // another system (phase 4) starts on the next step. Also makes vector
  // growth during the step unable to invalidate iteration.
  const std::size_t systemCount = systems_.size();

  // Phase 1: snapshot preparation — deliberately empty in SIM-004; the
  // extension point for SIM-065 (replay) to capture pre-step state.

  // Phase 2: time advancement. Any failure (e.g. the overflow guard) is
  // propagated and no later phase runs.
  if (const Status advanced = world.advance(step_); advanced != Status::kOk) {
    return advanced;
  }

  // Phase 3: scheduled work whose due time has been reached. The run set
  // is fixed here: tasks scheduled during phases 3-4 (even with an
  // already-reached due time) run on the next step, which rules out
  // unbounded dispatch cascades inside one step. The due prefix is moved
  // out before execution so scheduling during the batch cannot invalidate
  // iteration.
  std::size_t readyCount = 0;
  while (readyCount < due_.size() && due_[readyCount].when <= world.now()) {
    ++readyCount;
  }
  if (readyCount > 0) {
    std::vector<Entry> batch;
    batch.reserve(readyCount);
    for (std::size_t i = 0; i < readyCount; ++i) {
      batch.push_back(std::move(due_[i]));
    }
    due_.erase(due_.begin(),
               due_.begin() + static_cast<std::ptrdiff_t>(readyCount));
    for (const Entry &entry : batch) {
      entry.task(world);
    }
  }

  // Phase 4: system updates in registration order (count captured at
  // step start — see above).
  for (std::size_t i = 0; i < systemCount; ++i) {
    systems_[i](world);
  }

  // Phase 5: event resolution (SIM-005). Deliver everything queued during
  // phases 1-4 (plus anything left over from earlier failed steps). The
  // bus detaches its queue first, so events published by handlers during
  // this drain are resolved in the NEXT step's phase 5 — the recursion
  // guard, extending the anti-cascade rule above to events.
  world.events().resolve(world);

  return Status::kOk;
}

} // namespace barricade