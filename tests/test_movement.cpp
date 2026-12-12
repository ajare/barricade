// SIM-012: Movement system tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-012-movement-system.md: characters move between
// rooms over simulation time (legs and doorway crossings consumed against
// a per-step budget); movement cannot pass through impassable objects
// (every write validated by setLocation; doors resolved live at crossings);
// movement can be interrupted (cancellation, supersession, re-plan,
// give-up); arrival and path invalidation are reported reliably (the
// MovementCompleted / MovementInterrupted / MovementReplanned catalogue
// types plus the now-consumed CharacterMoved / CharacterEnteredRoom).
// Also pins the reviewer decisions R1-R6 and the determinism guarantees.
// See docs/systems/movement.md.

#include "barricade/world/movement.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#ifdef BARRICADE_FIXTURE_DIR
// §6 fixture grounding: the happy path also runs against the repo's real
// two_rooms_door.json. The core has no JSON API — the blueprint arrives
// through the editor's rebuild path — so this compiles only when the
// tools are enabled, exactly like the [editor] suite.
#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/editor_file.hpp"
#include "barricade_editor/rebuild.hpp"
#include <filesystem>
#endif

#include <algorithm>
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

/// Named seed for the movement suites (committed tests use explicit named
/// seeds, per the harness convention).
constexpr std::uint64_t kMovementSeed = 0xBADC0DEULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_navigation.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy). Edges (ring
/// order): 0 bottom, 1 right, 2 top, 3 left.
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

/// Build a valid room definition or fail the test.
RoomDefinition makeRoom(const std::vector<Vec2> &vertices,
                        const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  return std::move(*def);
}

/// Register a room in a world's blueprint.
RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  const RoomDefinition def = makeRoom(vertices, name);
  RoomId id;
  REQUIRE(world.blueprint().addRoom(def, id) == Status::kOk);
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

/// The standard caller flow: the route from findPath's edge overload
/// (R5 — the door choices Dijkstra made travel with the route).
std::vector<NavigationEdge> routeBetween(WorldState &world, RoomId from,
                                         RoomId to) {
  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  REQUIRE(world.environment().findPath(from, to, path, edges) ==
          PathResult::kOk);
  return edges;
}

/// One line per recorded event, for order assertions and run comparison.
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
        } else {
          return "Other"; // ActionStarted/ActionCompleted/ThreatDetected.
        }
      },
      event);
}

