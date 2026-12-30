// SIM-033: Psychology tests.
//
// Covers the ticket's acceptance criteria — fear responds to perceived
// danger (T6/T15: the accumulation channel is the contract, driven exactly
// as the perception pipeline will; the world-driven scoring shift is the
// decision-side AC), fear can recover over time (T9/T10: the recovery
// tick and the equilibrium model), bravery modifies fear responses (T6's
// no-immunity pin, T14's differential), fear influences objective
// evaluation (T15's damped risk raw and relative shift; the seam cases in
// test_objective_scoring.cpp pin the arithmetic), and fear behaviour is
// reproducible and testable (T13's journal reproduction; every rule is a
// pure function of its value inputs).
//
// Plus the design's posture pins: the validate-once value (T1), the single
// write path's event-only-on-change semantics (T5), the fail-safe query
// battery (T4/T8/T12), the canonical system's ordering and own-state-only
// writes (T11), and the neutral-compatibility guarantee (T16: a fear-silent
// world scores and decides bit-identically to the pre-SIM-033 behaviour).
//
// Plus SIM-107's detection producer battery (the [fear-producers] section
// at the foot of the file): installFearProducers routes ThreatDetected
// through accumulateFear on the spotted character — the ruled magnitude
// end to end, the modulation differential, the cap's silence, the
// validate-first drop, the accumulation-vs-recovery balance, the re-emit
// cadence and the determinism pin.
// See docs/proposals/sim-033-individual-fear.md and
// docs/systems/psychology.md.

#include "barricade/world/psychology.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/objective_scoring.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/personality.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/world_state.hpp"
#include "support/event_recorder.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

// The state is a value type: trivially copyable and copy-constructible
// (the SIM-030/031/032 lesson — the private constexpr default constructor
// and the defaulted friend operator== require it).
static_assert(std::is_trivially_copyable_v<PsychologyState>);
static_assert(std::is_copy_constructible_v<PsychologyState>);

// The dimension vocabulary is exactly one axis today, and the completeness
// machinery is compile-checked (the runtime pins live in T3).
static_assert(kPsychologyDimensionCount == 1u);
static_assert(std::size(kAllPsychologyDimensions) == kPsychologyDimensionCount);

