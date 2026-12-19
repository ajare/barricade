// SIM-034: Group fear influence tests.
//
// Covers the ticket's acceptance criteria — fear can spread between nearby
// characters (T3: the propagation scenario), brave characters can reassure
// others (T6: the reassurance differential), proximity affects influence
// (T4/T5: distance decay and the radius/room gates), group influence does
// not imply automatic obedience (T9: the system writes psychology only and
// emits no decision-side event), and update order does not produce
// unintended cascading advantages (T8: the chain freeze, T8b: permutation
// invariance).
//
// Plus the design's posture pins: the pure rules over the full authored
// range (T1/T2), the receiver's own damping on the group path (T7), the
// aggregated-signal cap (T11), the composition with recovery (T12),
// determinism and reproduction (T13), the fail-safe skip battery (T14), and
// the canonical registration running the group system (T15).
// See docs/proposals/sim-034-group-fear-influence.md and
// docs/systems/psychology.md.

#include "barricade/world/psychology.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/simulation.hpp"
#include "support/event_recorder.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

constexpr std::uint64_t kGroupSeed = 0x034C0FFEULL;

// ---------------------------------------------------------------------------
// Fixtures and helpers (the test_psychology.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square at the origin: strictly interior is 0 < x,y < 10.
std::vector<Vec2> roomARing() { return {{0, 0}, {10, 0}, {10, 10}, {0, 10}}; }

/// CCW 10×10 square adjacent to A along x=10: interior is 10 < x < 20.
std::vector<Vec2> roomBRing() { return {{10, 0}, {20, 0}, {20, 10}, {10, 10}}; }

/// Register a room in a world's blueprint.
RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name) {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

/// An attribute array with every attribute at the neutral 50 except
/// bravery, which takes \c bravery.
std::array<AttributeValue, kAttributeCount>
attributesWithBravery(AttributeValue bravery) {
  std::array<AttributeValue, kAttributeCount> values{};
  values.fill(50);
  values[static_cast<std::size_t>(AttributeKind::kBravery)] = bravery;
  return values;
}

/// A tendency array with every trait at the neutral 0 except emotional
/// stability, which takes \c stability.
std::array<PersonalityTendency, kPersonalityTraitCount>
personalityWithStability(PersonalityTendency stability) {
  std::array<PersonalityTendency, kPersonalityTraitCount> values{};
  values.fill(0);
  values[static_cast<std::size_t>(PersonalityTraitKind::kEmotionalStability)] =
      stability;
  return values;
}

/// Add a character definition with the given authored bravery and emotional
/// stability; returns its id.
AgentDefinitionId addDefinitionWith(WorldState &world,
                                    const std::string &name,
                                    AttributeValue bravery,
                                    PersonalityTendency stability) {
  AgentDefinitionId id;
  auto set = AttributeSet::tryCreate(attributesWithBravery(bravery));
  REQUIRE(set.has_value());
  auto personality =
      PersonalityDefinition::tryCreate(personalityWithStability(stability));
  REQUIRE(personality.has_value());
  REQUIRE(world.catalog().add(
              CharacterDefinition{name, CharacterProperties{*set, *personality}},
              id) == Status::kOk);
  return id;
}

/// Spawn a character; REQUIREs kOk; returns its id.
CharacterId spawnIn(WorldState &world, AgentDefinitionId def, RoomId room,
                    Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
  return id;
}

/// The agent's fear, asserting the component resolves.
PsychologyValue fearOf(const WorldState &world, CharacterId id) {
  const PsychologyState *state = findPsychologyState(world, EntityId(id));
  REQUIRE(state != nullptr);
  return state->get(PsychologyDimension::kFear);
}

/// Set a character's fear to an absolute value (spawns are calm, so this is
/// usually a rise from 0); REQUIREs kOk.
void setFear(WorldState &world, CharacterId id, PsychologyValue target) {
  const PsychologyValue current = fearOf(world, id);
  REQUIRE(applyPsychologyDelta(world, id, PsychologyDimension::kFear,
                               target - current) == Status::kOk);
}

/// The count of \c PsychologyChanged events in the recorder.
std::size_t countPsychEvents(const EventRecorder &recorder) {
  std::size_t count = 0;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    if (std::holds_alternative<PsychologyChanged>(entry.event)) {
      ++count;
    }
  }
  return count;
}

