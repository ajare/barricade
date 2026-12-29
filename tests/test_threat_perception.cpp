// SIM-040: Threat perception tests.
//
// Covers the ticket's acceptance criteria and the §5 verification plan of
// docs/proposals/sim-040-threat-perception.md: threats detect characters
// according to their capabilities (authored vision ranges, hearing radius
// with no sightline); detection is not omniscient (no-sense threats detect
// nothing; rooms and ranges gate); different threat types can have
// different sensory capabilities (one setup, distinct streams);
// observations are available to threat knowledge systems (the shipped
// belief channel fills the threat's KnowledgeBase). Also pins the design
// decisions D1-D11: the range lookup's fail-closed table, the parameterised
// range calculation (the SIM-036 delegation is bit-identical), the spawn
// mapping's fail-closed boundary, the ThreatDetected recognition emission
// (the event's first emitter — cadence, ordering, kind gate), stamping,
// first-kind-wins, detection-vs-selection separation and determinism.
// See docs/systems/perception.md and docs/systems/threats.md.

#include "barricade/world/perception.hpp"

#include "barricade/world/threat.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/geometry.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <entt/entity/registry.hpp>

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the threat-perception suites (explicit named seeds, per
/// the harness convention).
constexpr std::uint64_t kThreatPerceptionSeed = 0x7E4D9A21ULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_perception.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

/// CCW U-shaped room (the concave-visibility fixture, SIM-013 D1): a 12×12
/// square with a 6×8 notch cut from the top centre. A sightline between the
/// arms at y = 8 crosses the notch walls (x = 3 and x = 9) and is blocked —
/// while hearing, which needs no sightline (SIM-040 D2), admits the pair.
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

/// Bit-identical float comparison (the test_attribute_modifiers.cpp
/// helper, duplicated per file — the house pattern).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// The entity's entt handle or test failure (the documented seam).
entt::entity enttHandle(EntityId id) {
  entt::entity handle{};
  REQUIRE(EntityRegistry::tokenToEntt(id, handle));
  return handle;
}

/// One line per recorded event, for order assertions and run comparison.
/// ThreatDetected gets its own line (the recognition channel); the rest
/// follow the test_perception.cpp describe()'s shape.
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
                 std::to_string(o.position.x) + "," +
                 std::to_string(o.position.y) + "," +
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

/// True iff the event is one the perception stream may carry (the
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

/// The ObservationMade entries among the recorder's, in delivery order.
std::vector<EventRecorder::Entry> observations(const SimHarness &harness) {
  std::vector<EventRecorder::Entry> out;
  for (const auto &entry : harness.recorder().entries()) {
    if (std::holds_alternative<ObservationMade>(entry.event)) {
      out.push_back(entry);
    }
  }
  return out;
}

/// The ThreatDetected entries among the recorder's, in delivery order.
std::vector<EventRecorder::Entry> threatDetections(
    const SimHarness &harness) {
  std::vector<EventRecorder::Entry> out;
  for (const auto &entry : harness.recorder().entries()) {
    if (std::holds_alternative<ThreatDetected>(entry.event)) {
      out.push_back(entry);
    }
  }
  return out;
}

/// The Observation payload of a recorded ObservationMade entry.
const Observation &obsAt(const EventRecorder::Entry &entry) {
  return std::get<ObservationMade>(entry.event).observation;
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// Two 10×10 rooms sharing an edge (no door), one character definition,
/// perception registered. The workhorse for the system-level batteries.
struct ThreatPerceptionFixture {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10] — adjacent; no door, no passage
  AgentDefinitionId guard;

  ThreatPerceptionFixture() : harness(kThreatPerceptionSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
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

// ---------------------------------------------------------------------------
// D3 — Senses::rangeFor: the fail-closed range lookup (pure)
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: Senses::rangeFor is the fail-closed range "
          "lookup",
          "[threat-perception]") {
  // Absent entries take the per-kind default: kSameRoom keeps the M1
  // constant bit-for-bit (characters attach no range entries — D1/D3);
  // every other kind answers 0 (a default-wide ear would not be
  // fail-closed).
  const Senses empty;
  REQUIRE(bitsEqual(empty.rangeFor(ObservationKind::kSameRoom),
                   kPerceptionRange));
  REQUIRE(bitsEqual(empty.rangeFor(ObservationKind::kHearing), 0.0f));
  REQUIRE(bitsEqual(empty.rangeFor(ObservationKind::kCount), 0.0f));

  // Present and finite: the authored value, used as-is.
  Senses authored;
  authored.ranges[ObservationKind::kSameRoom] = 12.0f;
  authored.ranges[ObservationKind::kHearing] = 6.0f;
  REQUIRE(bitsEqual(authored.rangeFor(ObservationKind::kSameRoom), 12.0f));
  REQUIRE(bitsEqual(authored.rangeFor(ObservationKind::kHearing), 6.0f));
  // A finite value outside the authored sanity range (negative) is still
  // the value — the gate detects nothing with it (separation > negative is
  // always true); rejecting negatives is the spawn mapping's job (D6).
  Senses negative;
  negative.ranges[ObservationKind::kHearing] = -5.0f;
  REQUIRE(bitsEqual(negative.rangeFor(ObservationKind::kHearing), -5.0f));

  // Present and NON-FINITE: 0 — the NaN hole closed at the lookup. The
  // range gate is separation > effectiveRange → skip; a non-finite bound
  // makes every comparison false and fails the gate OPEN. Garbage senses
  // must detect nothing (D3).
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  for (const float garbage : {nan, inf, -inf}) {
    CAPTURE(garbage);
    Senses poisoned;
    poisoned.ranges[ObservationKind::kSameRoom] = garbage;
    poisoned.ranges[ObservationKind::kHearing] = garbage;
    REQUIRE(bitsEqual(poisoned.rangeFor(ObservationKind::kSameRoom), 0.0f));
    REQUIRE(bitsEqual(poisoned.rangeFor(ObservationKind::kHearing), 0.0f));
  }
}

// ---------------------------------------------------------------------------
// D4 — effectiveRangeFrom: the one calculation, parameterised base (pure)
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: effectiveRangeFrom parameterises the one "
          "range calculation — the SIM-036 delegation is bit-identical",
          "[threat-perception]") {
  // The neutral anchor is a theorem at any base: neutral/neutral returns
  // the base exactly (both terms × 1.0f).
  REQUIRE(bitsEqual(effectiveRangeFrom(kPerceptionRange, 0.5f, 0.5f),
                    kPerceptionRange));
  REQUIRE(bitsEqual(effectiveRangeFrom(20.0f, 0.5f, 0.5f), 20.0f));
  REQUIRE(bitsEqual(effectiveRangeFrom(3.0f, 0.5f, 0.5f), 3.0f));

  // The delegation: effectivePerceptionRange == effectiveRangeFrom at the
  // default base, bit-for-bit across a grid (every SIM-036 pin rides on
  // this — D4).
  for (float a = 0.0f; a <= 1.0f; a += 0.25f) {
    for (float s = 0.0f; s <= 1.0f; s += 0.25f) {
      CAPTURE(a);
      CAPTURE(s);
      REQUIRE(bitsEqual(effectivePerceptionRange(a, s),
                        effectiveRangeFrom(kPerceptionRange, a, s)));
    }
  }

  // An authored base scales the same terms: awareness 100 widens by ×1.3,
  // stealth 100 narrows by ×0.7 (the SIM-036 shape, at base 3).
  const float awarenessTerm =
      1.0f + (1.0f - 0.5f) * 2.0f * kAwarenessRangeWeight;
  const float stealthTerm =
      1.0f - (1.0f - 0.5f) * 2.0f * kStealthVisibilityWeight;
  REQUIRE(bitsEqual(effectiveRangeFrom(3.0f, 1.0f, 0.5f),
                    3.0f * awarenessTerm));
  REQUIRE(bitsEqual(effectiveRangeFrom(3.0f, 0.5f, 1.0f),
                    3.0f * stealthTerm));
  REQUIRE(effectiveRangeFrom(3.0f, 1.0f, 0.5f) == Approx(3.0f * 1.3f));
  REQUIRE(effectiveRangeFrom(3.0f, 0.5f, 1.0f) == Approx(3.0f * 0.7f));

  // Fail-closed: non-finite fractions are the neutral — the range stays
  // the base, never NaN (which would fail the gate open).
  const float nan = std::numeric_limits<float>::quiet_NaN();
  REQUIRE(bitsEqual(effectiveRangeFrom(4.0f, nan, nan), 4.0f));
  REQUIRE(bitsEqual(effectiveRangeFrom(4.0f, 1.0f, nan),
                    effectiveRangeFrom(4.0f, 1.0f, 0.5f)));
  // Finite out-of-range fractions clamp to the bound (the SIM-036 shape).
  REQUIRE(bitsEqual(effectiveRangeFrom(4.0f, 1.5f, 0.5f),
                    effectiveRangeFrom(4.0f, 1.0f, 0.5f)));
}

// ---------------------------------------------------------------------------
// D2 — detectHearing: radius-only, no sightline
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: detectHearing admits by radius with no "
          "sightline",
          "[threat-perception]") {
  ThreatPerceptionFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  auto &registry = world.entities().enttRegistry();

  // A hearer with a 6 m radius, at (2,5) in room A.
  const AgentDefinitionId hearerDef =
      addThreatDefinition(world, "Hearer",
                          sensesWith(false, 0.0f, true, 6.0f));
  const ThreatId hearer = fx.spawnThreatAt(hearerDef, fx.roomA, {2.0f, 5.0f});

  // Within radius → a candidate, geometry fields filled (the system
  // stamps the rest — R5).
  {
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    const std::vector<Observation> heard = detectHearing(world, hearer);
    REQUIRE(heard.size() == 1u);
    REQUIRE(heard[0].observer == hearer);
    REQUIRE(heard[0].observed == guard);
    REQUIRE(heard[0].room == fx.roomA);
    REQUIRE(heard[0].position.x == 6.0f);
    REQUIRE(heard[0].position.y == 5.0f);
    // Candidate records carry their defaults until the system stamps them.
    REQUIRE(heard[0].confidence == kDefaultObservationConfidence);
    setLocation(world, guard, fx.roomA, Vec2{8.5f, 5.0f}); // 6.5 m > 6 m
    REQUIRE(detectHearing(world, hearer).empty());
    setLocation(world, guard, fx.roomA, Vec2{8.0f, 5.0f}); // exactly 6 m
    REQUIRE(detectHearing(world, hearer).size() == 1u); // inclusive boundary
    // Park the guard beyond the radius, so the blocks that follow see
    // only their own injected state.
    setLocation(world, guard, fx.roomA, Vec2{9.5f, 5.0f});
  }

  // Self-observation is excluded (the rule-level exclusion, R4).
  {
    ThreatPerceptionFixture solo;
    SIM_HARNESS_CONTEXT(solo.harness);
    const AgentDefinitionId def = addThreatDefinition(
        solo.world(), "Solo", sensesWith(false, 0.0f, true, 10.0f));
    const ThreatId lone = solo.spawnThreatAt(def, solo.roomA, {5.0f, 5.0f});
    REQUIRE(detectHearing(solo.world(), lone).empty());
  }

  // The room barrier: hearing never crosses rooms (SIM-048's territory) —
  // even with a radius wide enough to span both rooms, the room compare
  // gates first.
  {
    ThreatPerceptionFixture split;
    SIM_HARNESS_CONTEXT(split.harness);
    const AgentDefinitionId def = addThreatDefinition(
        split.world(), "WideEar", sensesWith(false, 0.0f, true, 100.0f));
    const ThreatId listener =
        split.spawnThreatAt(def, split.roomA, {2.0f, 5.0f});
    const CharacterId other = split.spawnGuardAt(split.roomB, {12.0f, 5.0f});
    const std::vector<Observation> heard =
        detectHearing(split.world(), listener);
    REQUIRE(heard.empty()); // the barrier holds regardless of separation
    (void)other;
  }

  // Non-finite separation fails the gate CLOSED (the seam-injection case;
  // every public write path validates strictly-finite positions).
  {
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    registry.get<CharacterState>(enttHandle(guard))
        .agent.position.x = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(detectHearing(world, hearer).empty());
  }

  // An observer without Senses answers empty (fail-safe — the rule never
  // throws for invalid input).
  {
    const EntityId bare = world.entities().create();
    registry.emplace<AgentState>(enttHandle(bare),
                                 AgentState{fx.roomA, {4.0f, 5.0f}});
    REQUIRE(detectHearing(world, bare).empty());
  }

  // A possessed kind with no authored radius entry detects nothing
  // (rangeFor's absent-entry default for kHearing is 0 — no default-wide
  // ear).
  {
    const EntityId earless = world.entities().create();
    registry.emplace<AgentState>(enttHandle(earless),
                                 AgentState{fx.roomA, {4.0f, 5.0f}});
    registry.emplace<Senses>(enttHandle(earless),
                             Senses{{ObservationKind::kHearing}, {}});
    REQUIRE(detectHearing(world, earless).empty());
  }

  // The hook's whole character: in the U-room, a sightline between the
  // arms is BLOCKED by the notch walls — vision (same observer, same
  // room, within range) admits nothing, while hearing admits the pair.
  // A dedicated U-room world (the fixture's room A is square — the U
  // geometry needs its own blueprint entry).
  {
    SimHarness uHarness(kThreatPerceptionSeed);
    WorldState &uWorld = uHarness.world();
    const RoomId uRoom = addRoom(uWorld, roomU(), "U");
    uWorld.environment().compile(uWorld.blueprint());
    const AgentDefinitionId uGuard = addCharacterDefinition(uWorld);
    // Both senses, both radii wide enough to span the arms (9 m apart):
    // the vision/half contrast is the room's walls, not the ranges.
    const AgentDefinitionId uDef = addThreatDefinition(
        uWorld, "UWatcher", sensesWith(true, 10.0f, true, 10.0f));
    ThreatId watcher;
    REQUIRE(spawnThreat(uWorld, uDef, uRoom, Vec2{1.5f, 8.0f}, watcher) ==
            Status::kOk);
    CharacterId stranded;
    REQUIRE(spawnCharacter(uWorld, uGuard, uRoom, Vec2{10.5f, 8.0f},
                           stranded) == Status::kOk);

    // Vision: same room, within range — but the sightline crosses the
    // notch walls (x = 3 and x = 9 at y = 8): blocked.
    REQUIRE(detectSameRoom(uWorld, watcher).empty());
    // Hearing: no sightline test — admitted.
    const std::vector<Observation> heard = detectHearing(uWorld, watcher);
    REQUIRE(heard.size() == 1u);
    REQUIRE(heard[0].observed == stranded);
    REQUIRE(heard[0].room == uRoom);
  }

  // D5: the radius is the pure authored value — no attribute modulation
  // on either side (unlike vision's effectiveRangeFrom terms). Both
  // discriminators use the SAME 6 m radius: a maximally-aware hearer
  // (awareness 100 would widen a vision range to 7.8 m) still stops at
  // 6 m, and a maximally-stealthy target (stealth 100 would shrink a
  // vision range to 4.2 m) is still heard at 4.5 m.
  {
    ThreatProperties sharpProps = sensesWith(false, 0.0f, true, 6.0f);
    auto sharp = AttributeSet::tryCreate({50, 50, 100, 50, 50, 50, 50});
    REQUIRE(sharp.has_value());
    sharpProps.attributes = std::move(*sharp);
    const AgentDefinitionId sharpDef =
        addThreatDefinition(world, "SharpEar", sharpProps);
    const ThreatId sharpEar =
        fx.spawnThreatAt(sharpDef, fx.roomA, {2.0f, 5.0f});

    CharacterProperties slinkProps;
    auto slink = AttributeSet::tryCreate({50, 50, 50, 50, 50, 100, 50});
    REQUIRE(slink.has_value());
    slinkProps.attributes = std::move(*slink);
    const AgentDefinitionId slinkDef =
        addCharacterDefinition(world, "Slink", slinkProps);
    CharacterId nearTarget; // 4.5 m ≤ 6 — heard
    REQUIRE(spawnCharacter(world, slinkDef, fx.roomA, Vec2{6.5f, 5.0f},
                           nearTarget) == Status::kOk);
    CharacterId farTarget; // 7.5 m > 6 — not heard
    REQUIRE(spawnCharacter(world, slinkDef, fx.roomA, Vec2{9.5f, 5.0f},
                           farTarget) == Status::kOk);

    // The far target is beyond the radius for EVERY observer in the room
    // (the hearer's awareness cannot widen a hearing radius); the near
    // target is inside it (the target's stealth cannot shrink it). Other
    // room occupants (the earlier blocks' entities) are irrelevant —
    // neither discriminator depends on them.
    const std::vector<Observation> heard = detectHearing(world, sharpEar);
    bool heardNear = false;
    for (const Observation &o : heard) {
      REQUIRE(o.observed != farTarget); // no awareness widening
      if (o.observed == nearTarget) {
        heardNear = true;
      }
    }
    REQUIRE(heardNear); // no stealth shrinking
  }
}