namespace {

constexpr std::uint64_t kPsychologySeed = 0x033C0FFEULL;

// ---------------------------------------------------------------------------
// Fixtures and helpers (the test_physical_condition shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square at the origin (the test_characters.cpp pattern).
std::vector<Vec2> roomARing() { return {{0, 0}, {10, 0}, {10, 10}, {0, 10}}; }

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
/// bravery, which takes \c bravery (the independence probe's shape: one
/// authored axis, everything else average).
std::array<AttributeValue, kAttributeCount>
attributesWithBravery(AttributeValue bravery) {
  std::array<AttributeValue, kAttributeCount> values{};
  values.fill(50);
  values[static_cast<std::size_t>(AttributeKind::kBravery)] = bravery;
  return values;
}

/// A tendency array with every trait at the neutral 0 except emotional
/// stability, which takes \c stability (SIM-031's bipolar axis: positive =
/// composed, negative = reactive).
std::array<PersonalityTendency, kPersonalityTraitCount>
personalityWithStability(PersonalityTendency stability) {
  std::array<PersonalityTendency, kPersonalityTraitCount> values{};
  values.fill(0);
  values[static_cast<std::size_t>(PersonalityTraitKind::kEmotionalStability)] =
      stability;
  return values;
}

/// Add a character definition with the given authored bravery and
/// emotional stability; returns its id.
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
CharacterId spawnGuard(WorldState &world, AgentDefinitionId def, RoomId room,
                       Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
  return id;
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

/// Bit-exact float equality (the test_objective_scoring.cpp shape — memcmp
/// compares what the bits say; ±0.0 is the only distinction it waves
/// through, and none of these tests produce one).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// \brief The lightweight world: one room (A) and a neutral "Hero"
///   definition (bravery 0, stability 0 — undamped accumulation, base
///   recovery) with one spawned character. No doors, no compile — the
///   unit/system tests never need them.
struct Fixture {
  SimHarness harness;
  RoomId roomA;
  AgentDefinitionId hero;
  CharacterId heroId;

  Fixture() : harness(kPsychologySeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomARing(), "A");
    hero = addDefinitionWith(world, "Hero", 0, 0);
    heroId = spawnGuard(world, hero, roomA, {5.0f, 5.0f});
    // Flush the spawns' events: a clean baseline (the settle() shape).
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }

  /// Deliver the queued events (the phase-5 semantics) so the recorder's
  /// log reflects them — the recorder reads delivered events only (the
  /// physical-condition suite's resolve-before-count pattern).
  void settle() { world().events().resolve(world()); }
};

// ---------------------------------------------------------------------------
// T1 — The validate-once value
// ---------------------------------------------------------------------------

TEST_CASE("psychology: tryCreate rejects out of range, calm is the floor, "
          "constexpr construction holds",
          "[psychology]") {
  // Out-of-range input is rejected, never repaired (the tryCreate posture).
  REQUIRE_FALSE(PsychologyState::tryCreate(-1).has_value());
  REQUIRE_FALSE(PsychologyState::tryCreate(kMinPsychologyValue - 1).has_value());
  REQUIRE_FALSE(PsychologyState::tryCreate(kMaxPsychologyValue + 1).has_value());
  REQUIRE_FALSE(PsychologyState::tryCreate(std::numeric_limits<PsychologyValue>::min()).has_value());
  REQUIRE_FALSE(
      PsychologyState::tryCreate(std::numeric_limits<PsychologyValue>::max())
          .has_value());

  // In-range constructs; the bounds themselves are valid.
  REQUIRE(PsychologyState::tryCreate(kMinPsychologyValue).has_value());
  REQUIRE(PsychologyState::tryCreate(kMaxPsychologyValue).has_value());
  REQUIRE(PsychologyState::tryCreate(50).has_value());

  // calm() is the spawn default and equals tryCreate(0) exactly.
  const auto zero = PsychologyState::tryCreate(0);
  REQUIRE(zero.has_value());
  REQUIRE(PsychologyState::calm() == *zero);
  REQUIRE(PsychologyState::calm().get(PsychologyDimension::kFear) ==
          kMinPsychologyValue);

  // The literal-type discipline: constexpr construction compiles and the
  // value is usable in constant expressions (SIM-030's build lesson).
  constexpr PsychologyState untroubled = PsychologyState::calm();
  static_assert(untroubled.get(PsychologyDimension::kFear) ==
                    kMinPsychologyValue,
                "calm() must be usable in constant expressions");

  // Equality pins (the house posture).
  REQUIRE(PsychologyState::tryCreate(37) == PsychologyState::tryCreate(37));
  REQUIRE_FALSE(PsychologyState::tryCreate(37) ==
                PsychologyState::tryCreate(38));
}

// ---------------------------------------------------------------------------
// T2 — The clamped value rule
// ---------------------------------------------------------------------------

TEST_CASE("psychology: withDelta clamps at both bounds, is overflow-safe "
          "and pure",
          "[psychology]") {
  const PsychologyState calm = PsychologyState::calm();
  const PsychologyState full = *PsychologyState::tryCreate(100);

  // Plain moves.
  REQUIRE(calm.withDelta(PsychologyDimension::kFear, 30)
              .get(PsychologyDimension::kFear) == 30);
  REQUIRE(full.withDelta(PsychologyDimension::kFear, -30)
              .get(PsychologyDimension::kFear) == 70);

  // The boundaries: drift lands at the bound, never past it.
  REQUIRE(calm.withDelta(PsychologyDimension::kFear, -5) == calm);
  REQUIRE(full.withDelta(PsychologyDimension::kFear, 5) == full);
  REQUIRE(calm.withDelta(PsychologyDimension::kFear, 1000) == full);

  // Overflow-safe: the comparison is against the distance to the bound,
  // never value + delta (the test battery pins the extremes).
  REQUIRE(full.withDelta(PsychologyDimension::kFear,
                         std::numeric_limits<PsychologyValue>::max()) == full);
  REQUIRE(calm.withDelta(PsychologyDimension::kFear,
                         std::numeric_limits<PsychologyValue>::min()) == calm);

  // Purity: the rule writes nothing — the original is untouched.
  const PsychologyState base = PsychologyState::calm();
  (void)base.withDelta(PsychologyDimension::kFear, 42);
  REQUIRE(base.get(PsychologyDimension::kFear) == kMinPsychologyValue);
}

// ---------------------------------------------------------------------------
// T3 — The dimension vocabulary
// ---------------------------------------------------------------------------

TEST_CASE("psychology: the dimension vocabulary is complete — one axis "
          "today, the array iterates it",
          "[psychology]") {
  // The runtime pin of the compile-checked array.
  REQUIRE(kAllPsychologyDimensions[0] == PsychologyDimension::kFear);

  // Every dimension in the array indexes the state in range (the coverage
  // follows any added axis automatically).
  const PsychologyState state = PsychologyState::calm();
  for (const PsychologyDimension dimension : kAllPsychologyDimensions) {
    const PsychologyValue value = state.get(dimension);
    REQUIRE(value >= kMinPsychologyValue);
    REQUIRE(value <= kMaxPsychologyValue);
  }
}

// ---------------------------------------------------------------------------
// T4 — Spawn attaches; the query is fail-safe at every step
// ---------------------------------------------------------------------------

TEST_CASE("psychology: spawnCharacter attaches the calm state; "
          "findPsychologyState is null at every fail-safe step",
          "[psychology]") {
  Fixture fx;

  // The spawn default: attached, calm, in range.
  const PsychologyState *state = findPsychologyState(fx.world(), fx.heroId);
  REQUIRE(state != nullptr);
  REQUIRE(*state == PsychologyState::calm());
  REQUIRE(state->get(PsychologyDimension::kFear) == 0);

  // The default-constructed id is the invalid sentinel: null at the first
  // step.
  REQUIRE(findPsychologyState(fx.world(), EntityId{}) == nullptr);

  // A valid-but-unissued raw: null (the registry does not know it).
  REQUIRE(findPsychologyState(fx.world(), EntityId(9999)) == nullptr);

  // A live entity without the component (a bare harness spawn carries no
  // CharacterState): null at the kind guard.
  const EntityId bare = fx.harness.spawn();
  REQUIRE(findPsychologyState(fx.world(), bare) == nullptr);

  // A foreign world's token: the house posture (SIM-031 T7 — liveness is
  // per-registry). The aliasing entity in the other world carries no
  // character components — the kind guard keeps the answer null.
  {
    SimHarness other(kPsychologySeed + 1);
    const EntityId aliased = other.world().entities().create();
    REQUIRE(aliased.raw() == fx.heroId.raw());
    REQUIRE(other.world().entities().valid(fx.heroId)); // live — in other
    REQUIRE(findPsychologyState(other.world(), fx.heroId) == nullptr);
  }

  // A destroyed character: stale token answers null (the sweep path).
  REQUIRE(fx.harness.destroy(fx.heroId) == Status::kOk);
  REQUIRE(findPsychologyState(fx.world(), fx.heroId) == nullptr);
}

// ---------------------------------------------------------------------------
// T5 — The write path
// ---------------------------------------------------------------------------

TEST_CASE("psychology: applyPsychologyDelta — validate-first, clamped, "
          "event-only-on-change",
          "[psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  // Invalid and unissued tokens: kFailure, no state change, no event.
  REQUIRE(applyPsychologyDelta(world, CharacterId(9999),
                               PsychologyDimension::kFear, 10) ==
          Status::kFailure);
  // A floor no-op: kOk, nothing moved, nothing announced (the event's
  // name is a promise that something changed).
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               -5) == Status::kOk);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 0);

  // A live entity without CharacterState (the kind guard): a raw value
  // that aliases no character is rejected — the bare spawn's handle does
  // not carry the character components.
  const EntityId bare = fx.harness.spawn();
  REQUIRE(applyPsychologyDelta(world, CharacterId(bare.raw()),
                               PsychologyDimension::kFear, 10) ==
          Status::kFailure);

  // The move: 0 → 30, one event straddling the change.
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               30) == Status::kOk);
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 30);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 1u);

  // The clamp: +100 from 30 lands at the cap, the event says after = 100.
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               100) == Status::kOk);
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 100);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 2u);

  // Event-only-on-change: at the cap, further rise is a silent no-op.
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               5) == Status::kOk);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 2u); // unchanged

  // The fall: 100 → 0 with the event straddling it; then the floor no-op
  // (three events total: 0→30, 30→100, 100→0).
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               -100) == Status::kOk);
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 0);
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               -5) == Status::kOk);
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 0);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 3u);

  // The payload exactness: a fresh sequence's single event straddles the
  // change exactly (before/after are the in-range values).
  fx.harness.recorder().clear();
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               42) == Status::kOk);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 1u);
  for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
    if (const auto *e = std::get_if<PsychologyChanged>(&entry.event)) {
      REQUIRE(e->agent == EntityId(fx.heroId));
      REQUIRE(e->dimension == PsychologyDimension::kFear);
      REQUIRE(e->before == 0);
      REQUIRE(e->after == 42);
    }
  }
}

// ---------------------------------------------------------------------------
// T6 — The accumulation channel
// ---------------------------------------------------------------------------