/// True iff every delivered event is a \c PsychologyChanged (the group
/// system's only emission — the no-obedience structural pin).
bool allEventsArePsych(const EventRecorder &recorder) {
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    if (!std::holds_alternative<PsychologyChanged>(entry.event)) {
      return false;
    }
  }
  return true;
}

/// Bit-exact float equality (the test_objective_scoring.cpp shape).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// \brief The lightweight world: one room (A), no doors, no compile — the
/// unit/system tests never need them. Tests add definitions and spawn.
struct Fixture {
  SimHarness harness;
  RoomId roomA;

  Fixture() : harness(kGroupSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomARing(), "A");
    world.events().resolve(world); // flush any spawn events: a clean baseline
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }

  /// Deliver the queued events (the phase-5 semantics) so the recorder's
  /// log reflects them.
  void settle() { world().events().resolve(world()); }
};

// ---------------------------------------------------------------------------
// T1 — The proximity rule (pure)
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: the proximity factor decays linearly over the "
          "radius and clamps at both ends",
          "[group-psychology]") {
  // Full influence at zero separation.
  REQUIRE(bitsEqual(groupInfluenceProximityFactor(0.0f), 1.0f));
  // Zero influence at the radius and beyond.
  REQUIRE(bitsEqual(groupInfluenceProximityFactor(kGroupInfluenceRadiusMetres),
                    0.0f));
  REQUIRE(bitsEqual(
      groupInfluenceProximityFactor(kGroupInfluenceRadiusMetres + 1.0f), 0.0f));
  REQUIRE(bitsEqual(groupInfluenceProximityFactor(1000.0f), 0.0f));
  // Midpoint: half influence.
  REQUIRE(bitsEqual(groupInfluenceProximityFactor(kGroupInfluenceRadiusMetres /
                                                  2.0f),
                    0.5f));
  // A negative distance (never produced by Vec2::distance) clamps to full.
  REQUIRE(bitsEqual(groupInfluenceProximityFactor(-3.0f), 1.0f));

  // Monotone decreasing across the interior.
  float previous = groupInfluenceProximityFactor(0.0f);
  for (float d = 0.5f; d < kGroupInfluenceRadiusMetres; d += 0.5f) {
    const float factor = groupInfluenceProximityFactor(d);
    REQUIRE(factor <= previous);
    REQUIRE(factor >= 0.0f);
    REQUIRE(factor <= 1.0f);
    previous = factor;
  }

  // The rule is usable in constant expressions (the constexpr lineage).
  constexpr float full = groupInfluenceProximityFactor(0.0f);
  static_assert(full == 1.0f, "the proximity factor must be constexpr-usable");
}