// ---------------------------------------------------------------------------
// D1/D4 — vision honours the authored base range
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: vision honours the authored base range",
          "[threat-perception]") {
  ThreatPerceptionFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // A narrow-seer (3 m) at (2,5): the gate is the authored base, not the
  // M1 constant.
  const AgentDefinitionId seerDef =
      addThreatDefinition(world, "NarrowSeer",
                          sensesWith(true, 3.0f, false, 0.0f));
  const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {2.0f, 5.0f});

  const CharacterId far = fx.spawnGuardAt(fx.roomA, {5.5f, 5.0f}); // 3.5 m
  REQUIRE(detectSameRoom(world, seer).empty());
  setLocation(world, far, fx.roomA, Vec2{5.0f, 5.0f}); // exactly 3 m
  const std::vector<Observation> atRange = detectSameRoom(world, seer);
  REQUIRE(atRange.size() == 1u); // inclusive boundary, as always
  REQUIRE(atRange[0].observed == far);

  // Regression: the default guard senses are untouched — a character with
  // no authored entries still gates at kPerceptionRange (D1: characters
  // keep the M1 behaviour bit-for-bit).
  const CharacterId left = fx.spawnGuardAt(fx.roomA, {1.0f, 5.0f});
  const CharacterId right = fx.spawnGuardAt(fx.roomA, {9.0f, 5.0f}); // 8 m
  const std::vector<Observation> defaultSight = detectSameRoom(world, left);
  bool sawRight = false;
  for (const Observation &obs : defaultSight) {
    if (obs.observed == right) {
      sawRight = true;
    }
  }
  REQUIRE(sawRight); // 8 m ≤ kPerceptionRange: the default base intact

  // Awareness widens the AUTHORED range through the one calculation
  // (effectiveRangeFrom): awareness 100 → ×1.3 → 3.9 m, so 3.5 m is seen.
  auto sharp = AttributeSet::tryCreate({50, 50, 100, 50, 50, 50, 50});
  REQUIRE(sharp.has_value());
  ThreatProperties sharpProps = sensesWith(true, 3.0f, false, 0.0f);
  sharpProps.attributes = std::move(*sharp);
  const AgentDefinitionId sharpDef =
      addThreatDefinition(world, "SharpSeer", sharpProps);
  const ThreatId sharpSeer = fx.spawnThreatAt(sharpDef, fx.roomA, {2.0f, 5.0f});
  setLocation(world, far, fx.roomA, Vec2{5.5f, 5.0f}); // 3.5 m again
  bool sharpSaw = false;
  for (const Observation &obs : detectSameRoom(world, sharpSeer)) {
    if (obs.observed == far) {
      sharpSaw = true;
    }
  }
  REQUIRE(sharpSaw); // 3.5 ≤ 3.9: the authored base, modulated as ever
}

