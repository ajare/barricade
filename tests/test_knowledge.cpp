// SIM-014: Character knowledge base tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-014-character-knowledge.md: characters maintain
// independent knowledge; observations update only the observing character's
// knowledge; characters do not automatically know about undetected entities
// (room gate and line-of-sight gate); last-known positions can become stale
// without changing authoritative entity positions. Also pins the design
// decisions R1-R7 (spawn-attached component, world-level subscriber, typed
// last-wins records, payload-only monotonicity-guarded updates, derived
// per-fact-kind staleness, policy enum, append-only log) and the D1/D3
// behaviours (destroy-invalidation, install-once semantics). See
// docs/systems/knowledge.md.

#include "barricade/world/knowledge.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

using namespace barricade;
using test::SimHarness;

namespace {

/// Named seed for the knowledge suites (committed tests use explicit named
/// seeds, per the harness convention).
constexpr std::uint64_t kKnowledgeSeed = 0x4E6FE55ULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_perception.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy). Edges (ring
/// order): 0 bottom, 1 right, 2 top, 3 left.
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

/// CCW U-shaped room (the concave-visibility fixture): a 12×12 square with
/// a 6×8 notch cut from the top centre. The arms are 3 m wide; a sightline
/// between the arms at y = 8 crosses the notch walls (x = 3 and x = 9) and
/// is blocked, while the bottom band (y < 4) sees across.
std::vector<Vec2> roomU() {
  return {{0.0f, 0.0f},
          {12.0f, 0.0f},
          {12.0f, 12.0f},
          {9.0f, 12.0f},
          {9.0f, 4.0f},
          {3.0f, 4.0f},
          {3.0f, 12.0f},
          {0.0f, 12.0f}};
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

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// Single-room world, no systems registered: unit- and handler-level tests
/// (publish + resolve directly, or pure function calls).
struct PlainWorld {
  SimHarness harness;
  RoomId room;
  AgentDefinitionId guard;

  PlainWorld() : harness(kKnowledgeSeed) {
    WorldState &world = harness.world();
    room = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// Two 10×10 rooms sharing an edge, one door (the two_rooms_door.json
/// geometry, programmatic). Perception is registered by the caller.
struct TwoRoomKnowledge {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;

  TwoRoomKnowledge() : harness(kKnowledgeSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
  }

  void withPerception() { harness.addSystem(updatePerception); }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// The concave U-room fixture (the line-of-sight gate): one room, perception
/// registered by the fixture.
struct UKnowledge {
  SimHarness harness;
  RoomId room;
  AgentDefinitionId guard;

  UKnowledge() : harness(kKnowledgeSeed) {
    WorldState &world = harness.world();
    room = addRoom(world, roomU(), "U");
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    harness.addSystem(updatePerception);
  }

  WorldState &world() { return harness.world(); }

  CharacterId spawnGuard(const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// Hand-built observation records for the handler-level tests (seam
/// injection: the real pipeline stamps time/confidence/reason — these tests
/// pin the handler's behaviour on explicit records).
Observation makeObs(EntityId observer, EntityId observed, RoomId room,
                    Vec2 position, SimTimePoint time) {
  return Observation{observer, observed, room, position, time,
                     kDefaultObservationConfidence,
                     ObservationKind::kSameRoom};
}

} // namespace

// ---------------------------------------------------------------------------
// R1: spawn attaches the component; queries are fail-safe
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: spawn attaches an empty KnowledgeBase; queries are "
          "fail-safe",
          "[knowledge]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  const CharacterId id = fx.spawnGuard({5.0f, 5.0f});

  // R1: non-null from spawn, empty.
  const KnowledgeBase *kb = findKnowledge(world, id);
  REQUIRE(kb != nullptr);
  REQUIRE(kb->known.empty());
  REQUIRE(kb->observations.empty());
  REQUIRE(kb->knownRooms.empty());

  // Fail-safe queries: invalid and garbage tokens and live non-agents all
  // answer null/false — never throw.
  REQUIRE(findKnowledge(world, EntityId(999)) == nullptr);
  REQUIRE(findKnowledge(world, invalidId<EntityId>()) == nullptr);
  const EntityId plain = fx.harness.spawn(); // a bare entity, no components
  REQUIRE(findKnowledge(world, plain) == nullptr);
  REQUIRE(findKnownEntity(world, id, EntityId(999)) == nullptr);
  REQUIRE(findKnownEntity(world, id, id) == nullptr); // no belief about self
  REQUIRE_FALSE(knowsRoom(world, EntityId(999), fx.room));
  REQUIRE_FALSE(knowsRoom(world, id, fx.room));
  REQUIRE(fx.harness.destroy(plain) == Status::kOk);

  const CharacterId doomed = fx.spawnGuard({5.0f, 5.0f});
  REQUIRE(world.entities().destroy(doomed) == Status::kOk);
  REQUIRE(findKnowledge(world, doomed) == nullptr); // stale: gone, no dangling
}

// ---------------------------------------------------------------------------
// R5/R6: the window table and the staleness boundary
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: staleness windows default per kind; stale is strictly "
          "past the window",
          "[knowledge]") {
  // The table answers per kind; M1 every kind defaults to the global window.
  REQUIRE(staleDurationFor(KnowledgeFact::kPosition) ==
          kKnowledgeStaleDuration);
  REQUIRE(staleDurationFor(KnowledgeFact::kRoom) == kKnowledgeStaleDuration);
  // Fail-closed on the sentinel and on garbage: the default, never UB.
  REQUIRE(staleDurationFor(KnowledgeFact::kCount) == kKnowledgeStaleDuration);
  REQUIRE(staleDurationFor(static_cast<KnowledgeFact>(99)) ==
          kKnowledgeStaleDuration);

  // Boundary: an age exactly equal to the window is still fresh; stale is
  // strictly past (the deliberate other way round from the range gate).
  const KnownEntity entry{{0.0f, 0.0f}, RoomId(1), SimTimePoint{}, 1.0f};
  const SimTimePoint atWindow = SimTimePoint{} + kKnowledgeStaleDuration;
  REQUIRE_FALSE(factIsStale(entry, KnowledgeFact::kPosition, atWindow));
  REQUIRE(factIsStale(entry, KnowledgeFact::kPosition,
                      atWindow + SimDuration{1}));
  REQUIRE_FALSE(entryIsStale(entry, atWindow));
  REQUIRE(entryIsStale(entry, atWindow + SimDuration{1}));
}

TEST_CASE("Knowledge: per-fact windows age independently (test-seam "
          "overload)",
          "[knowledge]") {
  // The mechanism, with windows chosen per fact (the constexpr M1 windows
  // cannot be varied; the seam overload can).
  const KnownEntity entry{{0.0f, 0.0f}, RoomId(1), SimTimePoint{}, 1.0f};
  const SimTimePoint now = SimTimePoint{} + SimDuration{31};
  REQUIRE(factIsStale(entry, KnowledgeFact::kPosition, now, SimDuration{30}));
  REQUIRE_FALSE(factIsStale(entry, KnowledgeFact::kRoom, now,
                             SimDuration{120}));
  // entryIsStale consults the table (both 30 s in M1): both stale at 31 s.
  REQUIRE(entryIsStale(entry, now));
  // Boundary through the seam: age == window is fresh.
  REQUIRE_FALSE(factIsStale(entry, KnowledgeFact::kPosition, now,
                             SimDuration{31}));
}

// ---------------------------------------------------------------------------
// AC: observations update only the observing character's knowledge
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: an observation updates only the observing character's "
          "knowledge",
          "[knowledge]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const CharacterId a = fx.spawnGuard({3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard({7.0f, 5.0f});
  const CharacterId c = fx.spawnGuard({5.0f, 8.0f});

  world.events().publish(
      ObservationMade{makeObs(a, b, fx.room, {7.0f, 5.0f}, SimTimePoint{})});
  world.events().resolve(world);

  const KnowledgeBase *kbA = findKnowledge(world, a);
  REQUIRE(kbA != nullptr);
  REQUIRE(kbA->known.size() == 1u);
  const KnownEntity *knownB = findKnownEntity(world, a, b);
  REQUIRE(knownB != nullptr);
  REQUIRE(knownB->lastKnownPosition.x == 7.0f);
  REQUIRE(knownB->lastKnownRoom == fx.room);
  REQUIRE(knownB->lastObserved == SimTimePoint{});
  REQUIRE(kbA->observations.size() == 1u);
  REQUIRE(kbA->knownRooms.count(fx.room) == 1u);
  REQUIRE(knowsRoom(world, a, fx.room));

  // b and c: untouched — no observation named them as observer.
  REQUIRE(findKnowledge(world, b)->known.empty());
  REQUIRE(findKnowledge(world, b)->knownRooms.empty());
  REQUIRE(findKnowledge(world, c)->known.empty());
  REQUIRE(findKnowledge(world, c)->knownRooms.empty());
  REQUIRE_FALSE(knowsRoom(world, b, fx.room));

  // Records are treated as data (R4's payload-only posture): a
  // seam-injected record naming its own observer as observed — which the
  // perception rules never produce — creates a self-belief slot rather
  // than being content-filtered.
  world.events().publish(
      ObservationMade{makeObs(a, a, fx.room, {3.0f, 5.0f}, SimTimePoint{})});
  world.events().resolve(world);
  REQUIRE(findKnownEntity(world, a, a) != nullptr);
  REQUIRE(findKnowledge(world, a)->observations.size() == 2u);
  // Still only a's component changed.
  REQUIRE(findKnowledge(world, b)->known.empty());
}

TEST_CASE("Knowledge: resolveObservations installs the queued observations "
          "as belief and leaves other events queued",
          "[knowledge]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const CharacterId a = fx.spawnGuard({3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard({7.0f, 5.0f});
  // Flush the spawns' events: a clean baseline.
  world.events().resolve(world);
  REQUIRE(world.events().pending() == 0);

  // One observation for a and one non-observation event, interleaved.
  world.events().publish(
      ObservationMade{makeObs(a, b, fx.room, {7.0f, 5.0f}, SimTimePoint{})});
  world.events().publish(EntityCreated{EntityId{42}});
  REQUIRE(world.events().pending() == 2);

  // resolveObservations resolves ONLY the ObservationMade...
  resolveObservations(world);

  // ...which became belief for a (the observer); b, never an observer, is
  // untouched.
  REQUIRE(findKnownEntity(world, a, b) != nullptr);
  REQUIRE(findKnowledge(world, b)->known.empty());
  // ...and the non-observation event is still queued.
  REQUIRE(world.events().pending() == 1);

  // A full resolve then delivers the survivor (nothing left).
  world.events().resolve(world);
  REQUIRE(world.events().pending() == 0);
}

// ---------------------------------------------------------------------------
// R4: the monotonicity guard; the log records deliveries
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: an older record never rolls back a newer belief; the "
          "log records deliveries",
          "[knowledge]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const CharacterId a = fx.spawnGuard({3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard({7.0f, 5.0f});

  // Newer record first (t = 100 s), then an injected older record (t = 50 s,
  // different position): the guard holds the belief at the newer snapshot.
  world.events().publish(ObservationMade{
      makeObs(a, b, fx.room, {7.0f, 5.0f}, SimTimePoint{} + SimDuration{100})});
  world.events().publish(ObservationMade{
      makeObs(a, b, fx.room, {1.0f, 1.0f}, SimTimePoint{} + SimDuration{50})});
  world.events().resolve(world);

  const KnownEntity *known = findKnownEntity(world, a, b);
  REQUIRE(known != nullptr);
  REQUIRE(known->lastKnownPosition.x == 7.0f);
  REQUIRE(known->lastObserved == SimTimePoint{} + SimDuration{100});
  // The log is exempt from the guard: both deliveries are recorded.
  REQUIRE(findKnowledge(world, a)->observations.size() == 2u);

  // An equal-timestamp duplicate (re-emitted observation) is admitted; the
  // slot's values do not change.
  world.events().publish(ObservationMade{
      makeObs(a, b, fx.room, {7.0f, 5.0f}, SimTimePoint{} + SimDuration{100})});
  world.events().resolve(world);
  const KnownEntity *again = findKnownEntity(world, a, b);
  REQUIRE(again != nullptr);
  REQUIRE(again->lastKnownPosition.x == 7.0f);
  REQUIRE(again->lastObserved == SimTimePoint{} + SimDuration{100});
  REQUIRE(findKnowledge(world, a)->observations.size() == 3u);
}

// ---------------------------------------------------------------------------
// Fail-safe handler: destroyed or component-less observers
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: the handler is fail-safe on destroyed or "
          "component-less observers",
          "[knowledge]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const CharacterId a = fx.spawnGuard({3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard({7.0f, 5.0f});

  // Observer destroyed before the resolve: the delivery finds no component.
  world.events().publish(
      ObservationMade{makeObs(a, b, fx.room, {7.0f, 5.0f}, SimTimePoint{})});
  REQUIRE(fx.harness.destroy(a) == Status::kOk);
  world.events().resolve(world); // no crash; the destroy delivery is harmless
  REQUIRE(findKnowledge(world, b)->known.empty());

  // Garbage observer token: dropped silently.
  world.events().publish(ObservationMade{
      makeObs(EntityId(999), b, fx.room, {7.0f, 5.0f}, SimTimePoint{})});
  world.events().resolve(world);
  REQUIRE(findKnowledge(world, b)->known.empty());

  // Live entity without the component: dropped silently.
  const EntityId plain = fx.harness.spawn();
  world.events().publish(
      ObservationMade{makeObs(plain, b, fx.room, {7.0f, 5.0f},
                              SimTimePoint{})});
  world.events().resolve(world);
  REQUIRE(findKnowledge(world, b)->known.empty());
}

// ---------------------------------------------------------------------------
// D1: destroy-invalidation
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: destroying an observed entity drops its entry from "
          "every knowledge base",
          "[knowledge]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const CharacterId a = fx.spawnGuard({3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard({7.0f, 5.0f});

  world.events().publish(
      ObservationMade{makeObs(a, b, fx.room, {7.0f, 5.0f}, SimTimePoint{})});
  world.events().resolve(world);
  REQUIRE(findKnownEntity(world, a, b) != nullptr);

  REQUIRE(fx.harness.destroy(b) == Status::kOk);
  world.events().resolve(world);

  REQUIRE(findKnownEntity(world, a, b) == nullptr); // the belief is gone
  // History outlives belief: the raw record and the room knowledge remain.
  REQUIRE(findKnowledge(world, a)->observations.size() == 1u);
  REQUIRE(knowsRoom(world, a, fx.room));
}

