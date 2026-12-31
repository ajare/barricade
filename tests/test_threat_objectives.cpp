// SIM-042: Threat objective generation tests.
//
// Covers the ticket's acceptance criteria and the §5 verification plan of
// docs/proposals/sim-042-threat-objectives.md: threats generate objectives
// independently (their own walk, dispatch, holdings and pool entries — the
// character chain untouched); the objectives use the shared objective
// architecture (same manager, pool, lifecycle and events, through the
// AgentId owner widening); generation respects threat knowledge (the rules
// read the generating threat's own knowledge only); and different threat
// definitions produce different candidates (the capability gates and the
// preference scales — both authored data). Also pins the design decisions
// D1-D6: the owner domain widens to AgentId (D1), one rule vocabulary with
// kind-scoped dispatch (D2), the four-rule set with the room discriminator
// (D3), guard is kStay (D4), the multiplicative preference scales (D5), and
// the threat decision chain stays out until SIM-043 (D6). See
// docs/systems/objectives.md and docs/systems/threats.md.

#include "barricade/world/threat_objectives.hpp"

#include "barricade/world/knowledge.hpp"
#include "barricade/world/threat.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective_generation.hpp"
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
#include <limits>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the threat-objectives suite (explicit named seeds, per
/// the harness convention).
constexpr std::uint64_t kThreatObjectivesSeed = 0x0420BF7C3ULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_threat_knowledge.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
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

// ---------------------------------------------------------------------------
// Authored threat content (the two configuration axes: gates and scales)
// ---------------------------------------------------------------------------

/// The authored shape of a threat definition, one field per knob the rules
/// read. Defaults are the fail-closed direction: no senses, no capabilities,
/// neutral preference scales.
struct ThreatAuthored {
  bool vision = false;
  float visionRange = 0.0f;
  bool hearing = false;
  float hearingRange = 0.0f;
  bool canSearch = false;
  bool canGuard = false;
  // Preference scales (multiplicative on the rule row's priority); the
  // neutral 1.0 leaves the committed priority at the row's value.
  float followScale = 1.0f;      ///< ObjectiveType::kFollow.
  float investigateScale = 1.0f; ///< ObjectiveType::kInvestigate.
  float stayScale = 1.0f;        ///< ObjectiveType::kStay.
};

/// Materialise the authored shape into ThreatProperties.
ThreatProperties authoredProperties(const ThreatAuthored &a) {
  ThreatProperties props;
  props.senses.vision = a.vision;
  props.senses.visionRange = a.visionRange;
  props.senses.hearing = a.hearing;
  props.senses.hearingRange = a.hearingRange;
  props.capabilities.canSearch = a.canSearch;
  props.capabilities.canGuard = a.canGuard;
  props.objectives.priorityScale[static_cast<std::size_t>(
      ObjectiveType::kFollow)] = a.followScale;
  props.objectives.priorityScale[static_cast<std::size_t>(
      ObjectiveType::kInvestigate)] = a.investigateScale;
  props.objectives.priorityScale[static_cast<std::size_t>(
      ObjectiveType::kStay)] = a.stayScale;
  return props;
}

/// The full threat: vision + hearing, canSearch + canGuard, neutral scales.
ThreatAuthored fullAuthored() {
  ThreatAuthored a;
  a.vision = true;
  a.visionRange = 10.0f;
  a.hearing = true;
  a.hearingRange = 10.0f;
  a.canSearch = true;
  a.canGuard = true;
  return a;
}

// ---------------------------------------------------------------------------
// Holding / candidate queries
// ---------------------------------------------------------------------------

/// The held objective of \c type in \c owner's set, or \c nullptr.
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

/// The number of objectives \c owner holds (any type, any status).
std::size_t heldCount(const WorldState &world, AgentId owner) {
  const ObjectiveSet *set = world.objectives().findSet(world, owner);
  return set == nullptr ? 0u : set->heldCount();
}

/// One line per held objective: type, target shape, source, priority (the
/// determinism comparison's holdings dump).
std::vector<std::string> dumpHoldings(const WorldState &world,
                                      std::vector<AgentId> owners) {
  std::vector<std::string> lines;
  std::sort(owners.begin(), owners.end());
  for (const AgentId owner : owners) {
    const ObjectiveSet *set = world.objectives().findSet(world, owner);
    if (set == nullptr) {
      continue;
    }
    const auto emit = [&lines](const ObjectiveEntry &entry) {
      std::string target = "?";
      std::visit(
          [&target](const auto &t) {
            using T = std::decay_t<decltype(t)>;
            if constexpr (std::is_same_v<T, RoomTarget>) {
              target = "room(" + std::to_string(t.room.raw()) + ")";
            } else if constexpr (std::is_same_v<T, EntityTarget>) {
              target = "entity(" + std::to_string(t.entity.raw()) + ")";
            } else if constexpr (std::is_same_v<T, StayTarget>) {
              target = "stay";
            } else if constexpr (std::is_same_v<T, PointTarget>) {
              target = "point(" + std::to_string(t.point.x) + "," +
                       std::to_string(t.point.y) + ")";
            } else {
              target = "area";
            }
          },
          entry.instance.target);
      lines.push_back("hold(type=" +
                      std::to_string(static_cast<int>(entry.instance.definition
                                                           .type)) +
                      ",src=" +
                      std::to_string(static_cast<int>(entry.instance.source)) +
                      ",pri=" + std::to_string(entry.priority) + "," +
                      target + ")");
    };
    if (set->primary.has_value()) {
      emit(*set->primary);
    }
    for (const std::optional<ObjectiveEntry> &secondary : set->secondaries) {
      if (secondary.has_value()) {
        emit(*secondary);
      }
    }
  }
  return lines;
}