TEST_CASE("psychology: accumulateFear — the rule-modulated channel; "
          "bravery damps without immunity; stability signs it",
          "[psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  // The input contract: negative and out-of-range signals are rejected
  // whole — no write, no event.
  REQUIRE(accumulateFear(world, fx.heroId, -1) == Status::kFailure);
  REQUIRE(accumulateFear(world, fx.heroId, 101) == Status::kFailure);
  REQUIRE(accumulateFear(world, CharacterId(9999), 10) == Status::kFailure);
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 0);

  // The neutral character (bravery 0, stability 0): signal passes through
  // undamped — 40 in, 40 on the state.
  REQUIRE(accumulateFear(world, fx.heroId, 40) == Status::kOk);
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 40);

  // The pure rule, pinned directly (the modulation arithmetic):
  //   effective = signal × (1 − bravery × 0.75) × (1 − stability × 0.5)
  REQUIRE(bitsEqual(accumulateFearDelta(40, 0.0f, 0.0f), 40.0f));
  REQUIRE(bitsEqual(accumulateFearDelta(40, 0.5f, 0.0f), 25.0f));
  REQUIRE(bitsEqual(accumulateFearDelta(40, 1.0f, 0.0f), 10.0f));
  REQUIRE(bitsEqual(accumulateFearDelta(40, 0.0f, 1.0f), 20.0f));
  REQUIRE(bitsEqual(accumulateFearDelta(40, 0.0f, -1.0f), 60.0f));
  // Rounding: 31 × (1 − 0.3×0.75) = 24.025 → 24 (half away from zero).
  REQUIRE(bitsEqual(accumulateFearDelta(31, 0.3f, 0.0f), 24.025f));

  // The no-immunity pin, end-to-end: a bravery-100 character accumulates
  // a quarter of the signal — never zero.
  {
    AgentDefinitionId brave =
        addDefinitionWith(world, "Brave", 100, 0);
    CharacterId hero;
    REQUIRE(spawnCharacter(world, brave, fx.roomA, {3.0f, 5.0f}, hero) ==
            Status::kOk);
    REQUIRE(accumulateFear(world, hero, 40) == Status::kOk);
    const PsychologyValue fear =
        findPsychologyState(world, hero)->get(PsychologyDimension::kFear);
    REQUIRE(fear == 10); // 40 × (1 − 1.0×0.75) — strictly positive.
    REQUIRE(fear > 0);   // the ticket's AC, stated as arithmetic.
  }

  // The stability signs: composed (+100) halves, reactive (−100) and a
  // half — symmetric around the neutral, end-to-end.
  {
    AgentDefinitionId composed =
        addDefinitionWith(world, "Composed", 0, 100);
    AgentDefinitionId reactive =
        addDefinitionWith(world, "Reactive", 0, -100);
    CharacterId calmOne;
    CharacterId jittery;
    REQUIRE(spawnCharacter(world, composed, fx.roomA, {3.0f, 5.0f},
                           calmOne) == Status::kOk);
    REQUIRE(spawnCharacter(world, reactive, fx.roomA, {7.0f, 5.0f},
                           jittery) == Status::kOk);
    REQUIRE(accumulateFear(world, calmOne, 40) == Status::kOk);
    REQUIRE(accumulateFear(world, jittery, 40) == Status::kOk);
    REQUIRE(findPsychologyState(world, calmOne)
                ->get(PsychologyDimension::kFear) == 20);
    REQUIRE(findPsychologyState(world, jittery)
                ->get(PsychologyDimension::kFear) == 60);
  }

  // The channel routes through the write path: the events published are
  // PsychologyChanged, one per successful accumulation (settle delivers
  // the queue — the recorder reads delivered events).
  fx.settle();
  fx.harness.recorder().clear(); // clean baseline: earlier events delivered-and-dropped
  REQUIRE(accumulateFear(world, fx.heroId, 10) == Status::kOk);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 1u);
  // The cap: a signal that would carry fear past 100 lands at 100 (the
  // write path's clamping), still announced.
  REQUIRE(accumulateFear(world, fx.heroId, 100) == Status::kOk);
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 100);
}

// ---------------------------------------------------------------------------
// T7 — The recovery rule
// ---------------------------------------------------------------------------

TEST_CASE("psychology: fearRecoveryPerTurn — the pure table; recovery is "
          "structural across the whole authored space",
          "[psychology]") {
  // The pinned corners (recovery = round(5 × (1+s×0.5) × (1+b×0.5))):
  REQUIRE(fearRecoveryPerTurn(0.0f, 0.0f) == 5);   // neutral
  REQUIRE(fearRecoveryPerTurn(1.0f, 0.0f) == 8);   // 7.5 → 8
  REQUIRE(fearRecoveryPerTurn(0.0f, 1.0f) == 8);   // 7.5 → 8
  REQUIRE(fearRecoveryPerTurn(1.0f, 1.0f) == 11);  // 11.25 → 11
  REQUIRE(fearRecoveryPerTurn(0.0f, -1.0f) == 3);  // 2.5 → 3 (worst)
  REQUIRE(fearRecoveryPerTurn(1.0f, -1.0f) == 4);  // 3.75 → 4

  // The structural pin: recovery ≥ 1 for every authored bravery/stability
  // (eventual recovery is a constant-range fact, not a floor-hack) — and
  // the [3, 11] envelope over a dense sweep.
  for (int b = 0; b <= 100; b += 5) {
    for (int s = -100; s <= 100; s += 5) {
      const PsychologyValue recovery =
          fearRecoveryPerTurn(static_cast<float>(b) / 100.0f,
                              static_cast<float>(s) / 100.0f);
      REQUIRE(recovery >= 3);
      REQUIRE(recovery <= 11);
    }
  }

  // Monotonicity: more bravery or more stability never recovers slower.
  for (int s = -100; s <= 100; s += 25) {
    PsychologyValue previous = 0;
    for (int b = 0; b <= 100; b += 25) {
      const PsychologyValue recovery =
          fearRecoveryPerTurn(static_cast<float>(b) / 100.0f,
                              static_cast<float>(s) / 100.0f);
      REQUIRE(recovery >= previous);
      previous = recovery;
    }
  }

  // Determinism: the same inputs answer the same, repeatedly.
  REQUIRE(fearRecoveryPerTurn(0.37f, -0.62f) ==
          fearRecoveryPerTurn(0.37f, -0.62f));
}

// ---------------------------------------------------------------------------
// T8 — The seam resolver
// ---------------------------------------------------------------------------

TEST_CASE("psychology: fearFraction — fail-closed 0.0f, exact fear/100 "
          "otherwise",
          "[psychology]") {
  Fixture fx;
  WorldState &world = fx.world();

  // Calm is the neutral fraction.
  REQUIRE(bitsEqual(fearFraction(world, fx.heroId), 0.0f));

  // The conversion is exact over the scale.
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               50) == Status::kOk);
  REQUIRE(bitsEqual(fearFraction(world, fx.heroId), 0.5f));
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               50) == Status::kOk);
  REQUIRE(bitsEqual(fearFraction(world, fx.heroId), 1.0f));

  // Fail-closed at every step where the component cannot be resolved: the
  // neutral fraction — an agent without psychology modulates nothing.
  REQUIRE(bitsEqual(fearFraction(world, EntityId{}), 0.0f));
  REQUIRE(bitsEqual(fearFraction(world, EntityId(9999)), 0.0f));
  const EntityId bare = fx.harness.spawn();
  REQUIRE(bitsEqual(fearFraction(world, bare), 0.0f));
  REQUIRE(fx.harness.destroy(fx.heroId) == Status::kOk);
  REQUIRE(bitsEqual(fearFraction(world, fx.heroId), 0.0f));
}

