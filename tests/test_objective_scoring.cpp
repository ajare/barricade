// SIM-022: Objective utility scoring tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan of
// docs/proposals/sim-022-objective-utility-evaluation.md: each candidate
// receives an explainable utility score (AC1 — case 9's hand-arithmetic
// pin: the breakdown reproduces the total bit-exactly); evaluation
// factors can be tested independently (AC2 — case 2's six per-factor
// pins); the same inputs produce the same score (AC3 — case 8's repeat
// and world-mutation pins, bits not vibes); and the evaluator does not
// inspect information outside the decision context (AC4 — the signatures
// carry no world handle, and case 8's mutation pin varies the world
// underneath a frozen set). Also pins the terms guards (case 1), the
// priority normalisation and the scale (case 3), the urgency seed's
// honest zero (case 4), the per-type tables (case 5), the commitment
// standing order (case 6), the fail-closed normalisation (case 7) and
// the end-to-end mirror with its no-events pin (case 10). See
// docs/systems/objectives.md.

#include "barricade/world/objective_scoring.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <cmath>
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

/// Named seed for the scoring suite (committed tests use explicit named
/// seeds, per the harness convention).
constexpr std::uint64_t kScoringSeed = 0x5C0E155ULL;

// ---------------------------------------------------------------------------
// Structural asserts (the SIM-017/018/019/020/021 pattern continued)
// ---------------------------------------------------------------------------

static_assert(std::is_aggregate_v<PerTypeTerms>,
              "PerTypeTerms must be a plain aggregate — terms are data");
static_assert(std::is_aggregate_v<EvaluationTerms>,
              "EvaluationTerms must be a plain aggregate — the terms "
              "surface is data (SIM-022 D5)");
static_assert(std::is_aggregate_v<FactorTerm>,
              "FactorTerm must be a plain aggregate — the breakdown is data");
static_assert(std::is_aggregate_v<UtilityScore>,
              "UtilityScore must be a plain aggregate — a score is data, "
              "not behaviour");
static_assert(std::is_aggregate_v<ObjectiveScoreSet>,
              "ObjectiveScoreSet must be a pure aggregate — both vectors "
              "are data, supplied by scoring; no ranking (SIM-022 D3)");
static_assert(std::is_trivially_copyable_v<UtilityScore>,
              "UtilityScore must be a plain value: scores are compared by "
              "value and digested bit-exactly (AC3)");
static_assert(std::is_trivially_copyable_v<FactorTerm>,
              "FactorTerm must be a plain value: the breakdown is compared "
              "field-by-field, bit-exactly");
static_assert(std::is_trivially_copyable_v<EvaluationTerms>,
              "EvaluationTerms must be a plain value: the default table is "
              "constexpr data and custom terms copy by value");
static_assert(std::is_trivially_copyable_v<PerTypeTerms>,
              "PerTypeTerms must be a plain value: rows copy by value");

// ---------------------------------------------------------------------------
// Comparison helpers (the bits-not-vibes discipline)
// ---------------------------------------------------------------------------

/// Bit-exact float equality — the determinism suite's comparison (the
/// candidates suite's helper, ported): == would conflate the representations
/// that matter here (±0.0) and wave through NaN; memcmp compares what the
/// bits say.
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// The factor's enum position — the index into weights/factors arrays.
std::size_t factorIndex(UtilityFactor factor) {
  return static_cast<std::size_t>(factor);
}

bool factorEqual(const FactorTerm &a, const FactorTerm &b) {
  return bitsEqual(a.raw, b.raw) && bitsEqual(a.weight, b.weight) &&
         bitsEqual(a.weighted, b.weighted);
}

/// Bit-exact score equality: total + every factor term.
bool scoreEqual(const UtilityScore &a, const UtilityScore &b) {
  if (!bitsEqual(a.total, b.total)) {
    return false;
  }
  for (std::size_t i = 0; i < kUtilityFactorCount; ++i) {
    if (!factorEqual(a.factors[i], b.factors[i])) {
      return false;
    }
  }
  return true;
}

/// The total recomputed from the breakdown's contributions, in enum order
/// — the explainability pin's arithmetic (Σ weighted == total, bit-exact:
/// the scorer sums in enum order, so an independent sum in the same order
/// is bit-identical).
float sumWeightedInEnumOrder(const UtilityScore &score) {
  float sum = 0.0f;
  for (std::size_t i = 0; i < kUtilityFactorCount; ++i) {
    sum += score.factors[i].weighted;
  }
  return sum;
}

// ---------------------------------------------------------------------------
// World-free construction helpers (the scorers read no world state — the
// suite is world-free at its core: aggregates from literals, no fixture)
// ---------------------------------------------------------------------------

/// A definition of the given type with the SIM-017 member defaults and an
/// optional urgency seed (the seed is the urgency factor's only input).
ObjectiveDefinition defOf(ObjectiveType type, float urgencyDefault = 0.0f) {
  ObjectiveDefinition def;
  def.type = type;
  def.urgencyDefault = urgencyDefault;
  return def;
}

/// A target payload of the right kind for \c type. Scoring never reads
/// targets — the values exist to complete the aggregates (the type↔kind
/// triangle makes "right kind" a compile-checked property, not a test's).
ObjectiveTarget targetFor(ObjectiveType type) {
  switch (type) {
  case ObjectiveType::kMoveToLocation:
    return RoomTarget{RoomId{42}};
  case ObjectiveType::kFollow:
    return EntityTarget{EntityId{7}};
  case ObjectiveType::kStay:
    return StayTarget{};
  case ObjectiveType::kInvestigate:
    return PointTarget{Vec2{1.0f, 2.0f}};
  case ObjectiveType::kAvoidArea:
    return AreaTarget{Vec2{3.0f, 4.0f}, 2.0f};
  case ObjectiveType::kAttack:
    return AttackTarget{EntityId{7}};
  case ObjectiveType::kRetreat:
    return RetreatTarget{EntityId{7}};
  case ObjectiveType::kHide:
    return HideTarget{};
  case ObjectiveType::kSearchArea:
    return SearchAreaTarget{Vec2{5.0f, 6.0f}};
  case ObjectiveType::kCount:
    break;
  }
  return StayTarget{}; // Fail-closed: the sentinel never carries a target.
}

/// A value-constructed held entry: an active kInternal instance of \c type
/// with the given committed priority and slot. Scoring reads no world
/// state, so the instance needs no world to be meaningful (ids/owner are
/// placeholders — the scorer never reads them).
ObjectiveEntry heldOf(ObjectiveType type, float priority, ObjectiveSlot slot,
                      float urgencyDefault = 0.0f) {
  ObjectiveEntry entry{};
  entry.instance.id = ObjectiveId{1};
  entry.instance.owner = CharacterId{1};
  entry.instance.definition = defOf(type, urgencyDefault);
  entry.instance.target = targetFor(type);
  entry.instance.status = ObjectiveStatus::kActive;
  entry.instance.progress = 0.0f;
  entry.instance.source = ObjectiveSource::kInternal;
  entry.priority = priority;
  entry.slot = slot;
  return entry;
}

/// A value-constructed generated candidate: \c type's definition, the
/// rule table's provenance, the given table priority and urgency seed.
ObjectiveCandidate genOf(ObjectiveType type, float priority,
                         float urgencyDefault = 0.0f) {
  ObjectiveCandidate candidate{};
  candidate.definition = defOf(type, urgencyDefault);
  candidate.target = targetFor(type);
  candidate.priority = priority;
  candidate.rule = GenerationRuleId::kRemainWithGroup;
  return candidate;
}

