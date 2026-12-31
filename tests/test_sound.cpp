// SIM-048 — Sound propagation (the test suite).
//
// The 21 cases of the proposal's §5, one TEST_CASE each, every one tagged
// [sound] (house style: descriptive names, domain vocabulary, exact-position
// fixtures so the arithmetic is pinned rather than approximate). The seed is
// 0x51C048 — one past SIM-047's 0x51C047, the per-ticket convention.
//
// What the suite pins, in the proposal's own words:
//   1. same-room propagation and the budget arithmetic (§5.1)
//   2. the neutral-listener anchor: radius == kDefaultHearingRange gives
//      sensitivity exactly 1.0, so reach == range bit-for-bit (§5.2)
//   3. sensitivity scaling and the fail-closed listener gates (§5.3)
//   4. the door-penalty table, pure (§5.4)
//   5. cross-room propagation: walls block, doors carry, penalties shrink
//      reach exactly as authored (§5.5)
//   6. multi-hop: the cheapest acoustic route wins, open vs closed only
//      through the budget arithmetic (§5.6)
//   7. entity-less delivery: a sound may name no agent; the record carries
//      the invalid source, the log and recentHearings carry the record, and
//      staleness prunes the never-existed slot (§5.7)
//   8. the capability gate: only kHearing listeners hear; the perception
//      loop skips the rule-less kind without warning or crash (§5.8)
//   9. self-exclusion: a source never hears its own sound (§5.9)
//  10. footsteps: one emission per moving agent per step, after consumption,
//      deduplicated across legs and crossings, silent when still (§5.10)
//  11. stealth modulation: the centred term, bit-exact at neutral, and the
//      movement-driven reach it produces (§5.11)
//  12. door emission: one kDoor per successful transition, at the actor;
//      rejected transitions emit nothing (§5.12)
//  13. attack emission: one kImpact per resolution (hit AND miss), after
//      AttackResolved (§5.13)
//  14. the §4.2 canonical episode end to end: C opens D, T hears, investigates
//  15. silence and loss: stale hearing beliefs age out; kSearchHidden
//      engages past the unobserved gap (§5.15)
//  16. same-turn cadence: belief installed before generation, for both the
//      movement and the action emission path (D2)
//  17. determinism: two same-seed runs are bit-identical
//  18. fail-safe: garbage in, nothing out, never a throw
//  19. voice emission: one kVoice per sender per admitted share pass
//  20. cross-room voice: the voice event carries through an open door
//  21. content does not ride: the hearing listener learns the sender, not
//      the message's subject

#include "barricade/world/sound.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/action.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/communication.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/threat_objectives.hpp"
#include "barricade/world/world_state.hpp"
#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>
#include <entt/entity/registry.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// The suite's seed: SIM-048's ticket number's hex family, one past
/// SIM-047's 0x51C047 (the per-ticket convention).
constexpr std::uint64_t kSoundSeed = 0x51C048ULL;

// ---------------------------------------------------------------------------
// Small helpers (the per-file duplication is the house pattern)
// ---------------------------------------------------------------------------

/// Bit-identical float comparison (the test_attribute_modifiers.cpp helper,
/// duplicated per file — the house pattern).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// A float's raw bits as a string — the determinism dump compares these
/// bit-for-bit, so a rendering change can never mask a real difference.
std::string floatBits(float v) {
  std::uint32_t bits;
  std::memcpy(&bits, &v, sizeof(bits));
  return std::to_string(bits);
}

/// CCW square ring with its lower-left corner at (dx, dy) and the given
/// side length. Every door in this suite is authored at a wall midpoint
/// (t = 0.5), whose position is direction-independent — the exact pin.
std::vector<Vec2> roomRing(float dx, float dy, float size) {
  return {{dx, dy},
          {dx + size, dy},
          {dx + size, dy + size},
          {dx, dy + size}};
}

RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name) {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

/// Drain the queue and drop the recorded events (the settle pattern: spawns
/// and manual emissions must not leak into the next pin's counts).
void settle(SimHarness &harness) {
  harness.world().events().resolve(harness.world());
  harness.recorder().clear();
}

/// The hearing records (reason == kHearing) delivered to \c observer, in
/// delivery order.
std::vector<Observation> hearingRecords(const EventRecorder &recorder,
                                        EntityId observer) {
  std::vector<Observation> out;
  for (const ObservationMade &made : recorder.ofType<ObservationMade>()) {
    if (made.observation.observer == observer &&
        made.observation.reason == ObservationKind::kHearing) {
      out.push_back(made.observation);
    }
  }
  return out;
}

/// The count of hearing records delivered to \c observer.
std::size_t countHearing(const EventRecorder &recorder, EntityId observer) {
  return hearingRecords(recorder, observer).size();
}

/// The held objective of \c type for \c owner, or null (the
/// test_threat_objectives.cpp shape).
const ObjectiveEntry *findHeld(const WorldState &world, AgentId owner,
                               ObjectiveType type) {
  const ObjectiveSet *set = world.objectives().findSet(world, owner);
  if (set == nullptr) {
    return nullptr;
  }
  if (set->primary.has_value() &&
      set->primary->instance.definition.type == type) {
    return &*set->primary;
  }
  for (const std::optional<ObjectiveEntry> &secondary : set->secondaries) {
    if (secondary.has_value() &&
        secondary->instance.definition.type == type) {
      return &*secondary;
    }
  }
  return nullptr;
}

/// The observer's belief about \c subject, or null (the
/// test_communication.cpp shape).
const KnownEntity *beliefAbout(const WorldState &world, EntityId observer,
                               EntityId subject) {
  const KnowledgeBase *kb = findKnowledge(world, observer);
  if (kb == nullptr) {
    return nullptr;
  }
  const auto it = kb->known.find(subject);
  return it == kb->known.end() ? nullptr : &it->second;
}

// ---------------------------------------------------------------------------
// Agent authoring helpers
// ---------------------------------------------------------------------------

/// An attribute array with every attribute at the neutral 50.
std::array<AttributeValue, kAttributeCount> neutralAttributes() {
  std::array<AttributeValue, kAttributeCount> values{};
  values.fill(50);
  return values;
}

/// Add a neutral character definition (the test_communication.cpp shape);
/// returns its id.
AgentDefinitionId addNeutralCharacter(WorldState &world,
                                      const std::string &name) {
  AgentDefinitionId id;
  auto set = AttributeSet::tryCreate(neutralAttributes());
  REQUIRE(set.has_value());
  REQUIRE(world.catalog().add(
              CharacterDefinition{name,
                                  CharacterProperties{*set,
                                                      PersonalityDefinition::neutral()}},
              id) == Status::kOk);
  return id;
}

/// Add a character definition with one authored attribute (the stealth
/// variants of §5.11); returns its id.
AgentDefinitionId addCharacterWith(WorldState &world,
                                   const std::string &name,
                                   AttributeKind kind,
                                   AttributeValue value) {
  std::array<AttributeValue, kAttributeCount> values = neutralAttributes();
  values[static_cast<std::size_t>(kind)] = value;
  auto set = AttributeSet::tryCreate(values);
  REQUIRE(set.has_value());
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(
              CharacterDefinition{
                  name,
                  CharacterProperties{*set, PersonalityDefinition::neutral()}},
              id) == Status::kOk);
  return id;
}

CharacterId spawnCharacterAt(WorldState &world, AgentDefinitionId def,
                             RoomId room, Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
  return id;
}

/// Threat properties with the given hearing radius (the sensitivity
/// numerator); vision off unless asked (a hearing-only listener isolates
/// the sound channel from the sight channel).
ThreatProperties hearingThreatProperties(float hearingRange,
                                         bool vision = false,
                                         float visionRange = 0.0f) {
  ThreatProperties props;
  props.senses.hearing = true;
  props.senses.hearingRange = hearingRange;
  props.senses.vision = vision;
  props.senses.visionRange = visionRange;
  return props;
}

AgentDefinitionId addThreat(WorldState &world, const std::string &name,
                            ThreatProperties props) {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(ThreatDefinition{name, props}, id) ==
          Status::kOk);
  return id;
}

ThreatId spawnThreatAt(WorldState &world, AgentDefinitionId def, RoomId room,
                       Vec2 position) {
  ThreatId id;
  REQUIRE(spawnThreat(world, def, room, position, id) == Status::kOk);
  return id;
}

