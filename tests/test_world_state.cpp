// SIM-003: WorldState tests.
//
// Covers the ticket's acceptance criteria: every state category has an
// owner, systems access state without owning it, a test world can be
// constructed programmatically, and the world layer introduces no cycles
// (checked by convention — grep, see proposal §8).
// See docs/proposals/sim-003-world-state.md §10.

#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

using namespace barricade;

// Ownership/lifetime contract: the world is a single-instance root.
static_assert(!std::is_copy_constructible_v<WorldState>);
static_assert(!std::is_copy_assignable_v<WorldState>);
static_assert(!std::is_move_constructible_v<WorldState>);
static_assert(!std::is_move_assignable_v<WorldState>);

namespace {

/// Test-local component used only to prove component access through the
/// world's registry seam.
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
// Empty world
// ---------------------------------------------------------------------------

TEST_CASE("WorldState: default world is empty at epoch", "[world]") {
  WorldState world;
  REQUIRE(world.entities().aliveCount() == 0u);
  REQUIRE(world.now() == SimTimePoint{});
  // The environment owner exists and is stable per world instance.
  REQUIRE(&world.environment() == &world.environment());
}

// ---------------------------------------------------------------------------
// Entity access through the world
// ---------------------------------------------------------------------------

TEST_CASE("WorldState: entities spawn and destroy through the world",
          "[world]") {
  WorldState world;
  const EntityId a = world.entities().create();
  const EntityId b = world.entities().create();
  REQUIRE(world.entities().aliveCount() == 2u);
  REQUIRE(world.entities().valid(a));
  REQUIRE(world.entities().valid(b));

  REQUIRE(world.entities().destroy(b) == Status::kOk);
  REQUIRE_FALSE(world.entities().valid(b));
  REQUIRE(world.entities().aliveCount() == 1u);
  REQUIRE(world.entities().destroy(b) == Status::kFailure); // fails safely
}

TEST_CASE("WorldState: worlds are independent — no shared global state",
          "[world]") {
  WorldState w1;
  WorldState w2;

  const EntityId a = w1.entities().create();
  REQUIRE(w1.entities().aliveCount() == 1u);
  REQUIRE(w2.entities().aliveCount() == 0u);
  // Each world owns distinct instances of its state categories.
  REQUIRE(&w1.entities() == &w1.entities());
  REQUIRE(&w1.entities() != &w2.entities());
  REQUIRE(&w1.environment() != &w2.environment());
  // A token from one world is garbage in another: rejected safely.
  REQUIRE_FALSE(w2.entities().valid(a));
  REQUIRE(w2.entities().destroy(a) == Status::kFailure);

  REQUIRE(w1.advance(SimDuration{5}) == Status::kOk);
  REQUIRE(w2.now() == SimTimePoint{});
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------

TEST_CASE("WorldState: time advances predictably and never backwards",
          "[world]") {
  WorldState world;
  REQUIRE(world.now() == SimTimePoint{});

  REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration{1});

  REQUIRE(world.advance(SimDuration{0}) == Status::kOk); // no-op
  REQUIRE(world.now() == SimTimePoint{} + SimDuration{1});

  REQUIRE(world.advance(SimDuration{3}) == Status::kOk);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration{4});

  REQUIRE(world.advance(SimDuration{-2}) == Status::kFailure);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration{4}); // unchanged
}

TEST_CASE("WorldState: advancing past the duration range is rejected",
          "[world]") {
  // Overflow guard (review finding): the largest representable delta is
  // accepted; any further advance is rejected instead of overflowing
  // (signed overflow would be UB). Fresh world so the expected values
  // themselves cannot overflow.
  WorldState world;
  REQUIRE(world.advance(SimDuration::max()) == Status::kOk);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration::max());
  REQUIRE(world.advance(SimDuration{1}) == Status::kFailure);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration::max());
  REQUIRE(world.advance(SimDuration{0}) == Status::kOk); // still a no-op
}

// ---------------------------------------------------------------------------
// Programmatic test world (acceptance criterion 3)
// ---------------------------------------------------------------------------

TEST_CASE("WorldState: a test world can be built programmatically",
          "[world]") {
  // No rendering, no external I/O: construct, populate, advance, inspect.
  WorldState world;

  std::vector<EntityId> spawned;
  for (int i = 0; i < 5; ++i) {
    spawned.push_back(world.entities().create());
  }

  auto &enttRegistry = world.entities().enttRegistry();
  for (std::size_t i = 0; i < spawned.size(); ++i) {
    enttRegistry.emplace<Probe>(toEntt(spawned[i]),
                                Probe{static_cast<int>(i)});
  }

  REQUIRE(world.advance(SimDuration{10}) == Status::kOk);

  // Inspect the world we built.
  REQUIRE(world.entities().aliveCount() == 5u);
  REQUIRE(world.now() == SimTimePoint{} + SimDuration{10});
  for (std::size_t i = 0; i < spawned.size(); ++i) {
    const Probe *probe = enttRegistry.try_get<Probe>(toEntt(spawned[i]));
    REQUIRE(probe != nullptr);
    REQUIRE(probe->value == static_cast<int>(i));
  }
}

