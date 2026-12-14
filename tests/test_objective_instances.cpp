// SIM-018: Objective instance and lifecycle tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan
// of docs/proposals/sim-018-objective-instances.md: instances are made
// only through startObjective (creation contract enforced by the id
// guard); the lifecycle transitions are explicit and total (the §3.3
// table is the spec — every (operation, status) pair has a defined
// outcome); temporary interruption preserves the objective (AC2);
// invalid objectives are identified by a const world-side query and
// ended through the normal abandon path (AC3); and objective state is
// independent of plan and action state — structurally (the header's
// include list) and behaviourally (movement keeps running under
// suspension, AC4). Also pins D10 (persistence is carried, not yet
// differential) and the value semantics of the instance.
// See docs/systems/objectives.md.

#include "barricade/world/objective_instance.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the instance suites (committed tests use explicit
/// named seeds, per the harness convention).
constexpr std::uint64_t kObjectiveInstancesSeed = 0x0B5EEDC0DEULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the orders suite's shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

/// Register a room in a world's blueprint.
RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

/// Add a character definition to a world's catalog; returns its id.
AgentDefinitionId addDefinition(WorldState &world,
                                const std::string &name = "Guard") {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, CharacterProperties{}},
                               id) == Status::kOk);
  return id;
}

/// A definition of the given type with the SIM-017 member defaults.
ObjectiveDefinition defOf(ObjectiveType type,
                          ObjectivePersistence persistence =
                              ObjectivePersistence::kPersistent) {
  ObjectiveDefinition def;
  def.type = type;
  def.persistence = persistence;
  return def;
}

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// Two 10×10 rooms sharing an edge with one door at t = 0.5, the
/// blueprint compiled and updateMovement registered (the orders
/// suite's TwoRooms shape) — most cases only need room A; the
/// movement-under-suspension case needs the full pair.
struct ObjectiveWorld {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;

  ObjectiveWorld() : harness(kObjectiveInstancesSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    harness.addSystem(updateMovement);
  }

  WorldState &world() { return harness.world(); }
  const EventRecorder &recorder() const { return harness.recorder(); }

  CharacterId spawnGuard(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }

  /// Flush every queued event (spawn's EntityCreated included) so
  /// `pending() == 0` is a clean baseline for "nothing was published".
  void resolveAll() { world().events().resolve(world()); }
};

/// A hand-made instance for query-only cases (checkObjectiveValidity
/// answers about the target it holds; the id guard is a *transition*
/// contract, not a query precondition).
ObjectiveInstance probeWith(ObjectiveTarget target) {
  ObjectiveInstance probe{};
  probe.id = ObjectiveId(77);
  probe.target = std::move(target);
  return probe;
}

/// A made instance driven into the given status (via the real
/// transitions, so every setup path is itself exercised), with the
/// setup's events flushed.
ObjectiveInstance makeIn(WorldState &world, ObjectiveWorld &fx, CharacterId owner,
                         ObjectiveStatus status) {
  ObjectiveInstance inst;
  REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                         defOf(ObjectiveType::kStay), StayTarget{},
                         ObjectiveSource::kPlayer) ==
          ObjectiveStartResult::kStarted);
  if (status == ObjectiveStatus::kSuspended) {
    REQUIRE(suspendObjective(world, inst) == ObjectiveTransitionResult::kApplied);
  } else if (status == ObjectiveStatus::kCompleted) {
    REQUIRE(completeObjective(world, inst) == ObjectiveTransitionResult::kApplied);
  } else if (status == ObjectiveStatus::kAbandoned) {
    REQUIRE(abandonObjective(world, inst, ObjectiveAbandonReason::kExplicit) ==
            ObjectiveTransitionResult::kApplied);
  }
  REQUIRE(inst.status == status);
  fx.resolveAll();
  return inst;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Start creates, and says so
// ---------------------------------------------------------------------------