/// A copy of the default terms with one per-type row's benefit replaced —
/// the per-factor independence probes (vary one authored number, watch one
/// factor move).
EvaluationTerms termsWithBenefit(ObjectiveType type, float benefit) {
  EvaluationTerms terms = kDefaultEvaluationTerms;
  terms.byType[static_cast<std::size_t>(type)].benefit = benefit;
  return terms;
}

/// A copy of the default terms with one per-type row's risk replaced.
EvaluationTerms termsWithRisk(ObjectiveType type, float risk) {
  EvaluationTerms terms = kDefaultEvaluationTerms;
  terms.byType[static_cast<std::size_t>(type)].risk = risk;
  return terms;
}

/// A copy of the default terms with one per-type row's effort replaced.
EvaluationTerms termsWithEffort(ObjectiveType type, float effort) {
  EvaluationTerms terms = kDefaultEvaluationTerms;
  terms.byType[static_cast<std::size_t>(type)].effort = effort;
  return terms;
}

// ---------------------------------------------------------------------------
// Shape fixtures for the two integration cases (the candidates suite's
// fixture, ported: two rooms + door, alpha/beta/gamma positioned, no
// systems registered — manual control of perception, generation and time).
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

/// alpha {2,5} and beta {8,5} in room A (visible to each other), gamma
/// {15,5} in room B (never visible from A). No systems are registered on
/// the scheduler: perception and generation are called manually, and
/// harness.step() advances time alone.
struct ScoringWorld {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;
  CharacterId alpha; // roomA {2,5}
  CharacterId beta;  // roomA {8,5}
  CharacterId gamma; // roomB {15,5}

  ScoringWorld() : harness(kScoringSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    CharacterId id;
    REQUIRE(spawnCharacter(world, guard, roomA, {2.0f, 5.0f}, id) ==
            Status::kOk);
    alpha = id;
    REQUIRE(spawnCharacter(world, guard, roomA, {8.0f, 5.0f}, id) ==
            Status::kOk);
    beta = id;
    REQUIRE(spawnCharacter(world, guard, roomB, {15.0f, 5.0f}, id) ==
            Status::kOk);
    gamma = id;
    // The belief installer, once per world, before the first resolve (the
    // installKnowledge contract).
    installKnowledge(world);
    // Flush the spawns' EntityCreated so pending() == 0 is a clean
    // baseline for "nothing was published".
    resolveAll();
  }

  WorldState &world() { return harness.world(); }
  const WorldState &world() const { return harness.world(); }
  const EventRecorder &recorder() const { return harness.recorder(); }
  ObjectiveManager &manager() { return harness.world().objectives(); }

  /// Flush every queued event so `pending() == 0` is a clean baseline.
  void resolveAll() { world().events().resolve(world()); }

  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    resolveAll();
    harness.recorder().clear();
  }

  /// One perception pass + resolution: publishes this turn's observations
  /// and installs the beliefs (phase-4 + phase-5, hand-driven).
  void perceiveAndResolve() {
    updatePerception(world());
    resolveAll();
  }

  /// One generation run + resolution: the events a run commits are
  /// delivered (the recorder reads delivered events only).
  void generateAndResolve() {
    generatePersonalObjectives(world());
    resolveAll();
  }

  /// Advance simulation time by \c steps one-second steps with no systems
  /// registered — time moves, beliefs age, nothing else happens.
  void advanceSteps(int steps) {
    for (int i = 0; i < steps; ++i) {
      REQUIRE(harness.step() == Status::kOk);
    }
  }

  /// Insert a kStay objective; REQUIREs kInserted; returns the id.
  ObjectiveId insertStay(CharacterId who, float priority,
                         ObjectiveSource source = ObjectiveSource::kPlayer) {
    ObjectiveId id;
    REQUIRE(manager().insertObjective(world(), who, defOf(ObjectiveType::kStay),
                                      StayTarget{}, source, priority, id) ==
            ObjectiveInsertResult::kInserted);
    return id;
  }

  /// Fill \c who's set to capacity with kPlayer kStay objectives at
  /// in-scale priorities (0.4/0.6/0.8 — inside the [0, 1] scale this
  /// ticket establishes, so the integration pins clean normalisation).
  void fillWithPlayerStays(CharacterId who) {
    insertStay(who, 0.4f);
    insertStay(who, 0.6f);
    insertStay(who, 0.8f);
  }

  /// Destroy \c who's entity; REQUIREs kOk. The established invalidity
  /// construction (the manager/candidates suites' pattern).
  void destroy(CharacterId who) {
    REQUIRE(world().entities().destroy(EntityId(who)) == Status::kOk);
  }
};

/// Count the recorder's delivered entries — the "published nothing" pin's
/// arithmetic (the recorder reads delivered events only; settle() empties
/// the log, so a post-settle count of zero means nothing arrived).
std::size_t countEntries(const EventRecorder &recorder) {
  std::size_t count = 0;
  for ([[maybe_unused]] const auto &entry : recorder.entries()) {
    ++count;
  }
  return count;
}

// ---------------------------------------------------------------------------
// Case 1 — terms structure: the authored values, the guards, the sum
// ---------------------------------------------------------------------------

TEST_CASE("scoring: the default terms carry the authored values and pass "
          "their guards",
          "[scoring]") {
  // The weights, in enum order — every authored number pinned bit-exactly
  // (a terms edit is a deliberate act; the suite makes it visible).
  REQUIRE(bitsEqual(kDefaultEvaluationTerms.weights[factorIndex(UtilityFactor::kPriority)], 0.30f));
  REQUIRE(bitsEqual(kDefaultEvaluationTerms.weights[factorIndex(UtilityFactor::kUrgency)], 0.15f));
  REQUIRE(bitsEqual(kDefaultEvaluationTerms.weights[factorIndex(UtilityFactor::kExpectedBenefit)], 0.20f));
  REQUIRE(bitsEqual(kDefaultEvaluationTerms.weights[factorIndex(UtilityFactor::kRisk)], 0.15f));
  REQUIRE(bitsEqual(kDefaultEvaluationTerms.weights[factorIndex(UtilityFactor::kTimeEffort)], 0.10f));
  REQUIRE(bitsEqual(kDefaultEvaluationTerms.weights[factorIndex(UtilityFactor::kCommitment)], 0.10f));

  // The weight sum: within the guard's tolerance, and pinned to the
  // evaluated value (decimal weights meet binary floats — the suite pins
  // the actual sum, per the proposal's resolved question).
  REQUIRE(kTermsWeightSum(kDefaultEvaluationTerms) >= 1.0f - 1e-5f);
  REQUIRE(kTermsWeightSum(kDefaultEvaluationTerms) <= 1.0f + 1e-5f);
  float expectedSum = 0.0f;
  for (float weight : {0.30f, 0.15f, 0.20f, 0.15f, 0.10f, 0.10f}) {
    expectedSum += weight;
  }
  REQUIRE(bitsEqual(kTermsWeightSum(kDefaultEvaluationTerms), expectedSum));

  // The per-type rows, in kAllObjectiveTypes order — {benefit, risk,
  // effort} per the proposal §3.2's table.
  const PerTypeTerms kExpected[kObjectiveTypeCount] = {
      {0.5f, 0.3f, 0.5f}, {0.7f, 0.4f, 0.4f}, {0.3f, 0.1f, 0.1f},
      {0.6f, 0.6f, 0.7f}, {0.4f, 0.2f, 0.2f},
      // SIM-044 added the attack rows (kAttack, kRetreat); SIM-104
      // retunes kRetreat so the hit-and-run composes — under attack,
      // withdrawal is the top-stakes, top-value goal (every factor adds
      // positively, so a safe-and-cheap row would score below the attack
      // it must displace). SIM-045 adds the concealment rows (kHide,
      // kSearchArea — M2 placeholders). Pinned from the test side;
      // SIM-063 tunes.
      {0.8f, 0.6f, 0.5f}, {1.0f, 0.9f, 0.7f},
      {0.5f, 0.1f, 0.2f}, {0.7f, 0.3f, 0.3f}};
  for (std::size_t type = 0; type < kObjectiveTypeCount; ++type) {
    const PerTypeTerms &row = kDefaultEvaluationTerms.byType[type];
    REQUIRE(bitsEqual(row.benefit, kExpected[type].benefit));
    REQUIRE(bitsEqual(row.risk, kExpected[type].risk));
    REQUIRE(bitsEqual(row.effort, kExpected[type].effort));
  }

  // The commitment values: full, partial, none.
  REQUIRE(bitsEqual(kDefaultEvaluationTerms.commitmentPrimary, 1.0f));
  REQUIRE(bitsEqual(kDefaultEvaluationTerms.commitmentSecondary, 0.5f));
  REQUIRE(bitsEqual(kDefaultEvaluationTerms.commitmentUnheld, 0.0f));

  // The guards hold for the default (the compile-time asserts already
  // enforce it; the runtime re-pin documents the contract).
  REQUIRE(kEvaluationTermsValuesValid(kDefaultEvaluationTerms));
  REQUIRE(kUtilityWeightsPositive(kDefaultEvaluationTerms));
  // The positivity fold has teeth: zeroing one weight (the silent
  // aggregate-init omission's shape) fails it.
  EvaluationTerms zeroed = kDefaultEvaluationTerms;
  zeroed.weights[factorIndex(UtilityFactor::kRisk)] = 0.0f;
  REQUIRE_FALSE(kUtilityWeightsPositive(zeroed));

  // The factor vocabulary: six factors, enum order.
  REQUIRE(kUtilityFactorCount == 6u);
  REQUIRE(kAllUtilityFactors[0] == UtilityFactor::kPriority);
  REQUIRE(kAllUtilityFactors[1] == UtilityFactor::kUrgency);
  REQUIRE(kAllUtilityFactors[2] == UtilityFactor::kExpectedBenefit);
  REQUIRE(kAllUtilityFactors[3] == UtilityFactor::kRisk);
  REQUIRE(kAllUtilityFactors[4] == UtilityFactor::kTimeEffort);
  REQUIRE(kAllUtilityFactors[5] == UtilityFactor::kCommitment);
}

