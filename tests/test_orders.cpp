// SIM-015: Player movement order tests (rewired by SIM-028).
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-015-player-movement-orders.md: orders are assigned
// per character (issue-time commands, R1); stay has clear, idempotent
// semantics; invalid and unreachable destinations are handled explicitly
// (the OrderResult outcomes plus the OrderRejected report); the model is
// extensible (the fail-closed visit). Also pins the decisions D1-D6 and
// the determinism guarantee. See docs/systems/orders.md.
//
// SIM-028 rewires the move happy path: a move order now commits an
// *intention* (a kMoveToLocation objective through the manager), not a
// route — initial route selection is the move action's job, and the
// end-to-end "order → plan → walk → arrival" pipeline is pinned in
// test_decision_loop.cpp. These tests therefore pin the order channel's
// own contract: the committed intention, the issue-time reports, the
// replace-or-insert supersession, and StayPut's set-aside; the setup
// conveniences that need an in-flight movement commit it directly
// (commitWalk), as the order path used to do inline.

#include "barricade/world/orders.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the order suites (committed tests use explicit named
/// seeds, per the harness convention).
constexpr std::uint64_t kOrdersSeed = 0xC0FFEE515ULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the movement suite's shapes, programmatic)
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

/// Commit a walk directly (findPath + startMovement) — the setup
/// convenience the order path used to provide inline. SIM-028:
/// interpretOrder now commits an intention (objective), not a route, so a
/// test that needs an in-flight movement for its setup commits it here;
/// the order-driven pipeline is test_decision_loop.cpp's subject.
void commitWalk(WorldState &world, CharacterId who, RoomId dest) {
  const AgentState *start = findAgent(world, who);
  REQUIRE(start != nullptr);
  if (start->room == dest) {
    return; // Already there — the kAlreadyTrue no-op, preserved.
  }
  std::vector<RoomId> path;
  std::vector<NavigationEdge> route;
  REQUIRE(world.environment().findPath(start->room, dest, path, route) ==
          PathResult::kOk);
  REQUIRE(startMovement(world, who, std::move(route)) == Status::kOk);
}

/// One line per recorded event, for run comparison (the movement suite's
/// describe, extended with OrderRejected).
std::string describe(const AnyEvent &event) {
  return std::visit(
      [](const auto &e) -> std::string {
        using T = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<T, EntityCreated>) {
          return "Created(" + std::to_string(e.entity.raw()) + ")";
        } else if constexpr (std::is_same_v<T, EntityDestroyed>) {
          return "Destroyed(" + std::to_string(e.entity.raw()) + ")";
        } else if constexpr (std::is_same_v<T, CharacterMoved>) {
          return "Moved(" + std::to_string(e.character.raw()) + " " +
                 std::to_string(e.from.x) + "," + std::to_string(e.from.y) +
                 " -> " + std::to_string(e.to.x) + "," +
                 std::to_string(e.to.y) + ")";
        } else if constexpr (std::is_same_v<T, CharacterEnteredRoom>) {
          return "Entered(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(e.room.raw()) + ")";
        } else if constexpr (std::is_same_v<T, MovementCompleted>) {
          return "Completed(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(e.destination.raw()) + ")";
        } else if constexpr (std::is_same_v<T, MovementInterrupted>) {
          return "Interrupted(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(static_cast<int>(e.reason)) + ")";
        } else if constexpr (std::is_same_v<T, MovementReplanned>) {
          return "Replanned(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(e.destination.raw()) + ")";
        } else if constexpr (std::is_same_v<T, ObservationMade>) {
          return "Observed(" + std::to_string(e.observation.observer.raw()) +
                 "->" + std::to_string(e.observation.observed.raw()) + ")";
        } else if constexpr (std::is_same_v<T, OrderRejected>) {
          return "OrderRejected(" + std::to_string(e.character.raw()) + "," +
                 std::to_string(static_cast<int>(e.reason)) + ")";
        } else if constexpr (std::is_same_v<T, ObjectiveStarted>) {
          return "ObjStarted(" + std::to_string(e.objective.raw()) + "," +
                 std::to_string(e.owner.raw()) + ")";
        } else if constexpr (std::is_same_v<T, ObjectiveCompleted>) {
          return "ObjCompleted(" + std::to_string(e.objective.raw()) + "," +
                 std::to_string(e.owner.raw()) + ")";
        } else if constexpr (std::is_same_v<T, ObjectiveAbandoned>) {
          return "ObjAbandoned(" + std::to_string(e.objective.raw()) + "," +
                 std::to_string(e.owner.raw()) + "," +
                 std::to_string(static_cast<int>(e.reason)) + ")";
        } else if constexpr (std::is_same_v<T, ObjectiveSuspended>) {
          return "ObjSuspended(" + std::to_string(e.objective.raw()) + "," +
                 std::to_string(e.owner.raw()) + ")";
        } else {
          return "Other"; // Any other catalog event.
        }
      },
      event);
}