/// Seed a belief through the real install path: publish a kSameRoom
/// observation and resolve it (the test_communication.cpp shape).
void seedBelief(WorldState &world, EntityId observer, EntityId observed,
                RoomId room, Vec2 position) {
  world.events().publish(ObservationMade{Observation{
      observer, observed, room, position, world.now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  world.events().resolve(world);
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// The unit fixture: one 20×20 room with knowledge installed (the belief
/// channel live), everything else per test.
struct SoundRoom {
  SimHarness harness;
  WorldState &world;
  RoomId roomA;

  explicit SoundRoom(float size = 20.0f)
      : harness(kSoundSeed), world(harness.world()) {
    roomA = addRoom(world, roomRing(0.0f, 0.0f, size), "A");
    world.environment().compile(world.blueprint());
    installKnowledge(world);
  }
};

/// Two 10×10 rooms A [0,10]² and B [10,20]×[0,10] sharing the wall x = 10
/// with one door at its midpoint (10, 5), plus room C [-10,0]×[0,10]
/// sharing A's left wall with NO door (the wall-blocks pin of §5.5).
struct DoorWorld {
  SimHarness harness;
  WorldState &world;
  RoomId roomA;
  RoomId roomB;
  RoomId roomC;
  DoorRef doorAB;

  explicit DoorWorld() : harness(kSoundSeed), world(harness.world()) {
    roomA = addRoom(world, roomRing(0.0f, 0.0f, 10.0f), "A");
    roomB = addRoom(world, roomRing(10.0f, 0.0f, 10.0f), "B");
    roomC = addRoom(world, roomRing(-10.0f, 0.0f, 10.0f), "C");
    doorAB = DoorRef{roomA, 1, 0.5f};
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    installKnowledge(world);
  }
};

/// The multi-hop fixture of §5.6: a 2×2 grid of 20×20 rooms —
///   A [0,20]²  (SW)   B [20,40]×[0,20]  (SE)
///   C [0,20]×[20,40]  (NW)   D [20,40]² (NE)
/// with one door per shared internal wall, all at midpoints:
///   AB (20,10), AC (10,20), BD (30,20), CD (20,30).
/// AB and BD start open; AC and CD start closed (the compile default).
struct MultiHopWorld {
  SimHarness harness;
  WorldState &world;
  RoomId roomA;
  RoomId roomB;
  RoomId roomC;
  RoomId roomD;

  explicit MultiHopWorld() : harness(kSoundSeed), world(harness.world()) {
    roomA = addRoom(world, roomRing(0.0f, 0.0f, 20.0f), "A");
    roomB = addRoom(world, roomRing(20.0f, 0.0f, 20.0f), "B");
    roomC = addRoom(world, roomRing(0.0f, 20.0f, 20.0f), "C");
    roomD = addRoom(world, roomRing(20.0f, 20.0f, 20.0f), "D");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(roomA, 2, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(roomB, 2, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(roomC, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // AB and BD open; AC and CD closed.
    REQUIRE(world.environment().openDoor(roomA, 1, 0.5f) == Status::kOk);
    REQUIRE(world.environment().openDoor(roomB, 2, 0.5f) == Status::kOk);
    installKnowledge(world);
  }
};

/// The three-room movement fixture of §5.10: A [0,10]², B [10,20]×[0,10],
/// C [20,30]×[0,10], doors AB (10,5) and BC (20,5), the movement system
/// registered. A character routed A→C walks 25.75 m: leg 7.75 + crossing
/// 0.5 + leg 9.5 + crossing 0.5 + leg 7.5 (kDoorwayClearance = 0.25, so a
/// crossing costs 2δ = 0.5).
struct ThreeRoomMovement {
  SimHarness harness;
  WorldState &world;
  RoomId roomA;
  RoomId roomB;
  RoomId roomC;

  explicit ThreeRoomMovement() : harness(kSoundSeed), world(harness.world()) {
    roomA = addRoom(world, roomRing(0.0f, 0.0f, 10.0f), "A");
    roomB = addRoom(world, roomRing(10.0f, 0.0f, 10.0f), "B");
    roomC = addRoom(world, roomRing(20.0f, 0.0f, 10.0f), "C");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(roomB, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The doors are OPEN: the walker's two crossing steps emit their
    // footstep across the room boundary (the listener trails one room
    // behind at emission time), and the open-door penalty keeps the
    // cross-room budget inside the 6 m base range with margin.
    REQUIRE(world.environment().openDoor(roomA, 1, 0.5f) == Status::kOk);
    REQUIRE(world.environment().openDoor(roomB, 1, 0.5f) == Status::kOk);
    harness.scheduler().addSystem(updateMovement);
  }
};

/// The route from \c from to \c to as navigation edges (the
/// test_movement.cpp shape); fails the test loudly on no route.
std::vector<NavigationEdge> routeBetween(const WorldState &world, RoomId from,
                                         RoomId to) {
  std::vector<RoomId> path;
  std::vector<NavigationEdge> edges;
  REQUIRE(world.environment().findPath(from, to, path, edges) ==
          PathResult::kOk);
  return edges;
}

// ---------------------------------------------------------------------------
// §5.1 — Same-room propagation
// ---------------------------------------------------------------------------

TEST_CASE("sound: same-room propagation carries every listener within the "
          "sound's range and no listener beyond it (the budget arithmetic)",
          "[sound]") {
  SoundRoom fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  // The source is a character at (5,5); the listener is a hearing threat
  // with the neutral radius, so sensitivity is exactly 1.0 and capacity is
  // exactly the sound's range (§5.2's anchor — this case rides it).
  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const AgentDefinitionId listenerDef =
      addThreat(world, "Listener", hearingThreatProperties(10.0f));
  const CharacterId source = spawnCharacterAt(world, neutral, fx.roomA,
                                              {5.0f, 5.0f});
  const ThreatId listener = spawnThreatAt(world, listenerDef, fx.roomA,
                                          {15.0f, 5.0f});
  settle(fx.harness);

  const auto emitFromSource = [&](float range) {
    emitSound(world, SoundSpec{SoundCategory::kFootstep, EntityId(source),
                               fx.roomA, {5.0f, 5.0f}, range});
    world.events().resolve(world);
  };

  // d = 5 ≤ 10: heard (budget 5 ≥ 0).
  setThreatLocation(world, listener, fx.roomA, {10.0f, 5.0f});
  emitFromSource(10.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
  const Observation heard = hearingRecords(fx.harness.recorder(),
                                           EntityId(listener)).front();
  // The record carries the SOUND's place and time, not the listener's.
  REQUIRE(heard.room == fx.roomA);
  REQUIRE(bitsEqual(heard.position.x, 5.0f));
  REQUIRE(bitsEqual(heard.position.y, 5.0f));
  REQUIRE(heard.observed == EntityId(source));
  REQUIRE(heard.time == world.now());
  settle(fx.harness);

  // d = 10 exactly — the boundary is inclusive (budget 0 ≥ 0): heard.
  setThreatLocation(world, listener, fx.roomA, {15.0f, 5.0f});
  emitFromSource(10.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
  settle(fx.harness);

  // d = 10 + one ulp: NOT heard (budget < 0). The boundary is a real
  // boundary, not a tolerance.
  setThreatLocation(world, listener, fx.roomA,
                    {std::nextafterf(15.0f, std::numeric_limits<float>::infinity()), 5.0f});
  emitFromSource(10.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 0u);
  settle(fx.harness);

  // d = 10.5, comfortably beyond: NOT heard.
  setThreatLocation(world, listener, fx.roomA, {15.5f, 5.0f});
  emitFromSource(10.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 0u);
}

// ---------------------------------------------------------------------------
// §5.2 — The neutral-listener anchor
// ---------------------------------------------------------------------------

TEST_CASE("sound: a listener with the default hearing radius hears exactly "
          "the sound's range — sensitivity 1.0, bit for bit",
          "[sound]") {
  SoundRoom fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  // The identity the whole scaling story rests on: radius == anchor gives
  // sensitivity exactly 1.0, and capacity == range exactly.
  REQUIRE(bitsEqual(kDefaultHearingRange / kDefaultHearingRange, 1.0f));
  REQUIRE(bitsEqual(12.0f * (kDefaultHearingRange / kDefaultHearingRange),
                    12.0f));

  const AgentDefinitionId listenerDef =
      addThreat(world, "Listener", hearingThreatProperties(10.0f));
  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId source = spawnCharacterAt(world, neutral, fx.roomA,
                                              {4.0f, 5.0f});
  const ThreatId listener = spawnThreatAt(world, listenerDef, fx.roomA,
                                          {16.0f, 5.0f});
  settle(fx.harness);

  // A sound of range 12: the neutral listener hears at d = 12 exactly
  // (capacity 12 × 1.0 = 12; budget 0 ≥ 0) — reach == range, no slack.
  emitSound(world, SoundSpec{SoundCategory::kImpact, EntityId(source),
                             fx.roomA, {4.0f, 5.0f}, 12.0f});
  world.events().resolve(world);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
  settle(fx.harness);

  // One ulp beyond: NOT heard (budget = −ulp < 0).
  setThreatLocation(world, listener, fx.roomA,
                    {std::nextafterf(16.0f, std::numeric_limits<float>::infinity()), 5.0f});
  emitSound(world, SoundSpec{SoundCategory::kImpact, EntityId(source),
                             fx.roomA, {4.0f, 5.0f}, 12.0f});
  world.events().resolve(world);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 0u);
}

// ---------------------------------------------------------------------------
// §5.3 — Sensitivity scaling and the fail-closed gates
// ---------------------------------------------------------------------------

TEST_CASE("sound: the authored radius scales reach exactly, and every "
          "degenerate listener hears nothing (fail-closed)",
          "[sound]") {
  // A 40×40 room so the doubled reach (24 m) fits inside it.
  SoundRoom fx(40.0f);
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId source = spawnCharacterAt(world, neutral, fx.roomA,
                                              {5.0f, 5.0f});
  settle(fx.harness);

  const auto emitRange12 = [&] {
    emitSound(world, SoundSpec{SoundCategory::kImpact, EntityId(source),
                               fx.roomA, {5.0f, 5.0f}, 12.0f});
    world.events().resolve(world);
  };

  // Radius 20 → sensitivity 2.0 → capacity 24: the listener at d = 24
  // hears (budget 0); one ulp beyond does not. Reach doubled with radius.
  const ThreatId sharp =
      spawnThreatAt(world, addThreat(world, "Sharp", hearingThreatProperties(20.0f)),
                    fx.roomA, {29.0f, 5.0f});
  emitRange12();
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(sharp)) == 1u);
  settle(fx.harness);
  setThreatLocation(world, sharp, fx.roomA,
                    {std::nextafterf(29.0f, std::numeric_limits<float>::infinity()), 5.0f});
  emitRange12();
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(sharp)) == 0u);
  settle(fx.harness);

  // Contrast: the neutral listener at the SAME position (d = 24 > 12)
  // hears nothing — the doubling is the radius's doing, not the room's.
  const ThreatId flat =
      spawnThreatAt(world, addThreat(world, "Flat", hearingThreatProperties(10.0f)),
                    fx.roomA, {29.0f, 5.0f});
  emitRange12();
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(flat)) == 0u);
  settle(fx.harness);

  // Radius 0 → sensitivity 0 → nothing, even at distance zero.
  const ThreatId deaf =
      spawnThreatAt(world, addThreat(world, "Deaf", hearingThreatProperties(0.0f)),
                    fx.roomA, {5.0f, 6.0f});
  emitRange12();
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(deaf)) == 0u);
  settle(fx.harness);

  // Non-finite radius → rangeFor's isfinite gate zeroes it → nothing.
  const ThreatId nanRadius = spawnThreatAt(
      world,
      addThreat(world, "NanRadius",
                hearingThreatProperties(std::numeric_limits<float>::quiet_NaN())),
      fx.roomA, {5.0f, 7.0f});
  emitRange12();
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(nanRadius)) == 0u);
  settle(fx.harness);

  // A Senses component with kHearing but NO authored range entry: the
  // per-kind default (0.0f) applies → nothing. Hand-built through the
  // entt seam — the only way to attach a range-less Senses.
  const EntityId bare = fx.harness.spawn();
  entt::entity handle{};
  REQUIRE(EntityRegistry::tokenToEntt(bare, handle));
  world.entities().enttRegistry().emplace<Senses>(
      handle, Senses{{ObservationKind::kHearing}, {}});
  const Senses *senses = findSenses(world, bare);
  REQUIRE(senses != nullptr);
  REQUIRE(senses->has(ObservationKind::kHearing));
  REQUIRE(bitsEqual(senses->rangeFor(ObservationKind::kHearing), 0.0f));
  emitRange12();
  REQUIRE(countHearing(fx.harness.recorder(), bare) == 0u);
  settle(fx.harness);

  // An entity with no Senses component at all is skipped, not crashed on.
  const EntityId unattached = fx.harness.spawn();
  REQUIRE(findSenses(world, unattached) == nullptr);
  emitRange12();
  REQUIRE(countHearing(fx.harness.recorder(), unattached) == 0u);
}

