// SIM-007: test-harness tests.
//
// Covers the ticket's acceptance criteria: a simulation can be created and
// advanced without rendering or external services (every test here — no
// I/O exists anywhere in the path), world and agent state can be inspected
// (spawn/probe tests), a failing test carries its reproduction context
// (SIM_HARNESS_CONTEXT + diagnostics, proposal §4.4), and the smoke test
// constructs and advances an empty world. See
// docs/proposals/sim-007-test-harness.md §9.

#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

using namespace barricade;
using test::SimHarness;

namespace {

// Named seeds: committed tests never rely on the harness default
// (proposal §5).
constexpr std::uint64_t kSmokeSeed = 0x5EED001ULL;
constexpr std::uint64_t kSpawnSeed = 0x5EED002ULL;
constexpr std::uint64_t kDeterminismSeed = 0x5EED003ULL;
constexpr std::uint64_t kDivergenceSeedA = 0x5EED004ULL;
constexpr std::uint64_t kDivergenceSeedB = 0x5EED005ULL;
constexpr std::uint64_t kDiagSeed = 0x5EED006ULL;
constexpr std::uint64_t kFailSeed = 0x5EED007ULL;
constexpr std::uint64_t kDirectTimeSeed = 0x5EED008ULL;
constexpr std::uint64_t kRecorderSeed = 0x5EED009ULL;
constexpr std::uint64_t kLifecycleSeed = 0x5EED00AULL;
constexpr std::uint64_t kZeroSeed = 0x5EED00BULL;
constexpr std::uint64_t kDestroySeed = 0x5EED00CULL;

/// Stream key for the draw systems below (named per the SIM-006 convention:
/// systems draw through the world, keyed by a name fixed at the call site).
constexpr std::uint64_t kProbeStreamKey = 0xBADC0DEULL;

/// Test-local probe component: proves component ("agent") state is
/// inspectable through the harness's world, via the entt seam — the same
/// pattern test_world_state.cpp uses.
struct Probe {
  int value = 0;
};

/// Token -> entt handle (mirrors the registry's private conversion).
entt::entity toEntt(EntityId id) {
  return static_cast<entt::entity>(static_cast<std::uint32_t>(id.raw()));
}

/// What one seeded run produced (plain data — safe to return by value).
struct Run {
  std::vector<int> draws;           ///< Random draws, in step order.
  std::vector<EntityId> spawned;    ///< Entity ids, in spawn order.
  std::vector<EntityId> recorded;   ///< Recorded EntityCreated ids, in delivery order.
  SimTimePoint time{};              ///< Final simulation time.
};

/// One full seeded run: two spawns, then a system that draws from a named
/// random stream every step; ten steps. Used by the determinism tests.
///
/// Note: the harness constructed here lives inside the helper, so it cannot
/// carry SIM_HARNESS_CONTEXT (the scope rule of proposal §4.4); a failure
/// in this test reports the compared vectors, and the seeds are named
/// constants visible in this file.
Run runOnce(std::uint64_t seed) {
  Run result;
  SimHarness harness(seed);
  result.spawned.push_back(harness.spawn());
  result.spawned.push_back(harness.spawn());
  harness.addSystem([&result](WorldState &world) {
    result.draws.push_back(
        world.random().stream(kProbeStreamKey).uniformInt(0, 1000000));
  });
  REQUIRE(harness.runSteps(10) == Status::kOk);
  for (const test::EventRecorder::Entry &entry : harness.recorder().entries()) {
    if (const EntityCreated *created = std::get_if<EntityCreated>(&entry.event)) {
      result.recorded.push_back(created->entity);
    }
  }
  result.time = harness.world().now();
  return result;
}

} // namespace

// ---------------------------------------------------------------------------
// Acceptance criterion 4: the smoke test
// ---------------------------------------------------------------------------