// ---------------------------------------------------------------------------
// T9 — The system: recovery to calm
// ---------------------------------------------------------------------------

TEST_CASE("fear-system: updateFear decays fear to calm; the events match "
          "the movement exactly",
          "[fear-system]") {
  Fixture fx;
  WorldState &world = fx.world();

  // Fill to the cap (one event: 0 → 100); deliver and drop it for a
  // clean baseline.
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               100) == Status::kOk);
  fx.settle();
  fx.harness.recorder().clear();

  // The neutral hero (bravery 0, stability 0) recovers 5 per turn: 20
  // turns carry 100 → 0, one event per move.
  for (int i = 0; i < 20; ++i) {
    updateFear(world);
  }
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 0);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 20u);

  // The last event lands at 0; the 21st turn is a silent no-op (the
  // write path's event-only-on-change at the floor).
  bool sawFloor = false;
  for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
    if (const auto *e = std::get_if<PsychologyChanged>(&entry.event)) {
      REQUIRE(e->after >= 0);
      if (e->after == 0) {
        sawFloor = true;
      }
    }
  }
  REQUIRE(sawFloor);
  const std::size_t before = countPsychEvents(fx.harness.recorder());
  updateFear(world);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == before);
}

// ---------------------------------------------------------------------------
// T10 — The equilibrium model
// ---------------------------------------------------------------------------

TEST_CASE("fear-system: sustained accumulation holds fear at the balance; "
          "silence resumes the decay",
          "[fear-system]") {
  Fixture fx;
  WorldState &world = fx.world();

  // The neutral hero: +10 accumulated per turn, −5 recovered per turn —
  // net +5 per turn until the cap pins the cycle at [95, 100]: the
  // accumulation lands at the cap, the recovery steps one down.
  for (int i = 0; i < 20; ++i) {
    REQUIRE(accumulateFear(world, fx.heroId, 10) == Status::kOk);
    updateFear(world);
  }
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 95);

  // The clamp semantics at the boundary: force to the cap, then a further
  // rise is a silent no-op (the event's name is a promise).
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               100) == Status::kOk); // 95 → 100
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 100);
  fx.settle();
  fx.harness.recorder().clear(); // clean baseline
  REQUIRE(accumulateFear(world, fx.heroId, 10) == Status::kOk);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u); // clamped: no move
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 100);

  // Silence: the producer falls silent — the decay runs to calm (twenty
  // ticks carry 100 → 0).
  for (int i = 0; i < 20; ++i) {
    updateFear(world);
  }
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 0);
}

// ---------------------------------------------------------------------------
// T11 — Ordering and own-state-only writes
// ---------------------------------------------------------------------------

TEST_CASE("fear-system: updateFear walks ascending token order and writes "
          "only the processed agent's state",
          "[fear-system]") {
  Fixture fx;
  WorldState &world = fx.world();

  // A second character spawned after the hero: tokens are monotonically
  // allocated, so the hero's token is lower — the walk meets it first.
  const CharacterId second =
      spawnGuard(world, fx.hero, fx.roomA, {7.0f, 5.0f});
  REQUIRE(EntityId(fx.heroId) < EntityId(second));

  // Asymmetric fear: 70 on the hero, 30 on the second.
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               70) == Status::kOk);
  REQUIRE(applyPsychologyDelta(world, second, PsychologyDimension::kFear,
                               30) == Status::kOk);
  fx.settle();
  fx.harness.recorder().clear(); // clean baseline: the setup events dropped

  updateFear(world);

  // Both decayed by the neutral recovery — own-state-only: neither agent's
  // write touched the other.
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 65);
  REQUIRE(findPsychologyState(world, second)
              ->get(PsychologyDimension::kFear) == 25);

  // The event stream is in walk order: the hero's event first.
  fx.settle();
  std::vector<EntityId> movers;
  for (const EventRecorder::Entry &entry : fx.harness.recorder().entries()) {
    if (const auto *e = std::get_if<PsychologyChanged>(&entry.event)) {
      movers.push_back(e->agent);
    }
  }
  REQUIRE(movers.size() == 2u);
  REQUIRE(movers[0] == EntityId(fx.heroId));
  REQUIRE(movers[1] == EntityId(second));
}

// ---------------------------------------------------------------------------
// T12 — The system skips what it cannot resolve
// ---------------------------------------------------------------------------

TEST_CASE("fear-system: updateFear skips the component-less and the dead "
          "without events or faults",
          "[fear-system]") {
  Fixture fx;
  WorldState &world = fx.world();

  // Strip the hero's component through the entt seam: the character is
  // live, the component is gone — the system must skip it silently.
  entt::entity entity{};
  REQUIRE(EntityRegistry::tokenToEntt(EntityId(fx.heroId), entity));
  world.entities().enttRegistry().remove<PsychologyState>(entity);
  REQUIRE(findPsychologyState(world, fx.heroId) == nullptr);

  // A second, intact character keeps its state.
  const CharacterId second =
      spawnGuard(world, fx.hero, fx.roomA, {7.0f, 5.0f});
  REQUIRE(applyPsychologyDelta(world, second, PsychologyDimension::kFear,
                               40) == Status::kOk);
  fx.settle();
  fx.harness.recorder().clear(); // clean baseline: the 0→40 event dropped

  updateFear(world); // must not fault on the component-less hero
  REQUIRE(findPsychologyState(world, second)
              ->get(PsychologyDimension::kFear) == 35);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 1u); // only the second

  // The dead are not walked at all (the view is over live CharacterState).
  REQUIRE(fx.harness.destroy(second) == Status::kOk);
  fx.harness.recorder().clear();
  updateFear(world);
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);

  // An empty world: no walk, no events, no fault.
  WorldState empty(kPsychologySeed + 7);
  updateFear(empty);
}

// ---------------------------------------------------------------------------
// T13 — Reproducibility
// ---------------------------------------------------------------------------