// ---------------------------------------------------------------------------
// §5.4 — The door-penalty table (pure)
// ---------------------------------------------------------------------------

TEST_CASE("sound: the door acoustic penalty table — open-family 2, "
          "blocked-family 8, unknown fails safe to closed",
          "[sound]") {
  // The open family: open, broken, destroyed — a breached wall is acoustically
  // no worse than an open one.
  REQUIRE(bitsEqual(doorAcousticPenalty(DoorStatus::kOpen),
                    kDoorPenaltyOpen));
  REQUIRE(bitsEqual(doorAcousticPenalty(DoorStatus::kBroken),
                    kDoorPenaltyOpen));
  REQUIRE(bitsEqual(doorAcousticPenalty(DoorStatus::kDestroyed),
                    kDoorPenaltyOpen));

  // The blocked family: closed, locked.
  REQUIRE(bitsEqual(doorAcousticPenalty(DoorStatus::kClosed),
                    kDoorPenaltyClosed));
  REQUIRE(bitsEqual(doorAcousticPenalty(DoorStatus::kLocked),
                    kDoorPenaltyClosed));

  // The fail-safe default: a status outside the enum takes the closed
  // penalty (the conservative branch), never UB and never zero.
  REQUIRE(bitsEqual(doorAcousticPenalty(static_cast<DoorStatus>(99)),
                    kDoorPenaltyClosed));

  // The ordering the whole model rests on: a closed door costs strictly
  // more than an open one, and both cost strictly more than nothing.
  REQUIRE(kDoorPenaltyClosed > kDoorPenaltyOpen);
  REQUIRE(kDoorPenaltyOpen > 0.0f);
}

// ---------------------------------------------------------------------------
// §5.5 — Cross-room propagation: walls block, doors carry
// ---------------------------------------------------------------------------

TEST_CASE("sound: a door carries sound across rooms and its status shrinks "
          "the reach exactly as the penalty table says; a shared wall with "
          "no door carries nothing",
          "[sound]") {
  DoorWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;
  Environment &env = world.environment();

  // Source at (9,5) in A; the door's midpoint is (10,5); listener at
  // (15,5) in B. Pinned geometry: |S−D| = 1, |D−L| = 5.
  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const AgentDefinitionId listenerDef =
      addThreat(world, "Listener", hearingThreatProperties(10.0f));
  const CharacterId source = spawnCharacterAt(world, neutral, fx.roomA,
                                              {9.0f, 5.0f});
  const ThreatId listener = spawnThreatAt(world, listenerDef, fx.roomB,
                                          {15.0f, 5.0f});
  settle(fx.harness);

  const auto emitFromSource = [&](float range) {
    emitSound(world, SoundSpec{SoundCategory::kDoor, EntityId(source),
                               fx.roomA, {9.0f, 5.0f}, range});
    world.events().resolve(world);
  };

  // Closed door (the compile default): cost = 1 + 8 + 5 = 14. A sound of
  // range 8 (kDoorSoundRange) does NOT reach.
  REQUIRE(*env.doorStatus(fx.roomA, 1, 0.5f) == DoorStatus::kClosed);
  emitFromSource(8.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 0u);
  settle(fx.harness);

  // Open door: cost = 1 + 2 + 5 = 8. The SAME range-8 sound now reaches —
  // exactly at the boundary (budget 0 ≥ 0).
  REQUIRE(env.openDoor(fx.roomA, 1, 0.5f) == Status::kOk);
  emitFromSource(8.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
  settle(fx.harness);

  // The open reach is exactly 8 = 1 + 2 + 5: one ulp less, nothing.
  emitSound(world, SoundSpec{SoundCategory::kDoor, EntityId(source), fx.roomA,
                             {9.0f, 5.0f},
                             std::nextafterf(8.0f, 0.0f)});
  world.events().resolve(world);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 0u);
  settle(fx.harness);

  // Close again: the closed reach is exactly 14 = 1 + 8 + 5. At 14: heard
  // (budget 0). One ulp less: nothing.
  REQUIRE(env.closeDoor(fx.roomA, 1, 0.5f) == Status::kOk);
  emitFromSource(14.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
  settle(fx.harness);
  emitFromSource(std::nextafterf(14.0f, 0.0f));
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 0u);
  settle(fx.harness);

  // The wall with no door: room C shares A's left wall (x = 0) but has no
  // door — no nav edge, no acoustic edge. Even a range-100 sound from
  // (9,5) never reaches a listener at (-5,5) in C: walls block.
  const ThreatId blocked =
      spawnThreatAt(world, listenerDef, fx.roomC, {-5.0f, 5.0f});
  emitFromSource(100.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(blocked)) == 0u);
  // (The door-side listener is out of C's reach too — the sound reached no
  // one: total silence across the wall.)
  REQUIRE(hearingRecords(fx.harness.recorder(), EntityId(blocked)).empty());
}// ---------------------------------------------------------------------------
// §5.6 — Multi-hop: the cheapest acoustic route wins
// ---------------------------------------------------------------------------

TEST_CASE("sound: multi-hop propagation takes the cheapest acoustic route — "
          "a longer open route loses to a shorter closed one where the "
          "budget arithmetic says so, and vice versa",
          "[sound]") {
  MultiHopWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  // Pinned geometry (20×20 rooms, every door at a wall midpoint):
  //   A=[0,20]²  B=[20,40]×[0,20]  C=[0,20]×[20,40]  D=[20,40]²
  //   AB=(20,10) OPEN   AC=(10,20) CLOSED   BD=(30,20) OPEN   CD=(20,30) CLOSED
  // Source S=(6,16) in A: |S−AB| = sqrt(232) ≈ 15.2315, |S−AC| = sqrt(32) ≈ 5.6569.
  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId source =
      spawnCharacterAt(world, neutral, fx.roomA, {6.0f, 16.0f});
  const ThreatId listener = spawnThreatAt(
      world, addThreat(world, "Listener", hearingThreatProperties(10.0f)),
      fx.roomD, {21.0f, 39.0f});
  settle(fx.harness);

  const auto emitAtSource = [&](float range) {
    emitSound(world, SoundSpec{SoundCategory::kVoice, EntityId(source),
                               fx.roomA, {6.0f, 16.0f}, range});
    world.events().resolve(world);
  };

  // Phase 1 — listener (21,39) in D. |L−BD| = sqrt(442) ≈ 21.0238,
  // |L−CD| = sqrt(82) ≈ 9.0554, |AB−BD| = |AC−CD| = sqrt(200) ≈ 14.1421.
  //   route via B (open):   15.2315 + 2 + 14.1421 + 2 + 21.0238 ≈ 54.3974
  //   route via C (closed):  5.6569 + 8 + 14.1421 + 8 +  9.0554 ≈ 44.8544
  // Range 50: the SHORT CLOSED route carries the sound (44.85 ≤ 50) while
  // the longer open route is over budget (54.40 > 50) — heard, and the
  // arithmetic says the closed route is the one that did it.
  emitAtSource(50.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
  REQUIRE(hearingRecords(fx.harness.recorder(), EntityId(listener)).front().room ==
          fx.roomA);
  settle(fx.harness);

  // Range 40: neither route fits (44.85 > 40) — silence.
  emitAtSource(40.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 0u);
  settle(fx.harness);

  // Phase 2 — listener (25,22) in D. |L−BD| = sqrt(29) ≈ 5.3852,
  // |L−CD| = sqrt(89) ≈ 9.4340.
  //   route via B (open):   15.2315 + 2 + 14.1421 + 2 +  5.3852 ≈ 38.7588
  //   route via C (closed):  5.6569 + 8 + 14.1421 + 8 +  9.4340 ≈ 45.2330
  // Range 42: the LONG OPEN route wins (38.76 ≤ 42 < 45.23) — now the
  // geometrically SHORTER route (29.23 vs 34.76 of in-room travel) is the
  // one over budget, because the closed doors tax it. Heard.
  setThreatLocation(world, listener, fx.roomD, {25.0f, 22.0f});
  emitAtSource(42.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
  settle(fx.harness);

  // Range 38: even the open route no longer fits (38.76 > 38) — silence.
  emitAtSource(38.0f);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 0u);
}

// ---------------------------------------------------------------------------
// §5.7 — Entity-less delivery
// ---------------------------------------------------------------------------

TEST_CASE("sound: a sound may name no agent — the record carries the invalid "
          "source, the log and recentHearings carry it, and staleness "
          "prunes the never-existed slot",
          "[sound]") {
  SoundRoom fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  const ThreatId listener = spawnThreatAt(
      world, addThreat(world, "Listener", hearingThreatProperties(10.0f)),
      fx.roomA, {7.0f, 5.0f});
  settle(fx.harness);

  // The source is the invalid sentinel: no agent, no definition, nothing.
  const EntityId nobody = invalidId<EntityId>();
  REQUIRE_FALSE(nobody.valid());
  emitSound(world, SoundSpec{SoundCategory::kFootstep, nobody, fx.roomA,
                             {5.0f, 5.0f}, 10.0f});
  world.events().resolve(world);

  // The delivery happened: the record names the invalid source and carries
  // the SOUND's room and position (an entity-less fact).
  const std::vector<Observation> records =
      hearingRecords(fx.harness.recorder(), EntityId(listener));
  REQUIRE(records.size() == 1u);
  REQUIRE(records[0].observed == nobody);
  REQUIRE(records[0].room == fx.roomA);
  REQUIRE(bitsEqual(records[0].position.x, 5.0f));
  REQUIRE(bitsEqual(records[0].position.y, 5.0f));
  REQUIRE(records[0].source == nobody);

  // The append-only log and recentHearings carry the record.
  const KnowledgeBase *kb = findKnowledge(world, EntityId(listener));
  REQUIRE(kb != nullptr);
  REQUIRE(kb->observations.size() == 1u);
  REQUIRE(recentHearings(world, EntityId(listener), world.now()).size() == 1u);

  // The belief handler tolerates a token that never existed: the slot is
  // keyed by the invalid id (the documented hand-built-record posture).
  REQUIRE(beliefAbout(world, EntityId(listener), nobody) != nullptr);
  // The sound's room is learned — cumulative, never aged.
  REQUIRE(knowsRoom(world, EntityId(listener), fx.roomA));

  // Staleness prunes the slot: past the 30 s window the belief is gone and
  // recentHearings yields nothing — the listener loses track.
  REQUIRE(fx.harness.advanceBy(SimDuration{31}) == Status::kOk);
  updateKnowledge(world);
  REQUIRE(beliefAbout(world, EntityId(listener), nobody) == nullptr);
  REQUIRE(recentHearings(world, EntityId(listener), world.now()).empty());
  REQUIRE(knowsRoom(world, EntityId(listener), fx.roomA));
}

// ---------------------------------------------------------------------------
// §5.8 — The capability gate
// ---------------------------------------------------------------------------

TEST_CASE("sound: only kHearing listeners hear — the character's "
          "{kSameRoom} attachment and the vision-only threat hear nothing, "
          "and the perception loop skips the rule-less kind silently",
          "[sound]") {
  SoundRoom fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId character =
      spawnCharacterAt(world, neutral, fx.roomA, {5.0f, 5.0f});
  // The vision-only threat: senses {kSameRoom, kVision} — no kHearing kind.
  ThreatProperties watcherProps;
  watcherProps.senses.vision = true;
  watcherProps.senses.visionRange = 10.0f;
  const ThreatId watcher =
      spawnThreatAt(world, addThreat(world, "Watcher", watcherProps), fx.roomA,
                    {7.0f, 5.0f});
  const ThreatId listener = spawnThreatAt(
      world, addThreat(world, "Listener", hearingThreatProperties(10.0f)),
      fx.roomA, {6.0f, 6.0f});
  settle(fx.harness);

  // A range-100 sound at the character's own position: the character
  // ({kSameRoom} only) hears nothing; the vision-only threat hears nothing;
  // the hearing threat, 1.41 m away, does.
  emitSound(world, SoundSpec{SoundCategory::kImpact, EntityId(character),
                             fx.roomA, {5.0f, 5.0f}, 100.0f});
  world.events().resolve(world);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(character)) == 0u);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(watcher)) == 0u);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
  settle(fx.harness);

  // The perception loop: kHearing is rule-less (the sound module publishes
  // it; perception never does). The loop runs, produces same-room sight
  // records, and produces NO hearing record — no warning, no crash.
  updatePerception(world);
  world.events().resolve(world);
  std::size_t hearingFromLoop = 0;
  for (const ObservationMade &made :
       fx.harness.recorder().ofType<ObservationMade>()) {
    if (made.observation.reason == ObservationKind::kHearing) {
      ++hearingFromLoop;
    }
  }
  REQUIRE(hearingFromLoop == 0u);
  // Sanity: the loop DID run (sight records exist) — the skip is specific.
  REQUIRE_FALSE(fx.harness.recorder().ofType<ObservationMade>().empty());
}