// ---------------------------------------------------------------------------
// T2 — The propagation and reassurance signals (pure)
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: the signal rules scale with the source's "
          "fraction and the proximity, from a zero baseline",
          "[group-psychology]") {
  // A calm source (fear fraction 0) signals nothing — calm does not spread.
  REQUIRE(bitsEqual(fearPropagationSignal(0.0f, 1.0f), 0.0f));
  REQUIRE(bitsEqual(fearPropagationSignal(0.0f, 0.0f), 0.0f));
  // A courageless source (bravery fraction 0) reassures nothing.
  REQUIRE(bitsEqual(reassuranceAmount(0.0f, 1.0f), 0.0f));
  REQUIRE(bitsEqual(reassuranceAmount(0.0f, 0.0f), 0.0f));

  // A fully frightened source at full proximity signals the weight's cap:
  // 100 × 1.0 × kFearPropagationWeight × 1.0 = 25.
  const float expectedPropagation =
      static_cast<float>(kMaxPsychologyValue) * 1.0f * kFearPropagationWeight;
  REQUIRE(bitsEqual(fearPropagationSignal(1.0f, 1.0f), expectedPropagation));
  // A fully brave source at full proximity reassures the same cap.
  const float expectedReassurance =
      static_cast<float>(kMaxPsychologyValue) * 1.0f * kReassuranceWeight;
  REQUIRE(bitsEqual(reassuranceAmount(1.0f, 1.0f), expectedReassurance));

  // Linearity in the source fraction and the proximity factor.
  REQUIRE(bitsEqual(fearPropagationSignal(0.5f, 1.0f),
                    fearPropagationSignal(1.0f, 0.5f)));
  REQUIRE(bitsEqual(reassuranceAmount(0.5f, 1.0f),
                    reassuranceAmount(1.0f, 0.5f)));

  // Zero proximity contributes nothing regardless of the source.
  REQUIRE(bitsEqual(fearPropagationSignal(1.0f, 0.0f), 0.0f));
  REQUIRE(bitsEqual(reassuranceAmount(1.0f, 0.0f), 0.0f));

  // Non-negative across the authored domain.
  for (float fraction = 0.0f; fraction <= 1.0f; fraction += 0.25f) {
    for (float proximity = 0.0f; proximity <= 1.0f; proximity += 0.25f) {
      REQUIRE(fearPropagationSignal(fraction, proximity) >= 0.0f);
      REQUIRE(reassuranceAmount(fraction, proximity) >= 0.0f);
    }
  }

  // Constexpr usability.
  constexpr float cap = fearPropagationSignal(1.0f, 1.0f);
  static_assert(cap == 25.0f, "the propagation signal must be constexpr-usable");
}

// ---------------------------------------------------------------------------
// T3 — Fear spreads between nearby characters
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: a frightened neighbour raises a calm "
          "character's fear; the source is untouched",
          "[group-psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  // A neutral source (bravery 0, stability 0) filled to the cap; a neutral
  // receiver a metre away.
  const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
  const CharacterId source =
      spawnIn(world, neutral, fx.roomA, {4.0f, 5.0f});
  const CharacterId receiver =
      spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f});
  setFear(world, source, 100);
  fx.settle();
  fx.harness.recorder().clear(); // clean baseline: the setup event dropped

  updateGroupFear(world);

  // The receiver gains the damped propagation: signal = 100 × 1.0 × 0.25 ×
  // (1 − 1/5) = 20, undamped (bravery/stability 0) → +20. The source
  // receives nothing back (the receiver was calm in the snapshot).
  REQUIRE(fearOf(world, receiver) == 20);
  REQUIRE(fearOf(world, source) == 100);

  // Exactly one event: the receiver's move.
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 1u);
  bool sawReceiver = false;
  for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
    if (const auto *e = std::get_if<PsychologyChanged>(&entry.event)) {
      REQUIRE(e->dimension == PsychologyDimension::kFear);
      REQUIRE(e->before == 0);
      REQUIRE(e->after == 20);
      if (e->agent == EntityId(receiver)) {
        sawReceiver = true;
      }
    }
  }
  REQUIRE(sawReceiver);
}

// ---------------------------------------------------------------------------
// T4 — Proximity affects influence (distance decay)
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: influence decays with distance — a closer "
          "receiver is affected more",
          "[group-psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
  const CharacterId source =
      spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f});
  // Two receivers on opposite sides: 1 m and 4 m away (5 m apart, so they
  // do not influence each other — the boundary factor is 0).
  const CharacterId near = spawnIn(world, neutral, fx.roomA, {6.0f, 5.0f});
  const CharacterId far = spawnIn(world, neutral, fx.roomA, {1.0f, 5.0f});
  setFear(world, source, 100);
  fx.settle();
  fx.harness.recorder().clear();

  updateGroupFear(world);

  // Near: 100 × 1.0 × 0.25 × (1 − 1/5) = 20. Far: 25 × (1 − 4/5) = 5.
  REQUIRE(fearOf(world, near) == 20);
  REQUIRE(fearOf(world, far) == 5);
  REQUIRE(fearOf(world, near) > fearOf(world, far));
  // The source is calm-received and stays at the cap.
  REQUIRE(fearOf(world, source) == 100);
}