// ---------------------------------------------------------------------------
// D6 — the spawn mapping: fail-closed at the authoring boundary
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: spawn maps authored ThreatSenses fail-closed",
          "[threat-perception]") {
  ThreatPerceptionFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // Both senses, positive ranges: both kinds, both authored ranges.
  const AgentDefinitionId bothDef = addThreatDefinition(
      world, "Both", sensesWith(true, 12.0f, true, 6.0f));
  const ThreatId both = fx.spawnThreatAt(bothDef, fx.roomA, {5.0f, 5.0f});
  const Senses *bothSenses = findSenses(world, both);
  REQUIRE(bothSenses != nullptr);
  REQUIRE(bothSenses->kinds.size() == 2u);
  REQUIRE(bothSenses->has(ObservationKind::kSameRoom));
  REQUIRE(bothSenses->has(ObservationKind::kHearing));
  REQUIRE(bitsEqual(bothSenses->rangeFor(ObservationKind::kSameRoom), 12.0f));
  REQUIRE(bitsEqual(bothSenses->rangeFor(ObservationKind::kHearing), 6.0f));

  // Vision only: one kind; the hearing lookup stays the absent-entry
  // default (0 — no default-wide ear).
  const AgentDefinitionId visionDef =
      addThreatDefinition(world, "Eyes", sensesWith(true, 3.0f, false, 0.0f));
  const ThreatId eyes = fx.spawnThreatAt(visionDef, fx.roomA, {5.0f, 5.0f});
  const Senses *eyesSenses = findSenses(world, eyes);
  REQUIRE(eyesSenses != nullptr);
  REQUIRE(eyesSenses->kinds.size() == 1u);
  REQUIRE(eyesSenses->has(ObservationKind::kSameRoom));
  REQUIRE_FALSE(eyesSenses->has(ObservationKind::kHearing));
  REQUIRE(bitsEqual(eyesSenses->rangeFor(ObservationKind::kHearing), 0.0f));

  // The neutral definition: the component is attached (always present,
  // never detached) but empty — the threat detects nothing.
  const AgentDefinitionId neutralDef =
      addThreatDefinition(world, "Blank", ThreatProperties{});
  const ThreatId neutral = fx.spawnThreatAt(neutralDef, fx.roomA, {5.0f, 5.0f});
  const Senses *neutralSenses = findSenses(world, neutral);
  REQUIRE(neutralSenses != nullptr);
  REQUIRE(neutralSenses->kinds.empty());
  REQUIRE(neutralSenses->ranges.empty());

  // Garbage ranges never reach a gate: zero, negative, NaN and infinite
  // ranges all mean "no such sense" (D6) — no kind is wired.
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  struct Garbage {
    const char *name;
    ThreatProperties props;
  };
  const std::vector<Garbage> garbage = {
      {"zeroVision", sensesWith(true, 0.0f, false, 0.0f)},
      {"negativeVision", sensesWith(true, -3.0f, false, 0.0f)},
      {"nanVision", sensesWith(true, nan, false, 0.0f)},
      {"infVision", sensesWith(true, inf, false, 0.0f)},
      {"zeroHearing", sensesWith(false, 0.0f, true, 0.0f)},
      {"negativeHearing", sensesWith(false, 0.0f, true, -6.0f)},
      {"nanHearing", sensesWith(false, 0.0f, true, nan)},
      {"infHearing", sensesWith(false, 0.0f, true, inf)},
  };
  for (const Garbage &g : garbage) {
    CAPTURE(g.name);
    const AgentDefinitionId def = addThreatDefinition(world, g.name, g.props);
    const ThreatId t = fx.spawnThreatAt(def, fx.roomA, {5.0f, 5.0f});
    const Senses *s = findSenses(world, t);
    REQUIRE(s != nullptr); // the component is attached regardless
    REQUIRE(s->kinds.empty());
    REQUIRE(s->ranges.empty());
  }

  // Two threats from one definition share the mapping (the definition is
  // read, never copied at spawn — the runtime state is the reference).
  const ThreatId twin = fx.spawnThreatAt(bothDef, fx.roomA, {6.0f, 6.0f});
  const Senses *twinSenses = findSenses(world, twin);
  REQUIRE(twinSenses != nullptr);
  REQUIRE(twinSenses->kinds == bothSenses->kinds);
  REQUIRE(bitsEqual(twinSenses->rangeFor(ObservationKind::kSameRoom),
                    bothSenses->rangeFor(ObservationKind::kSameRoom)));
  REQUIRE(bitsEqual(twinSenses->rangeFor(ObservationKind::kHearing),
                    bothSenses->rangeFor(ObservationKind::kHearing)));
}