// ---------------------------------------------------------------------------
// §5.9 — Self-exclusion
// ---------------------------------------------------------------------------

TEST_CASE("sound: a source never hears its own sound — self-exclusion is by "
          "identity, and an entity-less source excludes nobody",
          "[sound]") {
  SoundRoom fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  const ThreatId first = spawnThreatAt(
      world, addThreat(world, "First", hearingThreatProperties(10.0f)),
      fx.roomA, {6.0f, 5.0f});
  const ThreatId second = spawnThreatAt(
      world, addThreat(world, "Second", hearingThreatProperties(10.0f)),
      fx.roomA, {7.0f, 5.0f});
  settle(fx.harness);

  // The sound is the first threat's voice: it hears ITSELF not (the
  // self-exclusion); the second threat, within range, does.
  emitSound(world, SoundSpec{SoundCategory::kVoice, EntityId(first), fx.roomA,
                             {5.0f, 5.0f}, 10.0f});
  world.events().resolve(world);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(first)) == 0u);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(second)) == 1u);
  settle(fx.harness);

  // An entity-less source excludes nobody: both threats hear it.
  emitSound(world, SoundSpec{SoundCategory::kVoice, invalidId<EntityId>(),
                             fx.roomA, {5.0f, 5.0f}, 10.0f});
  world.events().resolve(world);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(first)) == 1u);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(second)) == 1u);
}

// ---------------------------------------------------------------------------
// §5.10 — Footstep emission
// ---------------------------------------------------------------------------

TEST_CASE("sound: footsteps emit once per moving agent per step — at the "
          "post-consumption position, deduplicated across legs and crossings, "
          "silent when still, in walk order",
          "[sound]") {
  ThreeRoomMovement fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId walker =
      spawnCharacterAt(world, neutral, fx.roomA, {2.0f, 5.0f});
  // The listener trails the walker 1 m north (y = 6 stays strictly inside
  // every room on the route) and is re-seated after every step, so every
  // footstep lands within its 6 m base range with margin — including the
  // two crossing steps, where the sound sits one room ahead and the path
  // pays the open-door penalty (1.03 + 2 + 1 ≈ 4.03 ≤ 6).
  const ThreatId listener = spawnThreatAt(
      world, addThreat(world, "Listener", hearingThreatProperties(10.0f)),
      fx.roomA, {2.0f, 6.0f});
  settle(fx.harness);

  // Still: two idle steps emit nothing.
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);
  REQUIRE(fx.harness.recorder().ofType<ObservationMade>().empty());
  fx.harness.recorder().clear();

  // The A→C route: leg 7.75 + crossing 0.5 + leg 9.5 + crossing 0.5 =
  // 18.25 m → 19 steps at 1 m/s (kDefaultMovementSpeed = 1). The final
  // room's arrival point is its entry waypoint — there is no extra leg.
  const std::vector<NavigationEdge> route =
      routeBetween(world, fx.roomA, fx.roomC);
  REQUIRE(startMovement(world, walker, route) == Status::kOk);

  std::size_t totalRecords = 0;
  for (int step = 1; step <= 19; ++step) {
    INFO("footstep loop step " << step);
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    const std::vector<ObservationMade> made =
        fx.harness.recorder().ofType<ObservationMade>();
    // Exactly one emission per step — INCLUDING the steps that span a
    // leg-end (step 8) or a crossing (step 9): the dedup is real, never
    // doubled, never dropped.
    REQUIRE(made.size() == 1u);
    totalRecords += made.size();
    // The emission carries the POST-CONSUMPTION position.
    const AgentState *state = findAgent(world, EntityId(walker));
    REQUIRE(state != nullptr);
    REQUIRE(bitsEqual(made[0].observation.position.x, state->position.x));
    REQUIRE(bitsEqual(made[0].observation.position.y, state->position.y));
    if (step == 19) {
      // The arrival: the footstep landed in the destination room, and the
      // MovementCompleted precedes it in delivery order (the emission site
      // sits after the completion publication).
      REQUIRE(made[0].observation.room == fx.roomC);
      std::ptrdiff_t completedAt = -1;
      std::ptrdiff_t observedAt = -1;
      std::size_t index = 0;
      for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
        if (completedAt < 0 &&
            std::holds_alternative<MovementCompleted>(entry.event)) {
          completedAt = static_cast<std::ptrdiff_t>(index);
        }
        if (observedAt < 0 &&
            std::holds_alternative<ObservationMade>(entry.event)) {
          observedAt = static_cast<std::ptrdiff_t>(index);
        }
        ++index;
      }
      REQUIRE(completedAt >= 0);
      REQUIRE(observedAt > completedAt);
    }
    fx.harness.recorder().clear();
    // Re-seat the listener for the next step's footstep.
    setThreatLocation(world, listener, state->room,
                      {state->position.x, state->position.y + 1.0f});
  }
  REQUIRE(totalRecords == 19u);

  // Still after arrival: further steps emit nothing.
  REQUIRE(fx.harness.runSteps(3) == Status::kOk);
  REQUIRE(fx.harness.recorder().ofType<ObservationMade>().empty());
  fx.harness.recorder().clear();

  // Emission order follows the movement walk: two walkers stepping in the
  // same turn emit in ascending token order (the spawn order).
  const CharacterId firstWalker =
      spawnCharacterAt(world, neutral, fx.roomA, {2.0f, 5.0f});
  const CharacterId secondWalker =
      spawnCharacterAt(world, neutral, fx.roomA, {3.0f, 5.0f});
  const ThreatId pairListener = spawnThreatAt(
      world, addThreat(world, "PairListener", hearingThreatProperties(10.0f)),
      fx.roomA, {2.0f, 8.0f});
  settle(fx.harness);
  REQUIRE(startMovement(world, firstWalker,
                        routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);
  REQUIRE(startMovement(world, secondWalker,
                        routeBetween(world, fx.roomA, fx.roomB)) ==
          Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  const std::vector<ObservationMade> pair =
      fx.harness.recorder().ofType<ObservationMade>();
  REQUIRE(pair.size() == 2u);
  REQUIRE(pair[0].observation.observed == EntityId(firstWalker));
  REQUIRE(pair[1].observation.observed == EntityId(secondWalker));
  REQUIRE(pair[0].observation.observer == EntityId(pairListener));
  REQUIRE(pair[1].observation.observer == EntityId(pairListener));
}

// ---------------------------------------------------------------------------
// §5.11 — Stealth modulation
// ---------------------------------------------------------------------------

/// The stealth fixture: A [0,20]² and B [20,40]×[0,20] with the door at
/// (20,10); the movement system registered. Everything happens in A.
struct StealthWorld {
  SimHarness harness;
  WorldState &world;
  RoomId roomA;
  RoomId roomB;

  explicit StealthWorld() : harness(kSoundSeed), world(harness.world()) {
    roomA = addRoom(world, roomRing(0.0f, 0.0f, 20.0f), "A");
    roomB = addRoom(world, roomRing(20.0f, 0.0f, 20.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    harness.scheduler().addSystem(updateMovement);
  }
};

TEST_CASE("sound: stealth modulates the footstep range — the centred term "
          "bit-exact at neutral, and the movement-driven reach it produces",
          "[sound]") {
  // The pure arithmetic first: the neutral anchor is a theorem (the term
  // is × 1.0f exactly at neutral), and the two authored extremes replicate
  // the source's expression bit for bit.
  REQUIRE(bitsEqual(footstepSoundRange(0.5f), kFootstepSoundRange));
  const float stealthHigh = attributeFractionNormalised(1.0f);
  const float stealthLow = attributeFractionNormalised(0.0f);
  REQUIRE(bitsEqual(stealthHigh, 1.0f));
  REQUIRE(bitsEqual(stealthLow, 0.0f));
  REQUIRE(bitsEqual(footstepSoundRange(1.0f),
                    kFootstepSoundRange *
                        (1.0f - (stealthHigh - 0.5f) * 2.0f *
                                 kStealthNoiseWeight)));
  REQUIRE(bitsEqual(footstepSoundRange(0.0f),
                    kFootstepSoundRange *
                        (1.0f - (stealthLow - 0.5f) * 2.0f *
                                 kStealthNoiseWeight)));
  // Non-finite fractions sanitise to neutral (the fail-closed normaliser).
  REQUIRE(bitsEqual(footstepSoundRange(std::numeric_limits<float>::quiet_NaN()),
                    kFootstepSoundRange));
  // The ordering the centred term implies (kStealthNoiseWeight > 0):
  // stealthy walkers are quieter, loud walkers are louder.
  REQUIRE(footstepSoundRange(1.0f) < kFootstepSoundRange);
  REQUIRE(kFootstepSoundRange < footstepSoundRange(0.0f));

  // The movement-driven reach: three walkers step 1 m; each footstep's
  // range is the variant's; three listeners at fixed distances pin the
  // heard/not-heard arithmetic.
  StealthWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  const AgentDefinitionId neutralDef = addNeutralCharacter(world, "Neutral");
  const AgentDefinitionId quietDef =
      addCharacterWith(world, "Quiet", AttributeKind::kStealth, 100);
  const AgentDefinitionId loudDef =
      addCharacterWith(world, "Loud", AttributeKind::kStealth, 0);
  const CharacterId neutralWalker =
      spawnCharacterAt(world, neutralDef, fx.roomA, {1.0f, 10.0f});
  const CharacterId quietWalker =
      spawnCharacterAt(world, quietDef, fx.roomA, {4.0f, 10.0f});
  const CharacterId loudWalker =
      spawnCharacterAt(world, loudDef, fx.roomA, {6.0f, 10.0f});
  // Listeners: L1 at 6 m from the neutral footstep (budget exactly 0),
  // L3 4.5 m from the quiet footstep (0.3 m beyond its 4.2 m range), L2
  // 5 m from the loud footstep (within its 7.8 m range).
  const ThreatId l1 = spawnThreatAt(
      world, addThreat(world, "L1", hearingThreatProperties(10.0f)), fx.roomA,
      {8.0f, 10.0f});
  const ThreatId l2 = spawnThreatAt(
      world, addThreat(world, "L2", hearingThreatProperties(10.0f)), fx.roomA,
      {12.0f, 10.0f});
  const ThreatId l3 = spawnThreatAt(
      world, addThreat(world, "L3", hearingThreatProperties(10.0f)), fx.roomA,
      {9.5f, 10.0f});
  settle(fx.harness);

  const std::vector<NavigationEdge> route =
      routeBetween(world, fx.roomA, fx.roomB);
  REQUIRE(startMovement(world, neutralWalker, route) == Status::kOk);
  REQUIRE(startMovement(world, quietWalker, route) == Status::kOk);
  REQUIRE(startMovement(world, loudWalker, route) == Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Step 1 positions: neutral (2,10) range 6.0, quiet (5,10) range 4.2,
  // loud (7,10) range 7.8.
  //   L1 (8,10):  d = 6.0 / 3.0 / 1.0  → hears all three (0, 1.2, 6.8 left).
  //   L2 (12,10): d = 10.0 / 7.0 / 5.0 → hears only the loud footstep (2.8).
  //   L3 (9.5,10): d = 7.5 / 4.5 / 2.5 → hears only the loud footstep (5.3):
  //               4.5 > 4.2 — the stealthy walker's shrunken range is real.
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(l1)) == 3u);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(l2)) == 1u);
  REQUIRE(hearingRecords(fx.harness.recorder(), EntityId(l2)).front().observed ==
          EntityId(loudWalker));
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(l3)) == 1u);
  REQUIRE(hearingRecords(fx.harness.recorder(), EntityId(l3)).front().observed ==
          EntityId(loudWalker));
  REQUIRE(fx.harness.recorder().ofType<ObservationMade>().size() == 5u);

  // The threat emission site's fail-safe: a threat has no AttributeSet, so
  // attributeFractionsOf answers neutral 0.5 and the footstep range is the
  // base. A threat walker steps 1 m; the listener at exactly 6 m hears,
  // the one at 6.5 m does not.
  StealthWorld fx2;
  SIM_HARNESS_CONTEXT(fx2.harness);
  WorldState &world2 = fx2.world;
  // A threat walker: no AttributeSet is attached, so the emitter's stealth
  // input resolves neutral (the fail-safe resolver's answer).
  ThreatProperties walkerProps;
  const AgentDefinitionId walkerDef =
      addThreat(world2, "Walker", walkerProps);
  const ThreatId walker = spawnThreatAt(world2, walkerDef, fx2.roomA,
                                        {1.0f, 10.0f});
  const ThreatId at6 = spawnThreatAt(
      world2, addThreat(world2, "At6", hearingThreatProperties(10.0f)),
      fx2.roomA, {8.0f, 10.0f});
  const ThreatId at65 = spawnThreatAt(
      world2, addThreat(world2, "At65", hearingThreatProperties(10.0f)),
      fx2.roomA, {8.5f, 10.0f});
  // The fail-safe resolver's neutral answer for a component-less attribute
  // query (the emitter's stealth input).
  const std::array<float, kAttributeCount> threatFractions =
      attributeFractionsOf(world2, EntityId(walker));
  REQUIRE(bitsEqual(threatFractions[static_cast<std::size_t>(AttributeKind::kStealth)],
                    0.5f));
  settle(fx2.harness);
  REQUIRE(startMovement(world2, walker,
                        routeBetween(world2, fx2.roomA, fx2.roomB)) ==
          Status::kOk);
  REQUIRE(fx2.harness.runSteps(1) == Status::kOk);
  // One footstep at (2,5), base range 6.0: the listener at d = 6.0 hears
  // (budget 0); the one at 6.5 does not.
  REQUIRE(countHearing(fx2.harness.recorder(), EntityId(at6)) == 1u);
  REQUIRE(countHearing(fx2.harness.recorder(), EntityId(at65)) == 0u);
  REQUIRE(fx2.harness.recorder().ofType<ObservationMade>().size() == 1u);
}

