// SIM-007: SimHarness implementation. See sim_harness.hpp and
// docs/proposals/sim-007-test-harness.md §4.2.

#include "sim_harness.hpp"

#include <cstddef>
#include <utility>

namespace barricade::test {

namespace {

/// \brief Journal-safe status name (diagnostics text only).
const char *statusName(Status status) {
  return status == Status::kOk ? "ok" : "failure";
}

} // namespace

SimHarness::SimHarness(std::uint64_t seed, SimDuration step)
    : world_(seed), scheduler_(step), seed_(seed) {
  recorder_.subscribe(world_.events());
  note("harness: seed=" + std::to_string(seed) + ", step=" +
       std::to_string(step.count()) + "s");
}

WorldState &SimHarness::world() noexcept { return world_; }

const WorldState &SimHarness::world() const noexcept { return world_; }

Scheduler &SimHarness::scheduler() noexcept { return scheduler_; }

const Scheduler &SimHarness::scheduler() const noexcept { return scheduler_; }

EntityId SimHarness::spawn() {
  EntityId id = world_.entities().create();
  note("spawn id=" + std::to_string(id.raw()));
  return id;
}

Status SimHarness::destroy(EntityId id) {
  Status status = world_.entities().destroy(id);
  note("destroy id=" + std::to_string(id.raw()) + " -> " +
       statusName(status));
  return status;
}

void SimHarness::addSystem(SimTask system) {
  scheduler_.addSystem(std::move(system));
  note("addSystem");
}

void SimHarness::schedule(SimTimePoint when, SimTask task) {
  scheduler_.schedule(when, std::move(task));
  note("schedule t=" + std::to_string(when.time_since_epoch().count()) + "s");
}

Status SimHarness::step() {
  Status status = scheduler_.step(world_);
  ++stepCount_;
  note("step #" + std::to_string(stepCount_) + " -> " + statusName(status));
  return status;
}

Status SimHarness::runSteps(int count) {
  if (count < 0) {
    note("runSteps: negative count -> failure (no steps run)");
    return Status::kFailure;
  }
  for (int i = 0; i < count; ++i) {
    Status status = step();
    if (status != Status::kOk) {
      return status;
    }
  }
  note("runSteps(" + std::to_string(count) + ") complete");
  return Status::kOk;
}

Status SimHarness::advanceBy(SimDuration delta) {
  Status status = world_.advance(delta);
  note("advance " + std::to_string(delta.count()) + "s -> " +
       statusName(status));
  return status;
}

EventRecorder &SimHarness::recorder() noexcept { return recorder_; }

const EventRecorder &SimHarness::recorder() const noexcept { return recorder_; }

std::uint64_t SimHarness::seed() const noexcept { return seed_; }

SimDuration SimHarness::stepSize() const noexcept {
  return scheduler_.stepSize();
}

int SimHarness::stepCount() const noexcept { return stepCount_; }

std::string SimHarness::diagnostics() const {
  std::string out = "seed=" + std::to_string(seed_) +
                    " step=" + std::to_string(stepSize().count()) + "s" +
                    " steps=" + std::to_string(stepCount_) +
                    " pending=" +
                    std::to_string(world_.events().pending()) +
                    " recorded=" +
                    std::to_string(recorder_.entries().size()) + "\n";
  for (std::size_t i = 0; i < journal_.size(); ++i) {
    out += "  [" + std::to_string(i) + "] " + journal_[i] + "\n";
  }
  return out;
}

void SimHarness::note(std::string entry) {
  journal_.push_back(std::move(entry));
}

} // namespace barricade::test