// ---------------------------------------------------------------------------
// D8 — ThreatDetected: the recognition emission
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: ThreatDetected fires for threat-to-character "
          "detections — the event's first emitter",
          "[threat-perception]") {
  // A seeing threat and a character: the detection publishes both the
  // generic ObservationMade and the recognition event, payload ids
  // correct (threat = detector; `observer` = the spotted character — the
  // payload's naming, kept as-is: SIM-040 proposal §1.2.9).
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId seerDef =
        addThreatDefinition(fx.world(), "Seer",
                            sensesWith(true, 10.0f, false, 0.0f));
    const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});

    REQUIRE(fx.harness.runSteps(1) == Status::kOk);

    const std::vector<EventRecorder::Entry> detections =
        threatDetections(fx.harness);
    REQUIRE(detections.size() == 1u); // one detection, one recognition
    const ThreatDetected &event = std::get<ThreatDetected>(detections[0].event);
    REQUIRE(event.threat == seer);
    REQUIRE(event.observer == guard);

    // The guard's own senses see the threat too (kind-agnostic M1
    // behaviour, unchanged) — two observations, one recognition.
    const std::vector<EventRecorder::Entry> obs = observations(fx.harness);
    REQUIRE(obs.size() == 2u);

    // Ordering: the ObservationMade of the threat→guard candidate goes
    // out BEFORE its ThreatDetected (belief never waits on
    // classification), and the guard's observer run follows (token order:
    // the threat was spawned first).
    int observedThreatToGuard = -1;
    int recognition = -1;
    int observedGuardToThreat = -1;
    const auto &entries = fx.harness.recorder().entries();
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (std::holds_alternative<ObservationMade>(entries.at(i).event)) {
        const Observation &o = obsAt(entries.at(i));
        if (o.observer == seer && o.observed == guard) {
          observedThreatToGuard = static_cast<int>(i);
        } else if (o.observer == guard && o.observed == seer) {
          observedGuardToThreat = static_cast<int>(i);
        }
      } else if (std::holds_alternative<ThreatDetected>(entries.at(i).event)) {
        recognition = static_cast<int>(i);
      }
    }
    REQUIRE(observedThreatToGuard >= 0);
    REQUIRE(observedGuardToThreat >= 0);
    REQUIRE(observedThreatToGuard < recognition);
    REQUIRE(recognition < observedGuardToThreat);
  }

  // Hearing detections are recognised too — recognition is sense-agnostic.
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId earDef =
        addThreatDefinition(fx.world(), "Ear",
                            sensesWith(false, 0.0f, true, 10.0f));
    const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    const std::vector<EventRecorder::Entry> detections =
        threatDetections(fx.harness);
    REQUIRE(detections.size() == 1u);
    const ThreatDetected &event = std::get<ThreatDetected>(detections[0].event);
    REQUIRE(event.threat == ear);
    REQUIRE(event.observer == guard);
  }

  // Cadence (D8): a continuing detection re-emits EVERY step — no
  // cross-step dedup. The fear model's "producers falling silent"
  // semantics (SIM-033 Q3) presuppose firing while danger persists.
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId seerDef =
        addThreatDefinition(fx.world(), "Seer",
                            sensesWith(true, 10.0f, false, 0.0f));
    const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    REQUIRE(fx.harness.runSteps(3) == Status::kOk);
    REQUIRE(threatDetections(fx.harness).size() == 3u); // one per step
    (void)seer;
    (void)guard;
  }

  // No threat observer → no recognition (two characters).
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const CharacterId a = fx.spawnGuardAt(fx.roomA, {4.0f, 5.0f});
    const CharacterId b = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    REQUIRE(threatDetections(fx.harness).empty());
    REQUIRE(observations(fx.harness).size() == 2u); // they still see each other
    (void)a;
    (void)b;
  }

  // Threat→threat detection is an ordinary observation, NOT a
  // ThreatDetected — the event's payload is threat→character only (D8).
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId seerDef =
        addThreatDefinition(fx.world(), "Seer",
                            sensesWith(true, 10.0f, false, 0.0f));
    const ThreatId one = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
    const ThreatId two = fx.spawnThreatAt(seerDef, fx.roomA, {6.0f, 5.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    REQUIRE(threatDetections(fx.harness).empty());
    // They observe each other (the observables seam resolves standalone
    // AgentState agents — D11).
    const std::vector<EventRecorder::Entry> obs = observations(fx.harness);
    REQUIRE(obs.size() == 2u);
    (void)one;
    (void)two;
  }
}

