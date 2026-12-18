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

Scheduler::StepCursor Scheduler::beginStep() {
  StepCursor cursor;
  cursor.scheduler_ = this;
  // Captured at step start so the anti-cascade rule holds for systems
  // added during ANY phase: a system added by a task (phase 3) or by
  // another system (phase 4) starts on the next step. Also makes vector
  // growth during the step unable to invalidate iteration.
  cursor.systemCount_ = systems_.size();
  cursor.substep_ = 0;
  cursor.done_ = false;
  return cursor;
}

void Scheduler::runScheduledWork(WorldState &world) {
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
}

std::vector<Scheduler::ScheduledTaskInfo> Scheduler::dueTasks(
    SimTimePoint now) const {
  // due_ is sorted by (when, seq), so the due tasks are a prefix: the
  // leading entries whose due time the clock has reached. Same condition
  // (when <= now) and same order as runScheduledWork — this peeks at the
  // batch phase 3 would run; it never drains the queue.
  std::vector<ScheduledTaskInfo> out;
  for (std::size_t i = 0; i < due_.size() && due_[i].when <= now; ++i) {
    out.push_back(ScheduledTaskInfo{due_[i].when, i});
  }
  return out;
}

Status Scheduler::step(WorldState &world) {
  // A non-positive step size is a configuration error: fail before any
  // phase runs, consistent with WorldState::advance()'s input rules.
  if (step_.count() <= 0) {
    return Status::kFailure;
  }
  // One step is the cursor run to completion: the phase logic lives in
  // StepCursor::runNext, so step() and the phase-by-phase walk are the
  // same code and cannot diverge. The cursor captures the system count at
  // beginStep (the anti-cascade rule) and spends itself on a phase-2
  // failure — the loop below returns that status and stops.
  StepCursor cursor = beginStep();
  while (!cursor.done()) {
    const Status status = cursor.runNext(world);
    if (status != Status::kOk) {
      return status;
    }
  }
  return Status::kOk;
}

Status Scheduler::StepCursor::runNext(WorldState &world) {
  if (done_) {
    // Spent — completed, or spent by a phase-2 failure. Nothing runs; the
    // walk never rewinds.
    return Status::kFailure;
  }
  Scheduler &sched = *scheduler_;
  if (substep_ == 0) {
    // Phase 1: snapshot preparation — deliberately empty in SIM-004; the
    // extension point for SIM-065 (replay) to capture pre-step state.
  } else if (substep_ == 1) {
    // Phase 2: time advancement. A non-positive step is the scheduler's
    // own guard (step() checks it up front); a world rejection (the
    // overflow guard) propagates and spends the cursor — no later substep
    // runs.
    if (sched.step_.count() <= 0) {
      done_ = true;
      return Status::kFailure;
    }
    if (const Status advanced = world.advance(sched.step_);
        advanced != Status::kOk) {
      done_ = true;
      return advanced;
    }
  } else if (substep_ == 2) {
    // Phase 3: scheduled work (the due batch, fixed here).
    sched.runScheduledWork(world);
  } else if (substep_ < 3 + systemCount_) {
    // Phase 4: one registered system, in registration order (count
    // captured at beginStep — the anti-cascade rule).
    sched.systems_[substep_ - 3](world);
  } else {
    // Phase 5: event resolution (SIM-005). Deliver everything queued
    // during phases 1-4 (plus anything left over from earlier failed
    // steps). The bus detaches its queue first, so events published by
    // handlers during this drain are resolved in the NEXT step's phase 5 —
    // the recursion guard, extending the anti-cascade rule to events.
    world.events().resolve(world);
  }
  ++substep_;
  // 3 pre-system substeps (snapshot, time, scheduled) + systemCount_
  // system substeps + 1 resolve substep.
  if (substep_ >= systemCount_ + 4) {
    done_ = true;
  }
  return Status::kOk;
}

StepPhase Scheduler::StepCursor::nextPhase() const noexcept {
  if (done_) {
    return StepPhase::kCount;
  }
  if (substep_ == 0) {
    return StepPhase::kSnapshotPreparation;
  }
  if (substep_ == 1) {
    return StepPhase::kTimeAdvancement;
  }
  if (substep_ == 2) {
    return StepPhase::kScheduledWork;
  }
  if (substep_ < 3 + systemCount_) {
    return StepPhase::kSystemUpdate;
  }
  return StepPhase::kEventResolution;
}

std::size_t Scheduler::StepCursor::nextSystemIndex() const noexcept {
  if (nextPhase() != StepPhase::kSystemUpdate) {
    return systemCount_; // Sentinel: no system substep is pending.
  }
  return substep_ - 3;
}

} // namespace barricade