TEST_CASE("SimHarness smoke: constructs and advances an empty world",
          "[harness]") {
  SimHarness harness(kSmokeSeed);
  SIM_HARNESS_CONTEXT(harness);

  REQUIRE(harness.runSteps(5) == Status::kOk);
  REQUIRE(harness.world().now() == SimTimePoint{} + SimDuration{5});
  REQUIRE(harness.world().entities().aliveCount() == 0u);
  REQUIRE(harness.recorder().entries().empty());
  REQUIRE(harness.world().events().pending() == 0u);
  REQUIRE(harness.stepCount() == 5);
  REQUIRE(harness.stepSize() == SimDuration{1});
  REQUIRE(harness.seed() == kSmokeSeed);
}

// ---------------------------------------------------------------------------
// Acceptance criterion 2: inspect world and agent state
// ---------------------------------------------------------------------------

TEST_CASE("SimHarness: spawns entities and inspects state through the world",
          "[harness]") {
  SimHarness harness(kSpawnSeed);
  SIM_HARNESS_CONTEXT(harness);

  EntityId a = harness.spawn();
  EntityId b = harness.spawn();
  REQUIRE(a.valid());
  REQUIRE(b.valid());
  REQUIRE(a != b);
  REQUIRE(harness.world().entities().aliveCount() == 2u);

  // Component ("agent") state through the world's entt seam (SIM-002).
  auto &enttRegistry = harness.world().entities().enttRegistry();
  enttRegistry.emplace<Probe>(toEntt(a), Probe{7});
  const Probe *probe = enttRegistry.try_get<Probe>(toEntt(a));
  REQUIRE(probe != nullptr);
  REQUIRE(probe->value == 7);

  REQUIRE(harness.destroy(b) == Status::kOk);
  REQUIRE_FALSE(harness.world().entities().valid(b));
  REQUIRE(harness.world().entities().aliveCount() == 1u);
}

// ---------------------------------------------------------------------------
// Deterministic seed selection / repeatable runs
// ---------------------------------------------------------------------------

TEST_CASE("SimHarness: the same seed replays the same run", "[harness]") {
  const Run first = runOnce(kDeterminismSeed);
  const Run second = runOnce(kDeterminismSeed);

  REQUIRE(first.draws == second.draws);
  REQUIRE(first.spawned == second.spawned);
  REQUIRE(first.recorded == second.recorded);
  REQUIRE(first.time == second.time);
  REQUIRE(first.draws.size() == 10u); // the run actually drew
}

TEST_CASE("SimHarness: different seeds diverge where randomness is drawn",
          "[harness]") {
  // Same operations, two seeds; the draw sequences must differ. With 10
  // draws from 10^6 values, a collision has probability ~1e-54 — treated
  // as deterministic for test purposes (proposal §9).
  auto drawsFor = [](std::uint64_t seed) {
    std::vector<int> draws;
    SimHarness harness(seed);
    harness.addSystem([&draws](WorldState &world) {
      draws.push_back(
          world.random().stream(kProbeStreamKey).uniformInt(0, 1000000));
    });
    REQUIRE(harness.runSteps(10) == Status::kOk);
    return draws;
  };

  REQUIRE(drawsFor(kDivergenceSeedA) != drawsFor(kDivergenceSeedB));
}

// ---------------------------------------------------------------------------
// Acceptance criterion 3: reproduction information
// ---------------------------------------------------------------------------

TEST_CASE("SimHarness: diagnostics carry the seed and the journal",
          "[harness]") {
  SimHarness harness(kDiagSeed);
  SIM_HARNESS_CONTEXT(harness);

  EntityId e = harness.spawn();
  REQUIRE(harness.step() == Status::kOk);

  const std::string diag = harness.diagnostics();
  CHECK(diag.find("seed=" + std::to_string(kDiagSeed)) != std::string::npos);
  CHECK(diag.find("spawn id=" + std::to_string(e.raw())) != std::string::npos);
  CHECK(diag.find("step #1 -> ok") != std::string::npos);
  // Journal order: construction, spawn, step.
  CHECK(diag.find("harness: seed=") < diag.find("spawn id="));
  CHECK(diag.find("spawn id=") < diag.find("step #1"));
}