/// Event type + character id, for interleaving assertions (positions
/// ignored — they are pinned separately).
std::string kindOf(const AnyEvent &event) {
  return std::visit(
      [](const auto &e) -> std::string {
        using T = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<T, EntityCreated>) {
          return "Created";
        } else if constexpr (std::is_same_v<T, EntityDestroyed>) {
          return "Destroyed";
        } else if constexpr (std::is_same_v<T, CharacterMoved>) {
          return "Moved:" + std::to_string(e.character.raw());
        } else if constexpr (std::is_same_v<T, CharacterEnteredRoom>) {
          return "Entered:" + std::to_string(e.character.raw());
        } else if constexpr (std::is_same_v<T, MovementCompleted>) {
          return "Completed:" + std::to_string(e.character.raw());
        } else if constexpr (std::is_same_v<T, MovementInterrupted>) {
          return "Interrupted:" + std::to_string(e.character.raw());
        } else if constexpr (std::is_same_v<T, MovementReplanned>) {
          return "Replanned:" + std::to_string(e.character.raw());
        } else {
          return "Other";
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

std::vector<std::string> kindsAll(const EventRecorder &recorder) {
  std::vector<std::string> out;
  for (const auto &entry : recorder.entries()) {
    out.push_back(kindOf(entry.event));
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
/// two_rooms_door.json geometry, programmatic). The door compiles
/// kClosed. updateMovement is registered; the harness step is 1 second,
/// so one step is 1.0 m of movement at the default speed.
struct TwoRoomMovement {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;

  TwoRoomMovement() : harness(kMovementSeed) {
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

/// Chain A-B-C: three squares in a row, one door per shared wall (a's
/// right edge, b's right edge), both kClosed after compile.
struct ChainMovement {
  SimHarness harness;
  RoomId roomA;
  RoomId roomB;
  RoomId roomC;
  AgentDefinitionId guard;

  ChainMovement() : harness(kMovementSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    roomC = addRoom(world, roomSquare(20.0f, 0.0f), "C");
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

/// Chain A-B-C plus an isolated room E (no doors): drives the re-plan
/// machinery — an alternative route (B→C direct) exists from the middle
/// room, and no route exists from the isolated room.
struct ReplanMovement {
  SimHarness harness;
  RoomId roomA;
  RoomId roomB;
  RoomId roomC;
  RoomId roomIsolated;
  AgentDefinitionId guard;

  ReplanMovement() : harness(kMovementSeed) {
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

/// A concave L-room and its right neighbour: the L is the square
/// [0,10]×[0,10] minus [0,5]×[5,10] (concave vertex at (5,5)); the door
/// sits on the L's right edge at t = 0.8 → (10, 8). A character at (1,4)
/// walking to that door's exit waypoint (9.75, 8) crosses the notch —
/// the straight leg leaves the interior (the D2 concave-clip case).
struct ConcaveMovement {
  SimHarness harness;
  RoomId roomL;
  RoomId roomY;
  AgentDefinitionId guard;

  ConcaveMovement() : harness(kMovementSeed) {
    WorldState &world = harness.world();
    roomL = addRoom(
        world,
        {{0.0f, 0.0f},
         {10.0f, 0.0f},
         {10.0f, 10.0f},
         {5.0f, 10.0f},
         {5.0f, 5.0f},
         {0.0f, 5.0f}},
        "L");
    roomY = addRoom(world, roomSquare(10.0f, 0.0f), "Y");
    REQUIRE(world.blueprint().addDoor(roomL, 1, 0.8f, 1.0f) == Status::kOk);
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
// R1: the component is always present; status carries idleness
// ---------------------------------------------------------------------------

TEST_CASE("Movement: spawn attaches an idle MovementState; queries are "
          "fail-safe",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});

  // R1: non-null from spawn, kIdle, empty plan fields.
  const MovementState *mv = findMovement(world, id);
  REQUIRE(mv != nullptr);
  REQUIRE(mv->status == MovementStatus::kIdle);
  REQUIRE(mv->path.empty());
  REQUIRE(mv->legs.empty());
  REQUIRE(mv->crossings.empty());
  REQUIRE(mv->legIndex == 0u);
  REQUIRE_FALSE(mv->destination.valid());

  // Fail-safe queries: invalid, foreign/garbage, stale (destroyed) tokens
  // and live non-character entities all answer nullptr — never throw.
  REQUIRE(findMovement(world, CharacterId(999)) == nullptr);
  REQUIRE(findMovement(world, invalidId<CharacterId>()) == nullptr);
  const EntityId plain = fx.harness.spawn(); // a bare entity, no components
  REQUIRE(findMovement(world, CharacterId(plain.raw())) == nullptr);
  REQUIRE(fx.harness.destroy(plain) == Status::kOk);
  REQUIRE(findMovement(world, id) != nullptr); // still there

  const CharacterId doomed = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  REQUIRE(world.entities().destroy(doomed) == Status::kOk);
  REQUIRE(findMovement(world, doomed) == nullptr); // stale: gone, no dangling
}

// ---------------------------------------------------------------------------
// Happy path: single hop, closed door opened, passed and restored (R2)
// ---------------------------------------------------------------------------

TEST_CASE("Movement: happy path — single hop over a closed door, exact "
          "arrival, ordered events",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world); // settle the EntityCreated

  // The standard caller flow (R5): the route from findPath's edge overload.
  const std::vector<NavigationEdge> route = routeBetween(world, fx.roomA, fx.roomB);
  REQUIRE(startMovement(world, id, route) == Status::kOk);

  // Plan shape (R4's polyline shape pinned; validate-once geometry).
  {
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv != nullptr);
    REQUIRE(mv->status == MovementStatus::kMoving);
    REQUIRE(mv->path == std::vector<RoomId>({fx.roomA, fx.roomB}));
    REQUIRE(mv->destination == fx.roomB);
    REQUIRE(mv->legs.size() == 1u);
    REQUIRE(mv->legs[0].room == fx.roomA);
    REQUIRE(mv->legs[0].waypoints.size() == 2u); // M1: start + end
    REQUIRE(mv->legs[0].waypoints[0].x == Approx(5.0f));
    REQUIRE(mv->legs[0].waypoints[0].y == Approx(5.0f));
    // The exit waypoint: δ inside room A from the door point (10, 5).
    // Bit-level geometry (§6): every value here is dyadic, so exact
    // equality holds.
    REQUIRE(mv->legs[0].waypoints[1].x == 9.75f);
    REQUIRE(mv->legs[0].waypoints[1].y == 5.0f);
    REQUIRE(pointInPolygon(mv->legs[0].waypoints[1],
                           world.blueprint().room(fx.roomA)->vertices()));
    REQUIRE(mv->crossings.size() == 1u);
    REQUIRE(mv->crossings[0].to == fx.roomB);
    REQUIRE(mv->crossings[0].doorIndex == 0u);
    REQUIRE(mv->arrivalPoint.x == 10.25f);
    REQUIRE(mv->arrivalPoint.y == 5.0f);
    REQUIRE(mv->legIndex == 0u);
    REQUIRE(mv->phase == MovementPhase::kLeg);
    // Leg length: (5,5) -> (9.75,5) = 4.75 m; + 0.5 m crossing = 5.25 m.
    REQUIRE(mv->distanceRemaining == Approx(4.75f));
  }

  // 5.25 m at 1.0 m/s over 1-second steps: 6 steps to arrival.
  REQUIRE(fx.harness.runSteps(5) == Status::kOk);
  {
    // Mid-leg: one metre per step toward the exit waypoint.
    const CharacterState *ch = findCharacter(world, id);
    REQUIRE(ch != nullptr);
    REQUIRE(ch->agent.position.x == Approx(9.75f).epsilon(0.01f));
    REQUIRE(ch->agent.position.y == Approx(5.0f));
    REQUIRE(ch->agent.room == fx.roomA);
    // Step 5 ended mid-doorway: the partial payment is kept (D3).
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->status == MovementStatus::kMoving);
    REQUIRE(mv->phase == MovementPhase::kCrossing);
    REQUIRE(mv->distanceRemaining == Approx(0.25f));
  }
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Arrival: the exact entry waypoint (bit-level geometry), in room B.
  {
    const CharacterState *ch = findCharacter(world, id);
    REQUIRE(ch != nullptr);
    REQUIRE(ch->agent.room == fx.roomB);
    REQUIRE(ch->agent.position.x == 10.25f);
    REQUIRE(ch->agent.position.y == 5.0f);
  }
  {
    // R1: the component is still present, idle, plan cleared.
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv != nullptr);
    REQUIRE(mv->status == MovementStatus::kIdle);
    REQUIRE(mv->path.empty());
    REQUIRE(mv->legs.empty());
    REQUIRE(mv->crossings.empty());
  }

  // R2: the door ended a crossing in the state it was found — kClosed.
  REQUIRE(world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kClosed);

  // Event order: CharacterMoved per write, then CharacterEnteredRoom,
  // then MovementCompleted. 6 writes: 5 leg writes + the crossing flip.
  const std::vector<CharacterMoved> moved =
      ofTypeFor<CharacterMoved>(fx.harness.recorder(), id);
  REQUIRE(moved.size() == 6u);
  const std::vector<CharacterEnteredRoom> entered =
      ofTypeFor<CharacterEnteredRoom>(fx.harness.recorder(), id);
  REQUIRE(entered.size() == 1u);
  REQUIRE(entered[0].room == fx.roomB);
  const std::vector<MovementCompleted> completed =
      ofTypeFor<MovementCompleted>(fx.harness.recorder(), id);
  REQUIRE(completed.size() == 1u);
  REQUIRE(completed[0].destination == fx.roomB);
  REQUIRE(completed[0].character == id);

  // The full ordered log (positions included): Created, six Moved,
  // Entered, Completed.
  const std::vector<std::string> log = kindsAll(fx.harness.recorder());
  std::vector<std::string> expected;
  expected.push_back("Created");
  for (int i = 0; i < 6; ++i) {
    expected.push_back("Moved:" + std::to_string(id.raw()));
  }
  expected.push_back("Entered:" + std::to_string(id.raw()));
  expected.push_back("Completed:" + std::to_string(id.raw()));
  REQUIRE(log == expected);

  // Impassable objects (acceptance): across every recorded write, the
  // destination position lies strictly inside a room (walls never
  // breached).
  for (const CharacterMoved &move : moved) {
    REQUIRE((pointInPolygon(move.to,
                            world.blueprint().room(fx.roomA)->vertices()) ||
             pointInPolygon(move.to,
                            world.blueprint().room(fx.roomB)->vertices())));
  }

  // A later step moves nobody and fires nothing.
  fx.harness.recorder().clear();
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);
  REQUIRE(fx.harness.recorder().entries().empty());
}

#ifdef BARRICADE_FIXTURE_DIR

namespace {

/// The first room in a rebuilt blueprint whose definition carries `name`.
RoomId roomNamed(const WorldState &world, const std::string &name) {
  for (const auto &[id, def] : world.blueprint().rooms()) {
    if (def.name() == name) {
      return id;
    }
  }
  return invalidId<RoomId>();
}

} // namespace

TEST_CASE("Movement: happy path against the two_rooms_door fixture file",
          "[movement]") {
  // The same single-hop movement as the happy path above, but grounded in
  // the repo's real fixture (two 10×10 rooms, one door at t = 0.5) — the
  // programmatic fixture is geometry-identical; this pins the numbers to
  // the file. t_junction.json has no doors, so it models no movement
  // case; its door-less shared-wall geometry is a navigation-isolation
  // concern (covered there and by the give-up test).
  SimHarness harness(kMovementSeed);
  SIM_HARNESS_CONTEXT(harness);
  WorldState &world = harness.world();

  editor::EditBuffer buffer;
  const editor::FileLoadResult result = editor::loadBlueprintFile(
      (std::filesystem::path(BARRICADE_FIXTURE_DIR) / "two_rooms_door.json")
          .string(),
      buffer);
  REQUIRE(result.ok);
  REQUIRE(result.errors.empty());
  const editor::RebuildReport report = editor::rebuildBlueprint(buffer);
  REQUIRE(report.clean());
  world.blueprint() = report.blueprint;
  world.environment().compile(world.blueprint());

  const RoomId west = roomNamed(world, "west");
  const RoomId east = roomNamed(world, "east");
  REQUIRE(west.valid());
  REQUIRE(east.valid());

  // The fixture's door resolves onto the shared wall as authored.
  const DoorRuntime *door = world.environment().doorByIndex(0);
  REQUIRE(door != nullptr);
  REQUIRE(door->room == west);
  REQUIRE(door->edgeIndex == 1u);
  REQUIRE(door->t == Approx(0.5f));

  const AgentDefinitionId guard = addDefinition(world);
  CharacterId id;
  REQUIRE(spawnCharacter(world, guard, west, {5.0f, 5.0f}, id) ==
          Status::kOk);
  harness.addSystem(updateMovement);
  world.events().resolve(world);

  REQUIRE(startMovement(world, id, routeBetween(world, west, east)) ==
          Status::kOk);
  REQUIRE(harness.runSteps(6) == Status::kOk);

  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch != nullptr);
  REQUIRE(ch->agent.room == east);
  REQUIRE(ch->agent.position.x == Approx(10.25f));
  REQUIRE(ch->agent.position.y == Approx(5.0f));
  REQUIRE(world.environment().doorStatus(west, 1, 0.5f) ==
          DoorStatus::kClosed);
  REQUIRE(ofTypeFor<MovementCompleted>(harness.recorder(), id).size() == 1u);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);
}

#endif // BARRICADE_FIXTURE_DIR

// ---------------------------------------------------------------------------
// Time consumption (D6)
// ---------------------------------------------------------------------------

TEST_CASE("Movement: time consumption — travelled distance equals elapsed "
          "time × speed; a multi-second step spends its whole budget",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);

  // Three 1-second steps: exactly 3.0 m travelled (1.0 m/s).
  REQUIRE(fx.harness.runSteps(3) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch != nullptr);
  REQUIRE(ch->agent.position.x == Approx(8.0f).epsilon(0.01f));
  REQUIRE(ch->agent.position.y == Approx(5.0f));

  // A 2-second step (direct advance + one system run) spends 2.0 m in a
  // single write — movement consumes exactly the elapsed time, whatever
  // advanced it. After 3 steps 3.0 m of the 4.75 m leg is walked; the
  // 2 m step finishes the leg (1.75 m) and pays 0.25 m of the crossing.
  REQUIRE(world.advance(SimDuration{2}) == Status::kOk);
  updateMovement(world);
  world.events().resolve(world);
  ch = findCharacter(world, id);
  REQUIRE(ch != nullptr);
  REQUIRE(ch->agent.position.x == Approx(9.75f)); // the leg's exit waypoint
  REQUIRE(ch->agent.position.y == Approx(5.0f));
  const MovementState *mv = findMovement(world, id);
  REQUIRE(mv->status == MovementStatus::kMoving);
  REQUIRE(mv->phase == MovementPhase::kCrossing);
  REQUIRE(mv->distanceRemaining == Approx(0.25f));
}

// ---------------------------------------------------------------------------
// Multi-room path
// ---------------------------------------------------------------------------

TEST_CASE("Movement: multi-room path — both crossings resolve, legs stay "
          "in their rooms, arrival in the last room",
          "[movement]") {
  ChainMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);

  // Total: leg 4.75 + crossing 0.5 + leg 9.5 + crossing 0.5 = 15.25 m.
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomC)) ==
          Status::kOk);
  {
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->path == std::vector<RoomId>({fx.roomA, fx.roomB, fx.roomC}));
    REQUIRE(mv->legs.size() == 2u);
    REQUIRE(mv->legs[0].room == fx.roomA);
    REQUIRE(mv->legs[1].room == fx.roomB);
    REQUIRE(mv->crossings.size() == 2u);
    REQUIRE(mv->crossings[0].to == fx.roomB);
    REQUIRE(mv->crossings[1].to == fx.roomC);
    REQUIRE(mv->arrivalPoint.x == Approx(20.25f));
  }

  // 15.25 m ⇒ 16 steps. After 7 steps the first crossing is behind us
  // and the second leg is walking (cleanly mid-leg).
  REQUIRE(fx.harness.runSteps(7) == Status::kOk);
  {
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->status == MovementStatus::kMoving);
    REQUIRE(mv->legIndex == 1u);
    REQUIRE(mv->phase == MovementPhase::kLeg);
    const CharacterState *ch = findCharacter(world, id);
    REQUIRE(ch->agent.room == fx.roomB);
    REQUIRE(ch->agent.position.x == Approx(12.0f).epsilon(0.01f));
  }
  REQUIRE(fx.harness.runSteps(9) == Status::kOk);

  {
    const CharacterState *ch = findCharacter(world, id);
    REQUIRE(ch != nullptr);
    REQUIRE(ch->agent.room == fx.roomC);
    REQUIRE(ch->agent.position.x == Approx(20.25f));
    REQUIRE(ch->agent.position.y == Approx(5.0f));
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->status == MovementStatus::kIdle);
  }

  // Both doors opened, passed and restored.
  REQUIRE(world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kClosed);
  REQUIRE(world.environment().doorStatus(fx.roomB, 1, 0.5f) ==
          DoorStatus::kClosed);

  // Two CharacterEnteredRoom events (B then C) and one MovementCompleted.
  const std::vector<CharacterEnteredRoom> entered =
      ofTypeFor<CharacterEnteredRoom>(fx.harness.recorder(), id);
  REQUIRE(entered.size() == 2u);
  REQUIRE(entered[0].room == fx.roomB);
  REQUIRE(entered[1].room == fx.roomC);
  const std::vector<MovementCompleted> completed =
      ofTypeFor<MovementCompleted>(fx.harness.recorder(), id);
  REQUIRE(completed.size() == 1u);
  REQUIRE(completed[0].destination == fx.roomC);
}

