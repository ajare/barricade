// SIM-041: Threat knowledge tests.
//
// Covers the ticket's acceptance criteria and the §5 verification plan of
// docs/proposals/sim-041-threat-knowledge.md: threats can lose track of
// characters (the belief ages, then prunes); threats can investigate
// last-known positions (the knowledge-side enabler — the remembered
// position stays queryable after a loss and never leaks the post-loss
// truth); threats cannot act on information they have not acquired (no
// slot for the undetected; the no-sense threat knows nothing; nothing
// acts); and knowledge updates are testable independently (the
// handler-level drive, no full turn). Also pins the design decisions
// D1-D6: the component is reused, not rebuilt (no threat-specific
// knowledge type); heard disturbances surface through the log-scan query
// (no new storage); the retention window rides kKnowledgeStaleDuration;
// losing track is the staleness lifecycle; investigation is knowledge-
// layer (owner ruling Q1); and uncertainty is staleness plus absence
// (owner ruling Q3). See docs/systems/knowledge.md and
// docs/systems/threats.md.

#include "barricade/world/knowledge.hpp"

#include "barricade/world/threat.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/sound.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the threat-knowledge suites (explicit named seeds, per
/// the harness convention).
constexpr std::uint64_t kThreatKnowledgeSeed = 0x0411DEA75ULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_threat_perception.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

/// CCW U-shaped room (the concave-visibility fixture, SIM-013 D1): a 12×12
/// square with a 6×8 notch cut from the top centre. A sightline between
/// the arms at y = 8 crosses the notch walls (x = 3 and x = 9) and is
/// blocked — while hearing, which needs no sightline (SIM-040 D2), admits
/// the pair.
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

/// Add a character definition to a world's catalog (neutral properties
/// unless authored); returns its id.
AgentDefinitionId addCharacterDefinition(
    WorldState &world, const std::string &name = "Guard",
    CharacterProperties properties = {}) {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, std::move(properties)},
                               id) == Status::kOk);
  return id;
}

/// Add a threat definition to a world's catalog; returns its id.
AgentDefinitionId addThreatDefinition(WorldState &world,
                                      const std::string &name = "Stalker",
                                      ThreatProperties properties = {}) {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(ThreatDefinition{name, std::move(properties)},
                               id) == Status::kOk);
  return id;
}

/// Threat properties with the given authored senses (everything else
/// default — neutral attributes, no capabilities).
ThreatProperties sensesWith(bool vision, float visionRange, bool hearing,
                            float hearingRange) {
  ThreatProperties props;
  props.senses.vision = vision;
  props.senses.visionRange = visionRange;
  props.senses.hearing = hearing;
  props.senses.hearingRange = hearingRange;
  return props;
}

/// The entity's entt handle or test failure (the documented seam).
entt::entity enttHandle(EntityId id) {
  entt::entity handle{};
  REQUIRE(EntityRegistry::tokenToEntt(id, handle));
  return handle;
}

/// A hand-built observation record for the handler-level tests (seam
/// injection: the real pipeline stamps time/confidence/reason — these
/// tests pin the knowledge path's behaviour on explicit records).
Observation makeObs(EntityId observer, EntityId observed, RoomId room,
                    Vec2 position, SimTimePoint time,
                    ObservationKind reason = ObservationKind::kSameRoom) {
  return Observation{observer, observed, room, position, time,
                     kDefaultObservationConfidence, reason};
}

/// The observer's log records for one (observer, target) pair.
std::size_t countRecordsFor(const WorldState &world, EntityId observer,
                            EntityId target) {
  const KnowledgeBase *kb = findKnowledge(world, observer);
  if (kb == nullptr) {
    return 0;
  }
  std::size_t count = 0;
  for (const Observation &obs : kb->observations) {
    if (obs.observer == observer && obs.observed == target) {
      ++count;
    }
  }
  return count;
}

/// Field-wise observation equality (the records are inert data; no
/// operator== ships on the type).
bool sameObservation(const Observation &a, const Observation &b) {
  return a.observer == b.observer && a.observed == b.observed &&
         a.room == b.room && a.position.x == b.position.x &&
         a.position.y == b.position.y && a.time == b.time &&
         a.confidence == b.confidence && a.reason == b.reason;
}

/// Vector equality over the field-wise comparison (the query results).
bool sameObservations(const std::vector<Observation> &x,
                      const std::vector<Observation> &y) {
  if (x.size() != y.size()) {
    return false;
  }
  for (std::size_t i = 0; i < x.size(); ++i) {
    if (!sameObservation(x[i], y[i])) {
      return false;
    }
  }
  return true;
}