// ---------------------------------------------------------------------------
// Executor-driving helpers (§5.12, §5.13)
// ---------------------------------------------------------------------------

/// Insert a holder objective through the real manager; REQUIREs kInserted.
ObjectiveId insertHolder(WorldState &world, AgentId who, RoomId destination) {
  ObjectiveDefinition def;
  def.type = ObjectiveType::kMoveToLocation;
  ObjectiveId id;
  REQUIRE(world.objectives().insertObjective(
              world, who, def, RoomTarget{destination},
              ObjectiveSource::kPlayer, 1.0f, id) ==
          ObjectiveInsertResult::kInserted);
  return id;
}

/// A step for \c kind carrying \c param, with its builtin ActionId (the
/// test_action_execution.cpp shape — read from the registry, never
/// hard-coded).
PlannedAction mkStepFor(WorldState &world, ActionKind kind,
                        ActionParameter param) {
  PlannedAction step;
  for (const auto &[id, def] : world.actions().definitions()) {
    if (def.kind == kind) {
      step.action = id;
      break;
    }
  }
  step.parameter = std::move(param);
  step.cost = 1.0f;
  return step;
}

/// Engage a hand-built plan; REQUIREs kEngaged.
void engagePlan(WorldState &world, ObjectiveId objective, AgentId who,
                std::vector<PlannedAction> steps) {
  Plan plan;
  plan.objective = objective;
  plan.steps = std::move(steps);
  plan.totalCost = 0.0f;
  REQUIRE(world.plans().engage(world, who, plan) == PlanEngageResult::kEngaged);
}

/// The broken-door seam (the test_action_execution.cpp helper): M2 has no
/// break-door operation, so the lock/break edge is set through the
/// const_cast the house pattern documents.
void setDoorStatus(Environment &env, std::size_t doorIndex, DoorStatus status) {
  const DoorRuntime *door = env.doorByIndex(doorIndex);
  REQUIRE(door != nullptr);
  const_cast<DoorStatus &>(door->status) = status;
}

// ---------------------------------------------------------------------------
// §5.12 — Door emission
// ---------------------------------------------------------------------------

TEST_CASE("sound: a door transition emits one kDoor at the actor on "
          "completion — skipped and rejected transitions emit nothing",
          "[sound]") {
  DoorWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;
  installActionExecutor(world);

  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const ThreatId listener = spawnThreatAt(
      world, addThreat(world, "Listener", hearingThreatProperties(10.0f)),
      fx.roomA, {7.0f, 5.0f});
  settle(fx.harness);

  // Each transition gets its OWN actor: the executor resolves only the
  // PRIMARY objective slot (D3's structural rule — secondaries are never
  // read), so a second objective on the same agent would land in a
  // secondary slot and never run. A fresh agent always has an empty set,
  // so its holder objective is primary.
  const auto freshActor = [&]() -> CharacterId {
    const CharacterId actor =
        spawnCharacterAt(world, neutral, fx.roomA, {5.0f, 5.0f});
    settle(fx.harness);
    return actor;
  };

  // --- The open: start commits (nothing emitted, door still closed), the
  // completion flips the door AND emits — at the ACTOR (5,5), not the door
  // (10,5). ---
  {
    const CharacterId actor = freshActor();
    const ObjectiveId obj = insertHolder(world, actor, fx.roomB);
    engagePlan(world, obj, actor,
               {mkStepFor(world, ActionKind::kOpenDoor,
                          DoorParameter{fx.doorAB})});
    updateActions(world);
    world.events().resolve(world);
    REQUIRE(fx.harness.recorder().ofType<ActionStarted>().size() == 1u);
    REQUIRE(*world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
            DoorStatus::kClosed);
    REQUIRE(fx.harness.recorder().ofType<ObservationMade>().empty());
    fx.harness.recorder().clear();

    REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
    updateActions(world);
    world.events().resolve(world);
    REQUIRE(*world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
            DoorStatus::kOpen);
    REQUIRE(fx.harness.recorder().ofType<ActionCompleted>().size() == 1u);
    const std::vector<ObservationMade> opened =
        fx.harness.recorder().ofType<ObservationMade>();
    REQUIRE(opened.size() == 1u);
    REQUIRE(opened[0].observation.observed == EntityId(actor));
    REQUIRE(opened[0].observation.room == fx.roomA);
    REQUIRE(bitsEqual(opened[0].observation.position.x, 5.0f));
    REQUIRE(bitsEqual(opened[0].observation.position.y, 5.0f));
    // The listener (2 m away) hears the door's sound: 8 − 2 = 6 ≥ 0.
    REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
    fx.harness.recorder().clear();
  }

  // --- The close: the door is open now; the transition emits its own
  // kDoor at the closing actor. ---
  {
    const CharacterId actor = freshActor();
    const ObjectiveId obj = insertHolder(world, actor, fx.roomB);
    engagePlan(world, obj, actor,
               {mkStepFor(world, ActionKind::kCloseDoor,
                          DoorParameter{fx.doorAB})});
    updateActions(world);
    REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
    updateActions(world);
    world.events().resolve(world);
    REQUIRE(*world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
            DoorStatus::kClosed);
    const std::vector<ObservationMade> closed =
        fx.harness.recorder().ofType<ObservationMade>();
    REQUIRE(closed.size() == 1u);
    REQUIRE(closed[0].observation.observed == EntityId(actor));
    fx.harness.recorder().clear();
  }

  // --- Reopen: the door is closed; the transition emits again. ---
  {
    const CharacterId actor = freshActor();
    const ObjectiveId obj = insertHolder(world, actor, fx.roomB);
    engagePlan(world, obj, actor,
               {mkStepFor(world, ActionKind::kOpenDoor,
                          DoorParameter{fx.doorAB})});
    updateActions(world);
    REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
    updateActions(world);
    world.events().resolve(world);
    REQUIRE(*world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
            DoorStatus::kOpen);
    REQUIRE(fx.harness.recorder().ofType<ObservationMade>().size() == 1u);
    fx.harness.recorder().clear();
  }

  // --- The SATISFACTION SKIP: the door is open; kOpenDoor is already
  // satisfied, so the step is skipped with no action events and no
  // emission. ---
  {
    const CharacterId actor = freshActor();
    const ObjectiveId obj = insertHolder(world, actor, fx.roomB);
    engagePlan(world, obj, actor,
               {mkStepFor(world, ActionKind::kOpenDoor,
                          DoorParameter{fx.doorAB})});
    updateActions(world);
    world.events().resolve(world);
    REQUIRE(fx.harness.recorder().ofType<ActionStarted>().empty());
    REQUIRE(fx.harness.recorder().ofType<ObservationMade>().empty());
    fx.harness.recorder().clear();
  }

  // --- The REJECTED transition — a locked door: the start pipeline passes
  // (at the door, the door is blocked), but the validated transition fails
  // at completion. No emission on either path. ---
  {
    setDoorStatus(world.environment(), 0, DoorStatus::kLocked);
    const CharacterId actor = freshActor();
    const ObjectiveId obj = insertHolder(world, actor, fx.roomB);
    engagePlan(world, obj, actor,
               {mkStepFor(world, ActionKind::kOpenDoor,
                          DoorParameter{fx.doorAB})});
    updateActions(world);
    REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
    updateActions(world);
    world.events().resolve(world);
    REQUIRE(*world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
            DoorStatus::kLocked);
    REQUIRE(fx.harness.recorder().ofType<ObservationMade>().empty());
    fx.harness.recorder().clear();
  }

  // --- The UNKNOWN-ADDRESS transition: a door that does not exist fails
  // the kAtDoor precondition at start. No emission. ---
  {
    const CharacterId actor = freshActor();
    const ObjectiveId obj = insertHolder(world, actor, fx.roomB);
    engagePlan(world, obj, actor,
               {mkStepFor(world, ActionKind::kOpenDoor,
                          DoorParameter{DoorRef{RoomId{}, 9, 0.5f}})});
    updateActions(world);
    world.events().resolve(world);
    REQUIRE(fx.harness.recorder().ofType<ActionStarted>().empty());
    REQUIRE(fx.harness.recorder().ofType<ObservationMade>().empty());
  }
}