// ---------------------------------------------------------------------------
// R2: door restoration semantics
// ---------------------------------------------------------------------------

TEST_CASE("Movement: an open door is passed untouched — no restoration",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  REQUIRE(world.environment().openDoor(fx.roomA, 1, 0.5f) == Status::kOk);
  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);

  REQUIRE(fx.harness.runSteps(6) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.room == fx.roomB);
  // "If required" — the door was found open, so it stays open.
  REQUIRE(world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kOpen);
  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), id).size() == 1u);
}

TEST_CASE("Movement: a door closed mid-route is opened, passed and "
          "restored — live state at the resolution instant",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  REQUIRE(world.environment().openDoor(fx.roomA, 1, 0.5f) == Status::kOk);
  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);

  // One step, then close the door externally — the crossing must see the
  // live state, not the state at request time (no caching).
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(world.environment().closeDoor(fx.roomA, 1, 0.5f) == Status::kOk);

  REQUIRE(fx.harness.runSteps(5) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.room == fx.roomB);
  REQUIRE(ch->agent.position.x == Approx(10.25f));
  // Net effect: the door ended kClosed — opened, passed, restored.
  REQUIRE(world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kClosed);
  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), id).size() == 1u);
}

TEST_CASE("Movement: an external close during the crossing payment is "
          "seen at resolution",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  REQUIRE(world.environment().openDoor(fx.roomA, 1, 0.5f) == Status::kOk);
  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);

  // Five steps end mid-doorway (0.25 m of the 0.5 m crossing unpaid).
  REQUIRE(fx.harness.runSteps(5) == Status::kOk);
  {
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->phase == MovementPhase::kCrossing);
    REQUIRE(mv->distanceRemaining == Approx(0.25f));
  }
  // Close the door while the character is parked at the exit waypoint.
  REQUIRE(world.environment().closeDoor(fx.roomA, 1, 0.5f) == Status::kOk);

  // Resolution sees kClosed: opens, passes, restores — net kClosed.
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.room == fx.roomB);
  REQUIRE(world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kClosed);
  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), id).size() == 1u);
}