TEST_CASE("Objectives: start creates an active instance for every kind",
          "[objective]") {
  ObjectiveWorld fx;
  WorldState &world = fx.world();
  CharacterId owner = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  fx.resolveAll(); // flush the spawn's EntityCreated

  SECTION("kMoveToLocation") {
    ObjectiveDefinition def = defOf(ObjectiveType::kMoveToLocation);
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1), def,
                           RoomTarget{fx.roomA}, ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(inst.id == ObjectiveId(1));
    REQUIRE(inst.owner == owner);
    REQUIRE(inst.definition.type == ObjectiveType::kMoveToLocation);
    REQUIRE(inst.definition.priorityDefault == 0.0f);
    REQUIRE(inst.definition.urgencyDefault == 0.0f);
    REQUIRE(inst.definition.persistence == ObjectivePersistence::kPersistent);
    REQUIRE(std::holds_alternative<RoomTarget>(inst.target));
    REQUIRE(std::get<RoomTarget>(inst.target).room == fx.roomA);
    REQUIRE(inst.status == ObjectiveStatus::kActive);
    REQUIRE(inst.progress == 0.0f);
    REQUIRE(inst.source == ObjectiveSource::kPlayer);
    REQUIRE(inst.startedAt == world.now());
    REQUIRE(world.events().pending() == 1u);
    fx.resolveAll();
    const auto started = fx.recorder().ofType<ObjectiveStarted>();
    REQUIRE(started.size() == 1u);
    REQUIRE(started[0].objective == ObjectiveId(1));
    REQUIRE(started[0].owner == owner);
  }

  SECTION("kFollow") {
    CharacterId followed = fx.spawnGuard(fx.roomB, {15.0f, 5.0f});
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(2),
                           defOf(ObjectiveType::kFollow),
                           EntityTarget{followed},
                           ObjectiveSource::kInternal) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(std::holds_alternative<EntityTarget>(inst.target));
    REQUIRE(std::get<EntityTarget>(inst.target).entity == followed);
    REQUIRE(inst.source == ObjectiveSource::kInternal);
    REQUIRE(inst.status == ObjectiveStatus::kActive);
  }

  SECTION("kStay") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(3),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(std::holds_alternative<StayTarget>(inst.target));
    REQUIRE(inst.status == ObjectiveStatus::kActive);
  }

  SECTION("kInvestigate") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(4),
                           defOf(ObjectiveType::kInvestigate),
                           PointTarget{Vec2{3.5f, -2.25f}},
                           ObjectiveSource::kInternal) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(std::holds_alternative<PointTarget>(inst.target));
    REQUIRE(std::get<PointTarget>(inst.target).point.x == 3.5f);
    REQUIRE(std::get<PointTarget>(inst.target).point.y == -2.25f);
  }

  SECTION("kAvoidArea") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(5),
                           defOf(ObjectiveType::kAvoidArea),
                           AreaTarget{Vec2{0.0f, 0.0f}, 4.0f},
                           ObjectiveSource::kInternal) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(std::holds_alternative<AreaTarget>(inst.target));
    REQUIRE(std::get<AreaTarget>(inst.target).radius == 4.0f);
  }

  SECTION("the definition is copied by value") {
    ObjectiveDefinition def = defOf(ObjectiveType::kStay);
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(6), def, StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    // Mutating the source definition afterwards touches nothing (SIM-017
    // D2's by-value guarantee, instance scale).
    def.priorityDefault = 99.0f;
    def.persistence = ObjectivePersistence::kTransient;
    REQUIRE(inst.definition.priorityDefault == 0.0f);
    REQUIRE(inst.definition.persistence == ObjectivePersistence::kPersistent);
  }

  SECTION("every start publishes exactly one ObjectiveStarted") {
    for (std::uint64_t n = 1; n <= 5; ++n) {
      ObjectiveInstance inst;
      REQUIRE(startObjective(world, inst, owner, ObjectiveId(n),
                             defOf(ObjectiveType::kStay), StayTarget{},
                             ObjectiveSource::kPlayer) ==
              ObjectiveStartResult::kStarted);
    }
    REQUIRE(world.events().pending() == 5u);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ObjectiveStarted>().size() == 5u);
  }

  SECTION("start fully overwrites a reused out") {
    // §3.4: `out` is *fully populated* — a reused instance carries none
    // of its previous state into the made one (M17's mutant: start not
    // resetting progress).
    ObjectiveInstance out{};
    out.id = ObjectiveId(99);
    out.status = ObjectiveStatus::kCompleted;
    out.progress = 0.77f;
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(out.id == ObjectiveId(1));
    REQUIRE(out.status == ObjectiveStatus::kActive);
    REQUIRE(out.progress == 0.0f);
    REQUIRE(out.source == ObjectiveSource::kPlayer);
  }

  SECTION("startedAt is stamped from the world clock, not the epoch") {
    // Advance time first, so the stamp is observably not the
    // member-initialised default (M18's mutant: start not stamping).
    REQUIRE(fx.harness.advanceBy(SimDuration{5}) == Status::kOk);
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(inst.startedAt == world.now());
    REQUIRE(inst.startedAt != SimTimePoint{}); // non-epoch
  }
}