/// One line per recorded event, for the stream-purity battery (the
/// test_threat_perception.cpp describe()'s shape).
std::string describe(const AnyEvent &event) {
  return std::visit(
      [](const auto &e) -> std::string {
        using T = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<T, EntityCreated>) {
          return "Created(" + std::to_string(e.entity.raw()) + ")";
        } else if constexpr (std::is_same_v<T, EntityDestroyed>) {
          return "Destroyed(" + std::to_string(e.entity.raw()) + ")";
        } else if constexpr (std::is_same_v<T, ObservationMade>) {
          const Observation &o = e.observation;
          return "Observed(" + std::to_string(o.observer.raw()) + "," +
                 std::to_string(o.observed.raw()) + "," +
                 std::to_string(o.room.raw()) + "," +
                 std::to_string(static_cast<int>(o.reason)) + ")";
        } else if constexpr (std::is_same_v<T, ThreatDetected>) {
          return "ThreatDetected(" + std::to_string(e.threat.raw()) + "," +
                 std::to_string(e.observer.raw()) + ")";
        } else {
          return "Other"; // The action/plan/movement families: never here.
        }
      },
      event);
}

/// True iff the event is one the knowledge stream may carry (the
/// detection-vs-selection separation pin: nothing else may appear).
bool isAllowedStreamEvent(const AnyEvent &event) {
  return std::visit(
      [](const auto &e) -> bool {
        using T = std::decay_t<decltype(e)>;
        return std::is_same_v<T, EntityCreated> ||
               std::is_same_v<T, EntityDestroyed> ||
               std::is_same_v<T, ObservationMade> ||
               std::is_same_v<T, ThreatDetected>;
      },
      event);
}

/// Every knowledge base's full state, in ascending token order: belief
/// slots, log records, rooms and the query's answer (the determinism
/// comparison's dump — the test_knowledge.cpp pattern, extended with the
/// SIM-041 query surface).
std::vector<std::string> dumpKnowledge(WorldState &world) {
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
                      std::to_string(entry.second.lastKnownPosition.x) + "," +
                      std::to_string(entry.second.lastKnownPosition.y) + "," +
                      std::to_string(entry.second.lastKnownRoom.raw()) + "," +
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
                      "," + std::to_string(o.confidence) + "," +
                      std::to_string(static_cast<int>(o.reason)) + ")");
    }
    for (const RoomId room : kb->knownRooms) {
      lines.push_back("  room(" + std::to_string(room.raw()) + ")");
    }
    for (const Observation &o : recentHearings(world, holder,
                                               world.now())) {
      lines.push_back("  heard(" + std::to_string(o.observed.raw()) + "," +
                      std::to_string(o.position.x) + "," +
                      std::to_string(o.position.y) + "," +
                      std::to_string(o.time.time_since_epoch().count()) +
                      ")");
    }
  }
  return lines;
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// Three disjoint 10×10 rooms (no doors between them), one character
/// definition, perception registered. The workhorse for the system-level
/// batteries: rooms keep each threat's knowledge to its own setup. The
/// belief handler is installed explicitly by the test (the fixture does
/// not auto-install; the test_threat_perception precedent).
struct ThreatKnowledgeFixture {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10] — shares an edge with A; no door
  RoomId roomC; // [20,30]×[0,10]
  AgentDefinitionId guard;

  ThreatKnowledgeFixture() : harness(kThreatKnowledgeSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    roomC = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    world.environment().compile(world.blueprint());
    guard = addCharacterDefinition(world);
    harness.addSystem(updatePerception);
  }

  WorldState &world() { return harness.world(); }

  ThreatId spawnThreatAt(AgentDefinitionId definition, RoomId room,
                         const Vec2 &pos) {
    ThreatId id;
    REQUIRE(spawnThreat(world(), definition, room, pos, id) == Status::kOk);
    return id;
  }

  CharacterId spawnGuardAt(RoomId room, const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

/// The concave U-room fixture (the heard-through-walls contrast): one
/// room, perception registered by the fixture.
struct UKnowledgeFixture {
  SimHarness harness;
  RoomId room;
  AgentDefinitionId guard;

  UKnowledgeFixture() : harness(kThreatKnowledgeSeed) {
    WorldState &world = harness.world();
    room = addRoom(world, roomU(), "U");
    world.environment().compile(world.blueprint());
    guard = addCharacterDefinition(world);
    harness.addSystem(updatePerception);
  }

  WorldState &world() { return harness.world(); }

  ThreatId spawnThreatAt(AgentDefinitionId definition, const Vec2 &pos) {
    ThreatId id;
    REQUIRE(spawnThreat(world(), definition, room, pos, id) == Status::kOk);
    return id;
  }

  CharacterId spawnGuardAt(const Vec2 &pos) {
    CharacterId id;
    REQUIRE(spawnCharacter(world(), guard, room, pos, id) == Status::kOk);
    return id;
  }
};

} // namespace