TEST_CASE("Movement: concurrent characters serialise through one closed "
          "door in token order",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // Both characters route over the same closed door; the later-spawned
  // one has a longer leg (arrives two steps later).
  const CharacterId first = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  const CharacterId second = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
  REQUIRE(first < second); // spawn order == token order
  world.events().resolve(world);
  REQUIRE(startMovement(world, first, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);
  REQUIRE(startMovement(world, second, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);

  // first: 5.25 m ⇒ 6 steps. second: 6.75 + 0.5 = 7.25 m ⇒ 8 steps.
  REQUIRE(fx.harness.runSteps(8) == Status::kOk);

  const CharacterState *ch1 = findCharacter(world, first);
  const CharacterState *ch2 = findCharacter(world, second);
  REQUIRE(ch1->agent.room == fx.roomB);
  REQUIRE(ch2->agent.room == fx.roomB);
  REQUIRE(ch1->agent.position.x == Approx(10.25f));
  REQUIRE(ch2->agent.position.x == Approx(10.25f));
  REQUIRE(findMovement(world, first)->status == MovementStatus::kIdle);
  REQUIRE(findMovement(world, second)->status == MovementStatus::kIdle);

  // The door ends kClosed: each crossing found it closed (the first
  // restored it after its own passage), opened, passed and restored.
  REQUIRE(world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kClosed);
  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), first).size() == 1u);
  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), second).size() ==
          1u);

  // D8: within every step the lower token's events precede the higher
  // token's — the open→pass→close sequences serialise in token order.
  const std::vector<CharacterEnteredRoom> entered =
      fx.harness.recorder().ofType<CharacterEnteredRoom>();
  REQUIRE(entered.size() == 2u);
  REQUIRE(entered[0].character == first);
  REQUIRE(entered[1].character == second);
  const std::vector<MovementCompleted> completed =
      fx.harness.recorder().ofType<MovementCompleted>();
  REQUIRE(completed[0].character == first);
  REQUIRE(completed[1].character == second);
}

// ---------------------------------------------------------------------------
// Recompile invalidation + R6 index stability
// ---------------------------------------------------------------------------

TEST_CASE("Movement: recompile mid-move — doors reset, indices stable, "
          "the move completes",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Grow the blueprint (rooms C, D and a door between them) and recompile:
  // geometry immutable in M1, doors only appended — the existing door
  // keeps its compile-time index (R6 stability), and every door status
  // resets to kClosed.
  Blueprint &bp = world.blueprint();
  const RoomId roomC = addRoom(world, roomSquare(40.0f, 0.0f), "C");
  addRoom(world, roomSquare(50.0f, 0.0f), "D"); // the door's neighbour
  REQUIRE(bp.addDoor(roomC, 1, 0.5f, 1.0f) == Status::kOk);
  world.environment().compile(bp);

  REQUIRE(world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kClosed);
  {
    // The crossing's door index still names the same door (R6).
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->status == MovementStatus::kMoving);
    const DoorRuntime *door =
        world.environment().doorByIndex(mv->crossings[0].doorIndex);
    REQUIRE(door != nullptr);
    REQUIRE(door->room == fx.roomA);
    REQUIRE(door->edgeIndex == 1u);
    REQUIRE(door->t == Approx(0.5f));
  }

  // The character opens/restores doors as the route continues and
  // completes the move.
  REQUIRE(fx.harness.runSteps(5) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.room == fx.roomB);
  REQUIRE(ch->agent.position.x == Approx(10.25f));
  REQUIRE(world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kClosed);
  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), id).size() == 1u);
}