// ---------------------------------------------------------------------------
// Case 2 — factor independence (AC2): one input moves one factor
// ---------------------------------------------------------------------------

TEST_CASE("scoring: each factor can be tested independently — one input "
          "moves exactly one factor",
          "[scoring]") {
  // The independence contract: varying one factor's input changes that
  // factor's terms (bit-exactly) and nothing else; the total moves by the
  // same contribution (within float-sum tolerance).
  const auto requireOnlyFactorMoved =
      [](const UtilityScore &a, const UtilityScore &b,
         UtilityFactor moved) {
        const std::size_t f = factorIndex(moved);
        for (std::size_t i = 0; i < kUtilityFactorCount; ++i) {
          if (i != f) {
            REQUIRE(factorEqual(a.factors[i], b.factors[i]));
          }
        }
        REQUIRE(!factorEqual(a.factors[f], b.factors[f]));
        REQUIRE(std::fabs((b.total - a.total) -
                          (b.factors[f].weighted - a.factors[f].weighted)) <
                1e-6f);
      };

  SECTION("priority moves only the priority factor") {
    const ObjectiveEntry low =
        heldOf(ObjectiveType::kStay, 0.2f, ObjectiveSlot::kPrimary);
    const ObjectiveEntry high =
        heldOf(ObjectiveType::kStay, 0.7f, ObjectiveSlot::kPrimary);
    const UtilityScore a = scoreObjective(low);
    const UtilityScore b = scoreObjective(high);
    const std::size_t f = factorIndex(UtilityFactor::kPriority);
    REQUIRE(bitsEqual(a.factors[f].raw, 0.2f));
    REQUIRE(bitsEqual(b.factors[f].raw, 0.7f));
    REQUIRE(bitsEqual(b.factors[f].weighted, 0.7f * 0.30f));
    requireOnlyFactorMoved(a, b, UtilityFactor::kPriority);
  }

  SECTION("urgency moves only the urgency factor") {
    const ObjectiveCandidate calm = genOf(ObjectiveType::kFollow, 0.5f);
    const ObjectiveCandidate pressing =
        genOf(ObjectiveType::kFollow, 0.5f, 0.4f);
    const UtilityScore a = scoreObjective(calm);
    const UtilityScore b = scoreObjective(pressing);
    const std::size_t f = factorIndex(UtilityFactor::kUrgency);
    REQUIRE(bitsEqual(a.factors[f].raw, 0.0f));
    REQUIRE(bitsEqual(b.factors[f].raw, 0.4f));
    REQUIRE(bitsEqual(b.factors[f].weighted, 0.4f * 0.15f));
    requireOnlyFactorMoved(a, b, UtilityFactor::kUrgency);
  }

  SECTION("expected benefit moves only the benefit factor") {
    const ObjectiveCandidate a = genOf(ObjectiveType::kStay, 0.5f);
    const UtilityScore first = scoreObjective(a);
    const UtilityScore second =
        scoreObjective(a, termsWithBenefit(ObjectiveType::kStay, 0.9f));
    const std::size_t f = factorIndex(UtilityFactor::kExpectedBenefit);
    REQUIRE(bitsEqual(first.factors[f].raw, 0.3f));
    REQUIRE(bitsEqual(second.factors[f].raw, 0.9f));
    REQUIRE(bitsEqual(second.factors[f].weighted, 0.9f * 0.20f));
    requireOnlyFactorMoved(first, second, UtilityFactor::kExpectedBenefit);
  }

  SECTION("risk moves only the risk factor") {
    const ObjectiveCandidate a = genOf(ObjectiveType::kMoveToLocation, 0.5f);
    const UtilityScore first = scoreObjective(a);
    const UtilityScore second =
        scoreObjective(a, termsWithRisk(ObjectiveType::kMoveToLocation, 0.8f));
    const std::size_t f = factorIndex(UtilityFactor::kRisk);
    REQUIRE(bitsEqual(first.factors[f].raw, 0.3f));
    REQUIRE(bitsEqual(second.factors[f].raw, 0.8f));
    requireOnlyFactorMoved(first, second, UtilityFactor::kRisk);
  }

  SECTION("time/effort moves only the effort factor") {
    const ObjectiveCandidate a = genOf(ObjectiveType::kInvestigate, 0.5f);
    const UtilityScore first = scoreObjective(a);
    const UtilityScore second =
        scoreObjective(a, termsWithEffort(ObjectiveType::kInvestigate, 0.2f));
    const std::size_t f = factorIndex(UtilityFactor::kTimeEffort);
    REQUIRE(bitsEqual(first.factors[f].raw, 0.7f));
    REQUIRE(bitsEqual(second.factors[f].raw, 0.2f));
    requireOnlyFactorMoved(first, second, UtilityFactor::kTimeEffort);
  }

  SECTION("commitment moves only the commitment factor") {
    const ObjectiveEntry primary =
        heldOf(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary);
    const ObjectiveEntry secondary =
        heldOf(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kSecondary);
    const UtilityScore a = scoreObjective(primary);
    const UtilityScore b = scoreObjective(secondary);
    const std::size_t f = factorIndex(UtilityFactor::kCommitment);
    REQUIRE(bitsEqual(a.factors[f].raw, 1.0f));
    REQUIRE(bitsEqual(b.factors[f].raw, 0.5f));
    REQUIRE(bitsEqual(b.factors[f].weighted, 0.5f * 0.10f));
    requireOnlyFactorMoved(a, b, UtilityFactor::kCommitment);
  }
}