// ---------------------------------------------------------------------------
// D1: the component is reused — spawn attaches it empty; the sense
// profiles diverge (the ticket's "independent and potentially incomplete
// information")
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: spawn attaches an empty KnowledgeBase; sense "
          "profiles diverge after one run",
          "[threat-knowledge]") {
  ThreatKnowledgeFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const AgentDefinitionId seerDef =
      addThreatDefinition(world, "Seer", sensesWith(true, 10.0f, false, 0.0f));
  const AgentDefinitionId earDef =
      addThreatDefinition(world, "Ear", sensesWith(false, 0.0f, true, 10.0f));
  const AgentDefinitionId blankDef =
      addThreatDefinition(world, "Blank", sensesWith(false, 0.0f, false, 0.0f));

  // One room per threat: each knowledge base belongs to exactly one
  // setup (the observables seam is unfiltered — SIM-040 D11 — so co-
  // located threats would observe each other).
  const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
  const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomB, {14.0f, 5.0f});
  const ThreatId blank = fx.spawnThreatAt(blankDef, fx.roomC, {24.0f, 5.0f});
  const CharacterId guardA = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  const CharacterId guardB = fx.spawnGuardAt(fx.roomB, {16.0f, 5.0f});
  const CharacterId guardC = fx.spawnGuardAt(fx.roomC, {26.0f, 5.0f});

  // Spawn state: attached, empty (SIM-014's discipline; SIM-039's set).
  for (const ThreatId threat : {seer, ear, blank}) {
    const KnowledgeBase *kb = findKnowledge(world, threat);
    REQUIRE(kb != nullptr);
    REQUIRE(kb->known.empty());
    REQUIRE(kb->observations.empty());
    REQUIRE(kb->knownRooms.empty());
  }

  // SIM-048: hearing needs a sound source — the still guard emits
  // nothing on its own, so the test drives the write site directly: the
  // guard's footstep at its position (the ear, radius 10 → sensitivity
  // 1.0, hears it at 2 m ≤ 6). The movement emission's own pin lives in
  // test_sound.cpp.
  emitSound(world, SoundSpec{SoundCategory::kFootstep, guardB, fx.roomB,
                             Vec2{16.0f, 5.0f}, 6.0f});

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // The vision threat: the guard is known; the hearing query answers
  // empty (no ear — the channels never blur).
  const KnownEntity *seerBelief = findKnownEntity(world, seer, guardA);
  REQUIRE(seerBelief != nullptr);
  REQUIRE(recentHearings(world, seer, world.now()).empty());

  // The hearing threat: the heard footstep makes the guard known (the
  // record is in the log and the query — knowledge does not ask which
  // sense delivered — SIM-014's channel).
  REQUIRE(findKnownEntity(world, ear, guardB) != nullptr);
  const std::vector<Observation> earHeard =
      recentHearings(world, ear, world.now());
  REQUIRE(earHeard.size() == 1u);
  REQUIRE(earHeard[0].observed == guardB);
  REQUIRE(earHeard[0].reason == ObservationKind::kHearing);

  // The no-sense threat: nothing at all (SIM-040 D6's fail-closed spawn,
  // knowledge-side).
  const KnowledgeBase *blankKb = findKnowledge(world, blank);
  REQUIRE(blankKb != nullptr);
  REQUIRE(blankKb->known.empty());
  REQUIRE(blankKb->observations.empty());
  REQUIRE(blankKb->knownRooms.empty());
  REQUIRE(recentHearings(world, blank, world.now()).empty());

  // The one-way channel, pinned from the character side: guardC sees the
  // no-sense threat (characters carry kSameRoom from spawn), but the
  // threat never learns the character exists — knowledge flows only
  // through the observer's own senses (D1/D6).
  REQUIRE(findKnownEntity(world, guardC, blank) != nullptr);
}

// ---------------------------------------------------------------------------
// Tracked detections: the slot fields and the recognition co-firing
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: a detection fills the belief slot and co-fires "
          "ThreatDetected",
          "[threat-knowledge]") {
  ThreatKnowledgeFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const AgentDefinitionId seerDef =
      addThreatDefinition(world, "Seer", sensesWith(true, 10.0f, false, 0.0f));
  const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // The belief slot: the guard is known, at the observed position and
  // room, stamped with the observation's time and confidence (D6: the
  // fields ride the shipped channel bit-identically).
  const KnownEntity *belief = findKnownEntity(world, seer, guard);
  REQUIRE(belief != nullptr);
  REQUIRE(belief->lastKnownPosition.x == 6.0f);
  REQUIRE(belief->lastKnownPosition.y == 5.0f);
  REQUIRE(belief->lastKnownRoom == fx.roomA);
  REQUIRE(belief->lastObserved == world.now());
  REQUIRE(belief->confidence == kDefaultObservationConfidence);
  REQUIRE(knowsRoom(world, seer, fx.roomA));

  // The recognition channel co-fires: threat, spotted character (SIM-040
  // D8's payload, unchanged).
  bool fired = false;
  for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
    if (std::holds_alternative<ThreatDetected>(entry.event)) {
      const ThreatDetected &e = std::get<ThreatDetected>(entry.event);
      REQUIRE(e.threat.raw() == seer.raw());
      REQUIRE(e.observer.raw() == guard.raw());
      fired = true;
    }
  }
  REQUIRE(fired);

  // At the detection instant the belief equals the truth — the two
  // questions coincide only here, by observation; the split is
  // structural (D6's no-leak boundary).
  const AgentState *truth = findAgent(world, guard);
  REQUIRE(truth != nullptr);
  REQUIRE(truth->position.x == belief->lastKnownPosition.x);
  REQUIRE(truth->position.y == belief->lastKnownPosition.y);
}