// ---------------------------------------------------------------------------
// R3: re-plan and give-up machinery (via the relocation trigger, which
// drives the identical replan()/giveUp() code path)
// ---------------------------------------------------------------------------

TEST_CASE("Movement: re-plan after external relocation — same destination, "
          "new route, movement continues",
          "[movement]") {
  ReplanMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // Character in A heading to C (the only route runs A→B→C).
  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomC)) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Relocate the character into B mid-route (the pre-check trigger).
  REQUIRE(setLocation(world, id, fx.roomB, {15.0f, 5.0f}) == Status::kOk);

  // Next step: the pre-check fires; B != C, so the agent re-plans from B
  // to the SAME destination (C) and continues.
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  {
    const std::vector<MovementReplanned> replanned =
        ofTypeFor<MovementReplanned>(fx.harness.recorder(), id);
    REQUIRE(replanned.size() == 1u);
    REQUIRE(replanned[0].destination == fx.roomC); // goal unchanged
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->status == MovementStatus::kMoving);
    REQUIRE(mv->destination == fx.roomC);
    REQUIRE(mv->legs.size() == 1u);
    REQUIRE(mv->legs[0].room == fx.roomB); // new plan from the new room
  }

  // The new route executes to arrival: (15,5) → (19.75,5) → crossing →
  // (20.25,5).
  REQUIRE(fx.harness.runSteps(6) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.room == fx.roomC);
  REQUIRE(ch->agent.position.x == Approx(20.25f));
  REQUIRE(ch->agent.position.y == Approx(5.0f));
  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), id).size() == 1u);
  // No interruption: the re-planned movement completed.
  REQUIRE(ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id).empty());
}

TEST_CASE("Movement: relocation into the destination room ends the "
          "movement as completed",
          "[movement]") {
  ReplanMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomC)) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Relocate into the destination: the goal is reached however the agent
  // got here.
  REQUIRE(setLocation(world, id, fx.roomC, {25.0f, 5.0f}) == Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), id).size() == 1u);
  REQUIRE(ofTypeFor<MovementReplanned>(fx.harness.recorder(), id).empty());
  REQUIRE(ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id).empty());
  const MovementState *mv = findMovement(world, id);
  REQUIRE(mv->status == MovementStatus::kIdle);
  // The character stays where the relocation put it — movement does not
  // drag it anywhere on arrival.
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.position.x == Approx(25.0f));
  REQUIRE(ch->agent.room == fx.roomC);
}

TEST_CASE("Movement: no route means give up — stay where you are (R3)",
          "[movement]") {
  ReplanMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Relocate into the isolated room: no route to B exists from there.
  REQUIRE(setLocation(world, id, fx.roomIsolated, {45.0f, 45.0f}) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Give up: MovementInterrupted{kNoRoute}, position unchanged (strictly
  // inside the room it was relocated to), status idle.
  const std::vector<MovementInterrupted> interrupted =
      ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id);
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == MovementInterruptReason::kNoRoute);
  REQUIRE(ofTypeFor<MovementReplanned>(fx.harness.recorder(), id).empty());
  const MovementState *mv = findMovement(world, id);
  REQUIRE(mv->status == MovementStatus::kIdle);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.room == fx.roomIsolated);
  REQUIRE(ch->agent.position.x == Approx(45.0f));
  REQUIRE(ch->agent.position.y == Approx(45.0f));
  REQUIRE(pointInPolygon(ch->agent.position,
                         world.blueprint().room(fx.roomIsolated)->vertices()));

  // A later step moves nobody and fires nothing.
  fx.harness.recorder().clear();
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);
  REQUIRE(fx.harness.recorder().entries().empty());
}

// ---------------------------------------------------------------------------
// Interruption: cancellation and supersession
// ---------------------------------------------------------------------------

TEST_CASE("Movement: cancellation stops the movement; a second cancel is "
          "a no-op",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);

  REQUIRE(cancelMovement(world, id) == Status::kOk);
  world.events().resolve(world); // the terminal event resolves at the next
                                 // resolution point
  const std::vector<MovementInterrupted> interrupted =
      ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id);
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == MovementInterruptReason::kCancelled);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);

  // The character stops where it is; later steps move nobody.
  const Vec2 stoppedAt = findCharacter(world, id)->agent.position;
  fx.harness.recorder().clear();
  REQUIRE(fx.harness.runSteps(3) == Status::kOk);
  REQUIRE(fx.harness.recorder().entries().empty());
  REQUIRE(findCharacter(world, id)->agent.position == stoppedAt);

  // Idempotent cancel: kOk, no duplicate event.
  REQUIRE(cancelMovement(world, id) == Status::kOk);
  REQUIRE(ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id).empty());

  // Invalid tokens and non-characters fail.
  REQUIRE(cancelMovement(world, CharacterId(999)) == Status::kFailure);
  const EntityId plain = fx.harness.spawn();
  REQUIRE(cancelMovement(world, CharacterId(plain.raw())) == Status::kFailure);
}

TEST_CASE("Movement: a newer request supersedes the current movement",
          "[movement]") {
  ChainMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);

  // First movement: A → C.
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomC)) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Supersede with A → B: the old movement reports kSuperseded first.
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);
  world.events().resolve(world); // the terminal event resolves at the next
                                 // resolution point
  const std::vector<MovementInterrupted> superseded =
      ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id);
  REQUIRE(superseded.size() == 1u);
  REQUIRE(superseded[0].reason == MovementInterruptReason::kSuperseded);

  // The second movement completes to B.
  REQUIRE(fx.harness.runSteps(6) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.room == fx.roomB);
  REQUIRE(ch->agent.position.x == Approx(10.25f));
  const std::vector<MovementCompleted> completed =
      ofTypeFor<MovementCompleted>(fx.harness.recorder(), id);
  REQUIRE(completed.size() == 1u);
  REQUIRE(completed[0].destination == fx.roomB);

  // Order: the supersession precedes the completion.
  const std::vector<std::string> log = kindsAll(fx.harness.recorder());
  const auto interruptedAt = std::find(log.begin(), log.end(),
                                       "Interrupted:" + std::to_string(id.raw()));
  const auto completedAt = std::find(log.begin(), log.end(),
                                     "Completed:" + std::to_string(id.raw()));
  REQUIRE(interruptedAt != log.end());
  REQUIRE(completedAt != log.end());
  REQUIRE(interruptedAt < completedAt);

  // Starting fresh from idle fires no supersession event.
  fx.harness.recorder().clear();
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomB, fx.roomC)) ==
          Status::kOk);
  REQUIRE(ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id).empty());
}

// ---------------------------------------------------------------------------
// Invalid requests (validate-once: no state change, no events)
// ---------------------------------------------------------------------------