std::vector<std::string> describeAll(const EventRecorder &recorder) {
  std::vector<std::string> out;
  for (const auto &entry : recorder.entries()) {
    out.push_back(describe(entry.event));
  }
  return out;
}

/// Recorded payloads of type T whose character field is `id`.
template <typename T>
std::vector<T> ofTypeFor(const EventRecorder &recorder, CharacterId id) {
  std::vector<T> out;
  for (const T &payload : recorder.ofType<T>()) {
    if (payload.character == id) {
      out.push_back(payload);
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// Two 10×10 rooms sharing an edge, one door at t = 0.5 (the
/// two_rooms_door.json geometry, programmatic). updateMovement is
/// registered; the harness step is 1 second.
struct TwoRooms {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;

  TwoRooms() : harness(kOrdersSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    harness.addSystem(updateMovement);
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// Chain A-B-C plus an isolated room E (no doors): the isolated room has
/// no finite-weight route from anywhere — the unreachable-destination
/// fixture.
struct ChainWithIsolated {
  SimHarness harness;
  RoomId roomA;
  RoomId roomB;
  RoomId roomC;
  RoomId roomIsolated;
  AgentDefinitionId guard;

  ChainWithIsolated() : harness(kOrdersSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    roomC = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    roomIsolated = addRoom(world, roomSquare(40.0f, 40.0f), "isolated");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(roomB, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    harness.addSystem(updateMovement);
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

} // namespace

// ---------------------------------------------------------------------------
// Invalid character tokens: kInvalidCharacter, no event, no state change
// ---------------------------------------------------------------------------

TEST_CASE("Orders: invalid character tokens are rejected fail-safe with no "
          "report and no state change",
          "[orders]") {
  TwoRooms fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);

  // A destroyed character's token is stale.
  const CharacterId doomed = fx.spawnGuard(fx.roomA, {6.0f, 6.0f});
  REQUIRE(fx.harness.destroy(doomed) == Status::kOk);
  world.events().resolve(world);

  // A live plain (non-character) entity.
  const EntityId plain = fx.harness.spawn();
  world.events().resolve(world);
  fx.harness.recorder().clear();

  // Give the valid character an in-flight movement so "untouched" is a
  // real property: every failed attempt below must leave it running.
  // (SIM-028: the order path now commits an intention, not a route, so the
  // walk is committed directly here.)
  commitWalk(world, id, fx.roomB);
  const Vec2 movingFrom = findCharacter(world, id)->agent.position;
  fx.harness.recorder().clear();

  struct BadToken {
    const char *what;
    CharacterId id;
  };
  const std::vector<BadToken> badTokens{{"invalid sentinel", CharacterId{}},
                                        {"unknown token", CharacterId(999)},
                                        {"destroyed character", doomed},
                                        {"plain entity",
                                         CharacterId(plain.raw())}};

  for (const BadToken &bad : badTokens) {
    CAPTURE(bad.what);
    REQUIRE(world.events().pending() == 0u);
    REQUIRE(interpretOrder(world, bad.id, MoveToRoom{fx.roomB}) ==
            OrderResult::kInvalidCharacter);
    REQUIRE(world.events().pending() == 0u); // D3: no event for this outcome
    REQUIRE(interpretOrder(world, bad.id, StayPut{}) ==
            OrderResult::kInvalidCharacter);
    REQUIRE(world.events().pending() == 0u);
  }

  // The valid character's in-flight movement is untouched by every failed
  // attempt (no steps ran, so the position is unchanged either).
  const MovementState *mv = findMovement(world, id);
  REQUIRE(mv->status == MovementStatus::kMoving);
  REQUIRE(mv->destination == fx.roomB);
  REQUIRE(findCharacter(world, id)->agent.position == movingFrom);
  REQUIRE(findCharacter(world, id)->agent.room == fx.roomA);
}

// ---------------------------------------------------------------------------
// Move happy path: the order commits an intention (SIM-028)
// ---------------------------------------------------------------------------

TEST_CASE("Orders: a move order commits a move intention; issue time touches "
          "no movement",
          "[orders]") {
  TwoRooms fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);

  // SIM-028: the order committed an intention — a kMoveToLocation objective
  // toward B, player-sourced at the player priority — and touched no
  // movement (initial route selection is the move action's job now; the
  // end-to-end walk is test_decision_loop.cpp's subject).
  const ObjectiveSet *set = world.objectives().findSet(world, id);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  const ObjectiveEntry &entry = *set->primary;
  REQUIRE(entry.instance.definition.type == ObjectiveType::kMoveToLocation);
  REQUIRE(std::get<RoomTarget>(entry.instance.target).room == fx.roomB);
  REQUIRE(entry.instance.source == ObjectiveSource::kPlayer);
  REQUIRE(entry.priority == kPlayerOrderPriority);
  REQUIRE(entry.instance.definition.persistence ==
          ObjectivePersistence::kPersistent);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);

  // The commit is recorded (the objective's lifecycle event).
  REQUIRE(world.events().pending() == 1u);
  world.events().resolve(world);
  REQUIRE(fx.harness.recorder().ofType<ObjectiveStarted>().size() == 1u);
}

// ---------------------------------------------------------------------------
// D1: move-to-current-room is a successful no-op
// ---------------------------------------------------------------------------

TEST_CASE("Orders: move to the current room is kAlreadyTrue and touches "
          "nothing, including in-flight movement",
          "[orders]") {
  TwoRooms fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  // Idle character: satisfied intent, nothing happens.
  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomA}) ==
          OrderResult::kAlreadyTrue);
  REQUIRE(world.events().pending() == 0u);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);

  // A character already moving toward another room: the order is still
  // answered kAlreadyTrue (its current room is the target) and the
  // in-flight movement stays untouched. (SIM-028: the walk is committed
  // directly — the order path no longer commits movement.)
  commitWalk(world, id, fx.roomB);
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kMoving);

  const std::size_t eventsBefore = fx.harness.recorder().entries().size();
  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomA}) ==
          OrderResult::kAlreadyTrue);
  REQUIRE(world.events().pending() == 0u); // nothing published (D1)
  REQUIRE(fx.harness.recorder().entries().size() == eventsBefore);
  const MovementState *mv = findMovement(world, id);
  REQUIRE(mv->status == MovementStatus::kMoving);
  REQUIRE(mv->destination == fx.roomB); // the original plan, unchanged
}