// ---------------------------------------------------------------------------
// AC1: losing track — the belief ages, then prunes (D4: the shipped
// staleness lifecycle, no new "tracked" state)
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: a threat loses track — the belief ages, then "
          "prunes",
          "[threat-knowledge]") {
  ThreatKnowledgeFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const AgentDefinitionId seerDef =
      addThreatDefinition(world, "Seer", sensesWith(true, 10.0f, false, 0.0f));
  const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(findKnownEntity(world, seer, guard) != nullptr);

  // The target leaves: room B shares no door with room A (the room gate
  // ends the detection stream).
  REQUIRE(setLocation(world, guard, fx.roomB, {15.0f, 5.0f}) == Status::kOk);

  // Detection stops: no further records for the pair.
  const std::size_t recordsBefore = countRecordsFor(world, seer, guard);
  REQUIRE(recordsBefore == 1u);
  REQUIRE(fx.harness.runSteps(2) == Status::kOk);
  REQUIRE(countRecordsFor(world, seer, guard) == recordsBefore);

  // Within the window the belief is still fresh (the clock runs 1 s per
  // step and time advances before systems run, so the detection is
  // stamped at t = 1 s and the check lands at t = 3 s: a 2 s age against
  // the 30 s default).
  const KnownEntity *belief = findKnownEntity(world, seer, guard);
  REQUIRE(belief != nullptr);
  REQUIRE_FALSE(factIsStale(*belief, KnowledgeFact::kPosition, world.now()));

  // Past it, stale — strictly past the window (SIM-014's boundary).
  REQUIRE(world.advance(SimDuration{60}) == Status::kOk);
  REQUIRE(factIsStale(*belief, KnowledgeFact::kPosition, world.now()));

  // And the prune task removes the entry: nothing left to track.
  updateKnowledge(world);
  REQUIRE(findKnownEntity(world, seer, guard) == nullptr);

  // The authoritative position is untouched throughout (D6).
  const AgentState *truth = findAgent(world, guard);
  REQUIRE(truth != nullptr);
  REQUIRE(truth->position.x == 15.0f);
}

// ---------------------------------------------------------------------------
// AC2 + AC3 (knowledge layer, Q1): the last-known position survives the
// loss and never leaks the post-loss truth (D5/D6)
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: last-known positions survive the loss and "
          "never leak the truth",
          "[threat-knowledge]") {
  ThreatKnowledgeFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const AgentDefinitionId seerDef =
      addThreatDefinition(world, "Seer", sensesWith(true, 10.0f, false, 0.0f));
  const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // The target leaves the room.
  REQUIRE(setLocation(world, guard, fx.roomB, {15.0f, 5.0f}) == Status::kOk);
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // The investigation input ships: the remembered position,
  // bit-identical to the last observation — what SIM-042's
  // search-last-known rule and SIM-043's search action consume (D5).
  const KnownEntity *belief = findKnownEntity(world, seer, guard);
  REQUIRE(belief != nullptr);
  REQUIRE(belief->lastKnownPosition.x == 6.0f);
  REQUIRE(belief->lastKnownPosition.y == 5.0f);
  REQUIRE(belief->lastKnownRoom == fx.roomA);

  // While the truth has moved on: the belief never shows it (D6's
  // no-leak boundary — knowledge reads payloads, never findAgent).
  const AgentState *truth = findAgent(world, guard);
  REQUIRE(truth != nullptr);
  REQUIRE(truth->room == fx.roomB);
  REQUIRE(truth->position.x == 15.0f);
  REQUIRE_FALSE(belief->lastKnownPosition.x == truth->position.x);
}

