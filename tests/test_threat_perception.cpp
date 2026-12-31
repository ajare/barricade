// SIM-040: Threat perception tests.
//
// Covers the ticket's acceptance criteria and the §5 verification plan of
// docs/proposals/sim-040-threat-perception.md: threats detect characters
// according to their capabilities (authored vision ranges; hearing is
// noise-arrival detection — SIM-048 retired the entity-radius rule and
// re-pinned it through the sound module's emitSound); detection is not
// omniscient (no-sense threats detect nothing; rooms and ranges gate);
// different threat types can have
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
#include "barricade/world/sound.hpp"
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

/// The recorded ObservationMade entries naming one (observer, observed)
/// pair, in delivery order (the noise-model batteries filter this way —
/// several emissions share one world, and the records accumulate).
std::vector<const Observation *> observedPairs(const SimHarness &harness,
                                               EntityId observer,
                                               EntityId observed) {
  std::vector<const Observation *> out;
  for (const auto &entry : harness.recorder().entries()) {
    if (!std::holds_alternative<ObservationMade>(entry.event)) {
      continue;
    }
    const Observation &o = obsAt(entry);
    if (o.observer == observer && o.observed == observed) {
      out.push_back(&o);
    }
  }
  return out;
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
// SIM-048 — hearing IS noise-arrival detection: emitSound publishes the
// kHearing records; the detectHearing entity-radius rule retired with it
// (owner ruling Q-A). Budgets, sensitivity and doorways replace the radius.
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: hearing is noise arrival — budgets and "
          "sensitivity replace the entity-radius rule",
          "[threat-perception]") {
  ThreatPerceptionFixture fx;
  SIM_HARNESS_CONTEXT(fx.harness);
  WorldState &world = fx.world();
  auto &registry = world.entities().enttRegistry();

  // A hearer with a 6 m authored radius — sensitivity 6/10 = 0.6 (the
  // authored radius is the sensitivity NUMERATOR now, SIM-048 D4), at
  // (2,5) in room A. A 10 m-range sound gives it 6.0 m of capacity.
  const AgentDefinitionId hearerDef =
      addThreatDefinition(world, "Hearer",
                          sensesWith(false, 0.0f, true, 6.0f));
  const ThreatId hearer = fx.spawnThreatAt(hearerDef, fx.roomA, {2.0f, 5.0f});

  // Within capacity → the record: reason kHearing, observed/room/position
  // the SOUND's (the deliberate schema extension, SIM-048 D5), time the
  // emission time (instantaneous propagation, Q-C), confidence flat at
  // the default in v1 (D5's sanctioned fallback).
  {
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    emitSound(world, SoundSpec{SoundCategory::kFootstep, guard, fx.roomA,
                               Vec2{6.0f, 5.0f}, 10.0f});
    world.events().resolve(world);
    const std::vector<const Observation *> heard =
        observedPairs(fx.harness, hearer, guard);
    REQUIRE(heard.size() == 1u);
    REQUIRE(heard[0]->reason == ObservationKind::kHearing);
    REQUIRE(heard[0]->room == fx.roomA); // the sound's room
    REQUIRE(heard[0]->position.x == 6.0f);
    REQUIRE(heard[0]->position.y == 5.0f);
    REQUIRE(heard[0]->confidence == kDefaultObservationConfidence);
    REQUIRE(heard[0]->time == world.now());
    // Beyond capacity: 6.5 m > 6.0 — nothing.
    emitSound(world, SoundSpec{SoundCategory::kFootstep, guard, fx.roomA,
                               Vec2{8.5f, 5.0f}, 10.0f});
    world.events().resolve(world);
    REQUIRE(observedPairs(fx.harness, hearer, guard).size() == 1u);
    // The boundary is inclusive: exactly 6.0 m → heard.
    emitSound(world, SoundSpec{SoundCategory::kFootstep, guard, fx.roomA,
                               Vec2{8.0f, 5.0f}, 10.0f});
    world.events().resolve(world);
    REQUIRE(observedPairs(fx.harness, hearer, guard).size() == 2u);
  }

  // Sensitivity scales each listener's capacity — the neutral-anchor
  // theorem (SIM-048 D4): one 3 m sound, three listeners at 3 m. Neutral
  // (radius 10 → sensitivity 1.0) hears exactly the range; a 2×-radius
  // listener (20 → 2.0) hears; a half-radius listener (5 → 0.5) does not.
  {
    ThreatPerceptionFixture fx2;
    SIM_HARNESS_CONTEXT(fx2.harness);
    WorldState &world2 = fx2.world();
    const CharacterId source = fx2.spawnGuardAt(fx2.roomA, {5.0f, 5.0f});
    const AgentDefinitionId neutralDef = addThreatDefinition(
        world2, "NeutralEar", sensesWith(false, 0.0f, true, 10.0f));
    const AgentDefinitionId wideDef =
        addThreatDefinition(world2, "WideEar",
                            sensesWith(false, 0.0f, true, 20.0f));
    const AgentDefinitionId halfDef =
        addThreatDefinition(world2, "HalfEar",
                            sensesWith(false, 0.0f, true, 5.0f));
    const ThreatId neutral =
        fx2.spawnThreatAt(neutralDef, fx2.roomA, {8.0f, 5.0f});
    const ThreatId wide = fx2.spawnThreatAt(wideDef, fx2.roomA, {2.0f, 5.0f});
    const ThreatId half = fx2.spawnThreatAt(halfDef, fx2.roomA, {2.0f, 5.0f});
    emitSound(world2, SoundSpec{SoundCategory::kImpact, source, fx2.roomA,
                                Vec2{5.0f, 5.0f}, 3.0f});
    world2.events().resolve(world2);
    REQUIRE(observedPairs(fx2.harness, neutral, source).size() == 1u); // 3.0 ≤ 3.0
    REQUIRE(observedPairs(fx2.harness, wide, source).size() == 1u);    // 3.0 ≤ 6.0
    REQUIRE(observedPairs(fx2.harness, half, source).empty());         // 3.0 > 1.5
    (void)half;
  }

  // Self-exclusion: the emitter never hears its own sound (SIM-048 D4) —
  // a lone threat emitting at its own position hears nothing, whatever
  // the range.
  {
    ThreatPerceptionFixture solo;
    SIM_HARNESS_CONTEXT(solo.harness);
    const AgentDefinitionId def = addThreatDefinition(
        solo.world(), "Solo", sensesWith(false, 0.0f, true, 10.0f));
    const ThreatId lone = solo.spawnThreatAt(def, solo.roomA, {5.0f, 5.0f});
    emitSound(solo.world(), SoundSpec{SoundCategory::kImpact, lone,
                                      solo.roomA, Vec2{5.0f, 5.0f}, 100.0f});
    solo.world().events().resolve(solo.world());
    for (const EventRecorder::Entry &entry : observations(solo.harness)) {
      REQUIRE(obsAt(entry).observer != lone);
    }
  }

  // Fail-closed (the unchanged posture): the listener set is exactly the
  // kHearing holders with a usable radius — no default-wide ear.
  {
    // A character's {kSameRoom} attach: the capability gate excludes it.
    // A component-less entity (no Senses) and a possessed kind with no
    // authored radius entry (rangeFor answers 0) sit at (4,5), and the
    // sound lands right beside all three.
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    const EntityId bare = world.entities().create();
    registry.emplace<AgentState>(enttHandle(bare),
                                 AgentState{fx.roomA, {4.0f, 5.0f}});
    const EntityId earless = world.entities().create();
    registry.emplace<AgentState>(enttHandle(earless),
                                 AgentState{fx.roomA, {4.0f, 5.0f}});
    registry.emplace<Senses>(enttHandle(earless),
                             Senses{{ObservationKind::kHearing}, {}});
    emitSound(world, SoundSpec{SoundCategory::kImpact, guard, fx.roomA,
                               Vec2{4.0f, 5.0f}, 10.0f});
    world.events().resolve(world);
    for (const EventRecorder::Entry &entry : observations(fx.harness)) {
      const Observation &o = obsAt(entry);
      REQUIRE_FALSE(o.observer == guard);   // characters hear nothing
      REQUIRE_FALSE(o.observer == bare);    // no Senses, no ear
      REQUIRE_FALSE(o.observer == earless); // radius 0, no ear
    }
  }

  // Non-finite separation fails the gate CLOSED (the seam-injection case;
  // every public write path validates strictly-finite positions): the
  // arrival budget goes non-finite and the poisoned listener hears
  // nothing — even from a sound at its own position with a huge range.
  {
    const ThreatId poisoned =
        fx.spawnThreatAt(hearerDef, fx.roomA, {6.0f, 5.0f});
    registry.get<AgentState>(enttHandle(poisoned)).position.x =
        std::numeric_limits<float>::quiet_NaN();
    const CharacterId source = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    emitSound(world, SoundSpec{SoundCategory::kImpact, source, fx.roomA,
                               Vec2{6.0f, 5.0f}, 100.0f});
    world.events().resolve(world);
    for (const EventRecorder::Entry &entry : observations(fx.harness)) {
      REQUIRE_FALSE(obsAt(entry).observer == poisoned);
    }
  }

  // Fail-safe at the write site (§4.4/§5 test 18): garbage specs produce
  // no arrivals and never throw.
  {
    ThreatPerceptionFixture fx3;
    SIM_HARNESS_CONTEXT(fx3.harness);
    WorldState &world3 = fx3.world();
    const CharacterId source = fx3.spawnGuardAt(fx3.roomA, {5.0f, 5.0f});
    const AgentDefinitionId def = addThreatDefinition(
        world3, "Listener", sensesWith(false, 0.0f, true, 10.0f));
    fx3.spawnThreatAt(def, fx3.roomA, {8.0f, 5.0f});
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    emitSound(world3, SoundSpec{SoundCategory::kImpact, source, fx3.roomA,
                                Vec2{nan, 5.0f}, 10.0f}); // NaN position
    emitSound(world3, SoundSpec{SoundCategory::kImpact, source, fx3.roomA,
                                Vec2{5.0f, 5.0f}, nan}); // NaN range
    emitSound(world3, SoundSpec{SoundCategory::kImpact, source, fx3.roomA,
                                Vec2{5.0f, 5.0f}, -5.0f}); // negative range
    emitSound(world3, SoundSpec{SoundCategory::kImpact, source, fx3.roomA,
                                Vec2{5.0f, 5.0f}, inf}); // infinite range
    emitSound(world3, SoundSpec{SoundCategory::kImpact, source, RoomId(999),
                                Vec2{5.0f, 5.0f}, 10.0f}); // unknown room
    world3.events().resolve(world3);
    REQUIRE(observations(fx3.harness).empty()); // nothing arrived
  }

  // The room barrier, RE-FOUNDED by SIM-048: hearing now crosses rooms
  // through connected doorways — and ONLY through them.
  // (a) No doorway: the shared wall carries no acoustic edge, so a sound
  // in room B never reaches room A — not even with a 100 m radius
  // (sensitivity 10 → capacity 10 × range) and a 100 m sound.
  {
    const AgentDefinitionId wideEarDef = addThreatDefinition(
        world, "WideEar", sensesWith(false, 0.0f, true, 100.0f));
    const ThreatId listener =
        fx.spawnThreatAt(wideEarDef, fx.roomA, {2.0f, 5.0f});
    const CharacterId inB = fx.spawnGuardAt(fx.roomB, {12.0f, 5.0f});
    emitSound(world, SoundSpec{SoundCategory::kImpact, inB, fx.roomB,
                               Vec2{12.0f, 5.0f}, 100.0f});
    world.events().resolve(world);
    REQUIRE(observedPairs(fx.harness, listener, inB).empty());
  }

  // (b) A doorway carries the sound — and the door STATE is the
  // attenuation: source (12,5) in room B → door (10,5) is 2 m; the open
  // penalty is 2 m, the closed penalty 8 m; door → listener (2,5) in
  // room A is 8 m. Capacity 12 × 1.0 = 12: CLOSED → 18 m, not heard;
  // OPEN → 12 m, heard (inclusive). The record's room is the SOUND's.
  {
    SimHarness doorHarness(kThreatPerceptionSeed);
    WorldState &doorWorld = doorHarness.world();
    const RoomId roomA = addRoom(doorWorld, roomSquare(0.0f, 0.0f), "A");
    const RoomId roomB = addRoom(doorWorld, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(doorWorld.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) ==
            Status::kOk);
    doorWorld.environment().compile(doorWorld.blueprint());
    const AgentDefinitionId guardDef = addCharacterDefinition(doorWorld);
    const AgentDefinitionId earDef = addThreatDefinition(
        doorWorld, "DoorEar", sensesWith(false, 0.0f, true, 10.0f));
    ThreatId listener;
    REQUIRE(spawnThreat(doorWorld, earDef, roomA, Vec2{2.0f, 5.0f},
                        listener) == Status::kOk);
    CharacterId source;
    REQUIRE(spawnCharacter(doorWorld, guardDef, roomB, Vec2{12.0f, 5.0f},
                           source) == Status::kOk);

    // Closed (the compile's reset state): 2 + 8 + 8 = 18 > 12 — nothing.
    emitSound(doorWorld, SoundSpec{SoundCategory::kImpact, source, roomB,
                                   Vec2{12.0f, 5.0f}, 12.0f});
    doorWorld.events().resolve(doorWorld);
    REQUIRE(observedPairs(doorHarness, listener, source).empty());

    // Open: 2 + 2 + 8 = 12 ≤ 12 — heard through the doorway.
    REQUIRE(doorWorld.environment().openDoor(roomA, 1, 0.5f) ==
            Status::kOk);
    emitSound(doorWorld, SoundSpec{SoundCategory::kImpact, source, roomB,
                                   Vec2{12.0f, 5.0f}, 12.0f});
    doorWorld.events().resolve(doorWorld);
    const std::vector<const Observation *> heard =
        observedPairs(doorHarness, listener, source);
    REQUIRE(heard.size() == 1u);
    REQUIRE(heard[0]->room == roomB); // the SOUND's room, not the listener's
  }

  // The hook's whole character, re-founded: in the U-room, a sightline
  // between the arms is BLOCKED by the notch walls — vision (same room,
  // within range) admits nothing — while a sound needs NO line-of-sight
  // (the no-LOS posture is inherited verbatim, SIM-048 D3): the threat
  // hears the emission at the stranded character's position.
  {
    SimHarness uHarness(kThreatPerceptionSeed);
    WorldState &uWorld = uHarness.world();
    const RoomId uRoom = addRoom(uWorld, roomU(), "U");
    uWorld.environment().compile(uWorld.blueprint());
    const AgentDefinitionId uGuard = addCharacterDefinition(uWorld);
    // Both senses, both radii wide enough to span the arms (9 m apart):
    // the vision/hearing contrast is the room's walls, not the ranges.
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
    // Hearing: no sightline test — the 9 m budget ≤ 12 × 1.0: admitted.
    emitSound(uWorld, SoundSpec{SoundCategory::kFootstep, stranded, uRoom,
                                Vec2{10.5f, 8.0f}, 12.0f});
    uWorld.events().resolve(uWorld);
    const std::vector<const Observation *> heard =
        observedPairs(uHarness, watcher, stranded);
    REQUIRE(heard.size() == 1u);
    REQUIRE(heard[0]->room == uRoom);
  }

  // D5, re-founded: the listener's sensitivity is the PURE authored value
  // over the anchor — no attribute modulation on the listener side (an
  // awareness-100 threat does NOT hear 1.3× farther), and the write site
  // reads no source attribute either: a stealth-100 source's emission is
  // heard at the same distance as a neutral one. (The footstep RANGE's
  // stealth modulation is the movement emitter's — SIM-048 D4 — pinned
  // in test_sound.cpp.)
  {
    ThreatProperties sharpProps = sensesWith(false, 0.0f, true, 6.0f);
    auto sharp = AttributeSet::tryCreate({50, 50, 100, 50, 50, 50, 50});
    REQUIRE(sharp.has_value());
    sharpProps.attributes = std::move(*sharp);
    const AgentDefinitionId sharpDef =
        addThreatDefinition(world, "SharpEar", sharpProps);
    const ThreatId sharpEar =
        fx.spawnThreatAt(sharpDef, fx.roomA, {2.0f, 5.0f});

    // Capacity at range 6: 6 × 0.6 = 3.6 m. 3.5 m — heard; 4.2 m — NOT
    // (an awareness-widened capacity would be 3.6 × 1.3 = 4.68 and hear
    // it): the listener's attributes do not touch the sensitivity.
    const CharacterId near = fx.spawnGuardAt(fx.roomA, {5.5f, 5.0f});
    emitSound(world, SoundSpec{SoundCategory::kFootstep, near, fx.roomA,
                               Vec2{5.5f, 5.0f}, 6.0f});
    world.events().resolve(world);
    REQUIRE(observedPairs(fx.harness, sharpEar, near).size() == 1u);
    const CharacterId farther = fx.spawnGuardAt(fx.roomA, {6.2f, 5.0f});
    emitSound(world, SoundSpec{SoundCategory::kFootstep, farther, fx.roomA,
                               Vec2{6.2f, 5.0f}, 6.0f});
    world.events().resolve(world);
    REQUIRE(observedPairs(fx.harness, sharpEar, farther).empty());

    // The source side: stealth 100 does not gate the write site — the
    // emission's range is the emitter's input, not a function of the
    // source's attributes. 4.5 m ≤ 6.0 (capacity at range 10): heard.
    CharacterProperties slinkProps;
    auto slink = AttributeSet::tryCreate({50, 50, 50, 50, 50, 100, 50});
    REQUIRE(slink.has_value());
    slinkProps.attributes = std::move(*slink);
    const AgentDefinitionId slinkDef =
        addCharacterDefinition(world, "Slink", slinkProps);
    CharacterId slinkSrc;
    REQUIRE(spawnCharacter(world, slinkDef, fx.roomA, Vec2{6.5f, 5.0f},
                           slinkSrc) == Status::kOk);
    emitSound(world, SoundSpec{SoundCategory::kFootstep, slinkSrc, fx.roomA,
                               Vec2{6.5f, 5.0f}, 10.0f});
    world.events().resolve(world);
    REQUIRE(observedPairs(fx.harness, sharpEar, slinkSrc).size() == 1u);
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

  // SIM-048: hearing no longer rides recognition — recognition is
  // vision's event (SIM-040 D8's gate is the perception system's, and
  // the sound module never publishes ThreatDetected, SIM-048 D4). A
  // heard sound installs the kHearing record and NOTHING else on the
  // recognition channel.
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId earDef =
        addThreatDefinition(fx.world(), "Ear",
                            sensesWith(false, 0.0f, true, 10.0f));
    const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    // The character's footstep: 2 m ≤ 6 × 1.0 — heard (the character is
    // stationary, so the test drives the write site directly; the
    // movement emission's own pin lives in test_sound.cpp).
    emitSound(fx.world(), SoundSpec{SoundCategory::kFootstep, guard,
                                    fx.roomA, Vec2{6.0f, 5.0f}, 6.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk);
    REQUIRE(observedPairs(fx.harness, ear, guard).size() == 1u);
    // ...but no recognition rides it.
    REQUIRE(threatDetections(fx.harness).empty());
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

  // Walls block the noise model: with no doorway between the rooms, a
  // sound in room B never reaches a listener in room A — not even with a
  // 100 m authored radius (sensitivity 10, capacity 10 × range) and a
  // 100 m sound (SIM-048 D3: doors are the single source of acoustic
  // connection; a shared wall carries no edge).
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    const AgentDefinitionId wideEar = addThreatDefinition(
        fx.world(), "WideEar", sensesWith(false, 0.0f, true, 100.0f));
    const ThreatId listener = fx.spawnThreatAt(wideEar, fx.roomA, {2.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomB, {12.0f, 5.0f});
    emitSound(fx.world(), SoundSpec{SoundCategory::kImpact, guard, fx.roomB,
                                    Vec2{12.0f, 5.0f}, 100.0f});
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
  // unseen), hearing (5 m authored radius → sensitivity 0.5 — hears the
  // character's footstep at 2 m).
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

  // SIM-048: hearing needs a sound source — the still character emits
  // nothing on its own, so the test emits its footstep directly (2 m ≤
  // 6 × 0.5 = 3.0; the movement emission's own pin lives in
  // test_sound.cpp).
  emitSound(world, SoundSpec{SoundCategory::kFootstep, guard, fx.roomA,
                             Vec2{5.0f, 5.0f}, 6.0f});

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

  // Recognition follows VISION only (SIM-048 D4: no ThreatDetected
  // rides sound records — recognition is the perception system's
  // classification of its own candidates): the wide seer's detection,
  // and the ear's heard footstep publishes NO recognition.
  const std::vector<EventRecorder::Entry> detections =
      threatDetections(fx.harness);
  REQUIRE(detections.size() == 1u);
  {
    const ThreatDetected &event =
        std::get<ThreatDetected>(detections[0].event);
    REQUIRE(event.threat == wide);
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

  // Hearing-sourced knowledge, re-founded (SIM-048): the sound module
  // publishes the same channel — a footstep at the character's position
  // fills the same belief slots; knowledge does not ask which sense
  // delivered.
  {
    ThreatPerceptionFixture fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    installKnowledge(fx.world());
    const AgentDefinitionId earDef =
        addThreatDefinition(fx.world(), "Ear",
                            sensesWith(false, 0.0f, true, 10.0f));
    const ThreatId ear = fx.spawnThreatAt(earDef, fx.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx.spawnGuardAt(fx.roomA, {6.0f, 5.0f});
    REQUIRE(fx.harness.runSteps(1) == Status::kOk); // flush the spawns

    // The footstep: 2 m ≤ 6 × 1.0 — heard; the record rides the shipped
    // channel and the handler installs it like any observation.
    emitSound(fx.world(), SoundSpec{SoundCategory::kFootstep, guard,
                                    fx.roomA, Vec2{6.0f, 5.0f}, 6.0f});
    fx.world().events().resolve(fx.world());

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
// D10 + R6 (SIM-048-refounded) — stamping, and one record per pair
// ---------------------------------------------------------------------------

TEST_CASE("Threat perception: observations are stamped — time, confidence, "
          "reason — and first-kind-wins",
          "[threat-perception]") {
  // A threat with BOTH senses and a character within both ranges: one
  // observation for the pair, the vision claim (SIM-048: the perception
  // loop no longer samples kHearing — the sound module publishes outside
  // it — and the still character emits nothing, so no hearing record
  // exists to compete with or coexist alongside).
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
    REQUIRE(o.reason == ObservationKind::kSameRoom); // vision's claim (R6)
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

  // A hearing-only observer's records are stamped by the WRITE SITE
  // (SIM-048): emitSound stamps time = the emission time (instantaneous
  // propagation, Q-C) and confidence flat at the default in v1 (D5's
  // sanctioned fallback) — the record publishes fully stamped, reason
  // kHearing.
  {
    ThreatPerceptionFixture fx2;
    SIM_HARNESS_CONTEXT(fx2.harness);
    const AgentDefinitionId earDef =
        addThreatDefinition(fx2.world(), "Ear",
                            sensesWith(false, 0.0f, true, 8.0f));
    const ThreatId ear = fx2.spawnThreatAt(earDef, fx2.roomA, {4.0f, 5.0f});
    const CharacterId guard = fx2.spawnGuardAt(fx2.roomA, {6.0f, 5.0f});
    // 2 m ≤ 6 × 0.8 = 4.8 — heard.
    emitSound(fx2.world(), SoundSpec{SoundCategory::kFootstep, guard,
                                     fx2.roomA, Vec2{6.0f, 5.0f}, 6.0f});
    fx2.world().events().resolve(fx2.world());
    bool sawHearingRecord = false;
    for (const EventRecorder::Entry &entry : observations(fx2.harness)) {
      const Observation &o = obsAt(entry);
      if (o.observer != ear || o.observed != guard) {
        continue;
      }
      sawHearingRecord = true;
      REQUIRE(o.reason == ObservationKind::kHearing);
      REQUIRE(o.time == fx2.world().now()); // stamped at emission (Q-C)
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