// ---------------------------------------------------------------------------
// 2. Start rejects, quietly
// ---------------------------------------------------------------------------

TEST_CASE("Objectives: start rejects invalid inputs without side effects",
          "[objective]") {
  ObjectiveWorld fx;
  WorldState &world = fx.world();
  CharacterId owner = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  // A plain (non-agent) registry entity: world objects are entities
  // (SIM-002 scope rule) but carry no AgentState.
  EntityId plain = world.entities().create();
  fx.resolveAll();

  // A sentinel-filled `out`: every rejection must leave it untouched.
  ObjectiveInstance out{};
  out.status = ObjectiveStatus::kAbandoned;
  out.progress = 0.77f;

  SECTION("kInvalidOwner") {
    // The invalid sentinel token.
    REQUIRE(startObjective(world, out, CharacterId(), ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kInvalidOwner);
    // A live entity that is not a character (fail-safe token check).
    REQUIRE(startObjective(world, out, CharacterId(plain.raw()), ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kInvalidOwner);
  }

  SECTION("kInvalidId") {
    REQUIRE(startObjective(world, out, owner, invalidId<ObjectiveId>(),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kInvalidId);
  }

  SECTION("kTargetKindMismatch") {
    // A kStay definition cannot carry a room target.
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), RoomTarget{fx.roomA},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetKindMismatch);
    // A kFollow definition cannot carry a point target.
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kFollow),
                           PointTarget{Vec2{1.0f, 2.0f}},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetKindMismatch);
    // A kCount (or garbage) type enumerator is not a real type.
    ObjectiveDefinition countDef = defOf(ObjectiveType::kStay);
    countDef.type = ObjectiveType::kCount;
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1), countDef,
                           StayTarget{}, ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetKindMismatch);
  }

  SECTION("kTargetInvalid") {
    // A live non-agent entity is no one's follow target (SIM-017 D4).
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kFollow), EntityTarget{plain},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    // A destroyed entity.
    CharacterId doomed = fx.spawnGuard(fx.roomB, {15.0f, 5.0f});
    REQUIRE(world.entities().destroy(doomed) == Status::kOk);
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kFollow),
                           EntityTarget{doomed}, ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    // A room that never existed.
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kMoveToLocation),
                           RoomTarget{RoomId(4242)},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    // Non-finite / negative geometry.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kInvestigate),
                           PointTarget{Vec2{nan, 0.0f}},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kInvestigate),
                           PointTarget{Vec2{0.0f, inf}},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kAvoidArea),
                           AreaTarget{Vec2{0.0f, 0.0f}, 0.0f},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kAvoidArea),
                           AreaTarget{Vec2{0.0f, 0.0f}, -1.0f},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kAvoidArea),
                           AreaTarget{Vec2{nan, 0.0f}, 1.0f},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    // Infinite radius: !(radius > 0) alone would accept +inf — the
    // finiteness check is the only rejection path (F1's mutant).
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kAvoidArea),
                           AreaTarget{Vec2{0.0f, 0.0f}, inf},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kAvoidArea),
                           AreaTarget{Vec2{0.0f, 0.0f}, -inf},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
  }

  SECTION("the validation order is fixed: first failure wins") {
    // Both owner-invalid and kind-mismatched: the owner check comes first.
    REQUIRE(startObjective(world, out, CharacterId(), ObjectiveId(1),
                           defOf(ObjectiveType::kStay), RoomTarget{fx.roomA},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kInvalidOwner);
    // Both owner-invalid and id-invalid: the owner check comes first.
    REQUIRE(startObjective(world, out, CharacterId(), invalidId<ObjectiveId>(),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kInvalidOwner);
    // Id-invalid and kind-mismatched (valid owner): id before kind.
    REQUIRE(startObjective(world, out, owner, invalidId<ObjectiveId>(),
                           defOf(ObjectiveType::kStay), RoomTarget{fx.roomA},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kInvalidId);
    // Kind-invalid and semantically-invalid (valid owner + id): kind
    // before semantics — a kStay definition carrying a malformed point
    // target reports the mismatch, not the geometry failure.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay),
                           PointTarget{Vec2{nan, 0.0f}},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetKindMismatch);
  }

  SECTION("rejections are quiet and leave `out` untouched") {
    // A battery of rejections across all four classes.
    REQUIRE(startObjective(world, out, CharacterId(), ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kInvalidOwner);
    REQUIRE(startObjective(world, out, owner, invalidId<ObjectiveId>(),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kInvalidId);
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), RoomTarget{fx.roomA},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetKindMismatch);
    REQUIRE(startObjective(world, out, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kFollow), EntityTarget{plain},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kTargetInvalid);
    // No event was published by any rejection (the world sees only what
    // happened), and the sentinel-filled `out` is bit-identical.
    REQUIRE(world.events().pending() == 0u);
    REQUIRE(out.status == ObjectiveStatus::kAbandoned);
    REQUIRE(out.progress == 0.77f);
    REQUIRE(!out.id.valid());
  }
}

// ---------------------------------------------------------------------------
// 3. Interruption preserves (AC2)
// ---------------------------------------------------------------------------

TEST_CASE("Objectives: suspend and resume preserve the objective",
          "[objective]") {
  ObjectiveWorld fx;
  WorldState &world = fx.world();
  CharacterId owner = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  fx.resolveAll();

  ObjectiveInstance inst;
  REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                         defOf(ObjectiveType::kMoveToLocation),
                         RoomTarget{fx.roomB}, ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
  // A consumer-written progress value: suspension must not touch it.
  inst.progress = 0.42f;
  const SimTimePoint startedAt = inst.startedAt;
  fx.resolveAll();

  SECTION("suspend preserves every tracked field") {
    REQUIRE(suspendObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kSuspended);
    REQUIRE(inst.id == ObjectiveId(1));
    REQUIRE(inst.owner == owner);
    REQUIRE(inst.definition.type == ObjectiveType::kMoveToLocation);
    REQUIRE(std::holds_alternative<RoomTarget>(inst.target));
    REQUIRE(std::get<RoomTarget>(inst.target).room == fx.roomB);
    REQUIRE(inst.progress == 0.42f);
    REQUIRE(inst.source == ObjectiveSource::kPlayer);
    REQUIRE(inst.startedAt == startedAt);
    REQUIRE(world.events().pending() == 1u);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ObjectiveSuspended>().size() == 1u);
  }

  SECTION("resume restores kActive and changes nothing else") {
    REQUIRE(suspendObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(resumeObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kActive);
    REQUIRE(inst.progress == 0.42f); // not reset
    REQUIRE(inst.startedAt == startedAt);
    REQUIRE(std::get<RoomTarget>(inst.target).room == fx.roomB);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ObjectiveResumed>().size() == 1u);
  }

  SECTION("a full suspend/resume/suspend cycle is identity modulo status") {
    REQUIRE(suspendObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(resumeObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(suspendObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kSuspended);
    REQUIRE(inst.id == ObjectiveId(1));
    REQUIRE(inst.owner == owner);
    REQUIRE(inst.definition.type == ObjectiveType::kMoveToLocation);
    REQUIRE(std::get<RoomTarget>(inst.target).room == fx.roomB);
    REQUIRE(inst.progress == 0.42f);
    REQUIRE(inst.source == ObjectiveSource::kPlayer);
    REQUIRE(inst.startedAt == startedAt);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ObjectiveSuspended>().size() == 2u);
    REQUIRE(fx.recorder().ofType<ObjectiveResumed>().size() == 1u);
  }
}

// ---------------------------------------------------------------------------
// 4. Independence, behaviourally (AC4)
// ---------------------------------------------------------------------------

TEST_CASE("Objectives: movement continues under a suspended objective",
          "[objective]") {
  ObjectiveWorld fx;
  WorldState &world = fx.world();
  CharacterId guard = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  fx.resolveAll();

  // An objective to reach room B, plus a committed route A → B.
  ObjectiveInstance inst;
  REQUIRE(startObjective(world, inst, guard, ObjectiveId(1),
                         defOf(ObjectiveType::kMoveToLocation),
                         RoomTarget{fx.roomB}, ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  REQUIRE(world.environment().findPath(fx.roomA, fx.roomB, path, edges) ==
          PathResult::kOk);
  REQUIRE(startMovement(world, guard, edges) == Status::kOk);

  // Suspend the objective mid-movement: the objective layer neither
  // sees nor steers the movement system.
  REQUIRE(suspendObjective(world, inst) == ObjectiveTransitionResult::kApplied);
  REQUIRE(fx.harness.runSteps(15) == Status::kOk);

  // The movement ran to completion...
  REQUIRE(fx.recorder().ofType<MovementCompleted>().size() == 1u);
  REQUIRE(findCharacter(world, guard)->agent.room == fx.roomB);
  // ...while the suspended objective is untouched.
  REQUIRE(inst.status == ObjectiveStatus::kSuspended);
  REQUIRE(inst.id == ObjectiveId(1));
  REQUIRE(inst.owner == guard);
  REQUIRE(std::get<RoomTarget>(inst.target).room == fx.roomB);
  REQUIRE(inst.progress == 0.0f);
  // And the only objective events are the start and the suspension.
  REQUIRE(fx.recorder().ofType<ObjectiveStarted>().size() == 1u);
  REQUIRE(fx.recorder().ofType<ObjectiveSuspended>().size() == 1u);
  REQUIRE(fx.recorder().ofType<ObjectiveResumed>().size() == 0u);

  // Resuming after the fact works as always.
  REQUIRE(resumeObjective(world, inst) == ObjectiveTransitionResult::kApplied);
  REQUIRE(inst.status == ObjectiveStatus::kActive);
}

// ---------------------------------------------------------------------------
// 5. Terminals absorb; garbage stays out (AC1)
// ---------------------------------------------------------------------------

TEST_CASE("Objectives: terminals absorb and garbage stays out",
          "[objective]") {
  ObjectiveWorld fx;
  WorldState &world = fx.world();
  CharacterId owner = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  fx.resolveAll();

  SECTION("complete is terminal and absorbing") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(completeObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kCompleted);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ObjectiveCompleted>().size() == 1u);
    // Every further transition is rejected, silently.
    REQUIRE(suspendObjective(world, inst) ==
            ObjectiveTransitionResult::kWrongStatus);
    REQUIRE(resumeObjective(world, inst) ==
            ObjectiveTransitionResult::kWrongStatus);
    REQUIRE(completeObjective(world, inst) ==
            ObjectiveTransitionResult::kWrongStatus);
    REQUIRE(abandonObjective(world, inst, ObjectiveAbandonReason::kExplicit) ==
            ObjectiveTransitionResult::kWrongStatus);
    REQUIRE(inst.status == ObjectiveStatus::kCompleted);
    REQUIRE(world.events().pending() == 0u);
  }

  SECTION("abandon from active carries its reason") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(abandonObjective(world, inst, ObjectiveAbandonReason::kExplicit) ==
            ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kAbandoned);
    fx.resolveAll();
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == ObjectiveId(1));
    REQUIRE(abandoned[0].owner == owner);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kExplicit);
    // Double-abandon is rejected.
    REQUIRE(abandonObjective(world, inst, ObjectiveAbandonReason::kExplicit) ==
            ObjectiveTransitionResult::kWrongStatus);
    REQUIRE(world.events().pending() == 0u);
  }

  SECTION("abandon is defined from suspended; complete is not") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(suspendObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    // Completion is the outcome of pursuit; a suspended objective is
    // not being pursued.
    REQUIRE(completeObjective(world, inst) ==
            ObjectiveTransitionResult::kWrongStatus);
    REQUIRE(inst.status == ObjectiveStatus::kSuspended);
    // Abandonment is the general exit: defined from both non-terminals.
    REQUIRE(abandonObjective(world, inst, ObjectiveAbandonReason::kExplicit) ==
            ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kAbandoned);
  }

  SECTION("a default-constructed instance is rejected by every transition") {
    // The creation contract, enforced: the id guard comes first, because
    // kActive is the status enum's zero value and a garbage instance
    // must never read as active.
    ObjectiveInstance garbage{};
    REQUIRE(garbage.status == ObjectiveStatus::kActive); // zero-init reads active
    REQUIRE(suspendObjective(world, garbage) ==
            ObjectiveTransitionResult::kInvalidInstance);
    REQUIRE(resumeObjective(world, garbage) ==
            ObjectiveTransitionResult::kInvalidInstance);
    REQUIRE(completeObjective(world, garbage) ==
            ObjectiveTransitionResult::kInvalidInstance);
    REQUIRE(abandonObjective(world, garbage, ObjectiveAbandonReason::kExplicit) ==
            ObjectiveTransitionResult::kInvalidInstance);
    REQUIRE(garbage.status == ObjectiveStatus::kActive); // untouched
    REQUIRE(world.events().pending() == 0u);
  }

  SECTION("the transition matrix is total: every (operation, status) cell") {
    // The §3.3 table is the spec, so every cell of the matrix has a
    // defined outcome — asserted cell by cell, so a refactor that made
    // any rejection a no-op success (or vice versa) fails here.
    // Columns: suspend, resume, complete, abandon.
    constexpr std::pair<ObjectiveStatus,
                        std::array<ObjectiveTransitionResult, 4>> kMatrix[] = {
        {ObjectiveStatus::kActive,
         {ObjectiveTransitionResult::kApplied, ObjectiveTransitionResult::kWrongStatus,
          ObjectiveTransitionResult::kApplied, ObjectiveTransitionResult::kApplied}},
        {ObjectiveStatus::kSuspended,
         {ObjectiveTransitionResult::kWrongStatus, ObjectiveTransitionResult::kApplied,
          ObjectiveTransitionResult::kWrongStatus, ObjectiveTransitionResult::kApplied}},
        {ObjectiveStatus::kCompleted,
         {ObjectiveTransitionResult::kWrongStatus, ObjectiveTransitionResult::kWrongStatus,
          ObjectiveTransitionResult::kWrongStatus, ObjectiveTransitionResult::kWrongStatus}},
        {ObjectiveStatus::kAbandoned,
         {ObjectiveTransitionResult::kWrongStatus, ObjectiveTransitionResult::kWrongStatus,
          ObjectiveTransitionResult::kWrongStatus, ObjectiveTransitionResult::kWrongStatus}},
    };
    for (const auto &row : kMatrix) {
      CAPTURE(static_cast<int>(row.first));
      const ObjectiveInstance base = makeIn(world, fx, owner, row.first);
      const auto &expected = row.second;
      // The resulting status per applied transition (rejections leave it).
      const auto expectStatus = [](ObjectiveStatus from,
                                   ObjectiveTransitionResult result,
                                   ObjectiveStatus to) {
        return result == ObjectiveTransitionResult::kApplied ? to : from;
      };
      // suspend
      {
        ObjectiveInstance inst = base;
        REQUIRE(suspendObjective(world, inst) == expected[0]);
        REQUIRE(inst.status == expectStatus(row.first, expected[0],
                                            ObjectiveStatus::kSuspended));
        if (expected[0] == ObjectiveTransitionResult::kApplied) {
          fx.resolveAll();
        } else {
          REQUIRE(world.events().pending() == 0u);
        }
      }
      // resume
      {
        ObjectiveInstance inst = base;
        REQUIRE(resumeObjective(world, inst) == expected[1]);
        REQUIRE(inst.status == expectStatus(row.first, expected[1],
                                            ObjectiveStatus::kActive));
        if (expected[1] == ObjectiveTransitionResult::kApplied) {
          fx.resolveAll();
        } else {
          REQUIRE(world.events().pending() == 0u);
        }
      }
      // complete
      {
        ObjectiveInstance inst = base;
        REQUIRE(completeObjective(world, inst) == expected[2]);
        REQUIRE(inst.status == expectStatus(row.first, expected[2],
                                            ObjectiveStatus::kCompleted));
        if (expected[2] == ObjectiveTransitionResult::kApplied) {
          fx.resolveAll();
        } else {
          REQUIRE(world.events().pending() == 0u);
        }
      }
      // abandon
      {
        ObjectiveInstance inst = base;
        REQUIRE(abandonObjective(world, inst,
                                 ObjectiveAbandonReason::kExplicit) == expected[3]);
        REQUIRE(inst.status == expectStatus(row.first, expected[3],
                                            ObjectiveStatus::kAbandoned));
        if (expected[3] == ObjectiveTransitionResult::kApplied) {
          fx.resolveAll();
        } else {
          REQUIRE(world.events().pending() == 0u);
        }
      }
    }
  }

  SECTION("progress reaching 1.0 auto-completes nothing") {
    // D8: *what counts as done* is a planner/executor judgement;
    // completion is the explicit transition's report, never a number's.
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    inst.progress = 1.0f;
    REQUIRE(inst.status == ObjectiveStatus::kActive);
    REQUIRE(checkObjectiveValidity(world, inst) == ObjectiveValidity::kValid);
    // The only way out is an explicit transition.
    REQUIRE(completeObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kCompleted);
  }
}