/// One line per pooled candidate of \c owner: rule, type, priority (the
/// determinism comparison's pool digest).
std::vector<std::string> dumpPool(const WorldState &world, AgentId owner) {
  std::vector<std::string> lines;
  const std::vector<ObjectiveCandidate> *candidates =
      findGeneratedCandidates(world, owner);
  if (candidates == nullptr) {
    return lines;
  }
  for (const ObjectiveCandidate &candidate : *candidates) {
    const int ruleId = static_cast<int>(candidate.rule);
    const int typeId = static_cast<int>(candidate.definition.type);
    lines.push_back("pool(rule=" + std::to_string(ruleId) + ",type=" +
                    std::to_string(typeId) + ",pri=" +
                    std::to_string(candidate.priority) + ")");
  }
  return lines;
}

/// The ordered (objective, owner) pairs of every ObjectiveStarted delivered
/// so far — the generation run's whole event footprint (D6).
std::vector<std::pair<std::uint64_t, std::uint64_t>> startedDigest(
    const EventRecorder &recorder) {
  std::vector<std::pair<std::uint64_t, std::uint64_t>> out;
  for (const ObjectiveStarted &event : recorder.ofType<ObjectiveStarted>()) {
    out.emplace_back(event.objective.raw(), event.owner.raw());
  }
  return out;
}

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// Three disjoint 10×10 rooms (no doors between them), one character
/// definition, the belief handler installed. The workhorse: rooms keep each
/// threat's knowledge to its own setup (vision and hearing never cross rooms
/// — SIM-013/SIM-040), and no systems are registered on the scheduler, so
/// every system is called manually (updatePerception, generateThreatObjectives
/// are free functions) and harness.step() advances time alone — which is what
/// makes the staleness and window cases precise.
struct ThreatObjectivesFixture {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10] — shares an edge with A; no door
  RoomId roomC; // [20,30]×[0,10]
  AgentDefinitionId guard;

  ThreatObjectivesFixture() : harness(kThreatObjectivesSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    roomC = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    world.environment().compile(world.blueprint());
    guard = addCharacterDefinition(world);
    // The belief installer, once per world, before the first resolve (the
    // installKnowledge contract).
    installKnowledge(world);
  }

  WorldState &world() { return harness.world(); }
  const WorldState &world() const { return harness.world(); }
  const EventRecorder &recorder() const { return harness.recorder(); }
  ObjectiveManager &manager() { return harness.world().objectives(); }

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

  AgentDefinitionId addThreatDef(const ThreatAuthored &authored,
                                 const std::string &name = "Threat") {
    return addThreatDefinition(world(), name, authoredProperties(authored));
  }

  /// Flush every queued event so `pending() == 0` is a clean baseline.
  void resolveAll() { world().events().resolve(world()); }

  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    resolveAll();
    harness.recorder().clear();
  }

  /// One perception pass + resolution: publishes this turn's observations and
  /// installs the beliefs (phase-4 + phase-5, hand-driven).
  void perceiveAndResolve() {
    updatePerception(world());
    resolveAll();
  }

  /// One threat-generation run + resolution: the events a run commits are
  /// delivered (the recorder reads delivered events only — the same rule the
  /// scheduler's phase 5 enforces in a real turn).
  void generateAndResolve() {
    generateThreatObjectives(world());
    resolveAll();
  }

  /// Advance simulation time by \c steps one-second steps with no systems
  /// registered — time moves, beliefs age, nothing else happens.
  void advanceSteps(int steps) {
    for (int i = 0; i < steps; ++i) {
      REQUIRE(harness.step() == Status::kOk);
    }
  }
};

// ---------------------------------------------------------------------------
// Scenario helpers (the fixture is non-movable, so scenarios run ON a
// fixture created in the test scope and return only queryable data)
// ---------------------------------------------------------------------------

/// The search scenario: a vision threat + a character in room A, perceived,
/// then the threat MOVED to room B — its belief still places the character in
/// room A (the last observation), so the threat now believes the character is
/// elsewhere (search's domain, D3.2). \c canSearch gates the search rule;
/// \c investigateScale scales the kInvestigate priority. Returns the threat.
ThreatId runSearchSetup(ThreatObjectivesFixture &fx, bool canSearch,
                        float investigateScale) {
  WorldState &world = fx.world();
  ThreatAuthored authored;
  authored.vision = true;
  authored.visionRange = 10.0f;
  authored.canSearch = canSearch;
  authored.investigateScale = investigateScale;
  const AgentDefinitionId def = fx.addThreatDef(authored, "Searcher");
  const ThreatId threat = fx.spawnThreatAt(def, fx.roomA, {4.0f, 5.0f});
  fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  fx.perceiveAndResolve();
  REQUIRE(setThreatLocation(world, threat, fx.roomB, {14.0f, 5.0f}) ==
          Status::kOk);
  fx.settle();
  fx.generateAndResolve();
  return threat;
}

/// The search scenario's holdings dump (type, source, priority, target).
std::vector<std::string> runSearchDump(ThreatObjectivesFixture &fx,
                                       bool canSearch,
                                       float investigateScale) {
  const ThreatId threat = runSearchSetup(fx, canSearch, investigateScale);
  return dumpHoldings(fx.world(), {AgentId(threat)});
}