// ---------------------------------------------------------------------------
// D3: install-once semantics
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: double-install is documented, not catastrophic",
          "[knowledge]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);
  installKnowledge(world); // double install: the documented degradation

  const CharacterId a = fx.spawnGuard({3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard({7.0f, 5.0f});

  world.events().publish(
      ObservationMade{makeObs(a, b, fx.room, {7.0f, 5.0f}, SimTimePoint{})});
  world.events().resolve(world);

  REQUIRE(findKnownEntity(world, a, b) != nullptr);
  REQUIRE(findKnowledge(world, a)->known.size() == 1u); // one belief slot
  // The log records what the channel delivered — twice, because it did.
  REQUIRE(findKnowledge(world, a)->observations.size() == 2u);
}

// ---------------------------------------------------------------------------
// End-to-end: perception → event → belief in one stepped run
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: one stepped run fills the observer's belief from "
          "perception",
          "[knowledge]") {
  TwoRoomKnowledge fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();
  WorldState &world = fx.world();
  installKnowledge(world);

  const CharacterId a = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // a believes in b, and vice versa; the belief agrees with the record.
  const KnownEntity *knownB = findKnownEntity(world, a, b);
  REQUIRE(knownB != nullptr);
  REQUIRE(knownB->lastKnownPosition.x == 7.0f);
  REQUIRE(knownB->lastKnownRoom == fx.roomA);
  REQUIRE(knownB->lastObserved == world.now()); // stamped at generation
  REQUIRE(knownB->confidence == kDefaultObservationConfidence);
  REQUIRE(findKnownEntity(world, b, a) != nullptr);
  REQUIRE(knowsRoom(world, a, fx.roomA));
  REQUIRE_FALSE(knowsRoom(world, a, fx.roomB));

  // The belief index agrees with the channel history.
  const KnowledgeBase *kbA = findKnowledge(world, a);
  REQUIRE(kbA != nullptr);
  REQUIRE(kbA->observations.size() == 1u);
  REQUIRE(kbA->observations[0].observed == b);
}

