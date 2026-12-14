// SIM-015: Player movement order tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-015-player-movement-orders.md: orders are assigned
// per character (issue-time commands, R1); a move order results in route
// selection and movement (the findPath edge overload handed to
// startMovement); stay has clear, idempotent semantics; invalid and
// unreachable destinations are handled explicitly (the OrderResult
// outcomes plus the OrderRejected report); the model is extensible (the
// fail-closed visit). Also pins the decisions D1-D6 and the determinism
// guarantee. See docs/systems/orders.md.

#include "barricade/world/orders.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/movement.hpp"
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
        } else {
          return "Other"; // ActionStarted/ActionCompleted/ThreatDetected.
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
  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);
  world.events().resolve(world);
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
// Move happy path: route selection then movement (AC)
// ---------------------------------------------------------------------------

TEST_CASE("Orders: a move order results in route selection and movement to "
          "arrival",
          "[orders]") {
  TwoRooms fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);

  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);

  // The order committed a movement plan: the route navigation chose.
  const MovementState *mv = findMovement(world, id);
  REQUIRE(mv->status == MovementStatus::kMoving);
  REQUIRE(mv->destination == fx.roomB);
  REQUIRE(mv->path.size() == 2u);
  REQUIRE(mv->path.front() == fx.roomA);
  REQUIRE(mv->path.back() == fx.roomB);

  // Movement executes over steps; arrival completes the order's purpose.
  REQUIRE(fx.harness.runSteps(15) == Status::kOk);

  const std::vector<MovementCompleted> completed =
      ofTypeFor<MovementCompleted>(fx.harness.recorder(), id);
  REQUIRE(completed.size() == 1u);
  REQUIRE(completed[0].destination == fx.roomB);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);
  REQUIRE(findCharacter(world, id)->agent.room == fx.roomB);
  REQUIRE(pointInPolygon(
      findCharacter(world, id)->agent.position,
      world.blueprint().room(fx.roomB)->vertices()));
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
  // in-flight movement stays untouched.
  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);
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

TEST_CASE("Orders: a route navigation found but movement rejects reports "
          "kRouteRejected, not kUnreachable (D5)",
          "[orders]") {
  // A door authored exactly at a ring corner: navigation has an edge
  // (the wall is shared), but the doorway waypoints cannot be placed, so
  // startMovement rejects the route — a geometry failure on a found route.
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
          OrderResult::kRouteRejected);
  REQUIRE(world.events().pending() == 1u);
  world.events().resolve(world);
  const std::vector<OrderRejected> rejected =
      ofTypeFor<OrderRejected>(harness.recorder(), id);
  REQUIRE(rejected.size() == 1u);
  REQUIRE(rejected[0].reason == OrderResult::kRouteRejected);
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
  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);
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
// Supersession through orders (movement's existing rule, pinned here)
// ---------------------------------------------------------------------------

TEST_CASE("Orders: a newer move order supersedes the in-flight movement",
          "[orders]") {
  ChainWithIsolated fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);

  // Head for C (through B), then change the order to B mid-leg.
  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomC}) ==
          OrderResult::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(findMovement(world, id)->destination == fx.roomC);

  REQUIRE(interpretOrder(world, id, MoveToRoom{fx.roomB}) ==
          OrderResult::kOk);
  world.events().resolve(world);
  const std::vector<MovementInterrupted> interrupted =
      ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id);
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == MovementInterruptReason::kSuperseded);
  REQUIRE(findMovement(world, id)->destination == fx.roomB);

  // The new plan executes to arrival; the old destination never happens.
  REQUIRE(fx.harness.runSteps(15) == Status::kOk);
  const std::vector<MovementCompleted> completed =
      ofTypeFor<MovementCompleted>(fx.harness.recorder(), id);
  REQUIRE(completed.size() == 1u);
  REQUIRE(completed[0].destination == fx.roomB);
  REQUIRE(findCharacter(world, id)->agent.room == fx.roomB);
}

// ---------------------------------------------------------------------------
// Per-character assignment (AC): orders bind to the character ordered
// ---------------------------------------------------------------------------

TEST_CASE("Orders: orders are assigned per character; the unordered "
          "character does not move",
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

  REQUIRE(fx.harness.runSteps(15) == Status::kOk);

  // Every movement event names the mover only.
  for (const auto &entry : fx.harness.recorder().entries()) {
    std::visit(
        [&](const auto &e) {
          using T = std::decay_t<decltype(e)>;
          if constexpr (std::is_same_v<T, CharacterMoved> ||
                        std::is_same_v<T, CharacterEnteredRoom> ||
                        std::is_same_v<T, MovementCompleted> ||
                        std::is_same_v<T, MovementInterrupted>) {
            REQUIRE(e.character == mover);
          }
        },
        entry.event);
  }
  REQUIRE(findCharacter(world, mover)->agent.room == fx.roomB);
  REQUIRE(findCharacter(world, still)->agent.position == stillAt);
  REQUIRE(findMovement(world, still)->status == MovementStatus::kIdle);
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