// ---------------------------------------------------------------------------
// Case 3 — priority normalisation: the explicit channel and the scale
// ---------------------------------------------------------------------------

TEST_CASE("scoring: priority is the explicit number, clamped to the [0, 1] "
          "scale",
          "[scoring]") {
  const std::size_t f = factorIndex(UtilityFactor::kPriority);

  SECTION("in-range priorities pass through unchanged") {
    REQUIRE(bitsEqual(scoreObjective(heldOf(ObjectiveType::kStay, 0.0f,
                                            ObjectiveSlot::kPrimary))
                          .factors[f]
                          .raw,
                      0.0f));
    REQUIRE(bitsEqual(scoreObjective(heldOf(ObjectiveType::kStay, 0.5f,
                                            ObjectiveSlot::kPrimary))
                          .factors[f]
                          .raw,
                      0.5f));
    REQUIRE(bitsEqual(scoreObjective(heldOf(ObjectiveType::kStay, 1.0f,
                                            ObjectiveSlot::kPrimary))
                          .factors[f]
                          .raw,
                      1.0f));
  }

  SECTION("out-of-range finite priorities clamp to the bound") {
    REQUIRE(bitsEqual(scoreObjective(heldOf(ObjectiveType::kStay, -0.5f,
                                            ObjectiveSlot::kPrimary))
                          .factors[f]
                          .raw,
                      0.0f));
    REQUIRE(bitsEqual(scoreObjective(heldOf(ObjectiveType::kStay, 1.7f,
                                            ObjectiveSlot::kPrimary))
                          .factors[f]
                          .raw,
                      1.0f));
    REQUIRE(bitsEqual(scoreObjective(heldOf(ObjectiveType::kStay, 100.0f,
                                            ObjectiveSlot::kPrimary))
                          .factors[f]
                          .raw,
                      1.0f));
  }

  SECTION("priorityDefault is not read — the explicit channel rules") {
    // SIM-022 §5's recorded departure: the seed stays unread; a
    // definition carrying 9.0f seeds nothing — the committed number is
    // the input (the manager requires it; generation authors it).
    ObjectiveEntry entry =
        heldOf(ObjectiveType::kStay, 0.25f, ObjectiveSlot::kPrimary);
    entry.instance.definition.priorityDefault = 9.0f;
    REQUIRE(bitsEqual(scoreObjective(entry).factors[f].raw, 0.25f));
  }

  SECTION("generated reads the candidate's table priority") {
    REQUIRE(bitsEqual(scoreObjective(genOf(ObjectiveType::kFollow, 0.4f))
                          .factors[f]
                          .raw,
                      0.4f));
    REQUIRE(bitsEqual(scoreObjective(genOf(ObjectiveType::kFollow, 2.0f))
                          .factors[f]
                          .raw,
                      1.0f));
  }
}

// ---------------------------------------------------------------------------
// Case 4 — urgency: the seed, read as billed; zero today, honestly
// ---------------------------------------------------------------------------

TEST_CASE("scoring: urgency reads the definition seed — zero in every "
          "authored table today",
          "[scoring]") {
  const std::size_t f = factorIndex(UtilityFactor::kUrgency);

  SECTION("zero seeds contribute zero — today's honest state") {
    // Every definition the rule table authors seeds urgency 0.0f, so the
    // factor contributes zero for every real candidate — pinned, so the
    // day a table authors a seed the change is visible here.
    for (ObjectiveType type : kAllObjectiveTypes) {
      const UtilityScore held = scoreObjective(
          heldOf(type, 0.5f, ObjectiveSlot::kPrimary));
      const UtilityScore generated =
          scoreObjective(genOf(type, 0.5f));
      REQUIRE(bitsEqual(held.factors[f].raw, 0.0f));
      REQUIRE(bitsEqual(held.factors[f].weighted, 0.0f));
      REQUIRE(bitsEqual(generated.factors[f].raw, 0.0f));
      REQUIRE(bitsEqual(generated.factors[f].weighted, 0.0f));
    }
  }

  SECTION("non-zero seeds scale by the weight") {
    const UtilityScore score =
        scoreObjective(genOf(ObjectiveType::kFollow, 0.5f, 0.4f));
    REQUIRE(bitsEqual(score.factors[f].raw, 0.4f));
    REQUIRE(bitsEqual(score.factors[f].weighted, 0.4f * 0.15f));
  }

  SECTION("out-of-range seeds clamp") {
    REQUIRE(bitsEqual(scoreObjective(genOf(ObjectiveType::kFollow, 0.5f, 1.7f))
                          .factors[f]
                          .raw,
                      1.0f));
    REQUIRE(bitsEqual(scoreObjective(genOf(ObjectiveType::kFollow, 0.5f, -1.0f))
                          .factors[f]
                          .raw,
                      0.0f));
  }

  SECTION("held entries read the same seed") {
    const UtilityScore score = scoreObjective(
        heldOf(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, 0.6f));
    REQUIRE(bitsEqual(score.factors[f].raw, 0.6f));
    REQUIRE(bitsEqual(score.factors[f].weighted, 0.6f * 0.15f));
  }
}

// ---------------------------------------------------------------------------
// Case 5 — the per-type tables: the policy key, the rows, the isolation
// ---------------------------------------------------------------------------

TEST_CASE("scoring: benefit, risk and effort read their type's row — the "
          "policy key at work",
          "[scoring]") {
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  const std::size_t effortF = factorIndex(UtilityFactor::kTimeEffort);

  SECTION("every type reads its authored row") {
    for (ObjectiveType type : kAllObjectiveTypes) {
      const std::size_t index = static_cast<std::size_t>(type);
      const PerTypeTerms &row = kDefaultEvaluationTerms.byType[index];
      const UtilityScore score = scoreObjective(genOf(type, 0.5f));
      REQUIRE(bitsEqual(score.factors[benefitF].raw, row.benefit));
      REQUIRE(bitsEqual(score.factors[riskF].raw, row.risk));
      REQUIRE(bitsEqual(score.factors[effortF].raw, row.effort));
    }
  }

  SECTION("a row edit moves only that type's candidates") {
    const EvaluationTerms terms =
        termsWithBenefit(ObjectiveType::kStay, 0.9f);
    const ObjectiveCandidate stay = genOf(ObjectiveType::kStay, 0.5f);
    const ObjectiveCandidate follow = genOf(ObjectiveType::kFollow, 0.5f);
    REQUIRE(bitsEqual(scoreObjective(stay, terms).factors[benefitF].raw,
                      0.9f));
    REQUIRE(bitsEqual(scoreObjective(follow, terms).factors[benefitF].raw,
                      kDefaultEvaluationTerms.byType[1].benefit));
    // And only that one factor: the follow candidate is untouched.
    REQUIRE(scoreEqual(scoreObjective(follow, terms),
                       scoreObjective(follow)));
  }

  SECTION("the type changes move only the three per-type factors") {
    const ObjectiveEntry stay =
        heldOf(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, 0.2f);
    const ObjectiveEntry follow =
        heldOf(ObjectiveType::kFollow, 0.5f, ObjectiveSlot::kPrimary, 0.2f);
    const UtilityScore a = scoreObjective(stay);
    const UtilityScore b = scoreObjective(follow);
    // Priority, urgency and commitment are type-independent.
    REQUIRE(factorEqual(a.factors[factorIndex(UtilityFactor::kPriority)],
                        b.factors[factorIndex(UtilityFactor::kPriority)]));
    REQUIRE(factorEqual(a.factors[factorIndex(UtilityFactor::kUrgency)],
                        b.factors[factorIndex(UtilityFactor::kUrgency)]));
    REQUIRE(factorEqual(a.factors[factorIndex(UtilityFactor::kCommitment)],
                        b.factors[factorIndex(UtilityFactor::kCommitment)]));
    // The three per-type factors differ, per the rows.
    REQUIRE(bitsEqual(a.factors[benefitF].raw, 0.3f));
    REQUIRE(bitsEqual(b.factors[benefitF].raw, 0.7f));
    REQUIRE(bitsEqual(a.factors[riskF].raw, 0.1f));
    REQUIRE(bitsEqual(b.factors[riskF].raw, 0.4f));
    REQUIRE(bitsEqual(a.factors[effortF].raw, 0.1f));
    REQUIRE(bitsEqual(b.factors[effortF].raw, 0.4f));
  }
}