// ---------------------------------------------------------------------------
// Invalid and unreachable targets: explicit outcomes + report (AC)
// ---------------------------------------------------------------------------

TEST_CASE("Orders: an unknown room is kInvalidTarget and reported; an "
          "unreachable room is kUnreachable and reported",
          "[orders]") {
  ChainWithIsolated fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  // Unknown room ids (garbage and invalid sentinel): invalid target.
  for (const RoomId bad : {RoomId(999), RoomId{}}) {
    CAPTURE(bad.raw());
    REQUIRE(world.events().pending() == 0u);
    REQUIRE(interpretOrder(world, id, MoveToRoom{bad}) ==
            OrderResult::kInvalidTarget);
    REQUIRE(world.events().pending() == 1u);
    world.events().resolve(world);
    const std::vector<OrderRejected> rejected =
        ofTypeFor<OrderRejected>(fx.harness.recorder(), id);
    REQUIRE(rejected.size() == 1u);
    REQUIRE(rejected.back().reason == OrderResult::kInvalidTarget);
    REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);
    fx.harness.recorder().clear(); // one report per order, nothing more
  }

  // The isolated room is compiled and valid, but no finite-weight route
  // exists: unreachable, reported, nothing committed.
  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomIsolated}) ==
          OrderResult::kUnreachable);
  world.events().resolve(world);
  const std::vector<OrderRejected> rejected =
      ofTypeFor<OrderRejected>(fx.harness.recorder(), id);
  REQUIRE(rejected.size() == 1u);
  REQUIRE(rejected[0].reason == OrderResult::kUnreachable);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);
  REQUIRE(findCharacter(world, id)->agent.room == fx.roomA);
}