TEST_CASE("fear-system: same seed + same journal ⇒ same state and event "
          "stream",
          "[fear-system]") {
  // The journal: a fixed sequence of accumulations and recovery turns,
  // run on a given harness (the fixture is non-movable, so the journal
  // takes the harness by reference rather than returning one).
  auto runJournal = [](SimHarness &harness) {
    WorldState &world = harness.world();
    const RoomId room = addRoom(world, roomARing(), "A");
    const AgentDefinitionId def = addDefinitionWith(world, "Hero", 30, -20);
    CharacterId hero;
    REQUIRE(spawnCharacter(world, def, room, {5.0f, 5.0f}, hero) ==
            Status::kOk);
    world.events().resolve(world);
    harness.recorder().clear();

    REQUIRE(accumulateFear(world, hero, 40) == Status::kOk);
    REQUIRE(accumulateFear(world, hero, 20) == Status::kOk);
    updateFear(world);
    updateFear(world);
    REQUIRE(accumulateFear(world, hero, 60) == Status::kOk);
    updateFear(world);
    updateFear(world);
    updateFear(world);
    // Deliver the journal's events — the recorder reads delivered
    // events, so the comparison streams must be settled.
    world.events().resolve(world);
  };

  SimHarness first(kPsychologySeed);
  SimHarness second(kPsychologySeed);
  runJournal(first);
  runJournal(second);

  // The final states agree: read the live character's fear in each world
  // by walking the view (the systems' own enumeration).
  auto liveFear = [](const WorldState &world) {
    const auto &registry = world.entities().enttRegistry();
    auto view = registry.view<CharacterState>();
    std::vector<PsychologyValue> fears;
    for (const entt::entity entity : view) {
      const PsychologyState *state = registry.try_get<PsychologyState>(entity);
      fears.push_back(state == nullptr
                          ? -1
                          : state->get(PsychologyDimension::kFear));
    }
    return fears;
  };
  const std::vector<PsychologyValue> fearsFirst = liveFear(first.world());
  const std::vector<PsychologyValue> fearsSecond = liveFear(second.world());
  REQUIRE(fearsFirst == fearsSecond);
  REQUIRE_FALSE(fearsFirst.empty());
  REQUIRE(fearsFirst[0] > 0); // the journal left fear on the state

  // The event streams agree, entry for entry (variant index; and for the
  // psychology events, the full payload).
  const auto &logFirst = first.recorder().entries();
  const auto &logSecond = second.recorder().entries();
  REQUIRE(logFirst.size() == logSecond.size());
  for (std::size_t i = 0; i < logFirst.size(); ++i) {
    const EventRecorder::Entry &a = logFirst.at(i);
    const EventRecorder::Entry &b = logSecond.at(i);
    REQUIRE(a.event.index() == b.event.index());
    if (const auto *ea = std::get_if<PsychologyChanged>(&a.event)) {
      const auto *eb = std::get_if<PsychologyChanged>(&b.event);
      REQUIRE(eb != nullptr);
      REQUIRE(ea->agent == eb->agent);
      REQUIRE(ea->dimension == eb->dimension);
      REQUIRE(ea->before == eb->before);
      REQUIRE(ea->after == eb->after);
    }
  }
}

// ---------------------------------------------------------------------------
// T14 — The bravery differential, end to end
// ---------------------------------------------------------------------------

TEST_CASE("fear-scenario: bravery differentiates the response — the same "
          "signal, different fear, different recovery",
          "[fear-scenario]") {
  Fixture fx;
  WorldState &world = fx.world();

  // Two characters, one room, identical except bravery.
  const AgentDefinitionId brave =
      addDefinitionWith(world, "Brave", 100, 0);
  const AgentDefinitionId timid =
      addDefinitionWith(world, "Timid", 0, 0);
  const CharacterId braveId =
      spawnGuard(world, brave, fx.roomA, {3.0f, 5.0f});
  const CharacterId timidId = spawnGuard(world, timid, fx.roomA, {7.0f, 5.0f});

  // The same perceived danger, signal 40.
  REQUIRE(accumulateFear(world, braveId, 40) == Status::kOk);
  REQUIRE(accumulateFear(world, timidId, 40) == Status::kOk);
  REQUIRE(findPsychologyState(world, braveId)
              ->get(PsychologyDimension::kFear) == 10); // damped by bravery
  REQUIRE(findPsychologyState(world, timidId)
              ->get(PsychologyDimension::kFear) == 40); // undamped

  // One recovery turn: the brave recover faster (5 × 1.5 = 7.5 → 8) than
  // the timid (5) — the differential survives the tick.
  updateFear(world);
  REQUIRE(findPsychologyState(world, braveId)
              ->get(PsychologyDimension::kFear) == 2);
  REQUIRE(findPsychologyState(world, timidId)
              ->get(PsychologyDimension::kFear) == 35);
}

// ---------------------------------------------------------------------------
// T15 — Fear influences objective evaluation, world-driven
// ---------------------------------------------------------------------------

TEST_CASE("fear-scenario: fear damps the risk factor in the world-driven "
          "scoring — risky goals weigh less as fear rises",
          "[fear-scenario]") {
  Fixture fx;
  WorldState &world = fx.world();

  // Hold a safe goal (kStay, primary) and a risky one (kInvestigate,
  // secondary) — the two types whose risk priors differ most (0.1 vs 0.6).
  ObjectiveId stayId;
  REQUIRE(world.objectives().insertObjective(
              world, fx.heroId,
              [] {
                ObjectiveDefinition def;
                def.type = ObjectiveType::kStay;
                return def;
              }(),
              StayTarget{}, ObjectiveSource::kPlayer, 0.6f, stayId) ==
          ObjectiveInsertResult::kInserted);
  ObjectiveId investigateId;
  REQUIRE(world.objectives().insertObjective(
              world, fx.heroId,
              [] {
                ObjectiveDefinition def;
                def.type = ObjectiveType::kInvestigate;
                return def;
              }(),
              PointTarget{Vec2{1.0f, 2.0f}}, ObjectiveSource::kPlayer, 0.5f,
              investigateId) == ObjectiveInsertResult::kInserted);

  const std::size_t riskF =
      static_cast<std::size_t>(UtilityFactor::kRisk);

  // Collect the set (read-only) and locate the investigate entry — the
  // held half is in slot order (primary first), so the chain's flattened
  // scores line up with it.
  const ObjectiveCandidateSet set = collectObjectiveCandidates(world, fx.heroId);
  REQUIRE(set.held.size() == 2u);
  std::size_t investigateIndex = set.held.size();
  for (std::size_t i = 0; i < set.held.size(); ++i) {
    if (set.held[i].instance.definition.type == ObjectiveType::kInvestigate) {
      investigateIndex = i;
    }
  }
  REQUIRE(investigateIndex < set.held.size());

  // Calm: the risk raw is the un-damped prior (0.6 for investigate).
  const ObjectiveScoreSet calm =
      scoreObjectiveSet(set, kDefaultEvaluationTerms,
                        EvaluationContext{fearFraction(world, fx.heroId)});
  REQUIRE(bitsEqual(fearFraction(world, fx.heroId), 0.0f));
  REQUIRE(bitsEqual(calm.held[investigateIndex].factors[riskF].raw, 0.6f));

  // The perceived danger: signal 100 on the bravery-0 hero lands at the
  // cap — the world now carries full fear.
  REQUIRE(accumulateFear(world, fx.heroId, 100) == Status::kOk);
  REQUIRE(bitsEqual(fearFraction(world, fx.heroId), 1.0f));

  // The world-driven scoring: the resolver feeds the context, the risk
  // raw damps to a quarter (0.6 × (1 − 1.0×0.75) = 0.15 — exact: 0.25 is
  // a power of two), and the total drops.
  const ObjectiveScoreSet frightened =
      scoreObjectiveSet(set, kDefaultEvaluationTerms,
                        EvaluationContext{fearFraction(world, fx.heroId)});
  REQUIRE(bitsEqual(frightened.held[investigateIndex].factors[riskF].raw,
                    0.15f));
  REQUIRE(frightened.held[investigateIndex].total <
          calm.held[investigateIndex].total);

  // The relative shift: the risky goal loses more than the safe one —
  // selection tilts toward safety (the AC's "influences evaluation",
  // stated as arithmetic). The other held entry is the safe one (stay).
  const std::size_t otherIndex = investigateIndex == 0 ? 1u : 0u;
  const float gapCalm =
      calm.held[investigateIndex].total - calm.held[otherIndex].total;
  const float gapFrightened = frightened.held[investigateIndex].total -
                              frightened.held[otherIndex].total;
  REQUIRE(gapFrightened < gapCalm);

  // The chain wiring: the traced chain resolves the world's fear into the
  // context itself — its recorded scores carry the damped raw. SIM-036:
  // the chain resolves the agent's attribute set too, so the manual
  // comparison mirrors the full resolution (fear + attributes): the
  // hand-computed 0.15f above is the scorer's arithmetic under a
  // fear-only context; the chain's context is the hero's authored one
  // (bravery 0 → the centred risk multiplier rides along).
  EvaluationContext resolvedContext{fearFraction(world, fx.heroId)};
  if (const AttributeSet *attributes = findAttributeSet(world, fx.heroId)) {
    resolvedContext.attributes = *attributes;
  }
  const ObjectiveScoreSet chainMirror =
      scoreObjectiveSet(set, kDefaultEvaluationTerms, resolvedContext);
  const SelectionDiagnostics pipeline =
      runDecisionSelectionTraced(world, fx.heroId);
  REQUIRE(pipeline.scores.size() ==
          calm.held.size() + calm.generated.size());
  REQUIRE(bitsEqual(pipeline.scores[investigateIndex].factors[riskF].raw,
                    chainMirror.held[investigateIndex].factors[riskF].raw));
}