// ---------------------------------------------------------------------------
// AC: characters maintain independent knowledge
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: knowledge is independent — only what each agent "
          "observed",
          "[knowledge]") {
  TwoRoomKnowledge fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  fx.withPerception();
  WorldState &world = fx.world();
  installKnowledge(world);

  const CharacterId a = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard(fx.roomA, {7.0f, 5.0f});
  const CharacterId c = fx.spawnGuard(fx.roomB, {15.0f, 5.0f});

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // a and b see each other; c is in the other room and sees no one.
  REQUIRE(findKnownEntity(world, a, b) != nullptr);
  REQUIRE(findKnownEntity(world, b, a) != nullptr);
  REQUIRE(findKnownEntity(world, a, c) == nullptr); // c undetected by a
  REQUIRE(findKnownEntity(world, c, a) == nullptr);
  REQUIRE(findKnowledge(world, c)->known.empty());
  REQUIRE_FALSE(knowsRoom(world, c, fx.roomA));
}

// ---------------------------------------------------------------------------
// AC: characters do not automatically know about undetected entities
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: undetected entities stay unknown — room gate and "
          "line of sight",
          "[knowledge]") {
  // The room gate: characters in different rooms observe nothing of each
  // other, so neither holds a belief about the other.
  {
    TwoRoomKnowledge fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.withPerception();
    WorldState &world = fx.world();
    installKnowledge(world);

    const CharacterId a = fx.spawnGuard(fx.roomA, {3.0f, 5.0f});
    const CharacterId b = fx.spawnGuard(fx.roomB, {15.0f, 5.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);

    REQUIRE(findKnownEntity(world, a, b) == nullptr);
    REQUIRE(findKnownEntity(world, b, a) == nullptr);
    REQUIRE_FALSE(knowsRoom(world, a, fx.roomB));
  }

  // The line-of-sight gate: same room, in range (9 m ≤ 10 m), but a wall
  // corner stands between the occupants of the U-room's arms — no
  // observation, no belief. The bottom band sees across: same characters,
  // moved into the clear band, are observed on the next step.
  {
    UKnowledge fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world(); // perception registered by the fixture
    installKnowledge(world);

    const CharacterId left = fx.spawnGuard({1.5f, 8.0f});
    const CharacterId right = fx.spawnGuard({10.5f, 8.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);

    REQUIRE(findKnownEntity(world, left, right) == nullptr);
    REQUIRE(findKnownEntity(world, right, left) == nullptr);

    REQUIRE(setLocation(world, left, fx.room, {1.5f, 2.0f}) == Status::kOk);
    REQUIRE(setLocation(world, right, fx.room, {10.5f, 2.0f}) == Status::kOk);
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);

    REQUIRE(findKnownEntity(world, left, right) != nullptr);
    REQUIRE(findKnownEntity(world, right, left) != nullptr);
  }
}

// ---------------------------------------------------------------------------
// AC: last-known positions become stale without changing authoritative
// entity positions
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: last-known positions age without changing "
          "authoritative positions",
          "[knowledge]") {
  PlainWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const CharacterId a = fx.spawnGuard({3.0f, 5.0f});
  const CharacterId b = fx.spawnGuard({7.0f, 5.0f});

  // a observes b where b is.
  world.events().publish(
      ObservationMade{makeObs(a, b, fx.room, {7.0f, 5.0f}, world.now())});
  world.events().resolve(world);
  REQUIRE(findKnownEntity(world, a, b) != nullptr);

  // b moves — authoritatively — without being observed again.
  REQUIRE(setLocation(world, b, fx.room, {2.0f, 2.0f}) == Status::kOk);

  // The belief holds the old position (stale, but present); the truth has
  // moved on. The two questions never mix.
  const KnownEntity *known = findKnownEntity(world, a, b);
  REQUIRE(known != nullptr);
  REQUIRE(known->lastKnownPosition.x == 7.0f);
  const AgentState *truth = findAgent(world, b);
  REQUIRE(truth != nullptr);
  REQUIRE(truth->position.x == 2.0f);

  // Past the window: the fact is stale, and the prune task removes the
  // fully-stale entry. The authoritative position is untouched throughout;
  // the history remains.
  REQUIRE(world.advance(SimDuration{31}) == Status::kOk);
  REQUIRE(factIsStale(*known, KnowledgeFact::kPosition, world.now()));
  updateKnowledge(world);
  REQUIRE(findKnownEntity(world, a, b) == nullptr); // pruned
  REQUIRE(findAgent(world, b)->position.x == 2.0f);
  REQUIRE(findKnowledge(world, a)->observations.size() == 1u);
  REQUIRE(knowsRoom(world, a, fx.room));
}