// ---------------------------------------------------------------------------
// Case 6 — commitment: standing, not duration
// ---------------------------------------------------------------------------

TEST_CASE("scoring: the commitment factor is standing — primary, "
          "secondary, unheld",
          "[scoring]") {
  const std::size_t f = factorIndex(UtilityFactor::kCommitment);

  SECTION("the standing order: primary > secondary > unheld") {
    REQUIRE(bitsEqual(scoreObjective(
                          heldOf(ObjectiveType::kStay, 0.5f,
                                 ObjectiveSlot::kPrimary))
                          .factors[f]
                          .raw,
                      1.0f));
    REQUIRE(bitsEqual(scoreObjective(
                          heldOf(ObjectiveType::kStay, 0.5f,
                                 ObjectiveSlot::kSecondary))
                          .factors[f]
                          .raw,
                      0.5f));
    REQUIRE(bitsEqual(scoreObjective(genOf(ObjectiveType::kStay, 0.5f))
                          .factors[f]
                          .raw,
                      0.0f));
  }

  SECTION("all else equal, held-primary out-scores an unheld candidate") {
    const UtilityScore held = scoreObjective(
        heldOf(ObjectiveType::kFollow, 0.5f, ObjectiveSlot::kPrimary));
    const UtilityScore generated = scoreObjective(genOf(ObjectiveType::kFollow, 0.5f));
    // Every factor except commitment is identical (same type, priority,
    // urgency seed) — the standing bias is the only difference.
    for (std::size_t i = 0; i < kUtilityFactorCount; ++i) {
      if (i != f) {
        REQUIRE(factorEqual(held.factors[i], generated.factors[i]));
      }
    }
    REQUIRE(std::fabs((held.total - generated.total) - 0.10f) < 1e-6f);
  }

  SECTION("custom commitment values reorder the bias as authored") {
    EvaluationTerms terms = kDefaultEvaluationTerms;
    terms.commitmentPrimary = 0.0f;
    terms.commitmentSecondary = 0.0f;
    terms.commitmentUnheld = 1.0f;
    REQUIRE(bitsEqual(scoreObjective(
                          heldOf(ObjectiveType::kStay, 0.5f,
                                 ObjectiveSlot::kPrimary), terms)
                          .factors[f]
                          .raw,
                      0.0f));
    REQUIRE(bitsEqual(scoreObjective(genOf(ObjectiveType::kStay, 0.5f),
                                     terms)
                          .factors[f]
                          .raw,
                      1.0f));
  }
}

// ---------------------------------------------------------------------------
// Case 7 — fail-closed: non-finite in, zero contribution, nothing poisoned
// ---------------------------------------------------------------------------

TEST_CASE("scoring: non-finite inputs fail closed — the factor zeroes, "
          "the total stays finite",
          "[scoring]") {
  constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
  constexpr float kInf = std::numeric_limits<float>::infinity();
  const std::size_t priorityF = factorIndex(UtilityFactor::kPriority);
  const std::size_t urgencyF = factorIndex(UtilityFactor::kUrgency);
  const std::size_t benefitF = factorIndex(UtilityFactor::kExpectedBenefit);

  SECTION("kUnitClamp pins the normaliser") {
    REQUIRE(bitsEqual(kUnitClamp(kNaN), 0.0f));
    REQUIRE(bitsEqual(kUnitClamp(kInf), 0.0f));
    REQUIRE(bitsEqual(kUnitClamp(-kInf), 0.0f));
    REQUIRE(bitsEqual(kUnitClamp(-0.5f), 0.0f));
    REQUIRE(bitsEqual(kUnitClamp(1.5f), 1.0f));
    REQUIRE(bitsEqual(kUnitClamp(0.5f), 0.5f));
    REQUIRE(bitsEqual(kUnitClamp(0.0f), 0.0f));
    // The promised ±0.0 pair: -0.0 is finite and in-range, so it passes
    // through unchanged — bitsEqual distinguishes the signs, so the pin
    // has teeth (proposal §6 case 7's boundary set).
    REQUIRE(bitsEqual(kUnitClamp(-0.0f), -0.0f));
    REQUIRE(bitsEqual(kUnitClamp(1.0f), 1.0f));
  }

  SECTION("non-finite priorities contribute zero") {
    for (float bad : {kNaN, kInf, -kInf}) {
      ObjectiveEntry held =
          heldOf(ObjectiveType::kStay, bad, ObjectiveSlot::kPrimary);
      ObjectiveCandidate generated = genOf(ObjectiveType::kStay, bad);
      ObjectiveEntry clean =
          heldOf(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary);
      ObjectiveCandidate cleanGenerated = genOf(ObjectiveType::kStay, 0.5f);
      const UtilityScore heldScore = scoreObjective(held);
      const UtilityScore genScore = scoreObjective(generated);
      const UtilityScore cleanScore = scoreObjective(clean);
      const UtilityScore cleanGenScore = scoreObjective(cleanGenerated);
      REQUIRE(bitsEqual(heldScore.factors[priorityF].raw, 0.0f));
      REQUIRE(bitsEqual(heldScore.factors[priorityF].weighted, 0.0f));
      REQUIRE(bitsEqual(genScore.factors[priorityF].raw, 0.0f));
      // The other factors are unaffected — and identical to the clean
      // candidate's of the SAME origin (held vs held, generated vs
      // generated — the commitment factor is origin-specific and must not
      // cross the comparison).
      for (std::size_t i = 0; i < kUtilityFactorCount; ++i) {
        if (i != priorityF) {
          REQUIRE(factorEqual(heldScore.factors[i], cleanScore.factors[i]));
          REQUIRE(factorEqual(genScore.factors[i], cleanGenScore.factors[i]));
        }
      }
      REQUIRE(std::isfinite(heldScore.total));
      REQUIRE(std::isfinite(genScore.total));
    }
  }

  SECTION("non-finite urgency seeds contribute zero") {
    for (float bad : {kNaN, kInf, -kInf}) {
      const UtilityScore score =
          scoreObjective(genOf(ObjectiveType::kFollow, 0.5f, bad));
      REQUIRE(bitsEqual(score.factors[urgencyF].raw, 0.0f));
      REQUIRE(std::isfinite(score.total));
    }
  }

  SECTION("runtime-supplied terms are normalised too") {
    // The compile-time guards cover the default; a hand-built terms with
    // a NaN row falls to the normaliser — the factor zeroes, the rest
    // scores (D6's second half).
    EvaluationTerms terms = kDefaultEvaluationTerms;
    terms.byType[static_cast<std::size_t>(ObjectiveType::kStay)].benefit =
        kNaN;
    const UtilityScore score =
        scoreObjective(genOf(ObjectiveType::kStay, 0.5f), terms);
    REQUIRE(bitsEqual(score.factors[benefitF].raw, 0.0f));
    REQUIRE(std::isfinite(score.total));
  }

  SECTION("weights pass the normaliser too — no terms value poisons a "
          "total") {
    // The bug-hunt round's REAL BUG 1 fix, pinned: weights enter the
    // arithmetic through the same normaliser as the raws, so a
    // hand-built terms with non-finite weights cannot poison a total
    // (the sharpest falsifier was a NaN raw × inf weight — 0.0 × inf =
    // NaN — which once escaped), and out-of-range finite weights clamp
    // ("matters a lot" survives).
    for (float bad : {kNaN, kInf, -kInf}) {
      EvaluationTerms terms = kDefaultEvaluationTerms;
      terms.weights[factorIndex(UtilityFactor::kPriority)] = bad;
      const ObjectiveEntry entry =
          heldOf(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary);
      const UtilityScore score = scoreObjective(entry, terms);
      REQUIRE(bitsEqual(score.factors[priorityF].weighted, 0.0f));
      const UtilityScore clean = scoreObjective(entry);
      for (std::size_t i = 0; i < kUtilityFactorCount; ++i) {
        if (i != priorityF) {
          REQUIRE(factorEqual(score.factors[i], clean.factors[i]));
        }
      }
      REQUIRE(std::isfinite(score.total));
      REQUIRE(bitsEqual(sumWeightedInEnumOrder(score), score.total));
    }

    // The sharpest falsifier itself: a NaN priority with an inf weight.
    EvaluationTerms terms = kDefaultEvaluationTerms;
    terms.weights[factorIndex(UtilityFactor::kPriority)] = kInf;
    const ObjectiveEntry nanPriority =
        heldOf(ObjectiveType::kStay, kNaN, ObjectiveSlot::kPrimary);
    const UtilityScore score = scoreObjective(nanPriority, terms);
    REQUIRE(bitsEqual(score.factors[priorityF].weighted, 0.0f));
    REQUIRE(std::isfinite(score.total));

    // Out-of-range finite weights clamp, and the breakdown reports the
    // effective weight — the explainability arithmetic stays exact.
    terms = kDefaultEvaluationTerms;
    terms.weights[factorIndex(UtilityFactor::kPriority)] = 1.7f;
    const ObjectiveEntry entry =
        heldOf(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary);
    const UtilityScore clamped = scoreObjective(entry, terms);
    REQUIRE(bitsEqual(clamped.factors[priorityF].weight, 1.0f));
    REQUIRE(bitsEqual(clamped.factors[priorityF].weighted, 0.5f * 1.0f));
    REQUIRE(bitsEqual(sumWeightedInEnumOrder(clamped), clamped.total));
  }

  SECTION("a garbage type enumerator scores its per-type factors zero") {
    // The fail-closed index guard (the generationRuleFor posture): an
    // out-of-range type — hand-built definition, corrupted value — reads
    // no row; the type-independent factors still score.
    ObjectiveEntry entry =
        heldOf(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, 0.2f);
    entry.instance.definition.type = static_cast<ObjectiveType>(99);
    const UtilityScore score = scoreObjective(entry);
    REQUIRE(bitsEqual(score.factors[benefitF].raw, 0.0f));
    REQUIRE(bitsEqual(score.factors[factorIndex(UtilityFactor::kRisk)].raw,
                      0.0f));
    REQUIRE(bitsEqual(score.factors[factorIndex(UtilityFactor::kTimeEffort)]
                          .raw,
                      0.0f));
    REQUIRE(bitsEqual(score.factors[priorityF].raw, 0.5f));
    REQUIRE(bitsEqual(score.factors[urgencyF].raw, 0.2f));
    REQUIRE(bitsEqual(score.factors[factorIndex(UtilityFactor::kCommitment)]
                          .raw,
                      1.0f));
    REQUIRE(std::isfinite(score.total));
  }

  SECTION("an empty set scores to an empty scored set") {
    const ObjectiveScoreSet scored = scoreObjectiveSet(ObjectiveCandidateSet{});
    REQUIRE(scored.held.empty());
    REQUIRE(scored.generated.empty());
  }
}