// ---------------------------------------------------------------------------
// T16 — Neutral compatibility, end to end
// ---------------------------------------------------------------------------

TEST_CASE("fear-scenario: a fear-silent world's chain scores equal the "
          "manual resolution of the same state — SIM-036's attributes ride "
          "the context too",
          "[fear-scenario]") {
  Fixture fx;
  WorldState &world = fx.world();

  // Hold a goal; never write fear.
  ObjectiveId stayId;
  REQUIRE(world.objectives().insertObjective(
              world, fx.heroId,
              [] {
                ObjectiveDefinition def;
                def.type = ObjectiveType::kStay;
                return def;
              }(),
              StayTarget{}, ObjectiveSource::kPlayer, 0.6f, stayId) ==
          ObjectiveInsertResult::kInserted);

  // The manual scoring and the chain's recorded scores agree bit-for-bit —
  // the chain's context resolution mirrors the manual one. SIM-036: the
  // chain resolves the hero's authored attribute set too (the hero is
  // bravery 0 — not neutral), so the manual context carries it; the
  // pre-SIM-033 bit-identity now lives at the formula level (a neutral
  // attribute set is × 1.0f exactly — pinned per domain by the
  // attribute-modifiers suite).
  const ObjectiveCandidateSet set = collectObjectiveCandidates(world, fx.heroId);
  EvaluationContext resolvedContext{fearFraction(world, fx.heroId)};
  if (const AttributeSet *attributes = findAttributeSet(world, fx.heroId)) {
    resolvedContext.attributes = *attributes;
  }
  const ObjectiveScoreSet manual =
      scoreObjectiveSet(set, kDefaultEvaluationTerms, resolvedContext);
  const SelectionDiagnostics pipeline =
      runDecisionSelectionTraced(world, fx.heroId);
  REQUIRE(pipeline.scores.size() >= manual.held.size());
  for (std::size_t i = 0; i < manual.held.size(); ++i) {
    REQUIRE(bitsEqual(pipeline.scores[i].total, manual.held[i].total));
    for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
      REQUIRE(bitsEqual(pipeline.scores[i].factors[f].raw,
                        manual.held[i].factors[f].raw));
      REQUIRE(bitsEqual(pipeline.scores[i].factors[f].weighted,
                        manual.held[i].factors[f].weighted));
    }
  }

  // The fear-silent world is silent: no PsychologyChanged events at all
  // (spawn, collection and the chain publish none — recovery at calm is
  // the write path's no-op).
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);
}

// ---------------------------------------------------------------------------
// T17 — End to end: the system runs within the full step lifecycle
// ---------------------------------------------------------------------------

TEST_CASE("fear-scenario: updateFear runs within the full step lifecycle — "
          "fear decays one recovery per step and the events deliver in "
          "phase 5",
          "[fear-scenario]") {
  SimHarness harness(kPsychologySeed);
  WorldState &world = harness.world();

  // The canonical recipe (the test_simulation.cpp fixture's precedent):
  // the room into the blueprint, the environment compiled for the
  // planner, the bus subscriptions once per world before the first
  // resolve, then the canonical system order — the installed order, not
  // hand-registration. This is the case that pins the registration
  // itself: updateFear sixth of eight, running every step, delivering
  // through phase 5.
  const RoomId room = addRoom(world, roomARing(), "A");
  world.environment().compile(world.blueprint());
  installKnowledge(world);
  installActionExecutor(world);
  installDecisionLoop(world);
  installSimulationSystems(harness.scheduler());

  const AgentDefinitionId def = addDefinitionWith(world, "Hero", 0, 0);
  const CharacterId hero = spawnGuard(world, def, room, {5.0f, 5.0f});
  world.events().resolve(world); // flush the spawn: a clean baseline
  harness.recorder().clear();

  // Write fear: 100 (one event, 0 → 100); deliver and drop it.
  REQUIRE(applyPsychologyDelta(world, hero, PsychologyDimension::kFear,
                               100) == Status::kOk);
  world.events().resolve(world);
  harness.recorder().clear();

  // One full step: the scheduler runs the eight canonical systems —
  // updateFear among them — and phase 5 delivers the event. The neutral
  // hero recovers exactly 5 per turn.
  REQUIRE(harness.step() == Status::kOk);
  REQUIRE(findPsychologyState(world, hero)
              ->get(PsychologyDimension::kFear) == 95);
  const std::vector<PsychologyChanged> first =
      harness.recorder().ofType<PsychologyChanged>();
  REQUIRE(first.size() == 1u);
  REQUIRE(first[0].before == 100);
  REQUIRE(first[0].after == 95);

  // Nineteen more steps carry 95 → 0 (nineteen more events); the floor
  // is reached exactly, never silently mid-step.
  REQUIRE(harness.runSteps(19) == Status::kOk);
  REQUIRE(findPsychologyState(world, hero)
              ->get(PsychologyDimension::kFear) == 0);
  REQUIRE(harness.recorder().ofType<PsychologyChanged>().size() == 20u);

  // Three steps at calm: the recovery lands at the floor — the write
  // path's no-op holds through the full lifecycle (no events, no fault).
  REQUIRE(harness.runSteps(3) == Status::kOk);
  REQUIRE(findPsychologyState(world, hero)
              ->get(PsychologyDimension::kFear) == 0);
  REQUIRE(harness.recorder().ofType<PsychologyChanged>().size() == 20u);
}