// ---------------------------------------------------------------------------
// Determinism (the SIM-012 rule applied to knowledge state)
// ---------------------------------------------------------------------------

TEST_CASE("Knowledge: two identical runs produce bit-identical knowledge "
          "state",
          "[knowledge]") {
  // One scenario builder, two fresh harnesses, same named seed: the whole
  // knowledge state (belief slots, logs, rooms) must match. No
  // harness-context macro inside the builder: the harness is constructed in
  // a helper scope, so this test relies on its named seed and the direct
  // run comparison (the harness convention for such tests).
  auto run = []() {
    SimHarness harness(kKnowledgeSeed);
    WorldState &world = harness.world();
    const RoomId roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    const RoomId roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    const AgentDefinitionId guard = addDefinition(world);
    harness.addSystem(updatePerception);
    installKnowledge(world);

    CharacterId a;
    REQUIRE(spawnCharacter(world, guard, roomA, {3.0f, 5.0f}, a) ==
            Status::kOk);
    CharacterId b;
    REQUIRE(spawnCharacter(world, guard, roomA, {7.0f, 5.0f}, b) ==
            Status::kOk);
    CharacterId c;
    REQUIRE(spawnCharacter(world, guard, roomB, {15.0f, 5.0f}, c) ==
            Status::kOk);
    (void)b;
    (void)c;

    REQUIRE(harness.runSteps(3) == Status::kOk);

    // Dump every knowledge base, in ascending token order: belief slots,
    // log records, rooms.
    std::vector<std::string> lines;
    const auto &registry = world.entities().enttRegistry();
    std::vector<EntityId> holders;
    auto view = registry.view<KnowledgeBase>();
    for (const entt::entity entity : view) {
      holders.push_back(EntityRegistry::tokenFromEntt(entity));
    }
    std::sort(holders.begin(), holders.end());
    for (const EntityId holder : holders) {
      const KnowledgeBase *kb = findKnowledge(world, holder);
      lines.push_back("KB(" + std::to_string(holder.raw()) + ")");
      for (const auto &entry : kb->known) {
        lines.push_back("  known(" + std::to_string(entry.first.raw()) + "," +
                        std::to_string(entry.second.lastKnownPosition.x) +
                        "," +
                        std::to_string(entry.second.lastKnownPosition.y) +
                        "," + std::to_string(entry.second.lastKnownRoom.raw()) +
                        "," +
                        std::to_string(entry.second.lastObserved
                                           .time_since_epoch()
                                           .count()) +
                        "," + std::to_string(entry.second.confidence) + ")");
      }
      for (const Observation &o : kb->observations) {
        lines.push_back("  obs(" + std::to_string(o.observer.raw()) + "," +
                        std::to_string(o.observed.raw()) + "," +
                        std::to_string(o.room.raw()) + "," +
                        std::to_string(o.position.x) + "," +
                        std::to_string(o.position.y) + "," +
                        std::to_string(o.time.time_since_epoch().count()) +
                        ")");
      }
      for (const RoomId room : kb->knownRooms) {
        lines.push_back("  room(" + std::to_string(room.raw()) + ")");
      }
    }
    return lines;
  };

  const std::vector<std::string> first = run();
  const std::vector<std::string> second = run();
  REQUIRE(first == second);
  // Vacuity guard: the dump must carry belief content, not just the
  // unconditional per-holder header lines — a dead pipeline (no
  // observations ever delivered) would still produce equal, non-empty
  // lists.
  std::size_t beliefLines = 0;
  for (const std::string &line : first) {
    if (line.find("known(") != std::string::npos ||
        line.find("obs(") != std::string::npos) {
      ++beliefLines;
    }
  }
  REQUIRE(beliefLines > 0u);
}