// ---------------------------------------------------------------------------
// T5 — The radius and room gates
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: the radius and room gates block influence",
          "[group-psychology]") {
  // --- The radius gate: beyond the radius, no influence. ---
  {
    Fixture fx;
    WorldState &world = fx.world();
    const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
    const CharacterId source =
        spawnIn(world, neutral, fx.roomA, {1.0f, 5.0f});
    const CharacterId receiver =
        spawnIn(world, neutral, fx.roomA, {8.0f, 5.0f}); // 7 m > radius
    setFear(world, source, 100);
    fx.settle();
    fx.harness.recorder().clear();

    updateGroupFear(world);

    REQUIRE(fearOf(world, receiver) == 0); // outside the radius: untouched
    REQUIRE(fearOf(world, source) == 100);
    fx.settle();
    REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u); // silence
  }

  // --- The room gate: world-space adjacency across a wall does not count. ---
  {
    Fixture fx;
    WorldState &world = fx.world();
    const RoomId roomB = addRoom(world, roomBRing(), "B");
    const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
    // 2 m apart in world space, but on opposite sides of the x=10 wall.
    const CharacterId source =
        spawnIn(world, neutral, fx.roomA, {9.0f, 5.0f});
    const CharacterId receiver =
        spawnIn(world, neutral, roomB, {11.0f, 5.0f});
    setFear(world, source, 100);
    fx.settle();
    fx.harness.recorder().clear();

    updateGroupFear(world);

    REQUIRE(fearOf(world, receiver) == 0); // different room: blocked
    REQUIRE(fearOf(world, source) == 100);
    fx.settle();
    REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);
  }
}

// ---------------------------------------------------------------------------
// T6 — Brave characters can reassure others
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: a brave neighbour calms a frightened "
          "character; a courageless one emits nothing",
          "[group-psychology]") {
  // --- The brave source reassures. ---
  {
    Fixture fx;
    WorldState &world = fx.world();
    const AgentDefinitionId brave = addDefinitionWith(world, "Brave", 100, 0);
    const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
    const CharacterId source =
        spawnIn(world, brave, fx.roomA, {5.0f, 5.0f}); // calm but brave
    const CharacterId receiver =
        spawnIn(world, neutral, fx.roomA, {6.0f, 5.0f});
    setFear(world, receiver, 50);
    fx.settle();
    fx.harness.recorder().clear();

    updateGroupFear(world);

    // The receiver is reassured: 100 × 1.0 × 0.25 × 0.8 = 20 → 50 − 20 = 30.
    REQUIRE(fearOf(world, receiver) == 30);
    // The source picks up the receiver's fear, damped by its own bravery:
    // signal 10, accumulateFearDelta(10, 1.0, 0) = 2.5 → 3.
    REQUIRE(fearOf(world, source) == 3);
  }

  // --- The courageless source reassures nothing. ---
  {
    Fixture fx;
    WorldState &world = fx.world();
    const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
    const CharacterId source =
        spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f}); // bravery 0
    const CharacterId receiver =
        spawnIn(world, neutral, fx.roomA, {6.0f, 5.0f});
    setFear(world, receiver, 50);
    fx.settle();
    fx.harness.recorder().clear();

    updateGroupFear(world);

    // No reassurance (bravery 0): the receiver stays at 50. The source does
    // pick up the receiver's fear in return (propagation is mutual): signal
    // 100 × 0.5 × 0.25 × 0.8 = 10, undamped → 0 + 10 = 10.
    REQUIRE(fearOf(world, receiver) == 50);
    REQUIRE(fearOf(world, source) == 10);
  }
}