// ---------------------------------------------------------------------------
// SIM-107 (SIM-046 Q5-A) — the detection producer: installFearProducers
// subscribes ThreatDetected on the world's bus and routes each event
// through accumulateFear on the event's observer — the SPOTTED character —
// at kThreatDetectedFearSignal (the flagged placeholder). The handler
// never reads the threat payload (accumulateFear validates the observer,
// not the threat), so a minimal world with just the spotted character
// suffices and a raw ThreatId token rides the event. The session-side
// parity pin (the editor's apply path carrying the same install) lives in
// tests/test_sim_session.cpp.
// ---------------------------------------------------------------------------

TEST_CASE("fear-producers: ThreatDetected raises the spotted character's "
          "fear through the channel — the producer rides the existing rule, "
          "not a flat write",
          "[fear-producers]") {
  Fixture fx;
  WorldState &world = fx.world();
  installFearProducers(world); // once per world, before the first resolve

  // The raw threat token: the handler routes on the observer alone (the
  // threat payload is data the producer never reads), so no threat needs
  // spawning for these pins.
  const ThreatId threat{7};

  // The neutral character (bravery 50 → the 0.5 fraction, stability 0):
  //   delta = round(30 × (1 − 0.5×0.75) × (1 − 0×0.5)) = round(18.75) = 19.
  const AgentDefinitionId neutralDef =
      addDefinitionWith(world, "Neutral", 50, 0);
  const CharacterId neutralId =
      spawnGuard(world, neutralDef, fx.roomA, {3.0f, 5.0f});
  fx.settle();
  fx.harness.recorder().clear(); // clean baseline: the spawn's events dropped

  // The detection: publish enqueues, resolve delivers — the producer fires
  // at resolve (the phase-5 semantics; the subscribers run at delivery,
  // not at publication), and the fear lands on the observer.
  world.events().publish(ThreatDetected{threat, neutralId});
  fx.settle();
  // The handler's PsychologyChanged rides the NEXT resolve (the bus
  // snapshots the queue at drain start — a handler's publication affects
  // the next resolution, never the drain in hand), so settle again to
  // deliver the announcement into the recorder.
  fx.settle();

  REQUIRE(findPsychologyState(world, neutralId)
              ->get(PsychologyDimension::kFear) == 19);
  const std::vector<PsychologyChanged> events =
      fx.harness.recorder().ofType<PsychologyChanged>();
  REQUIRE(events.size() == 1u);
  REQUIRE(events[0].agent == EntityId(neutralId));
  REQUIRE(events[0].dimension == PsychologyDimension::kFear);
  REQUIRE(events[0].before == 0);
  REQUIRE(events[0].after == 19);

  // The modulation differentiates — the same signal, two more characters
  // (the producer rides the channel's rule, never a flat write):
  // brave+composed (bravery 100, stability +100):
  //   round(30 × 0.25 × 0.5) = round(3.75) = 4 — damped, never zero (the
  //   channel's no-immunity pin rides the producer). Timid+reactive
  //   (bravery 0, stability −100): round(30 × 1 × 1.5) = 45.
  const AgentDefinitionId composedDef =
      addDefinitionWith(world, "BraveComposed", 100, 100);
  const AgentDefinitionId reactiveDef =
      addDefinitionWith(world, "TimidReactive", 0, -100);
  const CharacterId composedId =
      spawnGuard(world, composedDef, fx.roomA, {5.0f, 3.0f});
  const CharacterId reactiveId =
      spawnGuard(world, reactiveDef, fx.roomA, {7.0f, 5.0f});
  fx.settle();
  fx.harness.recorder().clear();

  world.events().publish(ThreatDetected{threat, composedId});
  world.events().publish(ThreatDetected{threat, reactiveId});
  fx.settle();

  REQUIRE(findPsychologyState(world, composedId)
              ->get(PsychologyDimension::kFear) == 4);
  REQUIRE(findPsychologyState(world, reactiveId)
              ->get(PsychologyDimension::kFear) == 45);
}

TEST_CASE("fear-producers: a detection at the cap is a silent no-op; a "
          "destroyed or unissued observer drops silently",
          "[fear-producers]") {
  Fixture fx;
  WorldState &world = fx.world();
  installFearProducers(world);

  // The cap: fear 100 on the hero (one event), delivered and dropped for
  // a clean baseline; one detection lands at the cap — the write path's
  // event-only-on-change keeps it silent (the producer adds no event rule
  // of its own; the channel routes through applyPsychologyDelta).
  REQUIRE(applyPsychologyDelta(world, fx.heroId, PsychologyDimension::kFear,
                               100) == Status::kOk);
  fx.settle();
  fx.harness.recorder().clear();

  world.events().publish(ThreatDetected{ThreatId{7}, fx.heroId});
  fx.settle();
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 100);
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);

  // The silent drop (the validate-first posture): a destroyed observer and
  // an unissued raw token both answer accumulateFear's kFailure — no
  // write anywhere, no event, no fault. A third publication names the
  // invalid sentinel observer (the default-constructed token).
  const CharacterId doomed =
      spawnGuard(world, fx.hero, fx.roomA, {3.0f, 5.0f});
  fx.settle();
  REQUIRE(fx.harness.destroy(doomed) == Status::kOk);
  fx.harness.recorder().clear();

  world.events().publish(ThreatDetected{ThreatId{7}, doomed});
  world.events().publish(ThreatDetected{ThreatId{7}, CharacterId(9999)});
  world.events().publish(ThreatDetected{});
  fx.settle();
  REQUIRE(countPsychEvents(fx.harness.recorder()) == 0u);
  // The hero is untouched by the drops — no write landed anywhere.
  REQUIRE(findPsychologyState(world, fx.heroId)
              ->get(PsychologyDimension::kFear) == 100);
}