TEST_CASE("Movement: invalid requests are rejected without effect",
          "[movement]") {
  ChainMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);

  const std::vector<NavigationEdge> aToB = routeBetween(world, fx.roomA, fx.roomB);
  const std::vector<NavigationEdge> bToA = routeBetween(world, fx.roomB, fx.roomA);
  const std::vector<NavigationEdge> cToB = routeBetween(world, fx.roomC, fx.roomB);

  auto homeRoute = [&] {
    std::vector<NavigationEdge> r = aToB;
    r.push_back(bToA[0]); // a → b → a: back home.
    return r;
  };
  auto brokenChain = [&] {
    std::vector<NavigationEdge> r = aToB;
    r.push_back(cToB[0]); // c→b is not an edge of b's adjacency.
    return r;
  };
  // route[0] incident to A but leading nowhere: a→b then a hand-crafted
  // edge to an unknown room.
  auto unknownRoom = [&] {
    std::vector<NavigationEdge> r = aToB;
    r.push_back(NavigationEdge{RoomId(999), fx.roomB, 0, 0.5f, 0});
    return r;
  };

  struct Case {
    const char *what;
    std::vector<NavigationEdge> route;
    CharacterId character;
  };
  const std::vector<Case> cases{
      {"empty route", {}, id},
      {"destination == current room", homeRoute(), id},
      {"stale route (not incident to the current room)", bToA, id},
      {"broken chain", brokenChain(), id},
      {"unknown room in the route", unknownRoom(), id},
      {"unknown character token", aToB, CharacterId(999)},
  };

  for (const Case &c : cases) {
    CAPTURE(c.what);
    REQUIRE(world.events().pending() == 0u);
    REQUIRE(startMovement(world, c.character, c.route) == Status::kFailure);
    REQUIRE(world.events().pending() == 0u); // no events fired
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->status == MovementStatus::kIdle); // nothing changed
    REQUIRE(mv->path.empty());
  }

  // A live non-character entity is rejected.
  const EntityId plain = fx.harness.spawn();
  world.events().resolve(world);
  REQUIRE(startMovement(world, CharacterId(plain.raw()), aToB) ==
          Status::kFailure);

  // A failed request while moving leaves the current movement untouched.
  REQUIRE(startMovement(world, id, aToB) == Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(startMovement(world, id, {}) == Status::kFailure);
  REQUIRE(startMovement(world, id, bToA) == Status::kFailure);
  const MovementState *mv = findMovement(world, id);
  REQUIRE(mv->status == MovementStatus::kMoving);
  REQUIRE(mv->destination == fx.roomB);
}

TEST_CASE("Movement: a door whose doorway waypoints cannot be placed fails "
          "the request (fail-safe)",
          "[movement]") {
  // A door authored exactly at a ring corner: its wall point sits on the
  // corner, and both ±δ candidates land on wall lines — no strictly-
  // interior candidate exists, so the request fails rather than produce
  // geometry the strict-interior invariant would reject.
  SimHarness harness(kMovementSeed);
  SIM_HARNESS_CONTEXT(harness);
  WorldState &world = harness.world();
  const RoomId roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
  const RoomId roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
  REQUIRE(world.blueprint().addDoor(roomA, 1, 0.0f, 1.0f) == Status::kOk);
  world.environment().compile(world.blueprint());
  const AgentDefinitionId guard = addDefinition(world);

  CharacterId id;
  REQUIRE(spawnCharacter(world, guard, roomA, {5.0f, 5.0f}, id) ==
          Status::kOk);
  world.events().resolve(world);

  const std::vector<NavigationEdge> route = routeBetween(world, roomA, roomB);
  REQUIRE(startMovement(world, id, route) == Status::kFailure);
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);
}

// ---------------------------------------------------------------------------
// D2: the concave clip — terminal kPathInvalid, no re-plan
// ---------------------------------------------------------------------------

TEST_CASE("Movement: a leg that would leave a concave room's interior "
          "interrupts terminally with kPathInvalid",
          "[movement]") {
  ConcaveMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The character at (1,4) walks to the door at (10, 8): the straight
  // leg (1,4) → (9.75,8) crosses the notch [0,5]×[5,10] — outside the
  // L-room's interior.
  const CharacterId id = fx.spawnGuard(fx.roomL, {1.0f, 4.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomL, fx.roomY)) ==
          Status::kOk);

  // Steps 1 and 2 write valid interior points (~1 m and ~2 m along the
  // leg); step 3's write (~3 m along) lands in the notch and is rejected.
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);
  const Vec2 beforeFailure = findCharacter(world, id)->agent.position;
  REQUIRE(beforeFailure.x == Approx(2.82f).epsilon(0.05f));
  REQUIRE(beforeFailure.y == Approx(4.83f).epsilon(0.05f));

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  const std::vector<MovementInterrupted> interrupted =
      ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id);
  REQUIRE(interrupted.size() == 1u);
  REQUIRE(interrupted[0].reason == MovementInterruptReason::kPathInvalid);

  // Terminal: the character stays at the last validated write; the door
  // was never opened; no re-plan follows (unchanged geometry would
  // reproduce the identical leg).
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.position == beforeFailure);
  REQUIRE(ch->agent.room == fx.roomL);
  REQUIRE(world.environment().doorStatus(fx.roomL, 1, 0.8f) ==
          DoorStatus::kClosed);
  REQUIRE(ofTypeFor<CharacterEnteredRoom>(fx.harness.recorder(), id).empty());
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);

  // Across every recorded write, the position stayed strictly inside the
  // L-room (walls never breached).
  for (const CharacterMoved &move :
       ofTypeFor<CharacterMoved>(fx.harness.recorder(), id)) {
    REQUIRE(pointInPolygon(move.to,
                           world.blueprint().room(fx.roomL)->vertices()));
  }

  fx.harness.recorder().clear();
  REQUIRE(fx.harness.runSteps(3) == Status::kOk);
  REQUIRE(fx.harness.recorder().entries().empty());
  REQUIRE(findCharacter(world, id)->agent.position == beforeFailure);
}

// ---------------------------------------------------------------------------
// Degenerate legs: zero length is legitimate and must not NaN
// (post-implementation bug-hunt finding: 0/0 in pointAtDistance killed
// valid movements with a spurious kPathInvalid).
// ---------------------------------------------------------------------------