// ---------------------------------------------------------------------------
// T7 — The receiver's own damping rides the group path
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: a brave receiver catches less fear than a "
          "neutral one from the same source",
          "[group-psychology]") {
  // --- A neutral receiver. ---
  PsychologyValue neutralGain = 0;
  {
    Fixture fx;
    WorldState &world = fx.world();
    const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
    const CharacterId source =
        spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f});
    const CharacterId receiver =
        spawnIn(world, neutral, fx.roomA, {6.0f, 5.0f});
    setFear(world, source, 100);
    fx.settle();
    updateGroupFear(world);
    neutralGain = fearOf(world, receiver); // 20
  }

  // --- A brave receiver (bravery 100). ---
  PsychologyValue braveGain = 0;
  {
    Fixture fx;
    WorldState &world = fx.world();
    const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
    const AgentDefinitionId brave = addDefinitionWith(world, "Brave", 100, 0);
    const CharacterId source =
        spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f});
    const CharacterId receiver =
        spawnIn(world, brave, fx.roomA, {6.0f, 5.0f});
    setFear(world, source, 100);
    fx.settle();
    updateGroupFear(world);
    braveGain = fearOf(world, receiver); // accumulateFearDelta(20, 1.0, 0) = 5
  }

  REQUIRE(neutralGain == 20);
  REQUIRE(braveGain == 5);
  REQUIRE(neutralGain > braveGain); // bravery damps the spread, never immunity
  REQUIRE(braveGain > 0);           // ...but it is not immunity
}

// ---------------------------------------------------------------------------
// T8 — No cascading within a turn (the chain freeze)
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: influence is computed from a frozen snapshot — "
          "a turn's writes never feed the same turn's reads",
          "[group-psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  // A line: A — B — C, one metre apart. A is frightened; B and C are calm.
  const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
  const CharacterId a = spawnIn(world, neutral, fx.roomA, {2.0f, 5.0f});
  const CharacterId b = spawnIn(world, neutral, fx.roomA, {3.0f, 5.0f});
  const CharacterId c = spawnIn(world, neutral, fx.roomA, {4.0f, 5.0f});
  setFear(world, a, 100);
  fx.settle();
  fx.harness.recorder().clear();

  updateGroupFear(world);

  // B gains from A (distance 1 → 20) and nothing from C (calm): B = 20.
  REQUIRE(fearOf(world, b) == 20);
  // C gains from A directly (distance 2 → 15) and NOTHING from B's new fear
  // (B was frozen at 0 in the snapshot). A cascading pass would have added
  // B's post-write 20 → +4, giving C 19; the snapshot gives 15.
  REQUIRE(fearOf(world, c) == 15);
  // A gains nothing (B and C were calm): stays at the cap.
  REQUIRE(fearOf(world, a) == 100);

  // A second turn shows the diffusion progressing: the snapshot now holds
  // B = 20 and C = 15, so C gains from B as well as A.
  updateGroupFear(world);
  // C's second-turn gain: from A (15) + from B (frozen 20 → 100×0.2×0.25×0.8
  // = 4) = 19, minus recovery is not running here, so C = 15 + 19 = 34.
  REQUIRE(fearOf(world, c) == 34);
}