// ---------------------------------------------------------------------------
// 6. Validity rules (AC3)
// ---------------------------------------------------------------------------

TEST_CASE("Objectives: validity tracks the live world, not memory",
          "[objective]") {
  ObjectiveWorld fx;
  WorldState &world = fx.world();
  CharacterId owner = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  EntityId plain = world.entities().create();
  fx.resolveAll();

  SECTION("kStay is never invalid") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(checkObjectiveValidity(world, inst) == ObjectiveValidity::kValid);
    REQUIRE(world.entities().destroy(plain) == Status::kOk);
    REQUIRE(checkObjectiveValidity(world, inst) == ObjectiveValidity::kValid);
  }

  SECTION("kFollow: destruction invalidates, movement does not") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kFollow),
                           EntityTarget{owner}, ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(checkObjectiveValidity(world, inst) == ObjectiveValidity::kValid);
    // The target moved: still the entity the goal is about — replanning
    // is SIM-025's, invalidation is not.
    REQUIRE(setLocation(world, owner, fx.roomB, {15.0f, 5.0f}) == Status::kOk);
    REQUIRE(checkObjectiveValidity(world, inst) == ObjectiveValidity::kValid);
    // The target was destroyed: now it is invalid.
    REQUIRE(world.entities().destroy(owner) == Status::kOk);
    REQUIRE(checkObjectiveValidity(world, inst) ==
            ObjectiveValidity::kEntityDestroyed);
    // The composed end path (D4): identify, then abandon with the reason.
    REQUIRE(abandonObjective(world, inst,
                             ObjectiveAbandonReason::kTargetInvalid) ==
            ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kAbandoned);
    fx.resolveAll();
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kTargetInvalid);
  }

  SECTION("room validity reads the blueprint") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kMoveToLocation),
                           RoomTarget{fx.roomA}, ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(checkObjectiveValidity(world, inst) == ObjectiveValidity::kValid);
    // A probe instance with a room that never existed (the query
    // answers about the target it holds; creation rejection covers the
    // same rule at start time — case 2).
    REQUIRE(checkObjectiveValidity(world, probeWith(RoomTarget{RoomId(4242)})) ==
            ObjectiveValidity::kRoomMissing);
    // The authority choice is observable only on a room the compiled
    // environment does not know: a room added to the blueprint *after*
    // compile is present in the blueprint and absent from
    // roomsRuntime() — blueprint validity, not environment validity
    // (proposal §3.6; M07's mutant switched to roomsRuntime()).
    RoomId roomC = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    REQUIRE(world.environment().roomsRuntime().count(roomC) == 0u);
    ObjectiveInstance instC;
    REQUIRE(startObjective(world, instC, owner, ObjectiveId(2),
                           defOf(ObjectiveType::kMoveToLocation),
                           RoomTarget{roomC}, ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(checkObjectiveValidity(world, instC) == ObjectiveValidity::kValid);
  }

  SECTION("geometry validity is finiteness and positive radius") {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    // Valid probes.
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(PointTarget{Vec2{1.0f, 2.0f}})) ==
            ObjectiveValidity::kValid);
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(AreaTarget{Vec2{0.0f, 0.0f}, 1.0f})) ==
            ObjectiveValidity::kValid);
    // Invalid probes.
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(PointTarget{Vec2{nan, 0.0f}})) ==
            ObjectiveValidity::kMalformedGeometry);
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(PointTarget{Vec2{0.0f, inf}})) ==
            ObjectiveValidity::kMalformedGeometry);
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(AreaTarget{Vec2{nan, 0.0f}, 1.0f})) ==
            ObjectiveValidity::kMalformedGeometry);
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(AreaTarget{Vec2{0.0f, 0.0f}, 0.0f})) ==
            ObjectiveValidity::kMalformedGeometry);
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(AreaTarget{Vec2{0.0f, 0.0f}, -1.0f})) ==
            ObjectiveValidity::kMalformedGeometry);
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(AreaTarget{Vec2{0.0f, 0.0f}, nan})) ==
            ObjectiveValidity::kMalformedGeometry);
    // ±inf radius: the finiteness check, not the > 0 comparison, is
    // what rejects it (M11's surviving mutant).
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(AreaTarget{Vec2{0.0f, 0.0f}, inf})) ==
            ObjectiveValidity::kMalformedGeometry);
    REQUIRE(checkObjectiveValidity(world,
                                   probeWith(AreaTarget{Vec2{0.0f, 0.0f}, -inf})) ==
            ObjectiveValidity::kMalformedGeometry);
  }

  SECTION("resume is mechanical: it never auto-terminates a dead target") {
    // D4's strongest counter-argument, pinned: resume is the natural
    // re-check point, but making it auto-terminate would turn an
    // interruption cycle into a hidden destruction path (AC2's fear).
    // The holder composes query → abandon around its own policy; the
    // transition itself changes nothing but the status.
    CharacterId followed = fx.spawnGuard(fx.roomB, {15.0f, 5.0f});
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kFollow),
                           EntityTarget{followed},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(suspendObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    // The target dies during the suspension.
    REQUIRE(world.entities().destroy(followed) == Status::kOk);
    REQUIRE(checkObjectiveValidity(world, inst) ==
            ObjectiveValidity::kEntityDestroyed);
    // Resume still applies — mechanically.
    REQUIRE(resumeObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kActive);
    REQUIRE(std::get<EntityTarget>(inst.target).entity == followed);
    fx.resolveAll();
    REQUIRE(fx.recorder().ofType<ObjectiveResumed>().size() == 1u);
    // The ending is the holder's explicit, composed decision.
    REQUIRE(abandonObjective(world, inst,
                             ObjectiveAbandonReason::kTargetInvalid) ==
            ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kAbandoned);
  }

  SECTION("the query is const, silent and uncached") {
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kStay), StayTarget{},
                           ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
    fx.resolveAll(); // flush the start's event: the baseline is "nothing new"
    const ObjectiveInstance before = inst;
    REQUIRE(checkObjectiveValidity(world, inst) == ObjectiveValidity::kValid);
    REQUIRE(checkObjectiveValidity(world, inst) == ObjectiveValidity::kValid);
    // Repeated queries change nothing and publish nothing.
    REQUIRE(inst.status == before.status);
    REQUIRE(inst.progress == before.progress);
    REQUIRE(inst.startedAt == before.startedAt);
    REQUIRE(std::get_if<StayTarget>(&inst.target) != nullptr);
    REQUIRE(world.events().pending() == 0u);
  }
}