// ---------------------------------------------------------------------------
// Case 8 — determinism (AC3) and purity (AC4): bits, world-mutation pin
// ---------------------------------------------------------------------------

TEST_CASE("scoring: the same inputs produce the same score — bits, not "
          "vibes",
          "[scoring]") {
  SECTION("repeat scoring is bit-identical") {
    const ObjectiveEntry held =
        heldOf(ObjectiveType::kInvestigate, 0.6f, ObjectiveSlot::kSecondary,
               0.3f);
    const ObjectiveCandidate generated =
        genOf(ObjectiveType::kAvoidArea, 0.5f, 0.2f);
    for (int run = 0; run < 3; ++run) {
      REQUIRE(scoreEqual(scoreObjective(held), scoreObjective(held)));
      REQUIRE(scoreEqual(scoreObjective(generated),
                         scoreObjective(generated)));
    }
    ObjectiveCandidateSet set;
    set.held.push_back(held);
    set.generated.push_back(generated);
    REQUIRE(scoreEqual(scoreObjectiveSet(set).held[0],
                       scoreObjectiveSet(set).held[0]));
    REQUIRE(scoreEqual(scoreObjectiveSet(set).generated[0],
                       scoreObjectiveSet(set).generated[0]));
  }

  SECTION("a candidate's score does not depend on its company") {
    // Per-candidate purity, pinned: the same entry scores the same alone
    // as inside a set (SIM-023 will batch — the batching must not bite).
    const ObjectiveEntry follow =
        heldOf(ObjectiveType::kFollow, 0.45f, ObjectiveSlot::kPrimary);
    const UtilityScore alone = scoreObjective(follow);
    ObjectiveCandidateSet set;
    set.held.push_back(heldOf(ObjectiveType::kStay, 0.9f,
                              ObjectiveSlot::kPrimary));
    set.held.push_back(follow);
    set.held.push_back(heldOf(ObjectiveType::kAvoidArea, 0.1f,
                              ObjectiveSlot::kSecondary));
    set.generated.push_back(genOf(ObjectiveType::kInvestigate, 0.5f));
    const ObjectiveScoreSet scored = scoreObjectiveSet(set);
    REQUIRE(scoreEqual(scored.held[1], alone));
  }

  SECTION("the mirror aligns with the set, index for index") {
    ObjectiveCandidateSet set;
    set.held.push_back(heldOf(ObjectiveType::kStay, 0.9f,
                              ObjectiveSlot::kPrimary));
    set.held.push_back(heldOf(ObjectiveType::kFollow, 0.1f,
                              ObjectiveSlot::kSecondary));
    set.generated.push_back(genOf(ObjectiveType::kInvestigate, 0.5f));
    const ObjectiveScoreSet scored = scoreObjectiveSet(set);
    REQUIRE(scored.held.size() == 2u);
    REQUIRE(scored.generated.size() == 1u);
    // Order preserved verbatim: the priority raws trace the set's order.
    const std::size_t priorityF = factorIndex(UtilityFactor::kPriority);
    REQUIRE(bitsEqual(scored.held[0].factors[priorityF].raw, 0.9f));
    REQUIRE(bitsEqual(scored.held[1].factors[priorityF].raw, 0.1f));
    REQUIRE(bitsEqual(scored.generated[0].factors[priorityF].raw, 0.5f));
    // Index alignment: the mirror's entries equal the individual scorings.
    for (std::size_t i = 0; i < set.held.size(); ++i) {
      REQUIRE(scoreEqual(scored.held[i], scoreObjective(set.held[i])));
    }
    for (std::size_t i = 0; i < set.generated.size(); ++i) {
      REQUIRE(scoreEqual(scored.generated[i],
                         scoreObjective(set.generated[i])));
    }
  }

  SECTION("the world can move underneath — the snapshot does not") {
    // The AC4 pin, dynamic: score a collected set, then destroy targets,
    // advance time and re-run generation in the world — re-scoring the
    // SAME set value must produce bit-identical scores. The set is a
    // value snapshot; the scorer reads no world, so nothing it could read
    // has changed.
    ScoringWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.fillWithPlayerStays(fx.alpha);
    fx.perceiveAndResolve();
    fx.generateAndResolve();
    REQUIRE(fx.world().candidatePool().find(fx.alpha) != nullptr);

    const ObjectiveCandidateSet set =
        collectObjectiveCandidates(fx.world(), fx.alpha);
    REQUIRE(set.held.size() == 3u);
    REQUIRE(set.generated.size() == 1u);

    const ObjectiveScoreSet before = scoreObjectiveSet(set);

    // Mutate the world underneath the frozen set.
    fx.destroy(fx.gamma);          // a target's kind of world change
    fx.advanceSteps(100);          // the clock moves
    fx.generateAndResolve();       // the pool is rebuilt — world state changes

    // The mutation is observably real, not vacuous: re-collecting after
    // it returns a DIFFERENT set — beta's position belief has aged past
    // the staleness horizon, so the remainWithGroup premise no longer
    // holds and the generated half empties (3+1 → 3+0). Without this
    // pin, a mutation that silently did nothing would still pass the
    // bit-identity check below (bug-hunt round, FRAGILITY 2).
    const ObjectiveCandidateSet recollected =
        collectObjectiveCandidates(fx.world(), fx.alpha);
    REQUIRE(recollected.generated.size() != set.generated.size());

    const ObjectiveScoreSet after = scoreObjectiveSet(set);
    REQUIRE(after.held.size() == before.held.size());
    REQUIRE(after.generated.size() == before.generated.size());
    for (std::size_t i = 0; i < before.held.size(); ++i) {
      REQUIRE(scoreEqual(before.held[i], after.held[i]));
    }
    for (std::size_t i = 0; i < before.generated.size(); ++i) {
      REQUIRE(scoreEqual(before.generated[i], after.generated[i]));
    }
  }
}