TEST_CASE("WorldState: const reference gives read-only access", "[world]") {
  WorldState world;
  world.entities().create();
  REQUIRE(world.advance(SimDuration{3}) == Status::kOk);

  const WorldState &ro = world;
  REQUIRE(ro.entities().aliveCount() == 1u);
  REQUIRE(ro.now() == SimTimePoint{} + SimDuration{3});
  (void)ro.environment(); // the const accessor exists and compiles
}

// ---------------------------------------------------------------------------
// Determinism
// ---------------------------------------------------------------------------

TEST_CASE("WorldState: identical operation sequences yield identical state",
          "[world]") {
  auto run = [](WorldState &world, std::vector<SimTimePoint> &observations) {
    std::vector<EntityId> ids;
    for (int i = 0; i < 10; ++i) {
      ids.push_back(world.entities().create());
    }
    REQUIRE(world.entities().destroy(ids[3]) == Status::kOk);
    REQUIRE(world.entities().destroy(ids[7]) == Status::kOk);
    REQUIRE(world.advance(SimDuration{42}) == Status::kOk);

    observations.push_back(world.now());
    for (const EntityId id : ids) {
      // Encode liveness as a comparable observation.
      observations.push_back(world.entities().valid(id)
                                 ? SimTimePoint{SimDuration{1}}
                                 : SimTimePoint{});
    }
  };

  WorldState w1;
  WorldState w2;
  std::vector<SimTimePoint> obs1;
  std::vector<SimTimePoint> obs2;
  run(w1, obs1);
  run(w2, obs2);

  REQUIRE(obs1 == obs2);
  REQUIRE(w1.entities().aliveCount() == w2.entities().aliveCount());
}
// ---------------------------------------------------------------------------
// Action registry (SIM-024)
// ---------------------------------------------------------------------------

TEST_CASE("WorldState: the action registry carries the builtin nine",
          "[world]") {
  WorldState world;

  // The constructor installs the engine-builtin vocabulary: exactly nine
  // (SIM-044 appends kAttack; SIM-045 appends kHide/kSearch), ids 1..9
  // in declaration order (fixed install order -> fixed ids — the
  // determinism pin at world scale).
  REQUIRE(world.actions().definitionCount() == 9u);
  const ActionKind expected[] = {ActionKind::kMove,   ActionKind::kOpenDoor,
                                 ActionKind::kCloseDoor, ActionKind::kWait,
                                 ActionKind::kFollow, ActionKind::kStop,
                                 ActionKind::kAttack, ActionKind::kHide,
                                 ActionKind::kSearch};
  for (std::size_t i = 0; i < 9; ++i) {
    const ActionId id(i + 1);
    REQUIRE(world.actions().has(id));
    const ActionDefinition *def = world.actions().get(id);
    REQUIRE(def != nullptr);
    REQUIRE(def->kind == expected[i]);
    REQUIRE(def->estimatedDuration == kActionDurationEstimates[i]);
    REQUIRE(def->estimatedCost == kActionCostEstimates[i]);
    REQUIRE(def->interruptionPolicy == kActionInterruptionPolicies[i]);
  }

  // Id stability across worlds: a second world's registry is identical,
  // and its instances are distinct (ownership: the registry is world-held
  // state, like every other category).
  WorldState other;
  REQUIRE(other.actions().definitionCount() == 9u);
  REQUIRE(&world.actions() != &other.actions());
  REQUIRE(world.actions().get(ActionId{1})->kind ==
          other.actions().get(ActionId{1})->kind);

  // The registry is the extension surface: registration extends, never
  // renumbers (the M6 scenario-action path, proposal D9).
  ActionDefinition custom;
  custom.kind = ActionKind::kWait;
  ActionId customId;
  REQUIRE(world.actions().add(custom, customId) == Status::kOk);
  REQUIRE(customId.raw() == 10);
  REQUIRE(world.actions().definitionCount() == 10u);
  REQUIRE_FALSE(other.actions().has(customId));

  // Const access gives read-only discovery (the ownership contract's
  // access pattern).
  const WorldState &constWorld = world;
  REQUIRE(constWorld.actions().definitionCount() == 10u);
  REQUIRE(constWorld.actions().get(ActionId{10}) != nullptr);
}