/// The determinism scenario: a vision threat with a non-neutral follow scale
/// + a character in room A, perceived, generated. Returns the holdings, pool
/// and event digests.
std::tuple<std::vector<std::string>, std::vector<std::string>,
           std::vector<std::pair<std::uint64_t, std::uint64_t>>>
runDeterminismScenario(ThreatObjectivesFixture &fx) {
  WorldState &world = fx.world();
  ThreatAuthored authored;
  authored.vision = true;
  authored.visionRange = 10.0f;
  authored.followScale = 1.5f; // a non-neutral scale exercises the arithmetic
  const AgentDefinitionId def = fx.addThreatDef(authored, "Det");
  const ThreatId threat = fx.spawnThreatAt(def, fx.roomA, {4.0f, 5.0f});
  fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  fx.perceiveAndResolve();
  fx.settle();
  fx.generateAndResolve();
  return {dumpHoldings(world, {AgentId(threat)}),
          dumpPool(world, AgentId(threat)), startedDigest(fx.recorder())};
}

} // namespace

// ---------------------------------------------------------------------------
// §5.1: a freshly spawned threat generates nothing (the knowledge-driven
// rules have no input); the character chain is the suite-level regression
// gate (test_objective_generation.cpp stays green)
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: a freshly spawned threat generates nothing",
          "[threat-objectives]") {
  ThreatObjectivesFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // The blank threat: no senses, no capabilities. With no knowledge and no
  // gates, no rule fires — the spawn-empty pin. (A canGuard threat would
  // guard an empty set; this is the no-content baseline.)
  const AgentDefinitionId blankDef = fx.addThreatDef(ThreatAuthored{}, "Blank");
  const ThreatId blank = fx.spawnThreatAt(blankDef, fx.roomA, {4.0f, 5.0f});
  fx.settle(); // flush the spawn's EntityCreated
  fx.generateAndResolve();

  REQUIRE(heldCount(world, blank) == 0u);
  REQUIRE(findGeneratedCandidates(world, blank) == nullptr);
  REQUIRE(startedDigest(fx.recorder()).empty());

  // The full threat with no knowledge: the knowledge-driven rules (pursue,
  // investigate, search) have no input and produce nothing. Guard is the one
  // rule that fires without knowledge — pinned separately in §5.6.
  const AgentDefinitionId fullDef = fx.addThreatDef(fullAuthored(), "Full");
  const ThreatId full = fx.spawnThreatAt(fullDef, fx.roomB, {14.0f, 5.0f});
  fx.settle();
  fx.generateAndResolve();
  // The full threat's only candidate is the guard (kStay) — no knowledge,
  // nothing fresher wants it.
  REQUIRE(heldCount(world, full) == 1u);
  REQUIRE(findHeld(world, full, ObjectiveType::kStay) != nullptr);
}

// ---------------------------------------------------------------------------
// §5.2: pursue commits through the shared lifecycle; belief-vs-truth
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: pursue commits through the shared lifecycle",
          "[threat-objectives]") {
  ThreatObjectivesFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // A vision threat and a character, both in room A (the threat observes the
  // character: fresh same-room belief).
  ThreatAuthored visionSeeker;
  visionSeeker.vision = true;
  visionSeeker.visionRange = 10.0f;
  const AgentDefinitionId seekerDef = fx.addThreatDef(visionSeeker, "Seeker");
  const ThreatId seeker = fx.spawnThreatAt(seekerDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  fx.perceiveAndResolve();
  fx.settle();

  // The belief exists: the threat knows the character is in its room.
  REQUIRE(findKnownEntity(world, seeker, guard) != nullptr);

  fx.generateAndResolve();

  // One kFollow committed through the shared manager: source kInternal, the
  // row's (scale-neutral) priority, targeting the character.
  const ObjectiveEntry *follow =
      findHeld(world, seeker, ObjectiveType::kFollow);
  REQUIRE(follow != nullptr);
  REQUIRE(follow->instance.source == ObjectiveSource::kInternal);
  REQUIRE(follow->instance.owner == AgentId(seeker));
  REQUIRE(follow->priority ==
          generationRuleFor(GenerationRuleId::kPursueTarget).priority);
  REQUIRE(std::get<EntityTarget>(follow->instance.target).entity ==
          EntityId(guard));

  // The event footprint: exactly one ObjectiveStarted, owned by the threat
  // (D6 — generation publishes nothing of its own).
  const auto started = fx.recorder().ofType<ObjectiveStarted>();
  REQUIRE(started.size() == 1u);
  REQUIRE(started[0].owner == AgentId(seeker));

  // Belief-vs-truth: the character moves to room B. The held objective is
  // untouched (dedup suppresses a second), and no new candidate appears from
  // the moved position — generation reads belief, never truth.
  REQUIRE(setLocation(world, guard, fx.roomB, {15.0f, 5.0f}) == Status::kOk);
  fx.settle();
  fx.generateAndResolve();
  REQUIRE(heldCount(world, seeker) == 1u);
  REQUIRE(findHeld(world, seeker, ObjectiveType::kFollow) == follow);
  REQUIRE(startedDigest(fx.recorder()).empty()); // no new commit

  // And the authoritative position never entered a candidate: the held
  // target is still the character entity, and the threat's belief still
  // places the character in room A (the last observation), not room B.
  const KnownEntity *belief = findKnownEntity(world, seeker, guard);
  REQUIRE(belief != nullptr);
  REQUIRE(belief->lastKnownRoom == fx.roomA);
  const AgentState *truth = findAgent(world, guard);
  REQUIRE(truth != nullptr);
  REQUIRE(truth->room == fx.roomB);
}

// ---------------------------------------------------------------------------
// §5.3: pursue target liveness — dead characters and other threats generate
// nothing (the findCharacter gate, both directions)
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: pursue target liveness",
          "[threat-objectives]") {
  // Direction 1: a belief about another THREAT generates no pursue (the
  // findCharacter gate — threats observe each other, SIM-040 D11, but a
  // threat is not a pursuit target).
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatAuthored visionSeeker;
    visionSeeker.vision = true;
    visionSeeker.visionRange = 10.0f;
    const AgentDefinitionId seekerDef = fx.addThreatDef(visionSeeker, "Seeker");
    const ThreatId seeker = fx.spawnThreatAt(seekerDef, fx.roomA, {4.0f, 5.0f});
    // A second threat in the same room — observable, but not a character.
    const AgentDefinitionId otherDef = fx.addThreatDef(visionSeeker, "Other");
    const ThreatId other = fx.spawnThreatAt(otherDef, fx.roomA, {6.0f, 5.0f});
    fx.perceiveAndResolve();
    fx.settle();

    // The seeker observed the other threat (a belief exists), but pursue's
    // findCharacter gate rejects it.
    REQUIRE(findKnownEntity(world, seeker, other) != nullptr);
    fx.generateAndResolve();
    REQUIRE(findHeld(world, seeker, ObjectiveType::kFollow) == nullptr);
    REQUIRE(heldCount(world, seeker) == 0u);
  }

  // Direction 2: a destroyed character leaves no belief and generates no
  // pursue (the EntityDestroyed handler drops the belief; findCharacter would
  // reject it in any case).
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatAuthored visionSeeker;
    visionSeeker.vision = true;
    visionSeeker.visionRange = 10.0f;
    const AgentDefinitionId seekerDef = fx.addThreatDef(visionSeeker, "Seeker");
    const ThreatId seeker = fx.spawnThreatAt(seekerDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    fx.perceiveAndResolve();
    REQUIRE(findKnownEntity(world, seeker, guard) != nullptr);

    // Destroy the character: the belief is dropped, the entity is gone.
    REQUIRE(world.entities().destroy(EntityId(guard)) == Status::kOk);
    fx.resolveAll();
    REQUIRE(findKnownEntity(world, seeker, guard) == nullptr);
    fx.settle();

    fx.generateAndResolve();
    REQUIRE(findHeld(world, seeker, ObjectiveType::kFollow) == nullptr);
    REQUIRE(heldCount(world, seeker) == 0u);
  }
}