// ---------------------------------------------------------------------------
// Case 9 — explainability (AC1): the breakdown reproduces the score by
// hand arithmetic
// ---------------------------------------------------------------------------

TEST_CASE("scoring: the breakdown accounts for the score — by hand "
          "arithmetic, bit-exactly",
          "[scoring]") {
  // The explainability claim, as a test: for every entry of the matrix
  // (five types × held-primary, held-secondary, generated), the expected
  // raws are recomputed here from the inputs and the terms — independently
  // of the scorer's code path — and the expected total as their enum-order
  // weighted sum. Every number must match bit-for-bit.
  constexpr float kPriority = 0.6f;
  constexpr float kUrgency = 0.25f;

  for (ObjectiveType type : kAllObjectiveTypes) {
    const std::size_t typeIndex = static_cast<std::size_t>(type);
    const PerTypeTerms &row = kDefaultEvaluationTerms.byType[typeIndex];

    const float expectedRaws[3][kUtilityFactorCount] = {
        // held-primary, held-secondary, generated — commitment differs;
        // everything else is identical by construction.
        {kPriority, kUrgency, row.benefit, row.risk, row.effort,
         kDefaultEvaluationTerms.commitmentPrimary},
        {kPriority, kUrgency, row.benefit, row.risk, row.effort,
         kDefaultEvaluationTerms.commitmentSecondary},
        {kPriority, kUrgency, row.benefit, row.risk, row.effort,
         kDefaultEvaluationTerms.commitmentUnheld}};

    for (int origin = 0; origin < 3; ++origin) {
      const UtilityScore score = origin == 0
                                     ? scoreObjective(heldOf(
                                           type, kPriority,
                                           ObjectiveSlot::kPrimary, kUrgency))
                                     : origin == 1
                                         ? scoreObjective(heldOf(
                                               type, kPriority,
                                               ObjectiveSlot::kSecondary,
                                               kUrgency))
                                         : scoreObjective(genOf(
                                               type, kPriority, kUrgency));

      float expectedTotal = 0.0f;
      for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
        REQUIRE(bitsEqual(score.factors[f].raw, expectedRaws[origin][f]));
        REQUIRE(bitsEqual(score.factors[f].weight,
                          kDefaultEvaluationTerms.weights[f]));
        REQUIRE(bitsEqual(score.factors[f].weighted,
                          expectedRaws[origin][f] *
                              kDefaultEvaluationTerms.weights[f]));
        expectedTotal += score.factors[f].weighted;
      }
      REQUIRE(bitsEqual(score.total, expectedTotal));

      // The breakdown's own accounting: Σ contributions == total, and the
      // total is a score (in [0, 1]).
      REQUIRE(bitsEqual(sumWeightedInEnumOrder(score), score.total));
      REQUIRE(score.total >= 0.0f);
      REQUIRE(score.total <= 1.0f);
    }
  }
}

// ---------------------------------------------------------------------------
// Case 10 — integration: a collected set scores end to end, publishes
// nothing, and survives the SIM-023 chain shape one level down
// ---------------------------------------------------------------------------

TEST_CASE("scoring: a collected set scores end to end — and publishes "
          "nothing",
          "[scoring]") {
  ScoringWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);

  // alpha: full set of player stays (in-scale priorities) -> the generated
  // kFollow is rejected to the pool.
  fx.fillWithPlayerStays(fx.alpha);
  fx.perceiveAndResolve(); // alpha believes beta.
  fx.generateAndResolve();
  REQUIRE(fx.world().candidatePool().find(fx.alpha) != nullptr);

  fx.settle(); // The "nothing was published" baseline: log empty, pending 0.

  const ObjectiveCandidateSet set =
      collectObjectiveCandidates(fx.world(), fx.alpha);
  REQUIRE(set.held.size() == 3u);
  REQUIRE(set.generated.size() == 1u);
  REQUIRE(set.generated[0].definition.type == ObjectiveType::kFollow);

  const ObjectiveScoreSet scored = scoreObjectiveSet(set);
  REQUIRE(scored.held.size() == 3u);
  REQUIRE(scored.generated.size() == 1u);

  // The held half: slot order preserved, committed priorities pass through
  // the normaliser unchanged, commitment reads the standing.
  const std::size_t priorityF = factorIndex(UtilityFactor::kPriority);
  const std::size_t commitmentF = factorIndex(UtilityFactor::kCommitment);
  REQUIRE(bitsEqual(scored.held[0].factors[priorityF].raw, 0.4f));
  REQUIRE(bitsEqual(scored.held[1].factors[priorityF].raw, 0.6f));
  REQUIRE(bitsEqual(scored.held[2].factors[priorityF].raw, 0.8f));
  REQUIRE(bitsEqual(scored.held[0].factors[commitmentF].raw, 1.0f));
  REQUIRE(bitsEqual(scored.held[1].factors[commitmentF].raw, 0.5f));
  REQUIRE(bitsEqual(scored.held[2].factors[commitmentF].raw, 0.5f));

  // The generated half: the rule table's priority, the unheld commitment,
  // the kFollow row's priors.
  REQUIRE(bitsEqual(scored.generated[0].factors[priorityF].raw, 0.5f));
  REQUIRE(bitsEqual(scored.generated[0].factors[commitmentF].raw, 0.0f));
  REQUIRE(bitsEqual(scored.generated[0]
                        .factors[factorIndex(UtilityFactor::kExpectedBenefit)]
                        .raw,
                    0.7f));
  REQUIRE(bitsEqual(scored.generated[0].factors[factorIndex(UtilityFactor::kRisk)]
                        .raw,
                    0.4f));
  REQUIRE(bitsEqual(scored.generated[0]
                        .factors[factorIndex(UtilityFactor::kTimeEffort)]
                        .raw,
                    0.4f));

  // The mirror contract: index-aligned with the set, bit-identical to the
  // individual scorings.
  for (std::size_t i = 0; i < set.held.size(); ++i) {
    REQUIRE(scoreEqual(scored.held[i], scoreObjective(set.held[i])));
  }
  REQUIRE(scoreEqual(scored.generated[0], scoreObjective(set.generated[0])));

  // Scoring published nothing — the log is still empty (the recorder
  // reads delivered events; scoring touches no world, so nothing can
  // arrive).
  REQUIRE(countEntries(fx.recorder()) == 0u);

  // The SIM-023 chain shape, one level down: sweep -> collect -> score
  // runs clean and scores the same set (the sweep is a no-op here — every
  // holding is valid — which is the wired-chain prerequisite SIM-021
  // pinned).
  sweepInvalidObjectives(fx.world(), fx.alpha);
  const ObjectiveCandidateSet again =
      collectObjectiveCandidates(fx.world(), fx.alpha);
  REQUIRE(again.held.size() == set.held.size());
  REQUIRE(again.generated.size() == set.generated.size());
  const ObjectiveScoreSet rescored = scoreObjectiveSet(again);
  for (std::size_t i = 0; i < rescored.held.size(); ++i) {
    REQUIRE(scoreEqual(rescored.held[i], scored.held[i]));
  }
  for (std::size_t i = 0; i < rescored.generated.size(); ++i) {
    REQUIRE(scoreEqual(rescored.generated[i], scored.generated[i]));
  }
  REQUIRE(countEntries(fx.recorder()) == 0u);
}