// ---------------------------------------------------------------------------
// 7. Persistence is carried, not yet differential (D10)
// ---------------------------------------------------------------------------

TEST_CASE("Objectives: persistence policy does not alter lifecycle here",
          "[objective]") {
  ObjectiveWorld fx;
  WorldState &world = fx.world();
  CharacterId owner = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  fx.resolveAll();

  // Both policies run the identical lifecycle: the differential
  // semantics (transient objectives dying on plan failure) need a
  // plan-failure signal that exists only from SIM-026/027. What this
  // layer fixes: suspension never ends either policy, and invalidity
  // ends either policy.
  for (ObjectivePersistence policy : {ObjectivePersistence::kPersistent,
                                      ObjectivePersistence::kTransient}) {
    CAPTURE(static_cast<int>(policy));
    ObjectiveInstance inst;
    REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                           defOf(ObjectiveType::kFollow, policy),
                           EntityTarget{owner}, ObjectiveSource::kInternal) ==
            ObjectiveStartResult::kStarted);
    REQUIRE(inst.definition.persistence == policy);
    // Suspension and resumption: identical under both policies.
    REQUIRE(suspendObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kSuspended);
    REQUIRE(resumeObjective(world, inst) == ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kActive);
    // Invalidity ends the objective under both policies — via the
    // normal abandon path, never automatically.
    REQUIRE(world.entities().destroy(owner) == Status::kOk);
    REQUIRE(checkObjectiveValidity(world, inst) ==
            ObjectiveValidity::kEntityDestroyed);
    REQUIRE(abandonObjective(world, inst,
                             ObjectiveAbandonReason::kTargetInvalid) ==
            ObjectiveTransitionResult::kApplied);
    REQUIRE(inst.status == ObjectiveStatus::kAbandoned);
    // The owner is gone: start a fresh character for the next round.
    owner = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  }
}