// ---------------------------------------------------------------------------
// §5.4: investigate disturbance — the heard point, the window boundaries,
// the delivery-order tail
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: investigate disturbance",
          "[threat-objectives]") {
  ThreatObjectivesFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // A hearing-only threat (no vision, no caps): it hears the character but
  // does not see it, and no other rule can fire. The investigate rule reads
  // the hearing log, so the heard position is the candidate's target.
  ThreatAuthored earOnly;
  earOnly.hearing = true;
  earOnly.hearingRange = 10.0f;
  const AgentDefinitionId earDef = fx.addThreatDef(earOnly, "Ear");
  const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  // SIM-048: hearing is noise arrival — the still character is silent on
  // its own, so the test drives the write site directly: the character's
  // footstep at its position (2 m ≤ 6 × 1.0). The mechanism the rule
  // consumes (the hearing log) is unchanged.
  emitSound(world, SoundSpec{SoundCategory::kFootstep, guard, fx.roomA,
                             Vec2{6.0f, 5.0f}, 6.0f});
  fx.resolveAll();

  // The hearing is recorded.
  REQUIRE(recentHearings(world, ear, world.now()).size() == 1u);

  fx.generateAndResolve();
  const ObjectiveEntry *investigate =
      findHeld(world, ear, ObjectiveType::kInvestigate);
  REQUIRE(investigate != nullptr);
  REQUIRE(investigate->instance.source == ObjectiveSource::kInternal);
  // The target is the heard position (the character's position at the
  // hearing), not an entity.
  REQUIRE(std::get<PointTarget>(investigate->instance.target).point.x == 6.0f);
  REQUIRE(std::get<PointTarget>(investigate->instance.target).point.y == 5.0f);

  // Two hearings: the held kInvestigate is untouched. Move the character
  // and emit its second footstep — the type is already held, so dedup
  // suppresses the second candidate before the rule's tail selection is
  // consulted (that pin lives in the next case).
  REQUIRE(setLocation(world, guard, fx.roomA, {7.0f, 6.0f}) == Status::kOk);
  fx.settle();
  emitSound(world, SoundSpec{SoundCategory::kFootstep, guard, fx.roomA,
                             Vec2{7.0f, 6.0f}, 6.0f});
  fx.resolveAll();
  REQUIRE(recentHearings(world, ear, world.now()).size() == 2u);
  // The held kInvestigate is untouched (dedup: the type is already held).
  fx.generateAndResolve();
  investigate = findHeld(world, ear, ObjectiveType::kInvestigate);
  REQUIRE(investigate != nullptr);
  REQUIRE(std::get<PointTarget>(investigate->instance.target).point.x == 6.0f);
}