TEST_CASE("Movement: a zero-length first leg — spawned at the door — "
          "crosses and completes",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // (9.75, 5) is exactly the t = 0.5 door's exit waypoint: leg 0 has
  // length exactly 0 (start == end). That is a legitimate "already at
  // the door" position — strictly interior, so the spawn accepts it.
  const CharacterId id = fx.spawnGuard(fx.roomA, {9.75f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);
  {
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->legs.size() == 1u);
    REQUIRE(mv->legs[0].waypoints[0].x == Approx(9.75f));
    REQUIRE(mv->legs[0].waypoints[1].x == Approx(9.75f)); // degenerate
    REQUIRE(mv->distanceRemaining == 0.0f);
  }

  // One step's 1.0 m budget pays the 0.5 m crossing: arrival in one
  // step — no NaN, no kPathInvalid.
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch != nullptr);
  REQUIRE(ch->agent.room == fx.roomB);
  REQUIRE(ch->agent.position.x == Approx(10.25f));
  REQUIRE(ch->agent.position.y == Approx(5.0f));
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);
  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), id).size() == 1u);
  REQUIRE(ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id).empty());
  REQUIRE(world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kClosed);
}

TEST_CASE("Movement: a zero-length middle leg — a 2δ-wide corridor — "
          "walks through without interruption",
          "[movement]") {
  // L [0,10]² — corridor [10,10.5]×[0,10] — R [10.5,20.5]×[0,10],
  // doors at (10,5) and (10.5,5). The corridor leg runs from the first
  // door's corridor-side waypoint (10.25,5) to the second door's
  // corridor-side waypoint (10.25,5): length exactly 0, independent of
  // the character's start. Pre-fix this NaN'd the walk and stranded
  // every traveller in the corridor (kPathInvalid mid-route).
  SimHarness harness(kMovementSeed);
  SIM_HARNESS_CONTEXT(harness);
  WorldState &world = harness.world();
  const RoomId roomL = addRoom(world, roomSquare(0.0f, 0.0f), "L");
  const RoomId corridor = addRoom(
      world,
      {{10.0f, 0.0f}, {10.5f, 0.0f}, {10.5f, 10.0f}, {10.0f, 10.0f}},
      "corridor");
  const RoomId roomR = addRoom(world, roomSquare(10.5f, 0.0f), "R");
  REQUIRE(world.blueprint().addDoor(roomL, 1, 0.5f, 1.0f) == Status::kOk);
  REQUIRE(world.blueprint().addDoor(corridor, 1, 0.5f, 1.0f) == Status::kOk);
  world.environment().compile(world.blueprint());
  const AgentDefinitionId guard = addDefinition(world);
  harness.addSystem(updateMovement);

  CharacterId id;
  REQUIRE(spawnCharacter(world, guard, roomL, {5.0f, 5.0f}, id) ==
          Status::kOk);
  world.events().resolve(world);

  std::vector<RoomId> pathRooms;
  std::vector<NavigationEdge> route;
  REQUIRE(world.environment().findPath(roomL, roomR, pathRooms, route) ==
          PathResult::kOk);
  REQUIRE(route.size() == 2u);
  REQUIRE(startMovement(world, id, route) == Status::kOk);
  {
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->legs.size() == 2u);
    REQUIRE(mv->legs[1].room == corridor);
    // The corridor leg is degenerate: its two waypoints coincide.
    REQUIRE(mv->legs[1].waypoints.size() == 2u);
    REQUIRE(mv->legs[1].waypoints[0].x == Approx(10.25f));
    REQUIRE(mv->legs[1].waypoints[0].y == Approx(5.0f));
    REQUIRE(mv->legs[1].waypoints[1].x == Approx(10.25f));
    REQUIRE(mv->legs[1].waypoints[1].y == Approx(5.0f));
  }

  // Total: 4.75 + 0.5 + 0 + 0.5 = 5.75 m ⇒ 6 steps; arrival at the
  // second door's R-side entry waypoint (10.75, 5).
  REQUIRE(harness.runSteps(6) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch != nullptr);
  REQUIRE(ch->agent.room == roomR);
  REQUIRE(ch->agent.position.x == Approx(10.75f));
  REQUIRE(ch->agent.position.y == Approx(5.0f));
  REQUIRE(findMovement(world, id)->status == MovementStatus::kIdle);
  REQUIRE(ofTypeFor<MovementCompleted>(harness.recorder(), id).size() == 1u);
  REQUIRE(ofTypeFor<MovementInterrupted>(harness.recorder(), id).empty());
  // Both doors opened, passed and restored.
  REQUIRE(world.environment().doorStatus(roomL, 1, 0.5f) ==
          DoorStatus::kClosed);
  REQUIRE(world.environment().doorStatus(corridor, 1, 0.5f) ==
          DoorStatus::kClosed);
}

// ---------------------------------------------------------------------------
// R5/R6: parallel doors — the agent crosses the door navigation chose
// ---------------------------------------------------------------------------

TEST_CASE("Movement: parallel doors — the agent crosses the door "
          "Dijkstra chose, not the first-defined one",
          "[movement]") {
  // Two doors between A and B: the first-defined (t = 0.3) stays closed,
  // the later one (t = 0.8) is open, so Dijkstra prefers it by cost.
  // Pre-R5 (D7's hop re-resolution) would have sent the agent through the
  // closed first door — the divergence the reviewer flagged, pinned fixed.
  SimHarness harness(kMovementSeed);
  SIM_HARNESS_CONTEXT(harness);
  WorldState &world = harness.world();
  const RoomId roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
  const RoomId roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
  REQUIRE(world.blueprint().addDoor(roomA, 1, 0.3f, 1.0f) == Status::kOk);
  REQUIRE(world.blueprint().addDoor(roomA, 1, 0.8f, 1.0f) == Status::kOk);
  world.environment().compile(world.blueprint());
  REQUIRE(world.environment().openDoor(roomA, 1, 0.8f) == Status::kOk);
  const AgentDefinitionId guard = addDefinition(world);
  harness.addSystem(updateMovement);

  CharacterId id;
  REQUIRE(spawnCharacter(world, guard, roomA, {5.0f, 5.0f}, id) ==
          Status::kOk);
  world.events().resolve(world);

  const std::vector<NavigationEdge> route = routeBetween(world, roomA, roomB);
  REQUIRE(route.size() == 1u);
  REQUIRE(route[0].doorT == Approx(0.8f)); // the open door wins the cost
  REQUIRE(startMovement(world, id, route) == Status::kOk);

  // The crossing carries the chosen door's exact index (R5/R6).
  {
    const MovementState *mv = findMovement(world, id);
    REQUIRE(mv->crossings.size() == 1u);
    REQUIRE(mv->crossings[0].doorIndex == route[0].doorIndex);
    const DoorRuntime *door = world.environment().doorByIndex(mv->crossings[0].doorIndex);
    REQUIRE(door != nullptr);
    REQUIRE(door->t == Approx(0.8f)); // resolves to exactly that door
  }

  // Leg (5,5) → (9.75,8) ≈ 5.62 m + 0.5 m crossing ⇒ 7 steps; arrival at
  // the t=0.8 door's entry waypoint (10.25, 8) — crossing the t=0.3 door
  // would have arrived at (10.25, 3).
  REQUIRE(harness.runSteps(7) == Status::kOk);
  const CharacterState *ch = findCharacter(world, id);
  REQUIRE(ch->agent.room == roomB);
  REQUIRE(ch->agent.position.x == Approx(10.25f));
  REQUIRE(ch->agent.position.y == Approx(8.0f));

  // The open door was passed untouched; the first-defined door was never
  // touched at all.
  REQUIRE(world.environment().doorStatus(roomA, 1, 0.8f) == DoorStatus::kOpen);
  REQUIRE(world.environment().doorStatus(roomA, 1, 0.3f) == DoorStatus::kClosed);
}