// ---------------------------------------------------------------------------
// T8b — Permutation invariance (update order grants no advantage)
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: the outcome is invariant to spawn (token) "
          "order",
          "[group-psychology]") {
  // The scenario: P (fear 100, bravery 0) at (2,5), Q (fear 50, bravery 100)
  // at (5,5), R (fear 0, bravery 0) at (8,5). P–Q and Q–R are 3 m apart;
  // P–R is 6 m (no direct influence). The final fear of each character must
  // not depend on the order they were spawned in.
  auto runScenario = [](const std::array<int, 3> &spawnOrder) {
    SimHarness harness(kGroupSeed);
    WorldState &world = harness.world();
    const RoomId room = addRoom(world, roomARing(), "A");
    const AgentDefinitionId defP = addDefinitionWith(world, "P", 0, 0);
    const AgentDefinitionId defQ = addDefinitionWith(world, "Q", 100, 0);
    const AgentDefinitionId defR = addDefinitionWith(world, "R", 0, 0);
    const std::array<AgentDefinitionId, 3> defs = {defP, defQ, defR};
    const std::array<Vec2, 3> positions = {Vec2{2.0f, 5.0f}, Vec2{5.0f, 5.0f},
                                           Vec2{8.0f, 5.0f}};
    const std::array<PsychologyValue, 3> initialFear = {100, 50, 0};

    // Spawn the three characters in the order given by spawnOrder (which
    // only changes token allocation): character i always carries defs[i],
    // positions[i] and initialFear[i].
    std::array<CharacterId, 3> chars;
    for (int k = 0; k < 3; ++k) {
      const int characterIndex = spawnOrder[k];
      chars[characterIndex] =
          spawnIn(world, defs[characterIndex], room,
                  positions[characterIndex]);
    }
    for (int i = 0; i < 3; ++i) {
      setFear(world, chars[i], initialFear[i]);
    }
    world.events().resolve(world);
    harness.recorder().clear();

    updateGroupFear(world);

    return std::array<PsychologyValue, 3>{fearOf(world, chars[0]),
                                          fearOf(world, chars[1]),
                                          fearOf(world, chars[2])};
  };

  const std::array<PsychologyValue, 3> order1 =
      runScenario({{0, 1, 2}}); // spawn P, Q, R
  const std::array<PsychologyValue, 3> order2 =
      runScenario({{2, 1, 0}}); // spawn R, Q, P (reverse tokens)
  const std::array<PsychologyValue, 3> order3 =
      runScenario({{1, 2, 0}}); // spawn Q, R, P

  // Every permutation produces bit-identical per-character outcomes.
  for (std::size_t i = 0; i < 3; ++i) {
    REQUIRE(order1[i] == order2[i]);
    REQUIRE(order1[i] == order3[i]);
  }
}

// ---------------------------------------------------------------------------
// T9 — Group influence does not imply automatic obedience
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: the system writes psychology only — no other "
          "state moves and no decision-side event appears",
          "[group-psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
  const CharacterId source =
      spawnIn(world, neutral, fx.roomA, {4.0f, 5.0f});
  const CharacterId receiver =
      spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f});
  setFear(world, source, 100);
  fx.settle();

  // Capture the location state before.
  const AgentState *sourceBefore = findAgent(world, EntityId(source));
  const AgentState *receiverBefore = findAgent(world, EntityId(receiver));
  REQUIRE(sourceBefore != nullptr);
  REQUIRE(receiverBefore != nullptr);
  const Vec2 sourcePosBefore = sourceBefore->position;
  const Vec2 receiverPosBefore = receiverBefore->position;
  const RoomId sourceRoomBefore = sourceBefore->room;
  const RoomId receiverRoomBefore = receiverBefore->room;
  fx.harness.recorder().clear();

  updateGroupFear(world);

  // Locations are untouched: influence moves no one.
  const AgentState *sourceAfter = findAgent(world, EntityId(source));
  const AgentState *receiverAfter = findAgent(world, EntityId(receiver));
  REQUIRE(sourceAfter != nullptr);
  REQUIRE(receiverAfter != nullptr);
  REQUIRE(sourceAfter->position == sourcePosBefore);
  REQUIRE(receiverAfter->position == receiverPosBefore);
  REQUIRE(sourceAfter->room == sourceRoomBefore);
  REQUIRE(receiverAfter->room == receiverRoomBefore);

  // The only events are PsychologyChanged: no order, objective, plan or
  // action surface is touched, so no obedience can originate here.
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) > 0u);
  REQUIRE(allEventsArePsych(fx.harness.recorder()));
}

// ---------------------------------------------------------------------------
// T10 — Neutral compatibility: no qualifying pair is a silent no-op
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: a world with no qualifying pair is left "
          "bit-identical and silent",
          "[group-psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
  // Far apart (7 m > radius) with fear present: no pair qualifies.
  const CharacterId a = spawnIn(world, neutral, fx.roomA, {1.0f, 5.0f});
  const CharacterId b = spawnIn(world, neutral, fx.roomA, {8.0f, 5.0f});
  setFear(world, a, 50);
  fx.settle();
  fx.harness.recorder().clear();

  updateGroupFear(world);

  REQUIRE(fearOf(world, a) == 50);
  REQUIRE(fearOf(world, b) == 0);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);

}