// ---------------------------------------------------------------------------
// §5.13 — Attack emission
// ---------------------------------------------------------------------------

TEST_CASE("sound: an attack emits one kImpact at the attacker after "
          "AttackResolved — on the hit AND on the miss",
          "[sound]") {
  SimHarness harness(kSoundSeed);
  SIM_HARNESS_CONTEXT(harness);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomRing(0.0f, 0.0f, 10.0f), "A");
  world.environment().compile(world.blueprint());
  installKnowledge(world);
  installActionExecutor(world);

  // The target; the hearing listener (3 m from the attackers — well inside
  // the 20 m impact range); two attackers: accuracy 1.0 always hits,
  // accuracy 0.0 always misses (chance()'s contract).
  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId target = spawnCharacterAt(world, neutral, room,
                                              {4.0f, 5.0f});
  const ThreatId listener = spawnThreatAt(
      world, addThreat(world, "Listener", hearingThreatProperties(10.0f)),
      room, {6.0f, 5.0f});
  ThreatProperties hitProps;
  hitProps.capabilities.canAttack = true;
  hitProps.attack.damage = 10;
  hitProps.attack.accuracy = 1.0f;
  ThreatProperties missProps = hitProps;
  missProps.attack.accuracy = 0.0f;
  const AgentDefinitionId hitDef = addThreat(world, "Striker", hitProps);
  const AgentDefinitionId missDef = addThreat(world, "Whiff", missProps);
  const ThreatId hitter = spawnThreatAt(world, hitDef, room, {3.0f, 5.0f});
  const ThreatId misses = spawnThreatAt(world, missDef, room, {3.0f, 6.0f});
  // kAttack's preconditions: the target must be known (and same-room — it
  // is). Seed the belief through the real path.
  seedBelief(world, EntityId(hitter), EntityId(target), room,
             {4.0f, 5.0f});
  seedBelief(world, EntityId(misses), EntityId(target), room, {4.0f, 5.0f});
  settle(harness);

  // The hit resolution.
  const ObjectiveId hitObj = insertHolder(world, AgentId(hitter), room);
  engagePlan(world, hitObj, AgentId(hitter),
             {mkStepFor(world, ActionKind::kAttack,
                        EntityParameter{EntityId(target)})});
  updateActions(world);
  REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
  updateActions(world);
  world.events().resolve(harness.world());

  const std::vector<AttackResolved> resolutions =
      harness.recorder().ofType<AttackResolved>();
  REQUIRE(resolutions.size() == 1u);
  REQUIRE(resolutions[0].attacker == AgentId(hitter));
  REQUIRE(resolutions[0].target == AgentId(target));
  REQUIRE(resolutions[0].hit);
  REQUIRE(resolutions[0].damage == 10);
  const std::vector<ObservationMade> impact =
      harness.recorder().ofType<ObservationMade>();
  REQUIRE(impact.size() == 1u);
  REQUIRE(impact[0].observation.observed == EntityId(hitter));
  REQUIRE(impact[0].observation.room == room);
  REQUIRE(bitsEqual(impact[0].observation.position.x, 3.0f));
  REQUIRE(bitsEqual(impact[0].observation.position.y, 5.0f));
  REQUIRE(countHearing(harness.recorder(), EntityId(listener)) == 1u);
  harness.recorder().clear();

  // The miss resolution: the SAME emission shape — one kImpact at the
  // attacker, after AttackResolved. A miss is not silence.
  const ObjectiveId missObj = insertHolder(world, AgentId(misses), room);
  engagePlan(world, missObj, AgentId(misses),
             {mkStepFor(world, ActionKind::kAttack,
                        EntityParameter{EntityId(target)})});
  updateActions(world);
  REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
  updateActions(world);
  world.events().resolve(harness.world());

  const std::vector<AttackResolved> misses2 =
      harness.recorder().ofType<AttackResolved>();
  REQUIRE(misses2.size() == 1u);
  REQUIRE(misses2[0].attacker == AgentId(misses));
  REQUIRE_FALSE(misses2[0].hit);
  REQUIRE(misses2[0].damage == 0);
  REQUIRE(harness.recorder().ofType<ObservationMade>().size() == 1u);
  REQUIRE(countHearing(harness.recorder(), EntityId(listener)) == 1u);
}

// ---------------------------------------------------------------------------
// §5.14 — Threat attraction, end to end (the §4.2 canonical encounter)
// ---------------------------------------------------------------------------

TEST_CASE("sound: the §4.2 encounter — a character opens the door, the threat "
          "hears it through the open door and commits kInvestigate at the "
          "heard point (criterion 4: the sound attracted the threat with zero "
          "threat-side code)",
          "[sound]") {
  DoorWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;
  // The action executor (once per world, before the first resolve): C opens
  // the door through the real path, and the executor emits kDoor at C.
  installActionExecutor(world);

  // §4.2's geometry: C in room A 0.5 m from the door, T in room B 5 m from
  // it. T's hearing is 15 m → sensitivity 1.5 → capacity 8 × 1.5 = 12 m; the
  // open-door path costs 0.5 + 2 + 5 = 7.5 m → T hears. (Through a CLOSED
  // door the penalty is 8 → 13.5 m > 12 → T would not hear: the door state is
  // the attenuation, visibly — §5.5 pins that counterfactual.)
  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId carol =
      spawnCharacterAt(world, neutral, fx.roomA, {9.5f, 5.0f});
  const ThreatId tessa = spawnThreatAt(
      world, addThreat(world, "Tessa", hearingThreatProperties(15.0f)),
      fx.roomB, {15.0f, 5.0f});
  settle(fx.harness);

  // C performs kOpenDoor against D: the start commits (nothing emitted, the
  // door still closed), the completion flips it open AND emits kDoor at C
  // (9.5,5) — range 8, the door's base volume.
  const ObjectiveId openObj = insertHolder(world, carol, fx.roomB);
  engagePlan(world, openObj, carol,
             {mkStepFor(world, ActionKind::kOpenDoor,
                        DoorParameter{fx.doorAB})});
  updateActions(world);
  world.events().resolve(world);
  REQUIRE(*world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kClosed);
  REQUIRE(hearingRecords(fx.harness.recorder(), EntityId(tessa)).empty());
  fx.harness.recorder().clear();

  REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
  updateActions(world);
  world.events().resolve(world);
  REQUIRE(*world.environment().doorStatus(fx.roomA, 1, 0.5f) ==
          DoorStatus::kOpen);

  // T heard the creaking door: the record names C at C's position, in room A
  // (the SOUND's place), and the belief installed in the same turn.
  const std::vector<Observation> heard =
      hearingRecords(fx.harness.recorder(), EntityId(tessa));
  REQUIRE(heard.size() == 1u);
  REQUIRE(heard[0].observed == EntityId(carol));
  REQUIRE(heard[0].room == fx.roomA);
  REQUIRE(bitsEqual(heard[0].position.x, 9.5f));
  REQUIRE(bitsEqual(heard[0].position.y, 5.0f));
  const KnownEntity *belief =
      beliefAbout(world, EntityId(tessa), EntityId(carol));
  REQUIRE(belief != nullptr);
  fx.harness.recorder().clear();

  // Generation reads the hearing log and commits kInvestigate at the heard
  // point — the priority is 0.6 × T's (default 1.0) kInvestigate scale, and
  // the target is the heard POSITION, not an entity (the Disturbance term:
  // "where did I hear something?", never "what is where").
  generateThreatObjectives(world);
  world.events().resolve(world);
  const ObjectiveEntry *investigate =
      findHeld(world, AgentId(tessa), ObjectiveType::kInvestigate);
  REQUIRE(investigate != nullptr);
  REQUIRE(investigate->instance.source == ObjectiveSource::kInternal);
  REQUIRE(bitsEqual(investigate->priority, 0.6f));
  const PointTarget &target =
      std::get<PointTarget>(investigate->instance.target);
  REQUIRE(bitsEqual(target.point.x, 9.5f));
  REQUIRE(bitsEqual(target.point.y, 5.0f));
}