// ---------------------------------------------------------------------------
// AC: detection is not omniscient
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: detection is not omniscient — senses, rooms "
          "and ranges gate everything",
          "[threat-perception]") {
  // A senseless threat adjacent to a character, full sightline: nothing.
  // The guard still observes the threat (its own capability — the barrier
  // is per-agent, never global).
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId neutralDef =
        addThreatDefinition(fx.world(), "Blank", ThreatProperties{});
    const ThreatId blank = fx.spawnThreatAt(neutralDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    for (const EventRecorder::Entry &entry : observations(fx.harness)) {
      REQUIRE(obsAt(entry).observer != blank); // the threat observed nothing
    }
    REQUIRE(threatDetections(fx.harness).empty());
    // The guard's side is intact (the contrast that proves the barrier).
    bool guardSawThreat = false;
    for (const EventRecorder::Entry &entry : observations(fx.harness)) {
      if (obsAt(entry).observer == guard && obsAt(entry).observed == blank) {
        guardSawThreat = true;
      }
    }
    REQUIRE(guardSawThreat);
  }

  // Hearing does not cross rooms — even a 100 m radius.
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId wideEar = addThreatDefinition(
        fx.world(), "WideEar", sensesWith(false, 0.0f, true, 100.0f));
    const ThreatId listener = fx.spawnThreatAt(wideEar, fx.roomA, {2.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomB, {12.0f, 5.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    for (const EventRecorder::Entry &entry : observations(fx.harness)) {
      REQUIRE(obsAt(entry).observer != listener);
    }
    (void)guard;
  }

  // Range barriers hold for both kinds: a 2 m radius/vision at 5 m
  // separation admits nothing.
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId shortRange =
        addThreatDefinition(fx.world(), "Short",
                            sensesWith(true, 2.0f, true, 2.0f));
    const ThreatId near = fx.spawnThreatAt(shortRange, fx.roomA, {2.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {7.0f, 5.0f}); // 5 m
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    for (const EventRecorder::Entry &entry : observations(fx.harness)) {
      REQUIRE(obsAt(entry).observer != near);
    }
    (void)guard;
  }
}

// ---------------------------------------------------------------------------
// AC: different threat types can have different sensory capabilities
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: different threat types produce different "
          "observation streams from one setup",
          "[threat-perception]") {
  ThreatPerceptionFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();

  // One character at (5,5); three threat types around it: wide vision
  // (sees, 3 m), narrow vision (3 m radius — the character is 4 m away,
  // unseen), hearing (5 m radius — hears at 2 m).
  const AgentDefinitionId wideDef =
      addThreatDefinition(world, "Wide", sensesWith(true, 10.0f, false, 0.0f));
  const AgentDefinitionId narrowDef =
      addThreatDefinition(world, "Narrow",
                          sensesWith(true, 3.0f, false, 0.0f));
  const AgentDefinitionId earDef =
      addThreatDefinition(world, "Ear", sensesWith(false, 0.0f, true, 5.0f));
  const ThreatId wide = fx.spawnThreatAt(wideDef, fx.roomA, {2.0f, 5.0f});
  const ThreatId narrow = fx.spawnThreatAt(narrowDef, fx.roomA, {9.0f, 5.0f});
  const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {7.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {5.0f, 5.0f});

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // Threat-observer observations: exactly two — wide→guard (vision) and
  // ear→guard (hearing). The narrow seer sees nothing at 4 m.
  std::size_t wideSees = 0;
  std::size_t narrowSees = 0;
  std::size_t earHears = 0;
  bool earReasonHearing = false;
  for (const EventRecorder::Entry &entry : observations(fx.harness)) {
    const Observation &o = obsAt(entry);
    if (o.observer != wide && o.observer != narrow && o.observer != ear) {
      continue;
    }
    if (o.observed != guard) {
      continue;
    }
    if (o.observer == wide) {
      ++wideSees;
      REQUIRE(o.reason == ObservationKind::kSameRoom);
    } else if (o.observer == narrow) {
      ++narrowSees;
    } else {
      ++earHears;
      earReasonHearing = o.reason == ObservationKind::kHearing;
    }
  }
  REQUIRE(wideSees == 1u);
  REQUIRE(narrowSees == 0u);
  REQUIRE(earHears == 1u);
  REQUIRE(earReasonHearing);

  // Recognition follows the capabilities: two detections (wide, ear),
  // none from the narrow seer.
  const std::vector<EventRecorder::Entry> detections =
      threatDetections(fx.harness);
  REQUIRE(detections.size() == 2u);
  for (const EventRecorder::Entry &entry : detections) {
    const ThreatDetected &event = std::get<ThreatDetected>(entry.event);
    REQUIRE((event.threat == wide || event.threat == ear));
    REQUIRE(event.observer == guard);
  }
}

// ---------------------------------------------------------------------------
// AC: observations are available to threat knowledge systems
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: observations reach the threat's KnowledgeBase "
          "through the shipped belief channel",
          "[threat-perception]") {
  // Vision-sourced knowledge.
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    // The belief handler is installed explicitly (the fixture does not
    // auto-install; the test_threats liveness precedent).
    installKnowledge(fx.world());
    const AgentDefinitionId seerDef =
        addThreatDefinition(fx.world(), "Seer",
                            sensesWith(true, 10.0f, false, 0.0f));
    const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});

    REQUIRE(fx.harness.runSteps(1) == Status::kOk);

    const KnowledgeBase *kb = findKnowledge(fx.world(), seer);
    REQUIRE(kb != nullptr);
    // The belief slot: the guard is known, at the observed position and
    // room, stamped with the observation's time and confidence.
    const KnownEntity *belief = findKnownEntity(fx.world(), seer, guard);
    REQUIRE(belief != nullptr);
    REQUIRE(belief->lastKnownPosition.x == 6.0f);
    REQUIRE(belief->lastKnownPosition.y == 5.0f);
    REQUIRE(belief->lastKnownRoom == fx.roomA);
    REQUIRE(belief->lastObserved == fx.world().now());
    REQUIRE(belief->confidence == kDefaultObservationConfidence);
    // The channel history carries the record; the room is known.
    REQUIRE_FALSE(kb->observations.empty());
    REQUIRE(kb->knownRooms.count(fx.roomA) == 1u);
  }

  // Hearing-sourced knowledge: the same channel fills the same beliefs —
  // knowledge does not ask which sense delivered.
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    installKnowledge(fx.world());
    const AgentDefinitionId earDef =
        addThreatDefinition(fx.world(), "Ear",
                            sensesWith(false, 0.0f, true, 10.0f));
    const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});

    REQUIRE(fx.harness.runSteps(1) == Status::kOk);

    const KnownEntity *belief = findKnownEntity(fx.world(), ear, guard);
    REQUIRE(belief != nullptr);
    REQUIRE(belief->lastKnownPosition.x == 6.0f);
    REQUIRE(belief->lastKnownRoom == fx.roomA);
    const KnowledgeBase *kb = findKnowledge(fx.world(), ear);
    REQUIRE(kb != nullptr);
    bool heardRecord = false;
    for (const Observation &obs : kb->observations) {
      if (obs.observer == ear && obs.observed == guard &&
          obs.reason == ObservationKind::kHearing) {
        heardRecord = true;
      }
    }
    REQUIRE(heardRecord);
  }
}

