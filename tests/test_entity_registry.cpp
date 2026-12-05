// SIM-002: Entity registry tests.
//
// Covers the ticket's acceptance criteria: registration/retrieval/destruction,
// safe detection of invalid/stale/garbage ids, reuse safety (an id can never
// silently refer to a different entity), lifecycle hooks and the component
// seam. See docs/proposals/sim-002-entity-registry.md §9.

#include "barricade/core/entity_registry.hpp"

#include <catch.hpp>

#include <cstdint>
#include <limits>
#include <unordered_set>
#include <vector>

using namespace barricade;

namespace {

/// Records lifecycle callbacks in delivery order.
struct RecordingObserver : EntityLifecycleObserver {
  std::vector<EntityId> created;
  std::vector<EntityId> destroyed;

  void onEntityCreated(EntityId id) override { created.push_back(id); }
  void onEntityDestroyed(EntityId id) override { destroyed.push_back(id); }
};

/// Test-local component used only to prove the enttRegistry() seam.
struct Probe {
  int value = 0;
};

/// Bridge helper for tests: token -> entt handle (mirrors the registry's
/// private conversion; the token is the packed 32-bit handle).
entt::entity toEntt(EntityId id) {
  return static_cast<entt::entity>(static_cast<std::uint32_t>(id.raw()));
}

} // namespace

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

TEST_CASE("Registry: create yields valid, distinct tokens", "[registry]") {
  EntityRegistry registry;
  REQUIRE(registry.aliveCount() == 0u);

  std::unordered_set<EntityId> seen;
  for (int i = 0; i < 100; ++i) {
    const EntityId id = registry.create();
    REQUIRE(id.valid());
    // Bridge invariant: issued tokens fit the 32-bit entt handle space.
    REQUIRE(id.raw() <= std::numeric_limits<std::uint32_t>::max());
    REQUIRE(seen.insert(id).second); // distinct
    REQUIRE(registry.valid(id));
  }
  REQUIRE(seen.size() == 100u);
  REQUIRE(registry.aliveCount() == 100u);
}

// ---------------------------------------------------------------------------
// Retrieval / validity
// ---------------------------------------------------------------------------

TEST_CASE("Registry: default and invalid tokens are not valid",
          "[registry]") {
  EntityRegistry registry;
  const EntityId none = invalidId<EntityId>();
  REQUIRE_FALSE(registry.valid(none));
  REQUIRE(registry.aliveCount() == 0u);
}

// ---------------------------------------------------------------------------
// Destruction
// ---------------------------------------------------------------------------

TEST_CASE("Registry: destroy invalidates the token", "[registry]") {
  EntityRegistry registry;
  const EntityId id = registry.create();
  REQUIRE(registry.aliveCount() == 1u);

  REQUIRE(registry.destroy(id) == Status::kOk);
  REQUIRE_FALSE(registry.valid(id));
  REQUIRE(registry.aliveCount() == 0u);
}

TEST_CASE("Registry: double destroy fails safely", "[registry]") {
  EntityRegistry registry;
  const EntityId id = registry.create();

  REQUIRE(registry.destroy(id) == Status::kOk);
  REQUIRE(registry.destroy(id) == Status::kFailure);
  REQUIRE(registry.aliveCount() == 0u);
}

// ---------------------------------------------------------------------------
// Garbage safety
// ---------------------------------------------------------------------------

TEST_CASE("Registry: garbage and foreign tokens are handled safely",
          "[registry]") {
  EntityRegistry registry;
  const EntityId live = registry.create();

  const std::vector<EntityId> garbage = {
      invalidId<EntityId>(),                            // sentinel (uint64 max)
      EntityId(std::numeric_limits<std::uint32_t>::max()), // entt null handle
      EntityId(0u),                                     // index 0, version 0
      EntityId(std::numeric_limits<std::uint32_t>::max() + 1ull), // one past the 32-bit bound
      EntityId(0xdeadbeef'cafe'babeull),                // arbitrary 64-bit
      EntityId(1u),                                     // may be unissued
  };

  for (const EntityId bad : garbage) {
    if (bad == live) {
      continue; // don't touch the live token with this check
    }
    REQUIRE_FALSE(registry.valid(bad));
    REQUIRE(registry.destroy(bad) == Status::kFailure);
  }

  REQUIRE(registry.valid(live)); // untouched
  REQUIRE(registry.aliveCount() == 1u);
}

// ---------------------------------------------------------------------------
// Reuse safety (acceptance criterion 3)
// ---------------------------------------------------------------------------