TEST_CASE("Threat objectives: investigate takes the delivery-order tail",
          "[threat-objectives]") {
  // §5.4's "two hearings → the delivery-order tail wins" pin, isolated from
  // the dedup case above: the threat hears the character twice BEFORE any
  // generation, so its objective set is empty when the rule runs. The
  // committed kInvestigate must target the SECOND (tail) hearing's position,
  // proving the rule reads hearings.back() — a front() regression would
  // target the first hearing instead and this case would fail.
  ThreatObjectivesFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  ThreatAuthored earOnly;
  earOnly.hearing = true;
  earOnly.hearingRange = 10.0f;
  const AgentDefinitionId earDef = fx.addThreatDef(earOnly, "Ear");
  const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId character = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  // Hearing #1 at {6, 5} (SIM-048: driven at the write site — the still
  // character emits nothing on its own): the footstep at its position.
  emitSound(world, SoundSpec{SoundCategory::kFootstep, character, fx.roomA,
                             Vec2{6.0f, 5.0f}, 6.0f});
  fx.resolveAll();
  fx.settle();

  // Move the character and emit hearing #2 at {7, 6}: the log now
  // carries both, in delivery order.
  REQUIRE(setLocation(world, character, fx.roomA, {7.0f, 6.0f}) ==
          Status::kOk);
  fx.settle();
  emitSound(world, SoundSpec{SoundCategory::kFootstep, character, fx.roomA,
                             Vec2{7.0f, 6.0f}, 6.0f});
  fx.resolveAll();
  REQUIRE(recentHearings(world, ear, world.now()).size() == 2u);

  // Empty set, two hearings: the rule fires once, at the delivery-order
  // tail — {7, 6}, the second hearing — not the first ({6, 5}).
  fx.generateAndResolve();
  const ObjectiveEntry *investigate =
      findHeld(world, ear, ObjectiveType::kInvestigate);
  REQUIRE(investigate != nullptr);
  REQUIRE(investigate->instance.source == ObjectiveSource::kInternal);
  REQUIRE(std::get<PointTarget>(investigate->instance.target).point.x == 7.0f);
  REQUIRE(std::get<PointTarget>(investigate->instance.target).point.y == 6.0f);
}

TEST_CASE("Threat objectives: investigate window boundaries",
          "[threat-objectives]") {
  // An equal-age hearing is still recent (the inclusiveness the proposal
  // pins); one second past, the rule generates nothing.
  ThreatObjectivesFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  ThreatAuthored earOnly;
  earOnly.hearing = true;
  earOnly.hearingRange = 10.0f;
  const AgentDefinitionId earDef = fx.addThreatDef(earOnly, "Ear");
  const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  // SIM-048: driven at the write site (the still character emits nothing
  // on its own): the footstep at the character's position (2 m ≤ 6 ×
  // 1.0).
  emitSound(world, SoundSpec{SoundCategory::kFootstep, guard, fx.roomA,
                             Vec2{6.0f, 5.0f}, 6.0f});
  fx.resolveAll();
  fx.settle();

  // The hearing installed a belief about the character (the sound source).
  REQUIRE(findKnownEntity(world, ear, guard) != nullptr);

  const SimTimePoint stamp = world.now();
  REQUIRE(recentHearings(world, ear, stamp).size() == 1u);

  // Age exactly the window: still recent (the complement of factIsStale's
  // strictly-past rule). The investigate rule's input query still returns
  // the hearing at equal age.
  REQUIRE(world.advance(SimDuration{kKnowledgeStaleDuration}) == Status::kOk);
  REQUIRE(recentHearings(world, ear, world.now()).size() == 1u);

  // One second past the window: gone. The rule generates nothing (the
  // hearing-only threat has no other input).
  REQUIRE(world.advance(SimDuration{1}) == Status::kOk);
  REQUIRE(recentHearings(world, ear, world.now()).empty());
  fx.generateAndResolve();
  REQUIRE(heldCount(world, ear) == 0u);
  REQUIRE(findGeneratedCandidates(world, ear) == nullptr);
}