// ---------------------------------------------------------------------------
// D2/D3: heard disturbances — the query over the log, the walls deciding
// who hears, and the window's boundaries
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: heard disturbances surface through the query",
          "[threat-knowledge]") {
  // The U-room, sightline blocked, hearing radius covering the arms:
  // the hearing threat's log carries the record and the query answers
  // it — position, room, reason and stamp all the character's.
  UKnowledgeFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const AgentDefinitionId earDef =
      addThreatDefinition(world, "Ear", sensesWith(false, 0.0f, true, 10.0f));
  const ThreatId ear = fx.spawnThreatAt(earDef, {1.5f, 8.0f});
  const CharacterId stranded = fx.spawnGuardAt({10.5f, 8.0f});

  // SIM-048: hearing is noise arrival — the write site drives it (the
  // still character is silent on its own): the stranded character's
  // footstep at its position. No line-of-sight test: the 9 m budget ≤
  // 12 × 1.0 even with the notch walls between the arms.
  emitSound(world, SoundSpec{SoundCategory::kFootstep, stranded, fx.room,
                             Vec2{10.5f, 8.0f}, 12.0f});
  world.events().resolve(world);

  const KnowledgeBase *kb = findKnowledge(world, ear);
  REQUIRE(kb != nullptr);
  REQUIRE(kb->observations.size() == 1u); // one delivery, one record

  const std::vector<Observation> heard =
      recentHearings(world, ear, world.now());
  REQUIRE(heard.size() == 1u);
  REQUIRE(heard[0].observed == stranded);
  REQUIRE(heard[0].room == fx.room);
  REQUIRE(heard[0].position.x == 10.5f);
  REQUIRE(heard[0].position.y == 8.0f);
  REQUIRE(heard[0].reason == ObservationKind::kHearing);
  REQUIRE(heard[0].time == world.now());

  // The production window rides the default (D3): the explicit-window
  // call at kKnowledgeStaleDuration answers identically — the
  // delegation, pinned.
  REQUIRE(sameObservations(
      recentHearings(world, ear, world.now(), kKnowledgeStaleDuration),
      heard));

  // Freshness is the complement of staleness: an age exactly equal to
  // the window is still recent; one second past, gone.
  const SimTimePoint stamp = heard[0].time;
  REQUIRE(recentHearings(world, ear, stamp + kKnowledgeStaleDuration)
              .size() == 1u);
  REQUIRE(recentHearings(
              world, ear, stamp + kKnowledgeStaleDuration + SimDuration{1})
              .empty());

  // History outlives belief: past the retention window the query is
  // empty while the log keeps the record (the log is never pruned).
  REQUIRE(world.advance(SimDuration{60}) == Status::kOk);
  REQUIRE(recentHearings(world, ear, world.now()).empty());
  REQUIRE(findKnowledge(world, ear)->observations.size() == 1u);

  // The contrast: the same geometry with a vision-only threat — the
  // walls block the sightline, and with no ear there is no record at
  // all. Hearing is an independent channel, never a fallback.
  {
    UKnowledgeFixture fx2;
    SIM_HARNESS_CONTEXT(fx2.harness);
    WorldState &world2 = fx2.world();
    installKnowledge(world2);
    const AgentDefinitionId eyesDef = addThreatDefinition(
        world2, "Eyes", sensesWith(true, 10.0f, false, 0.0f));
    const ThreatId eyes = fx2.spawnThreatAt(eyesDef, {1.5f, 8.0f});
    const CharacterId stranded = fx2.spawnGuardAt({10.5f, 8.0f});

    // The same sound, emitted (SIM-048): with no ear there is no record
    // at all — the capability gate answers, not the walls.
    emitSound(world2, SoundSpec{SoundCategory::kFootstep, stranded,
                                fx2.room, Vec2{10.5f, 8.0f}, 12.0f});
    world2.events().resolve(world2);

    const KnowledgeBase *kb2 = findKnowledge(world2, eyes);
    REQUIRE(kb2 != nullptr);
    REQUIRE(kb2->observations.empty()); // the walls block the sightline
    REQUIRE(recentHearings(world2, eyes, world2.now()).empty());
    REQUIRE(findKnownEntity(world2, eyes, stranded) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// D6/AC3: the senses are independent information channels — each belief
// reflects exactly the sense that admitted it
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: senses are independent channels",
          "[threat-knowledge]") {
  // The sensitivity gate, knowledge-side (SIM-048 re-founds the radius
  // gate): the authored radius over the neutral anchor (6/10 = 0.6;
  // capacity 8 × 0.6 = 4.8 m) — the near emission (4.5 m) is heard, the
  // far one (7.5 m) is not. The characters are stationary (still =
  // silent), so the test emits each footstep directly.
  {
    ThreatKnowledgeFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    installKnowledge(world);
    const AgentDefinitionId earDef =
        addThreatDefinition(world, "Ear", sensesWith(false, 0.0f, true, 6.0f));
    const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {2.0f, 5.0f});
    const CharacterId nearTarget = fx.spawnGuardAt(fx.roomA, {6.5f, 5.0f});
    const CharacterId farTarget = fx.spawnGuardAt(fx.roomA, {9.5f, 5.0f});

    emitSound(world, SoundSpec{SoundCategory::kFootstep, nearTarget,
                               fx.roomA, Vec2{6.5f, 5.0f}, 8.0f});
    emitSound(world, SoundSpec{SoundCategory::kFootstep, farTarget,
                               fx.roomA, Vec2{9.5f, 5.0f}, 8.0f});
    world.events().resolve(world);

    REQUIRE(findKnownEntity(world, ear, nearTarget) != nullptr);
    REQUIRE(findKnownEntity(world, ear, farTarget) == nullptr);
    const std::vector<Observation> heard =
        recentHearings(world, ear, world.now());
    REQUIRE(heard.size() == 1u);
    REQUIRE(heard[0].observed == nearTarget);
  }

  // The vision threat sees at 8 m with clear LOS and never hears: no
  // hearing record exists to surface — even with a sound beside the
  // character (SIM-048: the capability gate, not the silence).
  {
    ThreatKnowledgeFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    installKnowledge(world);
    const AgentDefinitionId eyesDef = addThreatDefinition(
        world, "Eyes", sensesWith(true, 10.0f, false, 0.0f));
    const ThreatId eyes = fx.spawnThreatAt(eyesDef, fx.roomA, {1.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {9.0f, 5.0f});

    emitSound(world, SoundSpec{SoundCategory::kFootstep, guard, fx.roomA,
                               Vec2{9.0f, 5.0f}, 12.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);

    REQUIRE(findKnownEntity(world, eyes, guard) != nullptr);
    REQUIRE(recentHearings(world, eyes, world.now()).empty());
  }

  // A visible, STATIONARY character yields exactly one record — the
  // vision claim (SIM-048: the perception loop no longer samples
  // kHearing, and a still character emits no sound; a heard sound
  // publishes OUTSIDE the loop's dedup, SIM-048 D4).
  {
    ThreatKnowledgeFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    installKnowledge(world);
    const AgentDefinitionId bothDef = addThreatDefinition(
        world, "Both", sensesWith(true, 10.0f, true, 10.0f));
    const ThreatId both = fx.spawnThreatAt(bothDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});

    REQUIRE(fx.harness.runSteps(1) == Status::kOk);

    REQUIRE(findKnownEntity(world, both, guard) != nullptr);
    REQUIRE(recentHearings(world, both, world.now()).empty());
    // The one record claims vision (kSameRoom is declared first).
    const KnowledgeBase *kb = findKnowledge(world, both);
    REQUIRE(kb->observations.size() == 1u);
    REQUIRE(kb->observations[0].reason == ObservationKind::kSameRoom);
  }

  // ...while a character heard around the corner (no sightline) produces
  // the kHearing record: the U-room contrast, both-senses scaled.
  {
    UKnowledgeFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();
    installKnowledge(world);
    const AgentDefinitionId bothDef = addThreatDefinition(
        world, "Both", sensesWith(true, 10.0f, true, 10.0f));
    const ThreatId both = fx.spawnThreatAt(bothDef, {1.5f, 8.0f});
    const CharacterId stranded = fx.spawnGuardAt({10.5f, 8.0f});

    // SIM-048: the sound module publishes the record — the stranded
    // character's footstep (the 9 m budget, no LOS test, ≤ 12 × 1.0);
    // the sightline stays blocked, so the kHearing record is the only
    // one.
    emitSound(world, SoundSpec{SoundCategory::kFootstep, stranded, fx.room,
                               Vec2{10.5f, 8.0f}, 12.0f});
    world.events().resolve(world);

    const std::vector<Observation> heard =
        recentHearings(world, both, world.now());
    REQUIRE(heard.size() == 1u);
    REQUIRE(heard[0].observed == stranded);
    REQUIRE(heard[0].reason == ObservationKind::kHearing);
  }
}

// ---------------------------------------------------------------------------
// AC3: no unacquired information — and nothing acts (SIM-040's
// detection≠selection≠pursuit posture, re-pinned)
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: threats cannot act on information they have "
          "not acquired",
          "[threat-knowledge]") {
  ThreatKnowledgeFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const AgentDefinitionId seerDef =
      addThreatDefinition(world, "Seer", sensesWith(true, 10.0f, false, 0.0f));
  const AgentDefinitionId blankDef =
      addThreatDefinition(world, "Blank", sensesWith(false, 0.0f, false, 0.0f));
  const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
  const ThreatId blank = fx.spawnThreatAt(blankDef, fx.roomA, {5.0f, 6.0f});
  const CharacterId guardA = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  const CharacterId guardB = fx.spawnGuardAt(fx.roomB, {15.0f, 5.0f});

  REQUIRE(fx.harness.runSteps(2) == Status::kOk);

  // The undetected character holds no slot (the room gate ended the
  // stream before it began; characters do not automatically know about
  // undetected entities — SIM-014's rule, threat-scaled).
  REQUIRE(findKnownEntity(world, seer, guardB) == nullptr);

  // The no-sense threat's knowledge stays empty through stepped runs
  // (SIM-040 D6's fail-closed spawn, knowledge-side).
  const KnowledgeBase *blankKb = findKnowledge(world, blank);
  REQUIRE(blankKb != nullptr);
  REQUIRE(blankKb->known.empty());
  REQUIRE(blankKb->observations.empty());
  REQUIRE(blankKb->knownRooms.empty());

  // The belief never shows unacquired truth: guardA moves within the
  // room; the belief keeps the detection-instant snapshot until a
  // re-detection would refresh it (no step runs here).
  REQUIRE(setLocation(world, guardA, fx.roomA, {8.0f, 8.0f}) == Status::kOk);
  const KnownEntity *belief = findKnownEntity(world, seer, guardA);
  REQUIRE(belief != nullptr);
  REQUIRE(belief->lastKnownPosition.x == 6.0f);
  const AgentState *truth = findAgent(world, guardA);
  REQUIRE(truth != nullptr);
  REQUIRE(truth->position.x == 8.0f);

  // Nothing acts: the threat's movement state is idle (read through the
  // documented entt seam — findMovement is character-kind-guarded).
  const MovementState *movement =
      world.entities().enttRegistry().try_get<MovementState>(
          enttHandle(seer));
  REQUIRE(movement != nullptr);
  REQUIRE(movement->status == MovementStatus::kIdle);

  // And the stream carries only the lifecycle, observation and
  // recognition families — no movement, plan, decision or objective
  // events exist to carry action on the knowledge (SIM-040's
  // separation, re-pinned; the acting systems stay character-guarded
  // until SIM-043+).
  for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
    CAPTURE(describe(entry.event));
    REQUIRE(isAllowedStreamEvent(entry.event));
  }
}