// ---------------------------------------------------------------------------
// SIM-033's seam — the EvaluationContext input: neutral bit-identity,
// the risk damping arithmetic, and the structural independence of the
// other five factors.
// ---------------------------------------------------------------------------

TEST_CASE("scoring: SIM-033's seam — the neutral context is "
          "bit-identical to no context at all",
          "[scoring]") {
  // The compatibility guarantee as a test: every score computed with an
  // explicit neutral context equals its default (and therefore its
  // pre-SIM-033) value bit-for-bit — the damping multiplies by
  // (1 − 0 × damping) = 1.0f exactly.
  const EvaluationContext neutral{};
  REQUIRE(bitsEqual(neutral.fearFraction, 0.0f));

  const ObjectiveEntry held = heldOf(ObjectiveType::kInvestigate, 0.5f,
                                     ObjectiveSlot::kPrimary);
  REQUIRE(scoreEqual(scoreObjective(held),
                     scoreObjective(held, kDefaultEvaluationTerms, neutral)));
  REQUIRE(scoreEqual(scoreObjective(held, kDefaultEvaluationTerms),
                     scoreObjective(held, kDefaultEvaluationTerms, neutral)));

  const ObjectiveCandidate generated =
      genOf(ObjectiveType::kFollow, 0.5f);
  REQUIRE(scoreEqual(scoreObjective(generated),
                     scoreObjective(generated, kDefaultEvaluationTerms,
                                    neutral)));

  // The set level carries the same fact (the mirror passes the context
  // through to every entry).
  ObjectiveCandidateSet set;
  set.held.push_back(held);
  set.generated.push_back(generated);
  REQUIRE(scoreEqual(scoreObjectiveSet(set).held[0],
                     scoreObjectiveSet(set, kDefaultEvaluationTerms, neutral)
                         .held[0]));
  REQUIRE(scoreEqual(scoreObjectiveSet(set).generated[0],
                     scoreObjectiveSet(set, kDefaultEvaluationTerms, neutral)
                         .generated[0]));
}

TEST_CASE("scoring: SIM-033's seam — fear damps the risk factor by the "
          "exact arithmetic; non-finite fractions fail closed",
          "[scoring]") {
  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  // kInvestigate's authored risk prior is 0.6 (the default table).
  const ObjectiveEntry entry = heldOf(ObjectiveType::kInvestigate, 0.5f,
                                      ObjectiveSlot::kPrimary);

  // Full fear: 0.6 × (1 − 1.0 × 0.75) = 0.15 — exact, because 0.25 is a
  // power of two (the multiply rounds nothing).
  const UtilityScore full = scoreObjective(
      entry, kDefaultEvaluationTerms, EvaluationContext{1.0f});
  REQUIRE(bitsEqual(full.factors[riskF].raw, 0.15f));

  // Half fear: the same arithmetic as the scorer's site (the plumbing
  // pin — the context reaches the damping site and scales the clamped
  // prior by exactly one multiply).
  const UtilityScore half = scoreObjective(
      entry, kDefaultEvaluationTerms, EvaluationContext{0.5f});
  REQUIRE(bitsEqual(
      half.factors[riskF].raw,
      kUnitClamp(kUnitClamp(0.6f) * (1.0f - 0.5f * kFearRiskDamping))));
  // And the damping is monotone: full fear damps at least as hard as half.
  REQUIRE(half.factors[riskF].raw >= full.factors[riskF].raw);

  // Out-of-range finite fractions clamp (the normaliser's semantics: a
  // fear of 2.0 reads as 1.0 — "maximally afraid" survives).
  const UtilityScore over = scoreObjective(
      entry, kDefaultEvaluationTerms, EvaluationContext{2.0f});
  REQUIRE(bitsEqual(over.factors[riskF].raw, 0.15f));
  const UtilityScore under = scoreObjective(
      entry, kDefaultEvaluationTerms, EvaluationContext{-1.0f});
  REQUIRE(bitsEqual(under.factors[riskF].raw, 0.6f));

  // Non-finite fractions fail closed: no modulation (the fraction
  // normalises to 0, the factor is the identity) — never a poisoned raw,
  // never a NaN total.
  const float nonFinite[] = {std::numeric_limits<float>::quiet_NaN(),
                             std::numeric_limits<float>::infinity(),
                             -std::numeric_limits<float>::infinity()};
  for (const float value : nonFinite) {
    const UtilityScore score =
        scoreObjective(entry, kDefaultEvaluationTerms,
                       EvaluationContext{value});
    REQUIRE(bitsEqual(score.factors[riskF].raw, 0.6f));
    REQUIRE(std::isfinite(score.total));
  }
}

TEST_CASE("scoring: SIM-033's seam — the context touches risk only; the "
          "other five factors are invariant at any fear level",
          "[scoring]") {
  // The structural independence pin: varying the context moves the kRisk
  // raw (monotonically down) and leaves every other factor's raw, weight
  // and contribution bit-identical — the damping is one site, nothing
  // else reads the context.
  const ObjectiveEntry entry = heldOf(ObjectiveType::kInvestigate, 0.5f,
                                      ObjectiveSlot::kPrimary);
  const UtilityScore calm =
      scoreObjective(entry, kDefaultEvaluationTerms, EvaluationContext{0.0f});
  const UtilityScore afraid =
      scoreObjective(entry, kDefaultEvaluationTerms, EvaluationContext{0.75f});

  const std::size_t riskF = factorIndex(UtilityFactor::kRisk);
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    if (f == riskF) {
      continue;
    }
    REQUIRE(bitsEqual(calm.factors[f].raw, afraid.factors[f].raw));
    REQUIRE(bitsEqual(calm.factors[f].weight, afraid.factors[f].weight));
    REQUIRE(bitsEqual(calm.factors[f].weighted, afraid.factors[f].weighted));
  }
  // Risk moves, and only down.
  REQUIRE(afraid.factors[riskF].raw < calm.factors[riskF].raw);

  // The explainability arithmetic survives the damping: Σ contributions
  // == total, bit-exactly (the damped raw is what entered).
  float sum = 0.0f;
  for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
    sum += afraid.factors[f].weighted;
  }
  REQUIRE(bitsEqual(sum, afraid.total));
}

} // namespace