// ---------------------------------------------------------------------------
// D10 + R6 — stamping, and first-kind-wins across the two kinds
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: observations are stamped — time, confidence, "
          "reason — and first-kind-wins",
          "[threat-perception]") {
  // A threat with BOTH senses and a character within both ranges: one
  // observation for the pair, claimed by vision (kSameRoom is declared
  // first — R6's declaration order is the priority order).
  ThreatPerceptionFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  const AgentDefinitionId bothDef = addThreatDefinition(
      fx.world(), "Both", sensesWith(true, 8.0f, true, 8.0f));
  const ThreatId both = fx.spawnThreatAt(bothDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f}); // 2 m
  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  std::size_t threatObservations = 0;
  for (const EventRecorder::Entry &entry : observations(fx.harness)) {
    const Observation &o = obsAt(entry);
    if (o.observer != both || o.observed != guard) {
      continue;
    }
    ++threatObservations;
    REQUIRE(o.reason == ObservationKind::kSameRoom); // vision wins (R6)
    REQUIRE(o.time == fx.world().now());             // R5: stamped
    REQUIRE(o.confidence == kDefaultObservationConfidence); // constant (D10)
    REQUIRE(o.room == fx.roomA);
    REQUIRE(o.position.x == 6.0f);
  }
  REQUIRE(threatObservations == 1u); // one record per pair per step

  // Recognition rides the same dedup gate: a both-senses pair produces
  // exactly ONE ThreatDetected per step — not one per kind (the emission
  // sits on the claimed-candidate path, never the per-kind loop).
  const std::vector<EventRecorder::Entry> bothRecognitions =
      threatDetections(fx.harness);
  REQUIRE(bothRecognitions.size() == 1u);
  const ThreatDetected &bothEvent =
      std::get<ThreatDetected>(bothRecognitions.at(0).event);
  REQUIRE(bothEvent.threat == both);
  REQUIRE(bothEvent.observer == guard);

  // A hearing-only observer stamps kHearing — the reason names the
  // admitting capability (R2), and the stamping is the one system path.
  {
    ThreatPerceptionFixture fx2;
    SIM_HARNESS_CONTEXT(fx2.harness);
    const AgentDefinitionId earDef =
        addThreatDefinition(fx2.world(), "Ear",
                            sensesWith(false, 0.0f, true, 8.0f));
    const ThreatId ear = fx2.spawnThreatAt(earDef, fx2.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx2.spawnGuardAt(fx2.roomA, {6.0f, 5.0f});
    REQUIRE(fx2.harness.runSteps(1) == Status::kOk);
    bool sawHearingRecord = false;
    for (const EventRecorder::Entry &entry : observations(fx2.harness)) {
      const Observation &o = obsAt(entry);
      if (o.observer != ear || o.observed != guard) {
        continue;
      }
      sawHearingRecord = true;
      REQUIRE(o.reason == ObservationKind::kHearing);
      REQUIRE(o.time == fx2.world().now());
      REQUIRE(o.confidence == kDefaultObservationConfidence);
    }
    REQUIRE(sawHearingRecord);
    (void)guard;
  }
}