TEST_CASE("group-psychology: a calm, close group is equally silent (calm "
          "does not spread)",
          "[group-psychology]") {
  // A fresh world: the first T10 case's frightened character must not linger.
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
  const CharacterId c = spawnIn(world, neutral, fx.roomA, {2.0f, 5.0f});
  const CharacterId d = spawnIn(world, neutral, fx.roomA, {2.5f, 5.0f});
  fx.settle();
  fx.harness.recorder().clear();

  updateGroupFear(world);

  REQUIRE(fearOf(world, c) == 0);
  REQUIRE(fearOf(world, d) == 0);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);
}

// ---------------------------------------------------------------------------
// T11 — The aggregated propagation signal is capped at the scale's cap
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: many frightened neighbours saturate the "
          "receiver's signal at the cap, not past it",
          "[group-psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
  const AgentDefinitionId brave = addDefinitionWith(world, "Brave", 100, 0);

  // Five sources at the receiver's exact position (distance 0 → full
  // proximity), each signalling 25: an aggregated 125, capped to 100.
  std::vector<CharacterId> sources;
  for (int i = 0; i < 5; ++i) {
    sources.push_back(spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f}));
  }
  const CharacterId receiver = spawnIn(world, brave, fx.roomA, {5.0f, 5.0f});
  for (const CharacterId s : sources) {
    setFear(world, s, 100);
  }
  fx.settle();
  fx.harness.recorder().clear();

  updateGroupFear(world);

  // Capped signal 100, damped by the receiver's bravery (100 → ×0.25): 25.
  // Uncapped it would be 125 × 0.25 = 31.25 → 31; the cap lands at 25.
  REQUIRE(fearOf(world, receiver) == 25);
}

// ---------------------------------------------------------------------------
// T12 — Recovery and group influence compose
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: the group system acts on post-recovery fear, "
          "and a lone character still recovers to calm",
          "[group-psychology]") {
  // --- A lone frightened character recovers to calm (the group pass is a
  //     no-op with no neighbour). ---
  {
    Fixture fx;
    WorldState &world = fx.world();
    const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
    const CharacterId alone =
        spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f});
    setFear(world, alone, 100);
    fx.settle();

    for (int i = 0; i < 20; ++i) {
      updateFear(world);
      updateGroupFear(world); // no pair: silent
    }
    REQUIRE(fearOf(world, alone) == 0);
  }

  // --- One composed turn: recovery decays first, then the group layer acts
  //     on the post-recovery fear. ---
  {
    Fixture fx;
    WorldState &world = fx.world();
    const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
    const CharacterId source =
        spawnIn(world, neutral, fx.roomA, {4.0f, 5.0f});
    const CharacterId receiver =
        spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f});
    setFear(world, source, 100);
    fx.settle();

    updateFear(world);      // source 100 → 95, receiver 0 → 0
    updateGroupFear(world); // receiver gains from the source's 95: +19

    REQUIRE(fearOf(world, source) == 95);
    REQUIRE(fearOf(world, receiver) == 19);
  }
}