// ---------------------------------------------------------------------------
// Failure paths
// ---------------------------------------------------------------------------

TEST_CASE("SimHarness: failed steps are reported and time never moves",
          "[harness]") {
  // Non-positive step size: the scheduler rejects every step (SIM-004).
  SimHarness broken(kFailSeed, SimDuration{0});
  SIM_HARNESS_CONTEXT(broken);
  const SimTimePoint before = broken.world().now();
  REQUIRE(broken.step() == Status::kFailure);
  REQUIRE(broken.world().now() == before);
  REQUIRE(broken.stepCount() == 1); // attempts are counted (proposal §4.2)
  REQUIRE(broken.runSteps(3) == Status::kFailure);
  REQUIRE(broken.stepCount() == 2); // runSteps stops at the first failure
  REQUIRE(broken.world().now() == before);
  REQUIRE(broken.runSteps(-1) == Status::kFailure);
  REQUIRE(broken.stepCount() == 2); // a rejected runSteps runs nothing

  // Zero steps: a valid no-op run.
  SimHarness zero(kZeroSeed);
  SIM_HARNESS_CONTEXT(zero);
  REQUIRE(zero.runSteps(0) == Status::kOk);
  REQUIRE(zero.stepCount() == 0);
  REQUIRE(zero.world().now() == SimTimePoint{});

  // Direct time movement: negative deltas fail, zero deltas are no-ops.
  SimHarness harness(kDirectTimeSeed);
  SIM_HARNESS_CONTEXT(harness);
  REQUIRE(harness.advanceBy(SimDuration{-5}) == Status::kFailure);
  REQUIRE(harness.world().now() == SimTimePoint{});
  REQUIRE(harness.advanceBy(SimDuration{0}) == Status::kOk);
  REQUIRE(harness.world().now() == SimTimePoint{});
  REQUIRE(harness.advanceBy(SimDuration{3}) == Status::kOk);
  REQUIRE(harness.world().now() == SimTimePoint{} + SimDuration{3});
}

// ---------------------------------------------------------------------------
// Event capture
// ---------------------------------------------------------------------------

TEST_CASE("EventRecorder: records deliveries in order, with timestamps",
          "[harness]") {
  SimHarness harness(kRecorderSeed);
  SIM_HARNESS_CONTEXT(harness);

  EntityId a = harness.spawn();
  EntityId b = harness.spawn();
  // Queued by the lifecycle bridge; not delivered until a resolve.
  REQUIRE(harness.world().events().pending() == 2u);
  REQUIRE(harness.recorder().entries().empty()); // pending != recorded

  REQUIRE(harness.runSteps(1) == Status::kOk);
  REQUIRE(harness.world().events().pending() == 0u);

  const auto &entries = harness.recorder().entries();
  REQUIRE(entries.size() == 2u);
  REQUIRE(entries.at(0).when == SimTimePoint{} + SimDuration{1});
  REQUIRE(entries.at(1).when == SimTimePoint{} + SimDuration{1});
  const auto created = harness.recorder().ofType<EntityCreated>();
  REQUIRE(created.size() == 2u);
  REQUIRE(created[0].entity == a); // publication order preserved
  REQUIRE(created[1].entity == b);

  // A second publication with no resolve stays pending, unrecorded.
  EntityId c = harness.spawn();
  REQUIRE(harness.world().events().pending() == 1u);
  REQUIRE(harness.recorder().entries().size() == 2u);
  // Direct resolve (SIM-005 allows it outside the scheduler): recorded at
  // the current time — time does not move without a step.
  harness.world().events().resolve(harness.world());
  REQUIRE(harness.recorder().entries().size() == 3u);
  REQUIRE(harness.recorder().entries().at(2).when ==
          SimTimePoint{} + SimDuration{1});
  const auto afterResolve = harness.recorder().ofType<EntityCreated>();
  REQUIRE(afterResolve.size() == 3u);
  REQUIRE(afterResolve[2].entity == c);

  harness.recorder().clear();
  REQUIRE(harness.recorder().entries().empty());
}