// ---------------------------------------------------------------------------
// Ticket: keep detection distinct from target selection and pursuit
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: detection changes belief channels only — no "
          "selection, no pursuit",
          "[threat-perception]") {
  ThreatPerceptionFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  installKnowledge(fx.world());
  const AgentDefinitionId seerDef =
      addThreatDefinition(fx.world(), "Seer",
                          sensesWith(true, 10.0f, false, 0.0f));
  const ThreatId seer = fx.spawnThreatAt(seerDef, fx.roomA, {4.0f, 5.0f});
  const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});

  REQUIRE(fx.harness.runSteps(1) == Status::kOk);

  // The detection happened (the belief exists) — yet nothing acted on it.
  REQUIRE(findKnownEntity(fx.world(), seer, guard) != nullptr);

  // The threat's movement state is idle (read through the documented
  // entt seam — findMovement is character-kind-guarded).
  const MovementState *movement =
      fx.world().entities().enttRegistry().try_get<MovementState>(
          enttHandle(seer));
  REQUIRE(movement != nullptr);
  REQUIRE(movement->status == MovementStatus::kIdle);

  // The stream carries only the lifecycle, observation and recognition
  // families — no movement, plan, decision or objective events exist to
  // carry a pursuit (the acting systems stay character-guarded until
  // SIM-043+).
  for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
    CAPTURE(describe(entry.event));
    REQUIRE(isAllowedStreamEvent(entry.event));
  }
  (void)guard;
}