// ---------------------------------------------------------------------------
// AC4: knowledge updates are testable independently — the handler drive
// with threat tokens, no full turn (test_knowledge.cpp's pattern)
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: updates are testable independently — the "
          "handler drive with threat tokens",
          "[threat-knowledge]") {
  SimHarness harness(kThreatKnowledgeSeed);
  SIM_HARNESS_CONTEXT(harness);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomSquare(0.0f, 0.0f), "A");
  world.environment().compile(world.blueprint());
  const AgentDefinitionId guardDef = addCharacterDefinition(world);
  const AgentDefinitionId seerDef =
      addThreatDefinition(world, "Seer", sensesWith(true, 10.0f, false, 0.0f));
  installKnowledge(world);

  CharacterId guard;
  REQUIRE(spawnCharacter(world, guardDef, room, {7.0f, 5.0f}, guard) ==
          Status::kOk);
  ThreatId seer;
  REQUIRE(spawnThreat(world, seerDef, room, {3.0f, 5.0f}, seer) ==
          Status::kOk);
  // Flush the spawns' events: a clean baseline.
  world.events().resolve(world);
  REQUIRE(world.events().pending() == 0);

  // A seam-injected hearing observation naming the threat as observer —
  // no perception run, no full turn: the handler drive alone (the
  // records are data, never content-filtered — R4's posture).
  world.events().publish(ObservationMade{
      makeObs(seer, guard, room, {7.0f, 5.0f}, world.now(),
              ObservationKind::kHearing)});
  world.events().publish(EntityCreated{EntityId{42}});
  REQUIRE(world.events().pending() == 2);

  // resolveObservations resolves ONLY the ObservationMade...
  resolveObservations(world);

  // ...which became belief for the threat: the slot and the query both
  // answer...
  const KnownEntity *belief = findKnownEntity(world, seer, guard);
  REQUIRE(belief != nullptr);
  REQUIRE(recentHearings(world, seer, world.now()).size() == 1u);
  // ...the non-observation event is still queued...
  REQUIRE(world.events().pending() == 1);
  // ...and a character observer's knowledge is untouched (one observer,
  // one component — SIM-014's routing).
  REQUIRE(findKnowledge(world, guard)->observations.empty());

  // A full resolve then delivers the survivor (nothing left).
  world.events().resolve(world);
  REQUIRE(world.events().pending() == 0);
}

