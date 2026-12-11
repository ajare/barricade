// SIM-002: Entity registry implementation. See entity_registry.hpp for the
// design contract (entt bridge, validity semantics, scope rule).

#include "barricade/core/entity_registry.hpp"

#include <algorithm>

namespace barricade {
namespace {

constexpr std::uint64_t kTokenMax =
    std::numeric_limits<std::uint32_t>::max();

} // namespace

EntityId EntityRegistry::create() {
  const EntityId id = tokenFromEntt(registry_.create());
  notifyCreated(id);
  return id;
}

Status EntityRegistry::destroy(EntityId id) {
  entt::entity entity{};
  if (!tokenToEntt(id, entity) || !registry_.valid(entity)) {
    return Status::kFailure;
  }
  registry_.destroy(entity);
  notifyDestroyed(id);
  return Status::kOk;
}

bool EntityRegistry::valid(EntityId id) const {
  entt::entity entity{};
  if (!tokenToEntt(id, entity)) {
    return false;
  }
  return registry_.valid(entity);
}

std::size_t EntityRegistry::aliveCount() const noexcept {
  // entt v4's *entity* storage specialisation hard-codes a swap-only sparse
  // set, in which live entities occupy the head of the packed array (this is
  // the policy entt::registry::valid itself relies on: `index() <
  // free_list()`). For that policy the free-list head value equals the alive
  // count. Note this is specific to the entity storage; other storages may
  // use different deletion policies. Pinned by tests/test_entity_registry.cpp
  // (scale + churn cases) in case entt's internals ever change.
  const auto *store = registry_.storage<entt::entity>();
  return store != nullptr ? store->free_list() : 0;
}

void EntityRegistry::addObserver(EntityLifecycleObserver &observer) {
  observers_.push_back(&observer);
}

void EntityRegistry::removeObserver(EntityLifecycleObserver &observer) {
  std::erase(observers_, &observer);
}

entt::registry &EntityRegistry::enttRegistry() noexcept { return registry_; }

const entt::registry &EntityRegistry::enttRegistry() const noexcept {
  return registry_;
}

EntityId EntityRegistry::tokenFromEntt(entt::entity entity) noexcept {
  // entt::entity is an enum class over a 32-bit value in entt v4; the
  // packed handle occupies the low 32 bits of the token.
  return EntityId(static_cast<std::uint64_t>(static_cast<std::uint32_t>(entity)));
}

bool EntityRegistry::tokenToEntt(EntityId id, entt::entity &out) noexcept {
  const std::uint64_t raw = id.raw();
  if (raw > kTokenMax) {
    return false;
  }
  out = static_cast<entt::entity>(static_cast<std::uint32_t>(raw));
  return true;
}

void EntityRegistry::notifyCreated(EntityId id) {
  // Snapshot so observers may add/remove observers during callbacks.
  const std::vector<EntityLifecycleObserver *> snapshot = observers_;
  for (EntityLifecycleObserver *observer : snapshot) {
    observer->onEntityCreated(id);
  }
}

void EntityRegistry::notifyDestroyed(EntityId id) {
  const std::vector<EntityLifecycleObserver *> snapshot = observers_;
  for (EntityLifecycleObserver *observer : snapshot) {
    observer->onEntityDestroyed(id);
  }
}

} // namespace barricade