TEST_CASE("Registry: reused slots never alias old tokens", "[registry]") {
  EntityRegistry registry;

  // Churn: create a batch, destroy some, create more (slots get reused).
  std::vector<EntityId> first;
  for (int i = 0; i < 50; ++i) {
    first.push_back(registry.create());
  }
  for (std::size_t i = 0; i < first.size(); i += 2) {
    REQUIRE(registry.destroy(first[i]) == Status::kOk);
  }

  std::vector<EntityId> second;
  for (int i = 0; i < 50; ++i) {
    second.push_back(registry.create());
  }

  // Old (destroyed) tokens never resolve; new ones always do.
  for (std::size_t i = 0; i < first.size(); i += 2) {
    REQUIRE_FALSE(registry.valid(first[i]));
  }
  for (const EntityId id : second) {
    REQUIRE(registry.valid(id));
  }

  // No new token equals any old token (version bump on reuse).
  std::unordered_set<EntityId> oldTokens(first.begin(), first.end());
  for (const EntityId id : second) {
    REQUIRE(oldTokens.count(id) == 0u);
  }

  // Everything alive still behaves: 25 untouched first-batch tokens plus
  // the 50 new ones.
  REQUIRE(registry.aliveCount() == 75u);
  for (const EntityId id : second) {
    REQUIRE(registry.destroy(id) == Status::kOk);
  }
  REQUIRE(registry.aliveCount() == 25u);
  for (std::size_t i = 1; i < first.size(); i += 2) {
    REQUIRE(registry.valid(first[i]));
    REQUIRE(registry.destroy(first[i]) == Status::kOk);
  }
  REQUIRE(registry.aliveCount() == 0u);
}

// ---------------------------------------------------------------------------
// Lifecycle hooks
// ---------------------------------------------------------------------------

TEST_CASE("Registry: observers see lifecycle events in order",
          "[registry]") {
  EntityRegistry registry;
  RecordingObserver a;
  RecordingObserver b;
  registry.addObserver(a);
  registry.addObserver(b);

  const EntityId id1 = registry.create();
  const EntityId id2 = registry.create();
  REQUIRE(a.created == std::vector<EntityId>({id1, id2}));
  REQUIRE(b.created == a.created); // registration order preserved

  REQUIRE(registry.destroy(id1) == Status::kOk);
  REQUIRE(a.destroyed == std::vector<EntityId>({id1}));

  // Failed destroy fires nothing.
  REQUIRE(registry.destroy(id1) == Status::kFailure);
  REQUIRE(a.destroyed.size() == 1u);
  REQUIRE(registry.destroy(invalidId<EntityId>()) == Status::kFailure);
  REQUIRE(a.destroyed.size() == 1u);

  // Removed observers stop receiving.
  registry.removeObserver(b);
  const EntityId id3 = registry.create();
  REQUIRE(registry.valid(id3));
  REQUIRE(a.created.size() == 3u);
  REQUIRE(b.created.size() == 2u);

  // Removing an unknown observer is a no-op.
  registry.removeObserver(b);
  REQUIRE(registry.create().valid());
  REQUIRE(a.created.size() == 4u);
}

// ---------------------------------------------------------------------------
// Component seam
// ---------------------------------------------------------------------------

TEST_CASE("Registry: components round-trip through the seam",
          "[registry]") {
  EntityRegistry registry;
  const EntityId id = registry.create();

  auto &enttRegistry = registry.enttRegistry();
  enttRegistry.emplace<Probe>(toEntt(id), Probe{42});

  const Probe *probe = enttRegistry.try_get<Probe>(toEntt(id));
  REQUIRE(probe != nullptr);
  REQUIRE(probe->value == 42);

  // Destroying through the registry removes the entity (and its components).
  REQUIRE(registry.destroy(id) == Status::kOk);
  REQUIRE_FALSE(registry.valid(id));
}

// ---------------------------------------------------------------------------
// Scale
// ---------------------------------------------------------------------------

TEST_CASE("Registry: scale with interleaved create/destroy", "[registry]") {
  EntityRegistry registry;
  std::vector<EntityId> live;

  for (int round = 0; round < 20; ++round) {
    for (int i = 0; i < 250; ++i) {
      live.push_back(registry.create());
    }
    // Destroy every third token; keep the rest.
    std::vector<EntityId> survivors;
    for (std::size_t i = 0; i < live.size(); ++i) {
      if (i % 3 == 2) {
        REQUIRE(registry.destroy(live[i]) == Status::kOk);
      } else {
        survivors.push_back(live[i]);
      }
    }
    live.swap(survivors);
    REQUIRE(registry.aliveCount() == live.size());
  }

  for (const EntityId id : live) {
    REQUIRE(registry.valid(id));
    REQUIRE(registry.destroy(id) == Status::kOk);
  }
  REQUIRE(registry.aliveCount() == 0u);
}