// ---------------------------------------------------------------------------
// T13 — Reproducibility
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: same seed + same journal ⇒ same state and "
          "event stream",
          "[group-psychology]") {
  // The journal: spawn a source and a receiver, fill the source, run a few
  // composed turns. Run on two independent harnesses; the results must match
  // bit-for-bit.
  auto runJournal = [](SimHarness &harness) {
    WorldState &world = harness.world();
    const RoomId room = addRoom(world, roomARing(), "A");
    const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
    const AgentDefinitionId brave = addDefinitionWith(world, "Brave", 100, 0);
    const CharacterId source =
        spawnIn(world, neutral, room, {4.0f, 5.0f});
    const CharacterId receiver =
        spawnIn(world, brave, room, {5.0f, 5.0f});
    setFear(world, source, 100);
    world.events().resolve(world);

    for (int i = 0; i < 3; ++i) {
      updateFear(world);
      updateGroupFear(world);
    }

    std::vector<PsychologyValue> fears = {fearOf(world, source),
                                          fearOf(world, receiver)};
    // Each event as {agent raw, before, after}, all widened to uint64 so the
    // tuples compare uniformly (fear values are 0–100, never negative).
    std::vector<std::array<std::uint64_t, 3>> psychEvents;
    world.events().resolve(world);
    for (const EventRecorder::Entry &entry : harness.recorder().entries()) {
      if (const auto *e = std::get_if<PsychologyChanged>(&entry.event)) {
        psychEvents.push_back({e->agent.raw(),
                               static_cast<std::uint64_t>(e->before),
                               static_cast<std::uint64_t>(e->after)});
      }
    }
    return std::pair<std::vector<PsychologyValue>,
                     std::vector<std::array<std::uint64_t, 3>>>{
        fears, psychEvents};
  };

  // The recorder must be attached before the runs deliver events.
  SimHarness harnessA(kGroupSeed);
  SimHarness harnessB(kGroupSeed);
  // (EventRecorder is owned by each harness; attach nothing extra.)

  const auto resultA = runJournal(harnessA);
  const auto resultB = runJournal(harnessB);

  REQUIRE(resultA.first == resultB.first);
  REQUIRE(resultA.second == resultB.second);
}

// ---------------------------------------------------------------------------
// T14 — The system skips what it cannot resolve
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: updateGroupFear skips the component-less and "
          "the dead without events or faults",
          "[group-psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
  const CharacterId a = spawnIn(world, neutral, fx.roomA, {4.0f, 5.0f});
  const CharacterId b = spawnIn(world, neutral, fx.roomA, {5.0f, 5.0f});
  setFear(world, a, 100);

  // Strip b's component through the entt seam: a is live, b is not — the
  // system must skip b silently and still influence no one.
  entt::entity entity{};
  REQUIRE(EntityRegistry::tokenToEntt(EntityId(b), entity));
  world.entities().enttRegistry().remove<PsychologyState>(entity);
  REQUIRE(findPsychologyState(world, EntityId(b)) == nullptr);
  fx.settle();
  fx.harness.recorder().clear();

  updateGroupFear(world); // must not fault on the component-less b

  // a is unaffected (b could not receive), and nothing was published.
  REQUIRE(fearOf(world, a) == 100);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);

  // The dead are not walked at all.
  REQUIRE(fx.harness.destroy(a) == Status::kOk);
  fx.harness.recorder().clear();
  updateGroupFear(world);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);

  // An empty world: no walk, no events, no fault.
  WorldState empty(kGroupSeed + 7);
  updateGroupFear(empty);
}

// ---------------------------------------------------------------------------
// T15 — The canonical registration runs the group system
// ---------------------------------------------------------------------------

TEST_CASE("group-psychology: installSimulationSystems registers the group "
          "system; a canonical step applies it",
          "[group-psychology]") {
  // The full recipe (the test_simulation.cpp shape): the world-level
  // subscriptions plus the canonical order, now nine systems.
  SimHarness harness(kGroupSeed);
  WorldState &world = harness.world();
  const RoomId room = addRoom(world, roomARing(), "A");
  world.environment().compile(world.blueprint());
  installKnowledge(world);
  installActionExecutor(world);
  installDecisionLoop(world);
  installSimulationSystems(harness.scheduler());

  const AgentDefinitionId neutral = addDefinitionWith(world, "Neutral", 0, 0);
  const CharacterId source =
      spawnIn(world, neutral, room, {4.0f, 5.0f});
  const CharacterId receiver =
      spawnIn(world, neutral, room, {5.0f, 5.0f});
  setFear(world, source, 100);
  world.events().resolve(world);
  harness.recorder().clear();

  // One canonical turn: recovery decays the source, then the group system
  // (registered right after it) lifts the receiver off calm.
  REQUIRE(harness.step() == Status::kOk);

  REQUIRE(fearOf(world, receiver) > 0); // the group system ran
  REQUIRE(fearOf(world, source) < 100); // recovery ran too
}

} // namespace