// ---------------------------------------------------------------------------
// §5.5: the search gate — canSearch on fires, off degrades silently
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: the search gate", "[threat-objectives]") {
  // canSearch on: kInvestigate at the last-known position.
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const ThreatId threat = runSearchSetup(fx, true, 1.0f);
    WorldState &world = fx.world();
    const ObjectiveEntry *investigate =
        findHeld(world, threat, ObjectiveType::kInvestigate);
    REQUIRE(investigate != nullptr);
    REQUIRE(std::get<PointTarget>(investigate->instance.target).point.x ==
            6.0f);
    REQUIRE(std::get<PointTarget>(investigate->instance.target).point.y ==
            5.0f);
    // Pursue does NOT fire: the belief places the character elsewhere.
    REQUIRE(findHeld(world, threat, ObjectiveType::kFollow) == nullptr);
  }

  // canSearch off: the same knowledge generates nothing (the capability
  // degrades silently — "permissions, never obligations").
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const ThreatId threat = runSearchSetup(fx, false, 1.0f);
    WorldState &world = fx.world();
    REQUIRE(heldCount(world, threat) == 0u);
    REQUIRE(findGeneratedCandidates(world, threat) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// §5.6: the guard gate and negative trigger
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: the guard gate and negative trigger",
          "[threat-objectives]") {
  // canGuard + no fresh character belief → kStay (the threat guards an
  // empty set).
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatAuthored guarder;
    guarder.vision = true;
    guarder.visionRange = 10.0f;
    guarder.canGuard = true;
    const AgentDefinitionId def = fx.addThreatDef(guarder, "Guarder");
    const ThreatId threat = fx.spawnThreatAt(def, fx.roomA, {4.0f, 5.0f});
    fx.settle();
    fx.generateAndResolve();

    const ObjectiveEntry *stay = findHeld(world, threat, ObjectiveType::kStay);
    REQUIRE(stay != nullptr);
    REQUIRE(stay->instance.source == ObjectiveSource::kInternal);
  }

  // canGuard + a fresh character belief → no guard (something fresher wants
  // the threat; pursue fires instead).
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatAuthored guarder;
    guarder.vision = true;
    guarder.visionRange = 10.0f;
    guarder.canGuard = true;
    const AgentDefinitionId def = fx.addThreatDef(guarder, "Guarder");
    const ThreatId threat = fx.spawnThreatAt(def, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve();

    // The fresh character belief exists — it is what suppresses guarding.
    REQUIRE(findKnownEntity(world, threat, guard) != nullptr);
    REQUIRE(findHeld(world, threat, ObjectiveType::kStay) == nullptr);
    REQUIRE(findHeld(world, threat, ObjectiveType::kFollow) != nullptr);
  }

  // canGuard off + no belief → nothing (the gate degrades silently).
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatAuthored plain;
    plain.vision = true;
    plain.visionRange = 10.0f;
    const AgentDefinitionId def = fx.addThreatDef(plain, "Plain");
    const ThreatId threat = fx.spawnThreatAt(def, fx.roomA, {4.0f, 5.0f});
    fx.settle();
    fx.generateAndResolve();

    REQUIRE(heldCount(world, threat) == 0u);
  }

  // A belief about another THREAT does not suppress guarding (the negative
  // trigger counts only character beliefs).
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatAuthored guarder;
    guarder.vision = true;
    guarder.visionRange = 10.0f;
    guarder.canGuard = true;
    const AgentDefinitionId def = fx.addThreatDef(guarder, "Guarder");
    const ThreatId threat = fx.spawnThreatAt(def, fx.roomA, {4.0f, 5.0f});
    const AgentDefinitionId otherDef = fx.addThreatDef(guarder, "Other");
    const ThreatId other = fx.spawnThreatAt(otherDef, fx.roomA, {6.0f, 5.0f});
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve();

    // The threat observed the other threat (a belief), but it is not a
    // character — guarding stands.
    REQUIRE(findKnownEntity(world, threat, other) != nullptr);
    REQUIRE(findHeld(world, threat, ObjectiveType::kStay) != nullptr);
  }
}

// ---------------------------------------------------------------------------
// §5.7: AC4 — two definitions over identical knowledge diverge; the same
// definition over identical worlds is identical (the control)
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: definitions diverge over identical knowledge",
          "[threat-objectives]") {
  // Two configuration axes over the SAME other-room knowledge (the search
  // scenario): the capability gate (canSearch) and the preference scale
  // (investigateScale). Each sub-case runs on a fresh, identically-seeded
  // fixture, so the worlds are identical and only the authored content
  // differs.
  std::vector<std::string> canSearchOn;
  std::vector<std::string> scaleHigh;
  std::vector<std::string> scaleLow;
  std::vector<std::string> canSearchOff;
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    canSearchOn = runSearchDump(fx, true, 1.0f); // the reference set
  }
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    scaleHigh = runSearchDump(fx, true, 2.0f); // scale divergence
  }
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    scaleLow = runSearchDump(fx, true, 0.5f); // scale divergence
  }
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    canSearchOff = runSearchDump(fx, false, 1.0f); // capability divergence
  }

  // The reference set is non-empty (the search fired).
  REQUIRE_FALSE(canSearchOn.empty());
  // Scale divergence: the same rule, different committed priorities.
  REQUIRE_FALSE(canSearchOn == scaleHigh);
  REQUIRE_FALSE(scaleHigh == scaleLow);
  // Capability divergence: canSearch off generates nothing.
  REQUIRE(canSearchOff.empty());
  REQUIRE_FALSE(canSearchOn == canSearchOff);

  // The control: the SAME definition over identical worlds produces the
  // identical set.
  std::vector<std::string> controlA;
  std::vector<std::string> controlB;
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    controlA = runSearchDump(fx, true, 1.0f);
  }
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    controlB = runSearchDump(fx, true, 1.0f);
  }
  REQUIRE(controlA == controlB);
  REQUIRE(controlA == canSearchOn);
}