// ---------------------------------------------------------------------------
// §5.15 — Silence and loss of track (D4's intended behaviour change)
// ---------------------------------------------------------------------------

TEST_CASE("sound: a motionless character's hearing belief ages out — past the "
          "unobserved gap kSearchHidden engages, past the window the belief "
          "prunes and the threat loses track",
          "[sound]") {
  SoundRoom fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  // A hearing-only, search-capable threat and a character in the SAME room:
  // the belief kSearchHidden reads must place the character here (the
  // same-room split — searchLastKnown owns the elsewhere case).
  ThreatProperties searchProps = hearingThreatProperties(10.0f);
  searchProps.capabilities.canSearch = true;
  const AgentDefinitionId listenerDef =
      addThreat(world, "Listener", searchProps);
  const ThreatId listener =
      spawnThreatAt(world, listenerDef, fx.roomA, {10.0f, 5.0f});
  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId walker =
      spawnCharacterAt(world, neutral, fx.roomA, {5.0f, 5.0f});
  settle(fx.harness);

  // The character's ONE footstep: T hears it (d = 5 ≤ 6) and the belief
  // installs at the heard point. The character then stays motionless — a
  // still agent emits nothing, so the belief never refreshes (D4).
  emitSound(world, SoundSpec{SoundCategory::kFootstep, EntityId(walker),
                             fx.roomA, {5.0f, 5.0f}, 6.0f});
  world.events().resolve(world);
  REQUIRE(recentHearings(world, EntityId(listener), world.now()).size() == 1u);
  REQUIRE(beliefAbout(world, EntityId(listener), EntityId(walker)) != nullptr);
  fx.harness.recorder().clear();

  // Past the unobserved gap (kSearchSightGap = 2 s) but inside the staleness
  // window: generation now reads the age, and kSearchHidden engages — the
  // search owns the lost-sight-of case the pursuit no longer covers.
  REQUIRE(fx.harness.advanceBy(SimDuration{3}) == Status::kOk);
  generateThreatObjectives(world);
  world.events().resolve(world);
  const ObjectiveEntry *search =
      findHeld(world, AgentId(listener), ObjectiveType::kSearchArea);
  REQUIRE(search != nullptr);
  REQUIRE(search->instance.source == ObjectiveSource::kInternal);
  const SearchAreaTarget &area =
      std::get<SearchAreaTarget>(search->instance.target);
  REQUIRE(bitsEqual(area.point.x, 5.0f));
  REQUIRE(bitsEqual(area.point.y, 5.0f));
  fx.harness.recorder().clear();

  // Past the staleness window (kKnowledgeStaleDuration = 30 s): the prune
  // drops the never-refreshed belief and the hearing log falls out of the
  // window — the threat has lost track entirely. (t0 + 31 s total.)
  REQUIRE(fx.harness.advanceBy(SimDuration{28}) == Status::kOk);
  updateKnowledge(world);
  world.events().resolve(world);
  REQUIRE(beliefAbout(world, EntityId(listener), EntityId(walker)) == nullptr);
  REQUIRE(recentHearings(world, EntityId(listener), world.now()).empty());
}

// ---------------------------------------------------------------------------
// §5.16 — Same-turn cadence (D2's contract)
// ---------------------------------------------------------------------------

TEST_CASE("sound: a footstep emitted in updateMovement installs as belief "
          "before generation reads it — the threat commits within the SAME "
          "canonical turn (D2's cadence)",
          "[sound]") {
  DoorWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;
  // The full canonical stack: the world-level installs (once per world,
  // before the first resolve) plus the ordered systems (movement → … →
  // resolveObservations → … → generateThreatObjectives → decision loop).
  installActionExecutor(world);
  installDecisionLoop(world);
  installSimulationSystems(fx.harness.scheduler());

  // C walks A→B; T stands in A within footstep range. The footstep updateMovement
  // emits at C's post-consumption position rides the bus, resolveObservations
  // installs it as T's belief, and generateThreatObjectives reads it — all in
  // ONE turn. If generation ran before the resolve, T would hold nothing here
  // and the pin would need a second turn to fire.
  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId carol =
      spawnCharacterAt(world, neutral, fx.roomA, {2.0f, 5.0f});
  const ThreatId tessa = spawnThreatAt(
      world, addThreat(world, "Tessa", hearingThreatProperties(10.0f)),
      fx.roomA, {7.0f, 5.0f});
  settle(fx.harness);

  const std::vector<NavigationEdge> route = routeBetween(world, fx.roomA, fx.roomB);
  REQUIRE(startMovement(world, carol, route) == Status::kOk);

  // ONE canonical turn.
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // C moved one metre (the footstep's position), and T committed kInvestigate
  // at the heard point — in the same turn the sound was emitted.
  const AgentState *carolState = findAgent(world, EntityId(carol));
  REQUIRE(carolState != nullptr);
  REQUIRE(bitsEqual(carolState->position.x, 3.0f));
  REQUIRE(bitsEqual(carolState->position.y, 5.0f));
  const ObjectiveEntry *investigate =
      findHeld(world, AgentId(tessa), ObjectiveType::kInvestigate);
  REQUIRE(investigate != nullptr);
  REQUIRE(investigate->instance.source == ObjectiveSource::kInternal);
  const PointTarget &target =
      std::get<PointTarget>(investigate->instance.target);
  REQUIRE(bitsEqual(target.point.x, 3.0f));
  REQUIRE(bitsEqual(target.point.y, 5.0f));
}

// ---------------------------------------------------------------------------
// §5.17 — Determinism (D8): two same-seed runs are bit-identical
// ---------------------------------------------------------------------------

/// Run the §4.2 encounter on \c fx and render a deterministic dump of the
/// observation stream, the installed belief and the committed holding — every
/// float compared through its raw bits, so a rendering change can never mask a
/// real divergence (D8's bit-comparison).
std::string encounterDeterminismDump(DoorWorld &fx) {
  WorldState &world = fx.world;
  installActionExecutor(world);

  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId carol =
      spawnCharacterAt(world, neutral, fx.roomA, {9.5f, 5.0f});
  const ThreatId tessa = spawnThreatAt(
      world, addThreat(world, "Tessa", hearingThreatProperties(15.0f)),
      fx.roomB, {15.0f, 5.0f});
  world.events().resolve(world);
  fx.harness.recorder().clear();

  const ObjectiveId openObj = insertHolder(world, carol, fx.roomB);
  engagePlan(world, openObj, carol,
             {mkStepFor(world, ActionKind::kOpenDoor,
                        DoorParameter{fx.doorAB})});
  updateActions(world);
  world.events().resolve(world);
  REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
  updateActions(world);
  world.events().resolve(world);
  generateThreatObjectives(world);
  world.events().resolve(world);

  std::string dump;
  for (const ObservationMade &made :
       fx.harness.recorder().ofType<ObservationMade>()) {
    const Observation &o = made.observation;
    dump += "obs observer=" + std::to_string(o.observer.raw()) +
            " observed=" + std::to_string(o.observed.raw()) +
            " room=" + std::to_string(o.room.raw()) + " pos=" +
            floatBits(o.position.x) + "," + floatBits(o.position.y) +
            " time=" + std::to_string(o.time.time_since_epoch().count()) +
            " conf=" + floatBits(o.confidence) + " reason=" +
            std::to_string(static_cast<int>(o.reason)) + " source=" +
            std::to_string(o.source.raw()) + "\n";
  }
  const KnownEntity *belief =
      beliefAbout(world, EntityId(tessa), EntityId(carol));
  if (belief != nullptr) {
    dump += "belief pos=" + floatBits(belief->lastKnownPosition.x) + "," +
            floatBits(belief->lastKnownPosition.y) + " room=" +
            std::to_string(belief->lastKnownRoom.raw()) + " time=" +
            std::to_string(belief->lastObserved.time_since_epoch().count()) +
            " conf=" + floatBits(belief->confidence) + " source=" +
            std::to_string(belief->source.raw()) + "\n";
  }
  const ObjectiveEntry *held =
      findHeld(world, AgentId(tessa), ObjectiveType::kInvestigate);
  if (held != nullptr) {
    const PointTarget &pt = std::get<PointTarget>(held->instance.target);
    dump += "hold type=" +
            std::to_string(static_cast<int>(held->instance.definition.type)) +
            " priority=" + floatBits(held->priority) + " target=" +
            floatBits(pt.point.x) + "," + floatBits(pt.point.y) + "\n";
  }
  return dump;
}

TEST_CASE("sound: determinism — two same-seed runs of the encounter produce "
          "bit-identical observation streams, beliefs and holdings (D8)",
          "[sound]") {
  std::string first;
  {
    DoorWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    first = encounterDeterminismDump(fx);
  }
  std::string second;
  {
    DoorWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    second = encounterDeterminismDump(fx);
  }
  // The scenario produced output (the dump is not vacuously empty), and the
  // two runs are byte-for-byte identical.
  REQUIRE_FALSE(first.empty());
  REQUIRE(first == second);
}

// ---------------------------------------------------------------------------
// §5.18 — Fail-safe: garbage in, nothing out, never a throw
// ---------------------------------------------------------------------------

TEST_CASE("sound: fail-safe — a garbage SoundSpec produces no arrivals and "
          "never throws; an unknown room carries nothing",
          "[sound]") {
  SoundRoom fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;

  // A hearing listener within range of the (valid) source position: any
  // emission that propagates would be heard, so "no arrival" is observable.
  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId source = spawnCharacterAt(world, neutral, fx.roomA,
                                              {5.0f, 5.0f});
  const ThreatId listener = spawnThreatAt(
      world, addThreat(world, "Listener", hearingThreatProperties(10.0f)),
      fx.roomA, {10.0f, 5.0f});
  settle(fx.harness);

  const auto expectSilent = [&](const SoundSpec &spec) {
    REQUIRE_NOTHROW(emitSound(world, spec));
    world.events().resolve(world);
    REQUIRE(fx.harness.recorder().ofType<ObservationMade>().empty());
    fx.harness.recorder().clear();
  };

  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();

  // A non-finite or negative range: the spec-validation gate fails closed.
  expectSilent(SoundSpec{SoundCategory::kFootstep, EntityId(source), fx.roomA,
                         {5.0f, 5.0f}, nan});
  expectSilent(SoundSpec{SoundCategory::kFootstep, EntityId(source), fx.roomA,
                         {5.0f, 5.0f}, inf});
  expectSilent(SoundSpec{SoundCategory::kFootstep, EntityId(source), fx.roomA,
                         {5.0f, 5.0f}, -1.0f});
  // A non-finite position.
  expectSilent(SoundSpec{SoundCategory::kFootstep, EntityId(source), fx.roomA,
                         {nan, 5.0f}, 10.0f});
  expectSilent(SoundSpec{SoundCategory::kFootstep, EntityId(source), fx.roomA,
                         {5.0f, inf}, 10.0f});
  // An invalid room (the empty sentinel).
  expectSilent(SoundSpec{SoundCategory::kFootstep, EntityId(source), RoomId{},
                         {5.0f, 5.0f}, 10.0f});
  // A valid-but-unknown room: it resolves, but the graph carries no such room
  // — nothing propagates (fail-closed, matching navigation).
  expectSilent(SoundSpec{SoundCategory::kFootstep, EntityId(source),
                         RoomId{0x5EEDBEEFFull}, {5.0f, 5.0f}, 10.0f});

  // The positive control: a valid spec from the same source to the same
  // listener DOES arrive (d = 5 ≤ 10) — the silence above is the gate, not a
  // dead world.
  REQUIRE_NOTHROW(emitSound(world, SoundSpec{
                     SoundCategory::kFootstep, EntityId(source), fx.roomA,
                     {5.0f, 5.0f}, 10.0f}));
  world.events().resolve(world);
  REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
}