TEST_CASE("fear-producers: a detection then the recovery tick — the "
          "accumulation-vs-recovery dynamics",
          "[fear-producers]") {
  Fixture fx;
  WorldState &world = fx.world();
  installFearProducers(world);

  // The neutral character: one detection lands 19 (round(30 × 0.625));
  // its recovery is round(5 × 1 × 1.25) = 6 — the detection turn nets
  // +13, the balance the equilibrium model names (a producer holding
  // every turn wins over recovery; silence decays).
  const AgentDefinitionId neutralDef =
      addDefinitionWith(world, "Neutral", 50, 0);
  const CharacterId neutralId =
      spawnGuard(world, neutralDef, fx.roomA, {3.0f, 5.0f});
  fx.settle();
  fx.harness.recorder().clear();

  world.events().publish(ThreatDetected{ThreatId{7}, neutralId});
  fx.settle();
  REQUIRE(findPsychologyState(world, neutralId)
              ->get(PsychologyDimension::kFear) == 19);

  // The recovery tick (phase 4 of the turn; called directly here — the
  // file's system tests do the same): 19 → 13, one announced move.
  updateFear(world);
  REQUIRE(findPsychologyState(world, neutralId)
              ->get(PsychologyDimension::kFear) == 13);
  fx.settle();
  const std::vector<PsychologyChanged> events =
      fx.harness.recorder().ofType<PsychologyChanged>();
  REQUIRE(events.size() == 2u); // the detection's 0→19 and the recovery's
  REQUIRE(events[0].before == 0);
  REQUIRE(events[0].after == 19);
  REQUIRE(events[1].before == 19);
  REQUIRE(events[1].after == 13);
}

TEST_CASE("fear-producers: two detections in one resolve accumulate twice — "
          "the re-emit cadence below the cap",
          "[fear-producers]") {
  Fixture fx;
  WorldState &world = fx.world();
  installFearProducers(world);

  const AgentDefinitionId neutralDef =
      addDefinitionWith(world, "Neutral", 50, 0);
  const CharacterId neutralId =
      spawnGuard(world, neutralDef, fx.roomA, {3.0f, 5.0f});
  fx.settle();
  fx.harness.recorder().clear();

  // The emitter's cadence (SIM-033 Q3's "producers falling silent"
  // semantics): perception re-emits every detection, every step — two
  // publications, one resolve: the handler runs per delivery, in
  // publication order, and the fear accumulates twice (19 + 19 = 38,
  // below the cap — both moves announced).
  world.events().publish(ThreatDetected{ThreatId{7}, neutralId});
  world.events().publish(ThreatDetected{ThreatId{7}, neutralId});
  fx.settle();
  // The handlers' PsychologyChanged ride the next resolve (the bus's
  // snapshot rule) — settle again to deliver both announcements.
  fx.settle();
  REQUIRE(findPsychologyState(world, neutralId)
              ->get(PsychologyDimension::kFear) == 38);
  const std::vector<PsychologyChanged> events =
      fx.harness.recorder().ofType<PsychologyChanged>();
  REQUIRE(events.size() == 2u);
  REQUIRE(events[0].before == 0);
  REQUIRE(events[0].after == 19);
  REQUIRE(events[1].before == 19);
  REQUIRE(events[1].after == 38);
}

TEST_CASE("fear-producers: same setup + same publish sequence ⇒ identical "
          "fear values and event streams",
          "[fear-producers]") {
  // The journal: two characters and a fixed detection/recovery sequence,
  // run on a given harness (the T13 shape — the fixture is non-movable,
  // so the journal takes the harness by reference rather than returning
  // one).
  auto runJournal = [](SimHarness &harness) {
    WorldState &world = harness.world();
    const RoomId room = addRoom(world, roomARing(), "A");
    installFearProducers(world);
    const AgentDefinitionId neutralDef =
        addDefinitionWith(world, "Neutral", 50, 0);
    const AgentDefinitionId reactiveDef =
        addDefinitionWith(world, "Reactive", 0, -100);
    CharacterId neutralId;
    CharacterId reactiveId;
    REQUIRE(spawnCharacter(world, neutralDef, room, {3.0f, 5.0f},
                           neutralId) == Status::kOk);
    REQUIRE(spawnCharacter(world, reactiveDef, room, {7.0f, 5.0f},
                           reactiveId) == Status::kOk);
    world.events().resolve(world);
    harness.recorder().clear();

    // The journal: both spotted (the detections deliver, the fear lands:
    // 19 and 45), a recovery turn (19 → 13 and 45 → 42), the neutral
    // re-spotted (13 → 32). The handlers' PsychologyChanged ride the next
    // resolve (the bus's snapshot rule), so the final settle delivers
    // them into the compared stream.
    world.events().publish(ThreatDetected{ThreatId{7}, neutralId});
    world.events().publish(ThreatDetected{ThreatId{7}, reactiveId});
    world.events().resolve(world);
    updateFear(world);
    world.events().publish(ThreatDetected{ThreatId{7}, neutralId});
    world.events().resolve(world);
    world.events().resolve(world);
  };

  SimHarness first(kPsychologySeed);
  SimHarness second(kPsychologySeed);
  runJournal(first);
  runJournal(second);

  // The final states agree (the T13 comparison: read the live characters'
  // fear by walking the view — the systems' own enumeration).
  auto liveFear = [](const WorldState &world) {
    const auto &registry = world.entities().enttRegistry();
    auto view = registry.view<CharacterState>();
    std::vector<PsychologyValue> fears;
    for (const entt::entity entity : view) {
      const PsychologyState *state = registry.try_get<PsychologyState>(entity);
      fears.push_back(state == nullptr
                          ? -1
                          : state->get(PsychologyDimension::kFear));
    }
    return fears;
  };
  const std::vector<PsychologyValue> fearsFirst = liveFear(first.world());
  const std::vector<PsychologyValue> fearsSecond = liveFear(second.world());
  REQUIRE(fearsFirst == fearsSecond);
  REQUIRE(fearsFirst.size() == 2u);
  // The exact arithmetic, order-independent (the view's order is entt's):
  // the neutral 19 − 6 + 19 = 32; the reactive 45 − 3 = 42.
  std::vector<PsychologyValue> sorted = fearsFirst;
  std::sort(sorted.begin(), sorted.end());
  REQUIRE(sorted[0] == 32);
  REQUIRE(sorted[1] == 42);

  // The event streams agree, entry for entry (variant index; and for the
  // two payload types under test, the full payload).
  const auto &logFirst = first.recorder().entries();
  const auto &logSecond = second.recorder().entries();
  REQUIRE(logFirst.size() == logSecond.size());
  REQUIRE_FALSE(logFirst.empty());
  for (std::size_t i = 0; i < logFirst.size(); ++i) {
    const EventRecorder::Entry &a = logFirst.at(i);
    const EventRecorder::Entry &b = logSecond.at(i);
    REQUIRE(a.event.index() == b.event.index());
    if (const auto *ea = std::get_if<PsychologyChanged>(&a.event)) {
      const auto *eb = std::get_if<PsychologyChanged>(&b.event);
      REQUIRE(eb != nullptr);
      REQUIRE(ea->agent == eb->agent);
      REQUIRE(ea->dimension == eb->dimension);
      REQUIRE(ea->before == eb->before);
      REQUIRE(ea->after == eb->after);
    } else if (const auto *ea = std::get_if<ThreatDetected>(&a.event)) {
      const auto *eb = std::get_if<ThreatDetected>(&b.event);
      REQUIRE(eb != nullptr);
      REQUIRE(ea->threat == eb->threat);
      REQUIRE(ea->observer == eb->observer);
    }
  }
}

} // namespace