// ---------------------------------------------------------------------------
// Determinism — two runs, identical streams
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: determinism — identical setups and operation "
          "sequences yield bit-identical streams",
          "[threat-perception]") {
  auto runOnce = []() {
    ThreatPerceptionFixture fx;
    installKnowledge(fx.world());
    const AgentDefinitionId seerDef = addThreatDefinition(
        fx.world(), "Seer", sensesWith(true, 6.0f, true, 4.0f));
    const AgentDefinitionId earDef =
        addThreatDefinition(fx.world(), "Ear",
                            sensesWith(false, 0.0f, true, 4.0f));
    const AgentDefinitionId neutralDef =
        addThreatDefinition(fx.world(), "Blank", ThreatProperties{});
    fx.spawnThreatAt(seerDef, fx.roomA, {3.0f, 5.0f});
    fx.spawnThreatAt(earDef, fx.roomA, {7.0f, 5.0f});
    fx.spawnThreatAt(neutralDef, fx.roomA, {8.0f, 3.0f});
    fx.spawnGuardAt(fx.roomA, {5.0f, 5.0f});
    REQUIRE(fx.harness.runSteps(3) == Status::kOk);
    std::vector<std::string> stream;
    for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
      stream.push_back(describe(entry.event));
    }
    return stream;
  };

  const std::vector<std::string> first = runOnce();
  const std::vector<std::string> second = runOnce();
  REQUIRE(first == second);
  REQUIRE_FALSE(first.empty()); // the stream carries content, not nothing
  // Sanity: the run actually produced recognitions and observations.
  bool sawRecognition = false;
  bool sawObservation = false;
  for (const std::string &line : first) {
    sawRecognition = sawRecognition || line.rfind("ThreatDetected(", 0) == 0;
    sawObservation = sawObservation || line.rfind("Observed(", 0) == 0;
  }
  REQUIRE(sawRecognition);
  REQUIRE(sawObservation);
}

} // namespace