// ---------------------------------------------------------------------------
// 8. Value semantics
// ---------------------------------------------------------------------------

TEST_CASE("Objectives: instances are plain values", "[objective]") {
  ObjectiveWorld fx;
  WorldState &world = fx.world();
  CharacterId owner = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  fx.resolveAll();

  ObjectiveInstance inst;
  REQUIRE(startObjective(world, inst, owner, ObjectiveId(1),
                         defOf(ObjectiveType::kInvestigate),
                         PointTarget{Vec2{1.0f, 1.0f}},
                         ObjectiveSource::kPlayer) ==
            ObjectiveStartResult::kStarted);
  inst.progress = 0.5f;

  // Copies are independent (the trivially-copyable asserts are
  // runtime-pinned here, mirroring SIM-017's definition copy test).
  ObjectiveInstance copy = inst;
  copy.status = ObjectiveStatus::kCompleted;
  copy.progress = 1.0f;
  copy.id = ObjectiveId(99);
  REQUIRE(inst.status == ObjectiveStatus::kActive);
  REQUIRE(inst.progress == 0.5f);
  REQUIRE(inst.id == ObjectiveId(1));
  // A fresh copy is a fully valid instance in its own right: its
  // transitions work, and the original is untouched.
  ObjectiveInstance mover = inst;
  REQUIRE(completeObjective(world, mover) == ObjectiveTransitionResult::kApplied);
  REQUIRE(inst.status == ObjectiveStatus::kActive);
}