// ---------------------------------------------------------------------------
// Destroy integrity: the shipped EntityDestroyed handler, threat-scaled
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: destroying entities keeps the knowledge "
          "integrity",
          "[threat-knowledge]") {
  ThreatKnowledgeFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const AgentDefinitionId earDef =
      addThreatDefinition(world, "Ear", sensesWith(false, 0.0f, true, 10.0f));
  const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  // SIM-048: the hearing record comes from the write site — the still
  // character is silent on its own, so the test emits its footstep
  // directly (2 m ≤ 6 × 1.0).
  emitSound(world, SoundSpec{SoundCategory::kFootstep, guard, fx.roomA,
                             Vec2{6.0f, 5.0f}, 6.0f});
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);
  REQUIRE(findKnownEntity(world, ear, guard) != nullptr);
  const std::size_t records = findKnowledge(world, ear)->observations.size();
  REQUIRE(records >= 1u);

  // The destroyed character's slot drops from every KnowledgeBase
  // (SIM-014 D1's registry-integrity measure)...
  REQUIRE(fx.harness.destroy(guard) == Status::kOk);
  world.events().resolve(world);
  REQUIRE(findKnownEntity(world, ear, guard) == nullptr);
  // ...while the log keeps the raw record (history outlives belief)...
  REQUIRE(findKnowledge(world, ear)->observations.size() == records);
  // ...and the query's answer follows the same posture: records are
  // data, the observed token is never validated here (R4) — the dead
  // character's hearing record still surfaces (SIM-041 D2).
  REQUIRE(recentHearings(world, ear, world.now()).size() == 1u);

  // A destroyed observer's query answers empty — no dangling.
  const AgentDefinitionId seerDef =
      addThreatDefinition(world, "Seer", sensesWith(true, 10.0f, false, 0.0f));
  const ThreatId doomed = fx.spawnThreatAt(seerDef, fx.roomB, {15.0f, 5.0f});
  REQUIRE(fx.harness.destroy(doomed) == Status::kOk);
  world.events().resolve(world);
  REQUIRE(recentHearings(world, doomed, world.now()).empty());
}