// ---------------------------------------------------------------------------
// Destruction, zero-delta guard, multiple agents, determinism
// ---------------------------------------------------------------------------

TEST_CASE("Movement: destroying a moving character is silent; steps "
          "continue safely",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);

  // The component dies with the entity; EntityDestroyed already reports
  // the fact — no MovementInterrupted for a dead character.
  REQUIRE(world.entities().destroy(id) == Status::kOk);
  REQUIRE(fx.harness.runSteps(3) == Status::kOk); // no crash, skips it
  REQUIRE(ofTypeFor<MovementInterrupted>(fx.harness.recorder(), id).empty());
  REQUIRE(ofTypeFor<MovementCompleted>(fx.harness.recorder(), id).empty());
  REQUIRE(findMovement(world, id) == nullptr);
  const std::vector<EntityDestroyed> destroyed =
      fx.harness.recorder().ofType<EntityDestroyed>();
  REQUIRE(destroyed.size() == 1u);
}

TEST_CASE("Movement: a system step without time advancement moves nobody",
          "[movement]") {
  TwoRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
  world.events().resolve(world);
  REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);

  // No advance: lastUpdateAt equals now — zero elapsed, no movement, no
  // events, lastUpdateAt untouched.
  updateMovement(world);
  REQUIRE(world.events().pending() == 0u);
  REQUIRE(findCharacter(world, id)->agent.position.x == Approx(5.0f));
  REQUIRE(findMovement(world, id)->status == MovementStatus::kMoving);

  // Advancing one second moves exactly one metre.
  REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
  updateMovement(world);
  world.events().resolve(world);
  REQUIRE(findCharacter(world, id)->agent.position.x == Approx(6.0f).epsilon(0.01f));
  REQUIRE(ofTypeFor<CharacterMoved>(fx.harness.recorder(), id).size() == 1u);
}

TEST_CASE("Movement: multiple agents progress independently; events "
          "interleave in token order; runs are identical",
          "[movement]") {
  // Run the scenario and capture the full logs; running it twice with the
  // same seed and operations must produce bit-identical logs (D8's
  // explicit token sort, not entt's create/destroy-dependent iteration).
  auto runOnce = [] {
    TwoRoomMovement fx;
    WorldState &world = fx.world();
    const CharacterId first = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
    const CharacterId second = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
    world.events().resolve(world);
    REQUIRE(startMovement(world, first,
                          routeBetween(world, fx.roomA, fx.roomB)) ==
            Status::kOk);
    REQUIRE(startMovement(world, second,
                          routeBetween(world, fx.roomA, fx.roomB)) ==
            Status::kOk);
    REQUIRE(fx.harness.runSteps(8) == Status::kOk);
    return std::make_pair(describeAll(fx.harness.recorder()),
                          kindsAll(fx.harness.recorder()));
  };

  const auto [described1, kinds1] = runOnce();
  const auto [described2, kinds2] = runOnce();
  REQUIRE(described1 == described2); // bit-identical positions and events
  REQUIRE(kinds1 == kinds2);

  // The interleaving, pinned. The characters were spawned first (at
  // (5,5), 5.25 m ⇒ 6 steps) and second (at (3,5), 7.25 m ⇒ 8 steps);
  // their tokens resolve deterministically from the log itself.
  std::vector<std::string> ids;
  for (const std::string &kind : kinds1) {
    if (kind.rfind("Moved:", 0) == 0) {
      const std::string id = kind.substr(6);
      if (std::find(ids.begin(), ids.end(), id) == ids.end()) {
        ids.push_back(id);
      }
    }
  }
  REQUIRE(ids.size() == 2u);
  const std::string lower = ids[0] < ids[1] ? ids[0] : ids[1];
  const std::string higher = ids[0] < ids[1] ? ids[1] : ids[0];

  std::vector<std::string> expected{"Created", "Created"};
  for (int step = 0; step < 5; ++step) {
    // Steps 1-5: both characters walk; the lower token first (D8).
    expected.push_back("Moved:" + lower);
    expected.push_back("Moved:" + higher);
  }
  // Step 6: the lower-token character completes (flip write, entered,
  // completed), then the higher-token character walks.
  expected.push_back("Moved:" + lower);
  expected.push_back("Entered:" + lower);
  expected.push_back("Completed:" + lower);
  expected.push_back("Moved:" + higher);
  // Step 7: the higher-token character finishes its leg.
  expected.push_back("Moved:" + higher);
  // Step 8: it crosses and completes.
  expected.push_back("Moved:" + higher);
  expected.push_back("Entered:" + higher);
  expected.push_back("Completed:" + higher);
  REQUIRE(kinds1 == expected);
}

// ---------------------------------------------------------------------------
// Determinism: two identical harness runs produce identical logs
// ---------------------------------------------------------------------------

TEST_CASE("Movement: two identical runs produce bit-identical recorder "
          "logs",
          "[movement]") {
  auto runOnce = [] {
    ChainMovement fx;
    WorldState &world = fx.world();
    const CharacterId id = fx.spawnGuard(fx.roomA, {5.0f, 5.0f});
    world.events().resolve(world);
    REQUIRE(startMovement(world, id, routeBetween(world, fx.roomA, fx.roomC)) ==
            Status::kOk);
    REQUIRE(fx.harness.runSteps(16) == Status::kOk);
    return describeAll(fx.harness.recorder());
  };
  REQUIRE(runOnce() == runOnce());
}