// ---------------------------------------------------------------------------
// §5.8: AC3 — the no-leak battery
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: the no-leak battery", "[threat-objectives]") {
  ThreatObjectivesFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  ThreatAuthored visionSeeker;
  visionSeeker.vision = true;
  visionSeeker.visionRange = 10.0f;
  const AgentDefinitionId seekerDef = fx.addThreatDef(visionSeeker, "Seeker");
  const ThreatId seeker = fx.spawnThreatAt(seekerDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});

  // (a) An unobserved entity generates nothing: a second character in room C
  //     (never observed by the seeker) produces no candidate for the seeker.
  const CharacterId distant = fx.spawnGuardAt(fx.roomC, {24.0f, 5.0f});
  fx.perceiveAndResolve();
  fx.settle();
  fx.generateAndResolve();
  REQUIRE(findKnownEntity(world, seeker, distant) == nullptr);
  // The seeker's only candidate targets the observed guard, never the
  // unobserved distant character.
  const ObjectiveEntry *follow =
      findHeld(world, seeker, ObjectiveType::kFollow);
  REQUIRE(follow != nullptr);
  REQUIRE(std::get<EntityTarget>(follow->instance.target).entity ==
          EntityId(guard));

  // (b) A character's post-loss movement never appears in any candidate or
  //     held target, bit-identically.
  REQUIRE(setLocation(world, guard, fx.roomB, {15.0f, 5.0f}) == Status::kOk);
  fx.settle();
  const std::vector<std::string> before =
      dumpHoldings(world, {AgentId(seeker)});
  fx.generateAndResolve();
  const std::vector<std::string> after =
      dumpHoldings(world, {AgentId(seeker)});
  REQUIRE(after == before); // byte-identical: the moved truth leaked nowhere
  // And the authoritative position is untouched by the candidate.
  const AgentState *truth = findAgent(world, guard);
  REQUIRE(truth != nullptr);
  REQUIRE(truth->position.x == 15.0f);
  const KnownEntity *belief = findKnownEntity(world, seeker, guard);
  REQUIRE(belief != nullptr);
  REQUIRE_FALSE(belief->lastKnownPosition.x == truth->position.x);

  // (c) One threat's beliefs never feed another's: two threats in separate
  //     rooms, each observes its own character; neither sees the other's.
  //     (Room C — room B now holds the character moved in (b), and the
  //     point is isolation, so the second pair gets its own empty room.)
  {
    const ThreatId seekerB =
        fx.spawnThreatAt(seekerDef, fx.roomC, {24.0f, 5.0f});
    const CharacterId guardB = fx.spawnGuardAt(fx.roomC, {26.0f, 5.0f});
    fx.settle();
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve();
    // seekerB knows guardB, and neither threat knows the other's character.
    REQUIRE(findKnownEntity(world, seekerB, guardB) != nullptr);
    REQUIRE(findKnownEntity(world, seekerB, guard) == nullptr);
    REQUIRE(findKnownEntity(world, seeker, guardB) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// §5.9: dedup and the pool — a held type suppresses; a full set pools
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: dedup and the pool", "[threat-objectives]") {
  ThreatObjectivesFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  ThreatAuthored visionSeeker;
  visionSeeker.vision = true;
  visionSeeker.visionRange = 10.0f;
  const AgentDefinitionId seekerDef = fx.addThreatDef(visionSeeker, "Seeker");
  const ThreatId seeker = fx.spawnThreatAt(seekerDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  fx.perceiveAndResolve();
  fx.settle();

  // A held type suppresses its candidate (any slot, any status). Commit a
  // kFollow by hand, then generate: the pursue candidate is suppressed.
  ObjectiveId manual;
  REQUIRE(fx.manager().insertObjective(
              world, seeker,
              ObjectiveDefinition{ObjectiveType::kFollow, 0.0f, 0.0f,
                                  ObjectivePersistence::kPersistent},
              EntityTarget{EntityId(guard)}, ObjectiveSource::kPlayer, 0.9f,
              manual) == ObjectiveInsertResult::kInserted);
  fx.settle();
  fx.generateAndResolve();
  // Still exactly one holding (the manual kFollow); generation added none.
  REQUIRE(heldCount(world, seeker) == 1u);
  REQUIRE(startedDigest(fx.recorder()).empty());

  // A full set (3 held) pools the next candidate — queryable under the
  // threat owner via the re-typed findGeneratedCandidates.
  {
    ThreatObjectivesFixture fx2;
    SIM_HARNESS_CONTEXT(fx2.harness);
    WorldState &world2 = fx2.world();
    // The definition lives in each world's catalog — re-add it to fx2's.
    const AgentDefinitionId seekerDef2 =
        fx2.addThreatDef(visionSeeker, "Seeker");
    const ThreatId t = fx2.spawnThreatAt(seekerDef2, fx2.roomA, {4.0f, 5.0f});
    // The character the threat observes (the pursue candidate's target); its
    // id is not queried here, only its existence drives the belief.
    fx2.spawnGuardAt(fx2.roomA, {6.0f, 5.0f});
    fx2.perceiveAndResolve();
    // Fill the set with three player objectives of OTHER types (kStay,
    // kMoveToLocation, kAvoidArea are not produced by pursue), leaving the
    // kFollow slot for generation to pool.
    const ObjectiveDefinition stay{ObjectiveType::kStay, 0.0f, 0.0f,
                                   ObjectivePersistence::kPersistent};
    const ObjectiveDefinition moveTo{ObjectiveType::kMoveToLocation, 0.0f, 0.0f,
                                     ObjectivePersistence::kPersistent};
    const ObjectiveDefinition avoid{ObjectiveType::kAvoidArea, 0.0f, 0.0f,
                                    ObjectivePersistence::kPersistent};
    ObjectiveId id;
    REQUIRE(fx2.manager().insertObjective(
                world2, t, stay, StayTarget{}, ObjectiveSource::kPlayer, 0.1f,
                id) == ObjectiveInsertResult::kInserted);
    REQUIRE(fx2.manager().insertObjective(
                world2, t, moveTo, RoomTarget{fx2.roomB},
                ObjectiveSource::kPlayer, 0.2f, id) ==
            ObjectiveInsertResult::kInserted);
    REQUIRE(fx2.manager().insertObjective(
                world2, t, avoid, AreaTarget{{5.0f, 5.0f}, 2.0f},
                ObjectiveSource::kPlayer, 0.3f, id) ==
            ObjectiveInsertResult::kInserted);
    fx2.settle();
    fx2.generateAndResolve();
    // The set is full: the pursue candidate could not commit, so it pooled.
    REQUIRE(heldCount(world2, t) == 3u);
    const std::vector<ObjectiveCandidate> *pooled =
        findGeneratedCandidates(world2, t);
    REQUIRE(pooled != nullptr);
    REQUIRE(pooled->size() == 1u);
    REQUIRE((*pooled)[0].rule == GenerationRuleId::kPursueTarget);
    REQUIRE((*pooled)[0].definition.type == ObjectiveType::kFollow);

    // Dead-owner invisibility: destroy the threat, the pool entry is hidden
    // immediately (findGeneratedCandidates' liveness filter).
    REQUIRE(world2.entities().destroy(EntityId(t)) == Status::kOk);
    fx2.resolveAll();
    REQUIRE(findGeneratedCandidates(world2, t) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// §5.10: preferences arithmetic — the scale multiplies, non-finite fails
// closed to neutral
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: preferences arithmetic",
          "[threat-objectives]") {
  // A scale ≠ 1.0 multiplies the row priority (exact product).
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatAuthored authored;
    authored.vision = true;
    authored.visionRange = 10.0f;
    authored.followScale = 2.0f;
    const AgentDefinitionId def = fx.addThreatDef(authored, "Scaled");
    const ThreatId threat = fx.spawnThreatAt(def, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve();

    const ObjectiveEntry *follow =
        findHeld(world, threat, ObjectiveType::kFollow);
    REQUIRE(follow != nullptr);
    const float expected =
        generationRuleFor(GenerationRuleId::kPursueTarget).priority * 2.0f;
    REQUIRE(follow->priority == expected);
    REQUIRE(std::isfinite(follow->priority));
    // The candidate targets the observed character.
    REQUIRE(std::get<EntityTarget>(follow->instance.target).entity ==
            EntityId(guard));
  }

  // A non-finite scale fails closed to the neutral product (the committed
  // priority stays finite — the manager's guard never fires from authored
  // paths).
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    WorldState &world = fx.world();

    ThreatAuthored authored;
    authored.vision = true;
    authored.visionRange = 10.0f;
    authored.followScale = std::numeric_limits<float>::quiet_NaN();
    const AgentDefinitionId def = fx.addThreatDef(authored, "NaN");
    const ThreatId threat = fx.spawnThreatAt(def, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    fx.perceiveAndResolve();
    fx.settle();
    fx.generateAndResolve();

    const ObjectiveEntry *follow =
        findHeld(world, threat, ObjectiveType::kFollow);
    REQUIRE(follow != nullptr);
    // The neutral product: the row's priority unscaled.
    REQUIRE(follow->priority ==
            generationRuleFor(GenerationRuleId::kPursueTarget).priority);
    REQUIRE(std::isfinite(follow->priority));
    // The candidate targets the observed character.
    REQUIRE(std::get<EntityTarget>(follow->instance.target).entity ==
            EntityId(guard));
  }
}

// ---------------------------------------------------------------------------
// §5.11: destroy integrity — holdings and pool entries of a destroyed threat
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: destroy integrity", "[threat-objectives]") {
  ThreatObjectivesFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  ThreatAuthored visionSeeker;
  visionSeeker.vision = true;
  visionSeeker.visionRange = 10.0f;
  const AgentDefinitionId seekerDef = fx.addThreatDef(visionSeeker, "Seeker");
  const ThreatId seeker = fx.spawnThreatAt(seekerDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
  fx.perceiveAndResolve();
  fx.settle();
  fx.generateAndResolve();
  REQUIRE(heldCount(world, seeker) == 1u);
  // The threat's objective targets the observed character (the belief that
  // drove it), not the authoritative position.
  REQUIRE(findKnownEntity(world, seeker, guard) != nullptr);

  // A second character's holdings are untouched by the threat's destruction.
  const CharacterId other = fx.spawnGuardAt(fx.roomB, {14.0f, 5.0f});
  ObjectiveId otherId;
  REQUIRE(fx.manager().insertObjective(
              world, other,
              ObjectiveDefinition{ObjectiveType::kStay, 0.0f, 0.0f,
                                  ObjectivePersistence::kPersistent},
              StayTarget{}, ObjectiveSource::kPlayer, 0.5f, otherId) ==
          ObjectiveInsertResult::kInserted);

  // Destroy the threat: its set is invisible (findSet null via the widened
  // dead filter), no crash, no dangling.
  REQUIRE(world.entities().destroy(EntityId(seeker)) == Status::kOk);
  fx.resolveAll();
  REQUIRE(fx.manager().findSet(world, AgentId(seeker)) == nullptr);
  REQUIRE(findGeneratedCandidates(world, seeker) == nullptr);

  // The character's holdings are untouched.
  REQUIRE(fx.manager().findSet(world, AgentId(other)) != nullptr);
  REQUIRE(heldCount(world, other) == 1u);
}

// ---------------------------------------------------------------------------
// §5.12: determinism — two identical worlds + the same step sequence produce
// bit-identical holdings, pool contents and event digest
// ---------------------------------------------------------------------------

TEST_CASE("Threat objectives: determinism", "[threat-objectives]") {
  // The same setup run in two independently-seeded fixtures must produce
  // bit-identical state. The harness seed makes each fixture's world
  // identical, so the dumps must match exactly.
  std::vector<std::string> h1, p1;
  std::vector<std::pair<std::uint64_t, std::uint64_t>> e1;
  std::vector<std::string> h2, p2;
  std::vector<std::pair<std::uint64_t, std::uint64_t>> e2;
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    std::tie(h1, p1, e1) = runDeterminismScenario(fx);
  }
  {
    ThreatObjectivesFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    std::tie(h2, p2, e2) = runDeterminismScenario(fx);
  }
  REQUIRE(h1 == h2);
  REQUIRE(p1 == p2);
  REQUIRE(e1 == e2);
  // And the run actually produced something (the dumps are not both empty).
  REQUIRE_FALSE(h1.empty());
}