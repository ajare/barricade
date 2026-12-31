// SIM-003: WorldState implementation. See world_state.hpp for the
// ownership model and access contract.

#include "barricade/world/world_state.hpp"

#include <limits>

namespace barricade {

WorldState::WorldState(std::uint64_t seed) : random_(seed), bridge_(events_) {
  // SIM-005: wire the registry lifecycle seam to this world's event bus,
  // so create()/destroy() automatically enqueue EntityCreated /
  // EntityDestroyed. Publishing only enqueues, so this is safe even if
  // lifecycle operations happen during event resolution.
  entities_.addObserver(bridge_);
  // SIM-024: register the engine-builtin action vocabulary (every
  // ActionKind exactly once, in declaration order — ids 1..6). Fixed
  // install order -> fixed ids across every world; install-once posture,
  // documented in action.hpp.
  installBuiltinActions(actions_);
}

EntityRegistry &WorldState::entities() noexcept { return entities_; }

const EntityRegistry &WorldState::entities() const noexcept {
  return entities_;
}

Blueprint &WorldState::blueprint() noexcept { return blueprint_; }

const Blueprint &WorldState::blueprint() const noexcept { return blueprint_; }

AgentCatalog &WorldState::catalog() noexcept { return catalog_; }

const AgentCatalog &WorldState::catalog() const noexcept { return catalog_; }

ActionRegistry &WorldState::actions() noexcept { return actions_; }

const ActionRegistry &WorldState::actions() const noexcept {
  return actions_;
}

ObjectiveManager &WorldState::objectives() noexcept { return objectives_; }

const ObjectiveManager &WorldState::objectives() const noexcept {
  return objectives_;
}

PlanManager &WorldState::plans() noexcept { return plans_; }

const PlanManager &WorldState::plans() const noexcept { return plans_; }

ActionExecutor &WorldState::executions() noexcept { return executions_; }

const ActionExecutor &WorldState::executions() const noexcept {
  return executions_;
}

DiagnosticsStore &WorldState::diagnostics() noexcept { return diagnostics_; }

const DiagnosticsStore &WorldState::diagnostics() const noexcept {
  return diagnostics_;
}

ObjectiveCandidatePool &WorldState::candidatePool() noexcept {
  return candidatePool_;
}

const ObjectiveCandidatePool &WorldState::candidatePool() const noexcept {
  return candidatePool_;
}

PendingRequestStore &WorldState::pendingRequests() noexcept {
  return pendingRequests_;
}

const PendingRequestStore &WorldState::pendingRequests() const noexcept {
  return pendingRequests_;
}

Environment &WorldState::environment() noexcept { return environment_; }

const Environment &WorldState::environment() const noexcept {
  return environment_;
}

EventBus &WorldState::events() noexcept { return events_; }

const EventBus &WorldState::events() const noexcept { return events_; }

RandomService &WorldState::random() noexcept { return random_; }

const RandomService &WorldState::random() const noexcept { return random_; }

SimTimePoint WorldState::now() const noexcept { return now_; }

Status WorldState::advance(SimDuration delta) {
  if (delta.count() < 0) {
    // Time never runs backwards; reject and leave state untouched.
    return Status::kFailure;
  }
  // Overflow guard: reject a delta that would push now() past the duration
  // range instead of invoking signed-overflow UB. Practically unreachable
  // (~292 billion years of sim seconds) but keeps the "time only moves
  // forward" guarantee sanitizer-clean for every input.
  const auto maxCount = std::numeric_limits<SimDuration::rep>::max();
  const auto elapsed = (now_ - SimTimePoint{}).count();
  if (delta.count() > maxCount - elapsed) {
    return Status::kFailure;
  }
  now_ += delta; // zero delta is a kOk no-op
  return Status::kOk;
}

} // namespace barricade