TEST_CASE("Orders: a route found on a corner-door geometry commits an "
          "intention — route rejection is deferred to the move action "
          "(SIM-028)",
          "[orders]") {
  // A door authored exactly at a ring corner: navigation has an edge (the
  // wall is shared), so the order path's validation-only findPath succeeds
  // and the order commits an intention. SIM-015's kRouteRejected (the
  // startMovement geometry rejection surfacing at issue time) is retired
  // from the order path: the move action now hits that rejection at
  // execution time, not the order channel at issue time.
  SimHarness harness(kOrdersSeed);
  SIM_HARNESS_CONTEXT(harness);
  WorldState &world = harness.world();
  const RoomId roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
  const RoomId roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
  REQUIRE(world.blueprint().addDoor(roomA, 1, 0.0f, 1.0f) == Status::kOk);
  world.environment().compile(world.blueprint());
  const AgentDefinitionId guard = addDefinition(world);
  harness.addSystem(updateMovement);

  CharacterId id;
  REQUIRE(spawnCharacter(world, guard, roomA, {5.0f, 5.0f}, id) ==
          Status::kOk);
  world.events().resolve(world);

  REQUIRE(interpretOrder(world, id, MoveToRoom{roomB}) ==
          OrderResult::kOk);
  const ObjectiveSet *set = world.objectives().findSet(world, id);
  REQUIRE(set != nullptr);
  REQUIRE(set->primary.has_value());
  REQUIRE(std::get<RoomTarget>(set->primary->instance.target).room == roomB);
  // Issue time still touched no movement.
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);
}

// ---------------------------------------------------------------------------
// StayPut: cancel semantics and idempotence (AC, D2)
// ---------------------------------------------------------------------------

TEST_CASE("Orders: StayPut cancels in-flight movement and is idempotent",
          "[orders]") {
  TwoRooms fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  // Idle character: a successful no-op, no events.
  REQUIRE(interpretOrder(world, id, StayPut{}) == OrderResult::kOk);
  REQUIRE(world.events().pending() == 0u);
  // A second StayPut is again kOk (idempotence).
  REQUIRE(interpretOrder(world, id, StayPut{}) == OrderResult::kOk);
  REQUIRE(world.events().pending() == 0u);

  // Moving character: StayPut stops it at its last validated position.
  // (SIM-028: the walk is committed directly — the order path no longer
  // commits movement; and with no objective held, StayPut here exercises
  // the cancel half of its set-aside, the suspend half being
  // test_decision_loop.cpp's subject.)
  commitWalk(world, id, fx.roomB);
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kMoving);
  const Vec2 stoppedAt = findCharacter(world, id)->agent.position;
  REQUIRE(stoppedAt != Vec2{5.0f, 5.0f}); // it really had moved

  REQUIRE(interpretOrder(world, id, StayPut{}) == OrderResult::kOk);
  world.events().resolve(world);
  const std::vector<MovementInterrupted> interrupted =
      ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id);
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == MovementInterruptReason::kCancelled);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);
  REQUIRE(findCharacter(world, id)->agent.position == stoppedAt);
  REQUIRE(findCharacter(world, id)->agent.room == fx.roomA);

  // And staying while idle once more remains a silent success.
  REQUIRE(interpretOrder(world, id, StayPut{}) == OrderResult::kOk);
  REQUIRE(world.events().pending() == 0u);
}

// ---------------------------------------------------------------------------
// Supersession through orders (the intention layer, pinned here)
// ---------------------------------------------------------------------------

TEST_CASE("Orders: a newer move order supersedes the committed intention",
          "[orders]") {
  ChainWithIsolated fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  // Head for C, then change the order to B: the replace path takes the
  // primary (a same-type kMoveToLocation), abandoning the old intention
  // (kSuperseded) and committing the new one. (SIM-028: supersession now
  // lives at the intention layer; the cancelMovement half of the replace
  // path — superseding an in-flight walk — is exercised end to end in
  // test_decision_loop.cpp.)
  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomC}) ==
          OrderResult::kOk);
  const ObjectiveSet *setC = world.objectives().findSet(world, id);
  REQUIRE(setC != nullptr);
  REQUIRE(setC->primary.has_value());
  const ObjectiveId objC = setC->primary->instance.id;

  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);
  world.events().resolve(world);

  // The old intention is abandoned (superseded) and gone; the new one is
  // the primary, toward B, under a fresh id.
  REQUIRE(world.objectives().find(world, objC) == nullptr);
  const ObjectiveSet *setB = world.objectives().findSet(world, id);
  REQUIRE(setB != nullptr);
  REQUIRE(setB->primary.has_value());
  REQUIRE(std::get<RoomTarget>(setB->primary->instance.target).room ==
          fx.roomB);
  REQUIRE(setB->primary->instance.id != objC);

  // The supersession is recorded.
  bool sawSuperseded = false;
  for (const ObjectiveAbandoned &event :
       fx.harness.recorder().ofType<ObjectiveAbandoned>()) {
    if (event.objective == objC &&
        event.reason == ObjectiveAbandonReason::kSuperseded) {
      sawSuperseded = true;
    }
  }
  REQUIRE(sawSuperseded);
}