// ---------------------------------------------------------------------------
// The query's fail-safe battery (the findKnowledge posture)
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: the query is fail-safe", "[threat-knowledge]") {
  ThreatKnowledgeFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  installKnowledge(world);

  const SimTimePoint now = world.now();

  // Garbage and never-existed tokens: empty, never throws, never UB.
  REQUIRE(recentHearings(world, EntityId{999}, now).empty());

  // A live, component-less entity: empty.
  const EntityId bare = world.entities().create();
  REQUIRE(recentHearings(world, bare, now).empty());

  // The observer is kind-agnostic: a character token answers through the
  // same component-based path (characters carry only kSameRoom — empty
  // here, but the query never kind-checks — D1).
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  REQUIRE(recentHearings(world, guard, now).empty());

  // An empty log answers empty.
  const AgentDefinitionId seerDef =
      addThreatDefinition(world, "Seer", sensesWith(true, 10.0f, false, 0.0f));
  const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
  REQUIRE(recentHearings(world, seer, now).empty());

  // Future-dated records pass — the fail-safe direction staleness takes
  // (belief held longer, never dropped early).
  world.events().publish(ObservationMade{
      makeObs(seer, guard, fx.roomA, {6.0f, 5.0f}, now + SimDuration{5},
              ObservationKind::kHearing)});
  resolveObservations(world);
  const std::vector<Observation> heard = recentHearings(world, seer, now);
  REQUIRE(heard.size() == 1u);
  REQUIRE(heard[0].time == now + SimDuration{5});

  // The production overload delegates to the explicit window (D3's
  // pin): identical answers at kKnowledgeStaleDuration.
  REQUIRE(sameObservations(recentHearings(world, seer, now),
                           recentHearings(world, seer, now,
                                          kKnowledgeStaleDuration)));
}

// ---------------------------------------------------------------------------
// Determinism (the SIM-012 rule applied to the knowledge state)
// ---------------------------------------------------------------------------

TEST_CASE("Threat knowledge: two identical runs produce bit-identical "
          "knowledge state",
          "[threat-knowledge]") {
  // One scenario builder, two fresh harnesses, same named seed: the whole
  // knowledge state (belief slots, logs, rooms, query answers) must
  // match. The U-room carries both record kinds — the seen-and-blocked
  // pair yields the kSameRoom claim, the heard-around-the-corner pair
  // the kHearing record — so the dump exercises every field.
  auto run = []() {
    SimHarness harness(kThreatKnowledgeSeed);
    WorldState &world = harness.world();
    const RoomId room = addRoom(world, roomU(), "U");
    world.environment().compile(world.blueprint());
    const AgentDefinitionId guardDef = addCharacterDefinition(world);
    const AgentDefinitionId bothDef =
        addThreatDefinition(world, "Both",
                            sensesWith(true, 10.0f, true, 10.0f));
    harness.addSystem(updatePerception);
    installKnowledge(world);

    ThreatId watcher;
    REQUIRE(spawnThreat(world, bothDef, room, {1.5f, 8.0f}, watcher) ==
            Status::kOk);
    // The right arm: sightline blocked — SIM-048: the write site emits
    // the stranded character's footstep (the 9 m budget, no LOS test, ≤
    // 12 × 1.0), and the sound module publishes the kHearing record.
    CharacterId stranded;
    REQUIRE(spawnCharacter(world, guardDef, room, {10.5f, 8.0f}, stranded) ==
            Status::kOk);
    // The left arm: in sight — the vision claim (the perception loop's
    // only kind now; SIM-048's sound records publish outside it).
    CharacterId nearby;
    REQUIRE(spawnCharacter(world, guardDef, room, {2.0f, 2.0f}, nearby) ==
            Status::kOk);

    emitSound(world, SoundSpec{SoundCategory::kFootstep, stranded, room,
                               Vec2{10.5f, 8.0f}, 12.0f});
    REQUIRE(harness.runSteps(3) == Status::kOk);
    return dumpKnowledge(world);
  };

  const std::vector<std::string> first = run();
  const std::vector<std::string> second = run();
  REQUIRE(first == second);
  REQUIRE_FALSE(first.empty());
  // The dump is not vacuous: the run produced beliefs and hearing
  // records to compare.
  bool hasKnown = false;
  bool hasHeard = false;
  for (const std::string &line : first) {
    if (line.find("  known(") == 0) {
      hasKnown = true;
    }
    if (line.find("  heard(") == 0) {
      hasHeard = true;
    }
  }
  REQUIRE(hasKnown);
  REQUIRE(hasHeard);
}