// ---------------------------------------------------------------------------
// §5.19 — Voice emission: one kVoice per sender per admitted pass
// ---------------------------------------------------------------------------

TEST_CASE("sound: voice emission — one kVoice per sender per admitted share "
          "pass (multiple admitted items collapse to one), a pass whose gate "
          "withheld everything is silent, and the record rides the pass's "
          "self-resolve",
          "[sound]") {
  // --- Admitted: two shares, one voice. ---
  {
    SoundRoom fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world;

    const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
    const CharacterId sender =
        spawnCharacterAt(world, neutral, fx.roomA, {5.0f, 5.0f});
    const CharacterId subjectX =
        spawnCharacterAt(world, neutral, fx.roomA, {6.0f, 6.0f});
    const CharacterId subjectY =
        spawnCharacterAt(world, neutral, fx.roomA, {7.0f, 7.0f});
    const CharacterId receiver =
        spawnCharacterAt(world, neutral, fx.roomA, {8.0f, 8.0f});
    const ThreatId listener = spawnThreatAt(
        world, addThreat(world, "Listener", hearingThreatProperties(10.0f)),
        fx.roomA, {5.0f, 10.0f});
    settle(fx.harness);

    // The sender holds two fresh shareable beliefs.
    seedBelief(world, EntityId(sender), EntityId(subjectX), fx.roomA,
               {6.0f, 6.0f});
    seedBelief(world, EntityId(sender), EntityId(subjectY), fx.roomA,
               {7.0f, 7.0f});
    settle(fx.harness);

    updateCommunication(world);

    // The receiver learned BOTH subjects (two admitted shares)...
    REQUIRE(beliefAbout(world, EntityId(receiver), EntityId(subjectX)) !=
            nullptr);
    REQUIRE(beliefAbout(world, EntityId(receiver), EntityId(subjectY)) !=
            nullptr);
    // ...but the sender voiced ONCE: the listener hears a single record even
    // though the pass admitted two items (the per-sender dedup).
    REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 1u);
    // The voice record rode the pass's self-resolve: the listener's belief
    // about the SENDER installed in the same call (D2's cadence for
    // system-8 emissions — before any generation would read it).
    const KnownEntity *voiceBelief =
        beliefAbout(world, EntityId(listener), EntityId(sender));
    REQUIRE(voiceBelief != nullptr);
    REQUIRE(voiceBelief->source == EntityId(sender));
  }

  // --- Withheld: the gate closed every share, so the sender is silent. ---
  {
    SoundRoom fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world;

    const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
    const CharacterId sender =
        spawnCharacterAt(world, neutral, fx.roomA, {5.0f, 5.0f});
    const CharacterId subject =
        spawnCharacterAt(world, neutral, fx.roomA, {6.0f, 6.0f});
    const CharacterId receiver =
        spawnCharacterAt(world, neutral, fx.roomA, {8.0f, 8.0f});
    const ThreatId listener = spawnThreatAt(
        world, addThreat(world, "Listener", hearingThreatProperties(10.0f)),
        fx.roomA, {5.0f, 10.0f});
    settle(fx.harness);

    seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
               {6.0f, 6.0f});
    // The sender → receiver hostility above the ceiling: the gate withholds.
    REQUIRE(applyRelationshipDelta(world, EntityId(sender),
                                   EntityId(receiver),
                                   RelationshipDimension::kHostility, 80) ==
            Status::kOk);
    settle(fx.harness);

    updateCommunication(world);

    // The receiver learned nothing...
    REQUIRE(beliefAbout(world, EntityId(receiver), EntityId(subject)) ==
            nullptr);
    // ...and with nothing admitted, the sender emitted no voice: the listener
    // hears nothing.
    REQUIRE(countHearing(fx.harness.recorder(), EntityId(listener)) == 0u);
    REQUIRE(fx.harness.recorder().ofType<ObservationMade>().empty());
  }
}

// ---------------------------------------------------------------------------
// §5.20 — Cross-room voice: the voice carries through an open door
// ---------------------------------------------------------------------------

TEST_CASE("sound: cross-room voice — the voice event carries through an open "
          "door, the listener's recentHearings yields it, and "
          "kInvestigateDisturbance fires on it (the threat investigates the "
          "sender's position)",
          "[sound]") {
  DoorWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;
  // The door is OPEN: the voice crosses at penalty 2 (path 5 + 2 + 5 = 12 ≤
  // capacity 15). Through a CLOSED door the penalty is 8 (path 18 > 15) and
  // the voice would not carry — §5.5 pins that counterfactual.
  REQUIRE(world.environment().openDoor(fx.roomA, 1, 0.5f) == Status::kOk);

  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId sender =
      spawnCharacterAt(world, neutral, fx.roomA, {5.0f, 5.0f});
  const CharacterId subject =
      spawnCharacterAt(world, neutral, fx.roomA, {6.0f, 6.0f});
  const CharacterId partner =
      spawnCharacterAt(world, neutral, fx.roomA, {7.0f, 7.0f});
  // T in room B, hearing 15 → sensitivity 1.5 → voice capacity 10 × 1.5 = 15.
  const ThreatId tessa = spawnThreatAt(
      world, addThreat(world, "Tessa", hearingThreatProperties(15.0f)),
      fx.roomB, {15.0f, 5.0f});
  settle(fx.harness);

  // C shares: the gate admits the same-room partner, and the pass emits one
  // kVoice at C (5,5), range 10.
  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             {6.0f, 6.0f});
  settle(fx.harness);
  updateCommunication(world);

  // The gate admitted the same-room partner (the share that gives the pass
  // its voice) — the message belief installed there, sourced to the sender.
  REQUIRE(beliefAbout(world, EntityId(partner), EntityId(subject)) != nullptr);

  // The voice reached room B through the open door: T's recentHearings yields
  // it — the record carries the SOUND's place (room A, C's position), not the
  // listener's.
  const std::vector<Observation> hearings =
      recentHearings(world, EntityId(tessa), world.now());
  REQUIRE(hearings.size() == 1u);
  REQUIRE(hearings[0].observed == EntityId(sender));
  REQUIRE(hearings[0].room == fx.roomA);
  REQUIRE(bitsEqual(hearings[0].position.x, 5.0f));
  REQUIRE(bitsEqual(hearings[0].position.y, 5.0f));

  // kInvestigateDisturbance fires on it: T commits kInvestigate at the heard
  // point — the sender's position (the threat investigates the LOCATION).
  generateThreatObjectives(world);
  world.events().resolve(world);
  const ObjectiveEntry *investigate =
      findHeld(world, AgentId(tessa), ObjectiveType::kInvestigate);
  REQUIRE(investigate != nullptr);
  REQUIRE(investigate->instance.source == ObjectiveSource::kInternal);
  const PointTarget &target =
      std::get<PointTarget>(investigate->instance.target);
  REQUIRE(bitsEqual(target.point.x, 5.0f));
  REQUIRE(bitsEqual(target.point.y, 5.0f));
}

// ---------------------------------------------------------------------------
// §5.21 — Content does not ride (D10's pin)
// ---------------------------------------------------------------------------

/// The count of \c observer's delivered observations with \c reason.
std::size_t countObservationReason(const WorldState &world, EntityId observer,
                                   ObservationKind reason) {
  const KnowledgeBase *kb = findKnowledge(world, observer);
  if (kb == nullptr) {
    return 0;
  }
  std::size_t count = 0;
  for (const Observation &obs : kb->observations) {
    if (obs.reason == reason) {
      ++count;
    }
  }
  return count;
}

TEST_CASE("sound: content does not ride — the hearing listener's knowledge "
          "holds the kHearing record about the sender and NO kMessage record; "
          "the message-derived belief installs only in the admitted same-room "
          "receiver (D10)",
          "[sound]") {
  DoorWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world;
  REQUIRE(world.environment().openDoor(fx.roomA, 1, 0.5f) == Status::kOk);

  const AgentDefinitionId neutral = addNeutralCharacter(world, "Neutral");
  const CharacterId sender =
      spawnCharacterAt(world, neutral, fx.roomA, {5.0f, 5.0f});
  const CharacterId subject =
      spawnCharacterAt(world, neutral, fx.roomA, {6.0f, 6.0f});
  const CharacterId partner =
      spawnCharacterAt(world, neutral, fx.roomA, {7.0f, 7.0f});
  const ThreatId tessa = spawnThreatAt(
      world, addThreat(world, "Tessa", hearingThreatProperties(15.0f)),
      fx.roomB, {15.0f, 5.0f});
  settle(fx.harness);

  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             {6.0f, 6.0f});
  settle(fx.harness);
  updateCommunication(world);

  // The semantic channel installed the message belief in the ADMITTED
  // same-room receiver, sourced to the sender.
  const KnownEntity *partnerBelief =
      beliefAbout(world, EntityId(partner), EntityId(subject));
  REQUIRE(partnerBelief != nullptr);
  REQUIRE(partnerBelief->source == EntityId(sender));

  // The hearing listener learned the SENDER (via the voice), not the message's
  // subject: its log carries the kHearing record and NO kMessage record, and
  // it holds no belief about the subject (the content did not ride the sound).
  REQUIRE(countObservationReason(world, EntityId(tessa),
                                 ObservationKind::kHearing) >= 1u);
  REQUIRE(countObservationReason(world, EntityId(tessa),
                                 ObservationKind::kMessage) == 0u);
  REQUIRE(beliefAbout(world, EntityId(tessa), EntityId(sender)) != nullptr);
  REQUIRE(beliefAbout(world, EntityId(tessa), EntityId(subject)) == nullptr);
}

} // namespace