// ---------------------------------------------------------------------------
// Per-character assignment (AC): orders bind to the character ordered
// ---------------------------------------------------------------------------

TEST_CASE("Orders: orders are assigned per character; the unordered "
          "character is untouched",
          "[orders]") {
  TwoRooms fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId mover = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  const CharacterId still = fx.spawnGuard(fx.roomB, {15.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  const Vec2 stillAt = findCharacter(world, still)->agent.position;
  REQUIRE(interpretOrder(world, mover, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);
  REQUIRE(interpretOrder(world, still, StayPut{}) == OrderResult::kOk);

  // SIM-028: the order channel binds intentions per character — the mover
  // holds the move intention; `still` (holding nothing, and StayPut is a
  // no-op on a character with no objective) holds nothing and moved
  // nowhere. (The mover actually walking there is the decision pipeline's
  // subject — test_decision_loop.cpp.)
  REQUIRE(world.objectives().findSet(world, mover) != nullptr);
  REQUIRE(world.objectives().findSet(world, still) == nullptr);
  REQUIRE(findCharacter(world, still)->agent.position == stillAt);
  REQUIRE(findMovement(world, still)->status == MovementStatus::kIdle);

  // Every committed intention names the mover only.
  for (const ObjectiveStarted &event :
       fx.harness.recorder().ofType<ObjectiveStarted>()) {
    REQUIRE(event.owner == mover);
  }
}

// ---------------------------------------------------------------------------
// Determinism: same setup + same issue sequence => bit-identical runs
// ---------------------------------------------------------------------------

TEST_CASE("Orders: two identical runs produce bit-identical recorder "
          "output",
          "[orders]") {
  auto run = [] {
    SimHarness harness(kOrdersSeed);
    SIM_HARNESS_CONTEXT(harness);
    WorldState &world = harness.world();
    const RoomId roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    const RoomId roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    const RoomId roomIsolated =
        addRoom(world, roomSquare(40.0f, 40.0f), "isolated");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    const AgentDefinitionId guard = addDefinition(world);
    harness.addSystem(updateMovement);

    CharacterId id;
    REQUIRE(spawnCharacter(world, guard, roomA, {5.0f, 5.0f}, id) ==
            Status::kOk);
    world.events().resolve(world);

    // A fixed issue sequence mixing outcomes: accepted, no-op, unreachable,
    // invalid, stay — then steps, then a superseding order.
    REQUIRE(interpretOrder(world, id, MoveToRoom{roomA}) ==
            OrderResult::kAlreadyTrue);
    REQUIRE(interpretOrder(world, id, MoveToRoom{RoomId(999)}) ==
            OrderResult::kInvalidTarget);
    REQUIRE(interpretOrder(world, id, MoveToRoom{roomIsolated}) ==
            OrderResult::kUnreachable);
    REQUIRE(interpretOrder(world, id, MoveToRoom{roomB}) == OrderResult::kOk);
    REQUIRE(harness.runSteps(3) == Status::kOk);
    REQUIRE(interpretOrder(world, id, StayPut{}) == OrderResult::kOk);
    REQUIRE(harness.runSteps(5) == Status::kOk);
    REQUIRE(interpretOrder(world, id, MoveToRoom{roomB}) == OrderResult::kOk);
    REQUIRE(harness.runSteps(15) == Status::kOk);
    world.events().resolve(world);

    return describeAll(harness.recorder());
  };

  const std::vector<std::string> first = run();
  const std::vector<std::string> second = run();
  REQUIRE(first == second);
  REQUIRE_FALSE(first.empty());
}