TEST_CASE("EventRecorder: records EntityDestroyed too (the catalog fold)",
          "[harness]") {
  SimHarness harness(kDestroySeed);
  SIM_HARNESS_CONTEXT(harness);

  EntityId e = harness.spawn();
  REQUIRE(harness.runSteps(1) == Status::kOk);
  REQUIRE(harness.destroy(e) == Status::kOk);
  REQUIRE(harness.runSteps(1) == Status::kOk);

  // A second catalog type is recorded by the same fold — the auto-sync is
  // not just EntityCreated.
  const auto destroyed = harness.recorder().ofType<EntityDestroyed>();
  REQUIRE(destroyed.size() == 1u);
  REQUIRE(destroyed[0].entity == e);
  const auto created = harness.recorder().ofType<EntityCreated>();
  REQUIRE(created.size() == 1u);
  REQUIRE(created[0].entity == e);
}

TEST_CASE("EventRecorder: late subscribe records pending; double records twice",
          "[harness]") {
  // Standalone use (no harness — so no SIM_HARNESS_CONTEXT; the failure
  // context here is the world's own state, and the seed is the world's
  // default): pins the two subscription semantics documented in
  // event_recorder.hpp.
  WorldState world;
  test::EventRecorder recorder;

  // An event queued *before* the subscription is recorded when it resolves.
  EntityId e = world.entities().create();
  REQUIRE(world.events().pending() == 1u);
  recorder.subscribe(world.events());
  world.events().resolve(world);
  REQUIRE(recorder.entries().size() == 1u);
  REQUIRE(recorder.entries().at(0).when == SimTimePoint{});
  const auto created = recorder.ofType<EntityCreated>();
  REQUIRE(created.size() == 1u);
  REQUIRE(created[0].entity == e);

  // Subscribing the same recorder twice records each delivery twice
  // (list, not set — the SIM-004/005 philosophy).
  recorder.subscribe(world.events());
  world.entities().create();
  world.events().resolve(world);
  REQUIRE(recorder.entries().size() == 3u); // 1 + the same event twice
}

TEST_CASE("AppendLog: append order, reads, and out-of-range throws",
          "[harness]") {
  test::AppendLog<int> log;
  REQUIRE(log.empty());
  log.append(10);
  log.append(20);
  log.append(30);
  REQUIRE(log.size() == 3u);
  REQUIRE(log.at(0) == 10);
  REQUIRE(log.at(2) == 30);
  // Out-of-range is a programming error in test code, not an expected
  // failure: it throws (documented in append_log.hpp).
  REQUIRE_THROWS_AS(log.at(3), std::out_of_range);
  log.clear();
  REQUIRE(log.empty());
}

// ---------------------------------------------------------------------------
// Full step lifecycle through the harness (the worked example for later
// tickets: tasks, systems and events compose in one seeded run)
// ---------------------------------------------------------------------------

TEST_CASE("SimHarness: tasks and systems run through the step lifecycle",
          "[harness]") {
  SimHarness harness(kLifecycleSeed);
  SIM_HARNESS_CONTEXT(harness);

  int systemRuns = 0;
  int taskRuns = 0;
  SimTimePoint taskTime{};

  harness.addSystem([&systemRuns](WorldState &) { ++systemRuns; });
  harness.schedule(
      SimTimePoint{} + SimDuration{2},
      [&](WorldState &) {
        ++taskRuns;
        taskTime = harness.world().now();
      });

  // The risky assertion carries a mid-run diagnostics dump (proposal
  // §4.4): on failure the report shows the journal up to this point.
  INFO(harness.diagnostics());
  REQUIRE(harness.runSteps(3) == Status::kOk);
  REQUIRE(systemRuns == 3);              // every step
  REQUIRE(taskRuns == 1);                // one-shot
  REQUIRE(taskTime == SimTimePoint{} + SimDuration{2}); // fired when due
}