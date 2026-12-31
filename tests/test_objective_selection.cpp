// SIM-023: Objective decision selection tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan
// of docs/proposals/sim-023-decision-selection.md: agents do not
// oscillate between similarly scored objectives (AC1 — case 4's
// bit-exact margin boundary and case 9's iterated within-margin flips);
// a sufficiently important new objective can replace an existing one
// (AC2 — case 8's replace path end-to-end through the manager, with the
// event-order pins); objective switching is explainable (AC3 — case 10's
// per-reason hand-arithmetic matrix: the record's numbers re-derive the
// reason); and selection is deterministic for the same decision context
// (AC4 — case 7's repeat and world-mutation pins, bits not vibes; the
// signatures carry no world handle, structurally). Also pins the terms
// guards (case 1), the ranking and tie-breaks (case 2), the slot-keyed
// incumbent and the suspended-primary case (case 3), the same-type
// suppression (case 5), the kNoCandidates decision (case 6), every
// commit path including the failure honesty (case 8) and the full chain
// composition on a fixture world (case 11). See docs/systems/objectives.md.

#include "barricade/world/objective_selection.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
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

/// Named seed for the selection suite (committed tests use explicit
/// named seeds, per the harness convention).
constexpr std::uint64_t kSelectionSeed = 0x5E1E277ULL;

// ---------------------------------------------------------------------------
// Structural asserts (the SIM-017/018/019/020/021/022 pattern continued)
// ---------------------------------------------------------------------------

static_assert(std::is_aggregate_v<SelectionTerms>,
              "SelectionTerms must be a plain aggregate — terms are data");
static_assert(std::is_trivially_copyable_v<SelectionTerms>,
              "SelectionTerms must be a plain value: the default table is "
              "constexpr data and terms copy by value");
static_assert(std::is_aggregate_v<SelectionDecision>,
              "SelectionDecision must be a pure aggregate — the record is "
              "data, not behaviour (SIM-023 D8)");
static_assert(std::is_trivially_copyable_v<SelectionDecision>,
              "SelectionDecision must be a plain value: decisions are "
              "compared and digested by value (AC4)");
static_assert(
    std::variant_size_v<AnyEvent> == 32u,
    "the event catalog grew by exactly one (RequestProposed, SIM-047) on "
    "top of SearchResolved (SIM-045), AttackResolved (SIM-044), "
    "RelationshipChanged (SIM-035), "
    "PsychologyChanged (SIM-033), PhysicalConditionChanged (SIM-032), "
    "the action lifecycle endings (SIM-027) and the plan lifecycle six "
    "(SIM-026) — the three-place change is deliberate and counted");

// ---------------------------------------------------------------------------
// Comparison helpers (the bits-not-vibes discipline)
// ---------------------------------------------------------------------------

/// Bit-exact float equality — the determinism suite's comparison (the
/// scoring suite's helper, ported): == would conflate the representations
/// that matter here (±0.0) and wave through NaN; memcmp compares what the
/// bits say.
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// Candidate identity for the record pins: type + priority (bit-exact) +
/// rule provenance. Targets are variants without an operator==; the
/// three fields are what selection reads and what commit converts.
bool candidateEqual(const ObjectiveCandidate &a, const ObjectiveCandidate &b) {
  return a.definition.type == b.definition.type &&
         bitsEqual(a.priority, b.priority) && a.rule == b.rule;
}

/// Field-by-field decision equality — the determinism pin's comparison
/// (struct memcmp is not safe: the padding bytes are indeterminate).
bool decisionEqual(const SelectionDecision &a, const SelectionDecision &b) {
  if (a.reason != b.reason) {
    return false;
  }
  if (a.winner.has_value() != b.winner.has_value()) {
    return false;
  }
  if (a.winner.has_value() && *a.winner != *b.winner) {
    return false;
  }
  if (a.challenger.has_value() != b.challenger.has_value()) {
    return false;
  }
  if (a.challenger.has_value() && !candidateEqual(*a.challenger, *b.challenger)) {
    return false;
  }
  if (a.incumbent.has_value() != b.incumbent.has_value()) {
    return false;
  }
  if (a.incumbent.has_value() && *a.incumbent != *b.incumbent) {
    return false;
  }
  return bitsEqual(a.incumbentTotal, b.incumbentTotal) &&
         bitsEqual(a.challengerTotal, b.challengerTotal) &&
         bitsEqual(a.margin, b.margin);
}

/// Position of the first event of type T in the recorded log (-1 if
/// none) — for the event-order pins (the manager suite's helper, ported).
template <typename T>
int firstPositionOf(const EventRecorder &recorder) {
  std::size_t position = 0;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    if (std::holds_alternative<T>(entry.event)) {
      return static_cast<int>(position);
    }
    ++position;
  }
  return -1;
}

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
// World-free construction helpers (the selector reads no world state — the
// suite is world-free at its core: aggregates from literals, no fixture)
// ---------------------------------------------------------------------------

/// A definition of the given type with the SIM-017 member defaults.
ObjectiveDefinition defOf(ObjectiveType type) {
  ObjectiveDefinition def;
  def.type = type;
  return def;
}

/// A target payload of the right kind for \c type (the scoring suite's
/// helper, ported — selection never reads targets; they complete the
/// aggregates).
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
  case ObjectiveType::kAttack: // SIM-044: the new entity-targeted types.
    return AttackTarget{EntityId{7}};
  case ObjectiveType::kRetreat:
    return RetreatTarget{EntityId{7}};
  case ObjectiveType::kHide: // SIM-045: concealment — no target payload.
    return HideTarget{};
  case ObjectiveType::kSearchArea:
    return SearchAreaTarget{Vec2{5.0f, 6.0f}};
  case ObjectiveType::kCount:
    break;
  }
  return StayTarget{}; // Fail-closed: the sentinel never carries a target.
}

/// A value-constructed held entry: an instance of \c type with the given
/// committed priority, slot and id. Selection reads the id (the record),
/// the slot (incumbent keying) and the definition's type (suppression);
/// the rest completes the aggregate (ids/owner are placeholders — the
/// pure selector never resolves them).
ObjectiveEntry heldWith(ObjectiveType type, float priority, ObjectiveSlot slot,
                        ObjectiveId id,
                        ObjectiveStatus status = ObjectiveStatus::kActive) {
  ObjectiveEntry entry{};
  entry.instance.id = id;
  entry.instance.owner = CharacterId{1};
  entry.instance.definition = defOf(type);
  entry.instance.target = targetFor(type);
  entry.instance.status = status;
  entry.instance.progress = 0.0f;
  entry.instance.source = ObjectiveSource::kInternal;
  entry.priority = priority;
  entry.slot = slot;
  return entry;
}

/// A value-constructed generated candidate with a distinguishable
/// priority (the record-pin identity handle).
ObjectiveCandidate genWith(ObjectiveType type, float priority,
                           GenerationRuleId rule =
                               GenerationRuleId::kRemainWithGroup) {
  ObjectiveCandidate candidate{};
  candidate.definition = defOf(type);
  candidate.target = targetFor(type);
  candidate.priority = priority;
  candidate.rule = rule;
  return candidate;
}

/// A scored set with hand-picked EXACT totals — the policy cases'
/// instrument: selection reads only \c total (the breakdown is one layer
/// down, SIM-022's), so exact totals are the bit-exact control over the
/// margin comparison the scoring pipeline cannot offer. Factors stay
/// zero; the real-score pins live in cases 7 and 11, where the chain's
/// composition is the subject.
ObjectiveScoreSet scoredWith(const std::vector<float> &heldTotals,
                             const std::vector<float> &generatedTotals) {
  ObjectiveScoreSet scored;
  for (float total : heldTotals) {
    UtilityScore score{};
    score.total = total;
    scored.held.push_back(score);
  }
  for (float total : generatedTotals) {
    UtilityScore score{};
    score.total = total;
    scored.generated.push_back(score);
  }
  return scored;
}

// ---------------------------------------------------------------------------
// Shape fixture for the commit and chain cases (the scoring suite's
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
struct SelectionWorld {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;
  CharacterId alpha; // roomA {2,5}
  CharacterId beta;  // roomA {8,5}
  CharacterId gamma; // roomB {15,5}

  SelectionWorld() : harness(kSelectionSeed) {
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

  /// Insert a kStay objective; REQUIREs kInserted; returns the id.
  ObjectiveId insertStay(CharacterId who, float priority,
                         ObjectiveSource source = ObjectiveSource::kPlayer) {
    ObjectiveId id;
    REQUIRE(manager().insertObjective(world(), who, defOf(ObjectiveType::kStay),
                                      StayTarget{}, source, priority, id) ==
            ObjectiveInsertResult::kInserted);
    return id;
  }

  /// Destroy \c who's entity; REQUIREs kOk. The established invalidity
  /// construction (the manager/candidates suites' pattern).
  void destroy(CharacterId who) {
    REQUIRE(world().entities().destroy(EntityId(who)) == Status::kOk);
  }
};

// ---------------------------------------------------------------------------
// Case 1 — terms structure: the authored value, the guards, the vocabularies
// ---------------------------------------------------------------------------

TEST_CASE("selection: the default terms carry the authored margin and pass "
          "their guards",
          "[selection]") {
  // The margin, pinned bit-exactly (a terms edit is a deliberate act;
  // the suite makes it visible).
  REQUIRE(bitsEqual(kDefaultSelectionTerms.switchMargin, 0.05f));

  // The guard holds for the default (the compile-time assert already
  // enforces it; the runtime re-pin documents the contract).
  REQUIRE(kSelectionTermsValid(kDefaultSelectionTerms));

  // The guard has teeth: NaN, ±inf and out-of-range margins fail it;
  // the legal edges (0.0 = pure strict->, 1.0 = absolute lock) pass.
  REQUIRE_FALSE(kSelectionTermsValid(SelectionTerms{std::numeric_limits<float>::quiet_NaN()}));
  REQUIRE_FALSE(kSelectionTermsValid(SelectionTerms{std::numeric_limits<float>::infinity()}));
  REQUIRE_FALSE(kSelectionTermsValid(SelectionTerms{-std::numeric_limits<float>::infinity()}));
  REQUIRE_FALSE(kSelectionTermsValid(SelectionTerms{-0.1f}));
  REQUIRE_FALSE(kSelectionTermsValid(SelectionTerms{1.1f}));
  REQUIRE(kSelectionTermsValid(SelectionTerms{0.0f}));
  REQUIRE(kSelectionTermsValid(SelectionTerms{1.0f}));

  // The reason vocabulary: five values, declaration order pinned (the
  // append-only discipline — renumbering would silently reinterpret
  // every stored record and event).
  REQUIRE(static_cast<int>(SelectionReason::kNoCandidates) == 0);
  REQUIRE(static_cast<int>(SelectionReason::kRetainPrimary) == 1);
  REQUIRE(static_cast<int>(SelectionReason::kCommitNew) == 2);
  REQUIRE(static_cast<int>(SelectionReason::kReplacePrimary) == 3);
  REQUIRE(static_cast<int>(SelectionReason::kPromoteHeld) == 4);

  // The commit outcome vocabulary: four values, declaration order.
  REQUIRE(static_cast<int>(SelectionCommitResult::kCommitted) == 0);
  REQUIRE(static_cast<int>(SelectionCommitResult::kRetained) == 1);
  REQUIRE(static_cast<int>(SelectionCommitResult::kNoCandidates) == 2);
  REQUIRE(static_cast<int>(SelectionCommitResult::kFailed) == 3);
}

// ---------------------------------------------------------------------------
// Case 2 — ranking and tie-breaks (D3): first strict maximum, ties earliest
// ---------------------------------------------------------------------------

TEST_CASE("selection: the best challenger is the first strict maximum in "
          "set order — ties fall to the earliest entry",
          "[selection]") {
  SECTION("equal-scoring secondaries: the earlier one wins") {
    // Primary (incumbent, low) + two equal-scoring secondaries: both
    // clear the margin, the earlier (lower index) is the challenger.
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.1f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.held.push_back(
        heldWith(ObjectiveType::kInvestigate, 0.5f, ObjectiveSlot::kSecondary, ObjectiveId{2}));
    set.held.push_back(
        heldWith(ObjectiveType::kAvoidArea, 0.5f, ObjectiveSlot::kSecondary, ObjectiveId{3}));
    const ObjectiveScoreSet scored = scoredWith({0.10f, 0.50f, 0.50f}, {});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kPromoteHeld);
    REQUIRE(decision.winner.has_value());
    REQUIRE(*decision.winner == ObjectiveId{2}); // the earlier entry, not {3}
    REQUIRE(bitsEqual(decision.challengerTotal, 0.50f));
  }

  SECTION("a held-vs-generated tie falls to the held entry") {
    // Held is scanned first, so on a bit-equal total the held challenger
    // wins — the reason itself proves it (kPromoteHeld, not
    // kReplacePrimary).
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.1f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.held.push_back(
        heldWith(ObjectiveType::kInvestigate, 0.5f, ObjectiveSlot::kSecondary, ObjectiveId{2}));
    set.generated.push_back(genWith(ObjectiveType::kAvoidArea, 0.5f));
    const ObjectiveScoreSet scored = scoredWith({0.10f, 0.50f}, {0.50f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kPromoteHeld);
    REQUIRE(decision.winner.has_value());
    REQUIRE(*decision.winner == ObjectiveId{2});
    REQUIRE_FALSE(decision.challenger.has_value());
  }

  SECTION("equal-scoring generated candidates: production order wins") {
    // No holdings: no incumbent, unconditional win — and between the
    // two equal generated candidates the earlier (production order) is
    // the challenger. The distinguishable priorities identify the winner.
    ObjectiveCandidateSet set;
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.3f));
    set.generated.push_back(genWith(ObjectiveType::kAvoidArea, 0.7f));
    const ObjectiveScoreSet scored = scoredWith({}, {0.50f, 0.50f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kCommitNew);
    REQUIRE(decision.challenger.has_value());
    REQUIRE(candidateEqual(*decision.challenger,
                           genWith(ObjectiveType::kInvestigate, 0.3f)));
    REQUIRE(bitsEqual(decision.challenger->priority, 0.3f));
  }
}

// ---------------------------------------------------------------------------
// Case 3 — incumbent identification: slot-keyed, never positional (§3.3)
// ---------------------------------------------------------------------------

TEST_CASE("selection: the incumbent is the primary-slot entry, keyed by "
          "slot — never by position",
          "[selection]") {
  SECTION("the normal case: held[0] is the primary and the incumbent") {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.held.push_back(
        heldWith(ObjectiveType::kInvestigate, 0.2f, ObjectiveSlot::kSecondary, ObjectiveId{2}));
    const ObjectiveScoreSet scored = scoredWith({0.50f, 0.10f}, {});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
    REQUIRE(decision.incumbent.has_value());
    REQUIRE(*decision.incumbent == ObjectiveId{1});
    REQUIRE(bitsEqual(decision.incumbentTotal, 0.50f));
    REQUIRE(decision.winner.has_value());
    REQUIRE(*decision.winner == ObjectiveId{1}); // the retain selects the incumbent
  }

  SECTION("the suspended-primary case: held[0] is a secondary — no incumbent") {
    // Collection filtered the suspended primary occupant out of the set,
    // so held[0] is a SECONDARY: positional keying would name it
    // incumbent (and demand a margin). Slot keying finds no kPrimary
    // entry → no incumbent → the challenger wins UNCONDITIONALLY.
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.9f, ObjectiveSlot::kSecondary, ObjectiveId{2}));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.1f));
    const ObjectiveScoreSet scored = scoredWith({0.01f}, {0.99f});

    const SelectionDecision decision = selectObjective(set, scored);
    // kCommitNew (not kReplacePrimary) — the no-incumbent path, proven
    // by the reason itself; the low challenger total (0.99 vs nothing)
    // would never clear a margin against a 0.01 "positional incumbent".
    REQUIRE(decision.reason == SelectionReason::kCommitNew);
    REQUIRE_FALSE(decision.incumbent.has_value());
    REQUIRE(bitsEqual(decision.incumbentTotal, 0.0f));
  }

  SECTION("held secondaries without an incumbent promote unconditionally") {
    // The held-only variant of the same case: a secondary wins with no
    // incumbent and no margin (nothing to be sticky about).
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.01f, ObjectiveSlot::kSecondary, ObjectiveId{2}));
    const ObjectiveScoreSet scored = scoredWith({0.01f}, {});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kPromoteHeld);
    REQUIRE(decision.winner.has_value());
    REQUIRE(*decision.winner == ObjectiveId{2});
    REQUIRE_FALSE(decision.incumbent.has_value());
  }

  SECTION("the empty set decides kNoCandidates") {
    const ObjectiveCandidateSet set;
    const ObjectiveScoreSet scored;

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kNoCandidates);
    REQUIRE_FALSE(decision.winner.has_value());
    REQUIRE_FALSE(decision.challenger.has_value());
    REQUIRE_FALSE(decision.incumbent.has_value());
    REQUIRE(bitsEqual(decision.incumbentTotal, 0.0f));
    REQUIRE(bitsEqual(decision.challengerTotal, 0.0f));
  }
}

// ---------------------------------------------------------------------------
// Case 4 — margin arithmetic (AC1, D2): the bit-exact boundary
// ---------------------------------------------------------------------------

TEST_CASE("selection: the margin threshold is strict — at the margin "
          "retains, past it switches",
          "[selection]") {
  // The instrument: incumbent total 0.50, default margin 0.05, so the
  // switch threshold is 0.55 — pinned bit-exactly (the implementation's
  // single float addition, recomputed identically here).
  const float threshold = 0.50f + 0.05f;

  const auto decideWith = [](float challengerTotal,
                             const SelectionTerms &terms =
                                 kDefaultSelectionTerms) {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.6f));
    const ObjectiveScoreSet scored =
        scoredWith({0.50f}, {challengerTotal});
    return selectObjective(set, scored, terms);
  };

  SECTION("below the margin: retains") {
    const SelectionDecision decision = decideWith(0.54f);
    REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
    REQUIRE(bitsEqual(decision.challengerTotal, 0.54f));
  }

  SECTION("exactly at the margin: retains — strict >") {
    const SelectionDecision decision = decideWith(threshold);
    REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
    REQUIRE(bitsEqual(decision.challengerTotal, threshold));
    // The comparison the decision records re-derives (AC3):
    REQUIRE_FALSE(decision.challengerTotal >
                  decision.incumbentTotal + decision.margin);
  }

  SECTION("one ulp past the margin: switches") {
    const float past = std::nextafterf(threshold, std::numeric_limits<float>::infinity());
    REQUIRE(past > threshold); // the ulp is real, not a rounding illusion
    const SelectionDecision decision = decideWith(past);
    REQUIRE(decision.reason == SelectionReason::kReplacePrimary);
    REQUIRE(bitsEqual(decision.challengerTotal, past));
    REQUIRE(decision.challengerTotal >
            decision.incumbentTotal + decision.margin);
  }

  SECTION("no challenger: retains by absence") {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    const ObjectiveScoreSet scored = scoredWith({0.50f}, {});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
    REQUIRE(bitsEqual(decision.challengerTotal, 0.0f)); // absence, recorded
    REQUIRE(decision.winner.has_value());
    REQUIRE(*decision.winner == ObjectiveId{1});
  }

  SECTION("no incumbent: the win is unconditional — even at total 0.0") {
    ObjectiveCandidateSet set;
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.6f));
    const ObjectiveScoreSet scored = scoredWith({}, {0.0f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kCommitNew);
    REQUIRE(bitsEqual(decision.challengerTotal, 0.0f));
  }

  SECTION("custom margin 0.0: pure strict > — equal totals retain") {
    const SelectionTerms zeroMargin = {0.0f};
    const SelectionDecision equal = decideWith(0.50f, zeroMargin);
    REQUIRE(equal.reason == SelectionReason::kRetainPrimary);
    const float past = std::nextafterf(0.50f, std::numeric_limits<float>::infinity());
    const SelectionDecision switched = decideWith(past, zeroMargin);
    REQUIRE(switched.reason == SelectionReason::kReplacePrimary);
    REQUIRE(bitsEqual(switched.margin, 0.0f)); // the record carries the terms
  }

  SECTION("custom margin 1.0: absolute commitment lock") {
    const SelectionTerms locked = {1.0f};
    const SelectionDecision decision = decideWith(0.99f, locked);
    REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
  }

  SECTION("a non-finite margin fails closed toward commitment") {
    // §3.11's billing: a NaN margin makes every comparison false —
    // the decision retains, never switches on garbage terms.
    const SelectionTerms nanMargin = {std::numeric_limits<float>::quiet_NaN()};
    const SelectionDecision decision = decideWith(0.99f, nanMargin);
    REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
  }
}

// ---------------------------------------------------------------------------
// Case 5 — same-type suppression (D4, SIM-021's deferred policy)
// ---------------------------------------------------------------------------

TEST_CASE("selection: a generated candidate whose type matches an eligible "
          "held entry never wins — however high it scores",
          "[selection]") {
  SECTION("the top-scoring same-type candidate is suppressed") {
    // Held: a kStay primary (incumbent, 0.10). Generated: a kStay
    // candidate at 0.99 (top) and a kInvestigate candidate at 0.40.
    // Suppression kills the kStay candidate; the challenger is the
    // kInvestigate one — the recorded total (0.40, not 0.99) proves it.
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.1f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.generated.push_back(genWith(ObjectiveType::kStay, 0.9f));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.4f));
    const ObjectiveScoreSet scored = scoredWith({0.10f}, {0.99f, 0.40f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kReplacePrimary);
    REQUIRE(decision.challenger.has_value());
    REQUIRE(decision.challenger->definition.type == ObjectiveType::kInvestigate);
    REQUIRE(bitsEqual(decision.challengerTotal, 0.40f));
  }

  SECTION("no type match: no suppression") {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.1f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.4f));
    const ObjectiveScoreSet scored = scoredWith({0.10f}, {0.40f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kReplacePrimary);
    REQUIRE(decision.challenger->definition.type == ObjectiveType::kInvestigate);
  }

  SECTION("suppression scans ALL held entries, not just the incumbent") {
    // The secondary holds kAvoidArea: the generated kAvoidArea candidate
    // is suppressed against it (SIM-020 D2's one-per-type policy spans
    // every slot), and the next-best unsuppressed candidate wins.
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.1f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.held.push_back(heldWith(ObjectiveType::kAvoidArea, 0.2f,
                                ObjectiveSlot::kSecondary, ObjectiveId{2}));
    set.generated.push_back(genWith(ObjectiveType::kAvoidArea, 0.9f));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.3f));
    const ObjectiveScoreSet scored = scoredWith({0.10f, 0.20f}, {0.99f, 0.30f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kReplacePrimary);
    REQUIRE(decision.challenger->definition.type == ObjectiveType::kInvestigate);
    REQUIRE(bitsEqual(decision.challengerTotal, 0.30f));
  }

  SECTION("the suspended-same-type gap: accepted behaviour, pinned") {
    // §3.6's recorded gap as behaviour: alpha holds a SUSPENDED kStay
    // primary plus an eligible kInvestigate secondary. Collection
    // filtered the suspended entry out, so the set shows no eligible
    // kStay — a generated kStay candidate is NOT suppressed against it
    // (suppression scans the set's eligible-held types, not every
    // holding), and with no incumbent in the set it commits
    // unconditionally. Resuming the suspended entry leaves the pair
    // coexisting — SIM-020 D2's one-per-type policy spans generation's
    // own commit path, not the manager's.
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    const ObjectiveId suspendedStay = fx.insertStay(fx.alpha, 0.4f);
    ObjectiveId investigate;
    REQUIRE(fx.manager().insertObjective(
                fx.world(), fx.alpha, defOf(ObjectiveType::kInvestigate),
                PointTarget{Vec2{1.0f, 2.0f}}, ObjectiveSource::kPlayer,
                0.6f, investigate) == ObjectiveInsertResult::kInserted);
    REQUIRE(fx.manager().suspendObjective(fx.world(), suspendedStay) ==
            ObjectiveHoldResult::kApplied);
    fx.settle();

    // The set collection would produce: the suspended entry filtered
    // out, the secondary held, one generated kStay candidate.
    ObjectiveCandidateSet set;
    set.held.push_back(heldWith(ObjectiveType::kInvestigate, 0.6f,
                                ObjectiveSlot::kSecondary, investigate));
    set.generated.push_back(genWith(ObjectiveType::kStay, 0.5f));
    const ObjectiveScoreSet scored = scoredWith({0.50f}, {0.70f});

    // Not suppressed (no eligible kStay in the set) — and with the
    // suspended primary filtered out, no incumbent: unconditional.
    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kCommitNew);
    REQUIRE(decision.challenger.has_value());
    REQUIRE(decision.challenger->definition.type == ObjectiveType::kStay);

    // The set is not full (two held, one slot free): the commit inserts.
    REQUIRE(commitSelection(fx.world(), fx.alpha, decision) ==
            SelectionCommitResult::kCommitted);
    fx.resolveAll();
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha)->heldCount() == 3u);

    // Resume the suspended entry: the primary slot is occupied (the
    // suspended occupant still sits in it), so no cascade fires.
    REQUIRE(fx.manager().resumeObjective(fx.world(), suspendedStay) ==
            ObjectiveHoldResult::kApplied);
    fx.resolveAll();

    // The accepted gap as final state: two kStay entries coexist.
    const ObjectiveSet *held = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(held != nullptr);
    REQUIRE(held->heldCount() == 3u);
    REQUIRE(held->primary.has_value());
    REQUIRE(held->primary->instance.id == suspendedStay);
    REQUIRE(held->primary->instance.status == ObjectiveStatus::kActive);
    REQUIRE(held->primary->instance.definition.type == ObjectiveType::kStay);
    std::size_t stayCount = 0;
    if (held->primary->instance.definition.type == ObjectiveType::kStay) {
      ++stayCount;
    }
    for (const auto &secondary : held->secondaries) {
      if (secondary.has_value() &&
          secondary->instance.definition.type == ObjectiveType::kStay) {
        ++stayCount;
      }
    }
    REQUIRE(stayCount == 2u);
  }
}

// ---------------------------------------------------------------------------
// Case 6 — kNoCandidates: the decision, and the commit that changes nothing
// ---------------------------------------------------------------------------

TEST_CASE("selection: the empty set decides kNoCandidates, and committing "
          "it publishes nothing and changes nothing",
          "[selection]") {
  SelectionWorld fx;
  SIM_HARNESS_CONTEXT(fx.harness);

  SECTION("the empty set decides kNoCandidates") {
    const ObjectiveCandidateSet set;
    const ObjectiveScoreSet scored;
    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kNoCandidates);

    fx.settle();
    REQUIRE(commitSelection(fx.world(), fx.beta, decision) ==
            SelectionCommitResult::kNoCandidates);
    fx.resolveAll();
    REQUIRE(countEntries(fx.recorder()) == 0u);
    REQUIRE(fx.manager().findSet(fx.world(), fx.beta) == nullptr);
  }

  SECTION("a misaligned set pair trips the mirror guard — fail-closed") {
    // The defensive guard (§3.12's mirror-alignment guarantee): a set
    // with a held entry but a scored set whose held vector is empty can
    // never occur through collect→score (the mirror is index-for-index
    // by construction), but if one ever did, the selector fails closed
    // toward kNoCandidates — never indexing across vectors.
    // A real holding exists, so "the guard decided, not the commit" is
    // observable: the holding must survive the failed commit untouched.
    const ObjectiveId held = fx.insertStay(fx.alpha, 0.5f);
    fx.settle();

    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    const ObjectiveScoreSet scored = scoredWith({}, {}); // held mirror EMPTY

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kNoCandidates);

    REQUIRE(commitSelection(fx.world(), fx.alpha, decision) ==
            SelectionCommitResult::kNoCandidates);
    fx.resolveAll();
    REQUIRE(countEntries(fx.recorder()) == 0u);
    // The holdings are untouched (the guard decided, not the commit).
    REQUIRE(fx.manager().find(fx.world(), held) != nullptr);
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha)->heldCount() == 1u);
  }
}

// ---------------------------------------------------------------------------
// Case 7 — purity and determinism (AC4)
// ---------------------------------------------------------------------------

TEST_CASE("selection: the same decision context produces bit-identical "
          "decisions — and nothing outside it moves one",
          "[selection]") {
  SECTION("repeat selection is bit-identical") {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.6f));
    const ObjectiveScoreSet scored = scoredWith({0.50f}, {0.60f});

    const SelectionDecision first = selectObjective(set, scored);
    for (int i = 0; i < 10; ++i) {
      const SelectionDecision again = selectObjective(set, scored);
      REQUIRE(decisionEqual(first, again));
    }
  }

  SECTION("the world can move underneath — the frozen set does not") {
    // The AC4 pin, dynamic: collect and score, then mutate the world
    // (insert another holding), then select again on the SAME set and
    // scored values — bit-identical decisions. The selector reads no
    // world, so nothing it could read has changed.
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.insertStay(fx.alpha, 0.4f);
    fx.perceiveAndResolve();
    fx.generateAndResolve();

    const ObjectiveCandidateSet set =
        collectObjectiveCandidates(fx.world(), fx.alpha);
    const ObjectiveScoreSet scored = scoreObjectiveSet(set);
    const SelectionDecision first = selectObjective(set, scored);

    fx.insertStay(fx.alpha, 0.9f); // the world moves
    fx.resolveAll();

    const SelectionDecision again = selectObjective(set, scored);
    REQUIRE(decisionEqual(first, again));
  }

  SECTION("the record's payload is independent of later set mutation") {
    // D8's pin: the decision copies its generated winner — mutating the
    // source set afterwards leaves the record untouched (the record
    // outlives the snapshot, by design).
    ObjectiveCandidateSet set;
    set.generated.push_back(genWith(ObjectiveType::kStay, 0.6f));
    const ObjectiveScoreSet scored = scoredWith({}, {0.70f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kCommitNew);
    REQUIRE(decision.challenger.has_value());

    set.generated[0].priority = 0.99f; // the set moves on
    REQUIRE(bitsEqual(decision.challenger->priority, 0.6f));
  }
}

// ---------------------------------------------------------------------------
// Case 8 — the commit paths (AC2, D5–D8): every outcome, incl. the failures
// ---------------------------------------------------------------------------

TEST_CASE("selection: commit applies the decision through the manager — "
          "and publishes only what happened",
          "[selection]") {
  SECTION("insert: a generated winner with no incumbent commits as kInternal") {
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    // A hand-built decision context: one generated candidate, no holdings.
    ObjectiveCandidateSet set;
    set.generated.push_back(genWith(ObjectiveType::kStay, 0.6f));
    const ObjectiveScoreSet scored = scoredWith({}, {0.70f});
    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kCommitNew);

    fx.settle();
    REQUIRE(commitSelection(fx.world(), fx.beta, decision) ==
            SelectionCommitResult::kCommitted);
    fx.resolveAll();

    // The state: one held objective, primary, the candidate's OWN
    // priority (SIM-019 D3's conversion — no score touched it), source
    // kInternal (SIM-020's billing), active.
    const ObjectiveSet *held = fx.manager().findSet(fx.world(), fx.beta);
    REQUIRE(held != nullptr);
    REQUIRE(held->heldCount() == 1u);
    REQUIRE(held->primary.has_value());
    REQUIRE(held->primary->instance.definition.type == ObjectiveType::kStay);
    REQUIRE(bitsEqual(held->primary->priority, 0.6f));
    REQUIRE(held->primary->instance.source == ObjectiveSource::kInternal);
    REQUIRE(held->primary->instance.status == ObjectiveStatus::kActive);

    // The events: Started, then Selected with the NEWLY ISSUED id —
    // exactly two, in that order.
    const auto started = fx.recorder().ofType<ObjectiveStarted>();
    const auto selected = fx.recorder().ofType<ObjectiveSelected>();
    REQUIRE(started.size() == 1u);
    REQUIRE(selected.size() == 1u);
    REQUIRE(selected[0].objective == started[0].objective);
    REQUIRE(selected[0].reason == SelectionReason::kCommitNew);
    REQUIRE(firstPositionOf<ObjectiveStarted>(fx.recorder()) <
            firstPositionOf<ObjectiveSelected>(fx.recorder()));
  }

  SECTION("replace: an above-margin generated challenger supersedes the "
          "incumbent — make-before-break, event order pinned") {
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    const ObjectiveId primary = fx.insertStay(fx.alpha, 0.5f);
    const ObjectiveId secondary = fx.insertStay(fx.alpha, 0.6f);
    fx.settle();

    // A hand-built kReplacePrimary decision (commit takes any decision —
    // the record is self-contained, D8).
    SelectionDecision decision{};
    decision.reason = SelectionReason::kReplacePrimary;
    decision.challenger = genWith(ObjectiveType::kInvestigate, 0.7f);
    decision.incumbent = primary;
    decision.incumbentTotal = 0.40f;
    decision.challengerTotal = 0.60f;
    decision.margin = 0.05f;

    REQUIRE(commitSelection(fx.world(), fx.alpha, decision) ==
            SelectionCommitResult::kCommitted);
    fx.resolveAll();

    // The state: the new entry took the displaced's slot (primary); the
    // displaced is gone (find answers null); the secondary is untouched.
    const ObjectiveSet *held = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(held != nullptr);
    REQUIRE(held->heldCount() == 2u);
    REQUIRE(held->primary.has_value());
    REQUIRE(held->primary->instance.definition.type ==
            ObjectiveType::kInvestigate);
    REQUIRE(bitsEqual(held->primary->priority, 0.7f));
    REQUIRE(held->primary->instance.source == ObjectiveSource::kInternal);
    REQUIRE(fx.manager().find(fx.world(), primary) == nullptr);
    REQUIRE(held->secondaries[0].has_value());
    REQUIRE(held->secondaries[0]->instance.id == secondary);

    // The events, in the fixed order: Started (new) → Abandoned
    // {displaced, kSuperseded} (old) → Selected (the decision record).
    const auto started = fx.recorder().ofType<ObjectiveStarted>();
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    const auto selected = fx.recorder().ofType<ObjectiveSelected>();
    REQUIRE(started.size() == 1u);
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(selected.size() == 1u);
    REQUIRE(abandoned[0].objective == primary);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kSuperseded);
    REQUIRE(selected[0].objective == started[0].objective);
    REQUIRE(selected[0].reason == SelectionReason::kReplacePrimary);
    REQUIRE(firstPositionOf<ObjectiveStarted>(fx.recorder()) <
            firstPositionOf<ObjectiveAbandoned>(fx.recorder()));
    REQUIRE(firstPositionOf<ObjectiveAbandoned>(fx.recorder()) <
            firstPositionOf<ObjectiveSelected>(fx.recorder()));
  }

  SECTION("promote: a held winner moves up — no lifecycle events, fields survive") {
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    const ObjectiveId primary = fx.insertStay(fx.alpha, 0.5f);
    const ObjectiveId secondary = fx.insertStay(fx.alpha, 0.6f);
    // A consumer-owned write through the mutable find (SIM-018 D8's
    // sanctioned channel): progress must survive the swap.
    ObjectiveEntry *primaryEntry = fx.manager().find(fx.world(), primary);
    REQUIRE(primaryEntry != nullptr);
    primaryEntry->instance.progress = 0.3f;
    fx.settle();

    SelectionDecision decision{};
    decision.reason = SelectionReason::kPromoteHeld;
    decision.winner = secondary;
    decision.incumbent = primary;
    decision.incumbentTotal = 0.40f;
    decision.challengerTotal = 0.60f;
    decision.margin = 0.05f;

    REQUIRE(commitSelection(fx.world(), fx.alpha, decision) ==
            SelectionCommitResult::kCommitted);
    fx.resolveAll();

    // The state: the swap — winner primary (fields intact), the old
    // primary relocated to the winner's old slot (progress included).
    const ObjectiveSet *held = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(held != nullptr);
    REQUIRE(held->primary.has_value());
    REQUIRE(held->primary->instance.id == secondary);
    REQUIRE(held->primary->slot == ObjectiveSlot::kPrimary);
    REQUIRE(bitsEqual(held->primary->priority, 0.6f));
    REQUIRE(held->secondaries[0].has_value());
    REQUIRE(held->secondaries[0]->instance.id == primary);
    REQUIRE(held->secondaries[0]->slot == ObjectiveSlot::kSecondary);
    REQUIRE(bitsEqual(held->secondaries[0]->instance.progress, 0.3f));
    REQUIRE(held->secondaries[0]->instance.status == ObjectiveStatus::kActive);

    // The events: ONLY the decision record — promotion is a slot
    // movement (the slot-movement policy: no lifecycle event).
    REQUIRE(countEntries(fx.recorder()) == 1u);
    const auto selected = fx.recorder().ofType<ObjectiveSelected>();
    REQUIRE(selected.size() == 1u);
    REQUIRE(selected[0].objective == secondary);
    REQUIRE(selected[0].reason == SelectionReason::kPromoteHeld);
  }

  SECTION("retain: publishes the record, changes nothing") {
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    const ObjectiveId primary = fx.insertStay(fx.alpha, 0.5f);
    fx.settle();

    SelectionDecision decision{};
    decision.reason = SelectionReason::kRetainPrimary;
    decision.winner = primary;
    decision.incumbent = primary;
    decision.incumbentTotal = 0.50f;
    decision.challengerTotal = 0.0f;
    decision.margin = 0.05f;

    REQUIRE(commitSelection(fx.world(), fx.alpha, decision) ==
            SelectionCommitResult::kRetained);
    fx.resolveAll();

    // Exactly one event — the retain record (the ticket's "the reason
    // for switching OR REMAINING COMMITTED").
    REQUIRE(countEntries(fx.recorder()) == 1u);
    const auto selected = fx.recorder().ofType<ObjectiveSelected>();
    REQUIRE(selected.size() == 1u);
    REQUIRE(selected[0].objective == primary);
    REQUIRE(selected[0].reason == SelectionReason::kRetainPrimary);
    // The state is untouched.
    const ObjectiveSet *held = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(held != nullptr);
    REQUIRE(held->heldCount() == 1u);
    REQUIRE(held->primary->instance.id == primary);
  }

  SECTION("a full set with a suspended primary rejects the commit honestly") {
    // The §3.4 suspended-primary case, committed: three held (full), the
    // primary slot occupied by a SUSPENDED entry. The selector sees no
    // eligible incumbent (collection filtered it) and decides kCommitNew;
    // the commit's insert rejects kSlotsFull — kFailed, NO event, and
    // the state untouched. The decision stands; the commit is honest.
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    const ObjectiveId primary = fx.insertStay(fx.alpha, 0.4f);
    fx.insertStay(fx.alpha, 0.6f);
    fx.insertStay(fx.alpha, 0.8f);
    REQUIRE(fx.manager().suspendObjective(fx.world(), primary) ==
            ObjectiveHoldResult::kApplied);
    fx.settle();

    SelectionDecision decision{};
    decision.reason = SelectionReason::kCommitNew;
    decision.challenger = genWith(ObjectiveType::kInvestigate, 0.9f);
    decision.challengerTotal = 0.90f;
    decision.margin = 0.05f;

    REQUIRE(commitSelection(fx.world(), fx.alpha, decision) ==
            SelectionCommitResult::kFailed);
    fx.resolveAll();
    REQUIRE(countEntries(fx.recorder()) == 0u);

    // The state: unchanged — three held, the primary still suspended.
    const ObjectiveSet *held = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(held != nullptr);
    REQUIRE(held->heldCount() == 3u);
    REQUIRE(held->primary.has_value());
    REQUIRE(held->primary->instance.id == primary);
    REQUIRE(held->primary->instance.status == ObjectiveStatus::kSuspended);
  }

  SECTION("stale and malformed decisions fail closed — no events") {
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);
    fx.settle();

    // A stale id: the promote path's locate misses → kUnknownObjective
    // → kFailed.
    SelectionDecision stale{};
    stale.reason = SelectionReason::kPromoteHeld;
    stale.winner = ObjectiveId{9999};
    REQUIRE(commitSelection(fx.world(), fx.alpha, stale) ==
            SelectionCommitResult::kFailed);

    // A malformed record: kRetainPrimary without a winner.
    SelectionDecision malformed{};
    malformed.reason = SelectionReason::kRetainPrimary;
    REQUIRE(commitSelection(fx.world(), fx.alpha, malformed) ==
            SelectionCommitResult::kFailed);

    // A stale replace: the incumbent id no longer resolves.
    SelectionDecision staleReplace{};
    staleReplace.reason = SelectionReason::kReplacePrimary;
    staleReplace.challenger = genWith(ObjectiveType::kInvestigate, 0.7f);
    staleReplace.incumbent = ObjectiveId{8888};
    REQUIRE(commitSelection(fx.world(), fx.alpha, staleReplace) ==
            SelectionCommitResult::kFailed);

    // A dead agent: the insert's owner validation rejects (the manager's
    // check, not re-run by the commit).
    fx.destroy(fx.gamma);
    fx.settle();
    SelectionDecision doomed{};
    doomed.reason = SelectionReason::kCommitNew;
    doomed.challenger = genWith(ObjectiveType::kStay, 0.6f);
    REQUIRE(commitSelection(fx.world(), fx.gamma, doomed) ==
            SelectionCommitResult::kFailed);

    // Nothing was published by any of them.
    fx.resolveAll();
    REQUIRE(countEntries(fx.recorder()) == 0u);
  }
}

// ---------------------------------------------------------------------------
// Case 9 — the oscillation scenario (AC1): the margin's stickiness, iterated
// ---------------------------------------------------------------------------

TEST_CASE("selection: similarly scored objectives never oscillate — the "
          "margin's stickiness, iterated",
          "[selection]") {
  // One round of the iteration: a set with the current incumbent (the
  // primary, total incTotal) and a generated challenger (total chTotal);
  // the decision, exactly as the selector would make it in a turn.
  const auto round = [](float incTotal, float chTotal) {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.6f));
    const ObjectiveScoreSet scored = scoredWith({incTotal}, {chTotal});
    return selectObjective(set, scored);
  };

  SECTION("within-margin flips never switch — repeated, they retain") {
    // A = 0.50 incumbent, B = 0.53 challenger: 0.53 < 0.50 + 0.05 →
    // retain, every round. The AC1 failure mode, run.
    for (int i = 0; i < 5; ++i) {
      const SelectionDecision decision = round(0.50f, 0.53f);
      REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
    }
  }

  SECTION("a fixed within-margin pair can never oscillate") {
    // §3.4's contradiction argument, run: A vs B at fixed totals, the
    // incumbent never changing — twenty rounds, twenty retentions.
    for (int i = 0; i < 20; ++i) {
      const SelectionDecision decision = round(0.50f, 0.53f);
      REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
    }
  }

  SECTION("above the margin, switching happens — and back needs the full "
          "margin again") {
    // A = 0.50 vs B = 0.60: 0.60 > 0.55 → switch. B becomes the
    // incumbent.
    SelectionDecision decision = round(0.50f, 0.60f);
    REQUIRE(decision.reason == SelectionReason::kReplacePrimary);
    REQUIRE(bitsEqual(decision.challengerTotal, 0.60f));

    // Now B = 0.60 is the incumbent and A = 0.50 the challenger:
    // 0.50 < 0.65 → retain, repeatedly. No immediate revert — the margin
    // protects the new incumbent exactly as it protected the old one.
    for (int i = 0; i < 5; ++i) {
      decision = round(0.60f, 0.50f);
      REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
    }

    // A wins back only with a REAL margin: 0.66 > 0.60 + 0.05.
    decision = round(0.60f, 0.66f);
    REQUIRE(decision.reason == SelectionReason::kReplacePrimary);
  }
}

// ---------------------------------------------------------------------------
// Case 10 — explainability (AC3): the record's numbers re-derive the reason
// ---------------------------------------------------------------------------

TEST_CASE("selection: every decision's numbers re-derive its reason — the "
          "explanation is arithmetic",
          "[selection]") {
  // The re-derivation contract: a switching reason with an incumbent
  // demands challengerTotal > incumbentTotal + margin; a retain with a
  // challenger demands the comparison FAILED; a retain without one
  // carries the recorded absence.
  const auto rederives = [](const SelectionDecision &d) {
    if (d.reason == SelectionReason::kReplacePrimary ||
        d.reason == SelectionReason::kPromoteHeld) {
      if (d.incumbent.has_value()) {
        REQUIRE(d.challengerTotal > d.incumbentTotal + d.margin);
      }
      // No incumbent: the win was unconditional — nothing to compare.
    } else if (d.reason == SelectionReason::kRetainPrimary) {
      REQUIRE(d.winner.has_value());
      REQUIRE(d.winner == d.incumbent); // the retain selects the incumbent
      if (d.challengerTotal > 0.0f) {
        REQUIRE_FALSE(d.challengerTotal > d.incumbentTotal + d.margin);
      }
    }
  };

  SECTION("retain with a challenger: the comparison failed") {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.6f));
    const ObjectiveScoreSet scored = scoredWith({0.50f}, {0.40f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
    REQUIRE(bitsEqual(decision.incumbentTotal, 0.50f));
    REQUIRE(bitsEqual(decision.challengerTotal, 0.40f));
    REQUIRE(bitsEqual(decision.margin, 0.05f));
    // Hand arithmetic: 0.40 ≤ 0.50 + 0.05 = 0.55 → retain.
    REQUIRE_FALSE(decision.challengerTotal > decision.incumbentTotal +
                                     decision.margin);
    rederives(decision);
  }

  SECTION("replace: the comparison passed — hand arithmetic pinned") {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.6f));
    const ObjectiveScoreSet scored = scoredWith({0.50f}, {0.60f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kReplacePrimary);
    REQUIRE(bitsEqual(decision.incumbentTotal, 0.50f));
    REQUIRE(bitsEqual(decision.challengerTotal, 0.60f));
    REQUIRE(bitsEqual(decision.margin, 0.05f));
    // Hand arithmetic: 0.60 > 0.55 → switch.
    REQUIRE(decision.challengerTotal >
            decision.incumbentTotal + decision.margin);
    rederives(decision);
  }

  SECTION("promote over an incumbent: same arithmetic, held winner") {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.held.push_back(heldWith(ObjectiveType::kInvestigate, 0.7f,
                                ObjectiveSlot::kSecondary, ObjectiveId{2}));
    const ObjectiveScoreSet scored = scoredWith({0.50f, 0.70f}, {});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kPromoteHeld);
    REQUIRE(decision.winner.has_value());
    REQUIRE(*decision.winner == ObjectiveId{2});
    REQUIRE(bitsEqual(decision.incumbentTotal, 0.50f));
    REQUIRE(bitsEqual(decision.challengerTotal, 0.70f));
    rederives(decision);
  }

  SECTION("commit without an incumbent: unconditional — nothing compared") {
    ObjectiveCandidateSet set;
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.6f));
    const ObjectiveScoreSet scored = scoredWith({}, {0.20f});

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kCommitNew);
    REQUIRE_FALSE(decision.incumbent.has_value());
    REQUIRE(bitsEqual(decision.incumbentTotal, 0.0f));
    REQUIRE(bitsEqual(decision.challengerTotal, 0.20f));
    rederives(decision);
  }

  SECTION("no candidates: every field reads as absence") {
    const ObjectiveCandidateSet set;
    const ObjectiveScoreSet scored;

    const SelectionDecision decision = selectObjective(set, scored);
    REQUIRE(decision.reason == SelectionReason::kNoCandidates);
    REQUIRE_FALSE(decision.winner.has_value());
    REQUIRE_FALSE(decision.challenger.has_value());
    REQUIRE_FALSE(decision.incumbent.has_value());
    REQUIRE(bitsEqual(decision.incumbentTotal, 0.0f));
    REQUIRE(bitsEqual(decision.challengerTotal, 0.0f));
  }

  SECTION("a custom margin rides the record — the explanation never lies") {
    ObjectiveCandidateSet set;
    set.held.push_back(
        heldWith(ObjectiveType::kStay, 0.5f, ObjectiveSlot::kPrimary, ObjectiveId{1}));
    set.generated.push_back(genWith(ObjectiveType::kInvestigate, 0.6f));
    const ObjectiveScoreSet scored = scoredWith({0.50f}, {0.60f});

    // Under a 0.09 margin the same numbers RETAIN (0.60 < 0.59? no —
    // 0.50 + 0.09 = 0.59; 0.60 > 0.59 → still switches). Use 0.20:
    // 0.60 < 0.70 → retain, and the record says so.
    const SelectionDecision decision =
        selectObjective(set, scored, SelectionTerms{0.20f});
    REQUIRE(decision.reason == SelectionReason::kRetainPrimary);
    REQUIRE(bitsEqual(decision.margin, 0.20f));
    REQUIRE_FALSE(decision.challengerTotal >
                  decision.incumbentTotal + decision.margin);
    rederives(decision);
  }
}

// ---------------------------------------------------------------------------
// Case 11 — the chain composition end-to-end (sweep → collect → score →
// select → commit) on a fixture world
// ---------------------------------------------------------------------------

TEST_CASE("selection: the chain composition runs the full pipeline — and "
          "the sweep runs first",
          "[selection]") {
  SECTION("generation feeds the chain: a generated want replaces the "
          "player objective by the margin") {
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    // alpha's set is FULL of low-priority player stays (0.1f each — the
    // margin's arithmetic needs the incumbent weak enough for the
    // generated want to clear it); perception installs the belief;
    // generation runs — with the set full the kFollow candidate is
    // REJECTED into the pool (SIM-020 D1: the pool holds what a full
    // set rejects), where the chain finds it.
    const ObjectiveId stay1 = fx.insertStay(fx.alpha, 0.1f);
    const ObjectiveId stay2 = fx.insertStay(fx.alpha, 0.1f);
    fx.insertStay(fx.alpha, 0.1f);
    fx.perceiveAndResolve();
    fx.generateAndResolve();
    REQUIRE(fx.world().candidatePool().find(fx.alpha) != nullptr);
    // The set stayed full: generation committed nothing (SIM-020 D1).
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha)->heldCount() == 3u);

    // The expected decision, computed by the manual stages (the chain's
    // own sweep is a no-op here — nothing is invalid — so the manual
    // collect/score/select see exactly what the chain sees).
    const ObjectiveCandidateSet set =
        collectObjectiveCandidates(fx.world(), fx.alpha);
    REQUIRE(set.held.size() == 3u);
    REQUIRE(set.generated.size() == 1u);
    const ObjectiveScoreSet scored = scoreObjectiveSet(set);
    const SelectionDecision expected = selectObjective(set, scored);
    // The generated follow (0.5f priority, unheld — no commitment bias)
    // beats the 0.1f player stay incumbent by more than the margin on
    // the real scores; the held secondary stays do not outscore it.
    REQUIRE(expected.reason == SelectionReason::kReplacePrimary);
    REQUIRE(expected.challengerTotal >
            expected.incumbentTotal + expected.margin);

    fx.settle();
    const SelectionDecision decision =
        runDecisionSelection(fx.world(), fx.alpha);
    fx.resolveAll();

    // The chain decided identically to the manual stages.
    REQUIRE(decisionEqual(decision, expected));

    // The state: the generated follow took the incumbent's slot (kInternal,
    // the rule table's 0.5f priority); the player stay was superseded;
    // the secondary stays remain.
    const ObjectiveSet *held = fx.manager().findSet(fx.world(), fx.alpha);
    REQUIRE(held != nullptr);
    REQUIRE(held->heldCount() == 3u);
    REQUIRE(held->primary.has_value());
    REQUIRE(held->primary->instance.definition.type == ObjectiveType::kFollow);
    REQUIRE(bitsEqual(held->primary->priority, 0.5f));
    REQUIRE(held->primary->instance.source == ObjectiveSource::kInternal);
    REQUIRE(fx.manager().find(fx.world(), stay1) == nullptr);
    REQUIRE(held->secondaries[0].has_value());
    REQUIRE(held->secondaries[0]->instance.id == stay2);
    REQUIRE(held->secondaries[1].has_value());

    // The events: Started → Abandoned{kSuperseded} → Selected — exactly
    // three, in the fixed order.
    REQUIRE(countEntries(fx.recorder()) == 3u);
    REQUIRE(firstPositionOf<ObjectiveStarted>(fx.recorder()) <
            firstPositionOf<ObjectiveAbandoned>(fx.recorder()));
    REQUIRE(firstPositionOf<ObjectiveAbandoned>(fx.recorder()) <
            firstPositionOf<ObjectiveSelected>(fx.recorder()));
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == stay1);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kSuperseded);
  }

  SECTION("the sweep runs first: an invalid holding is ended before "
          "collection snapshots") {
    SelectionWorld fx;
    SIM_HARNESS_CONTEXT(fx.harness);

    // alpha holds a kFollow on beta; beta is destroyed — the holding's
    // target is invalid, and the chain's sweep must end it BEFORE
    // collection (so the decision is kNoCandidates, not a score of an
    // invalid candidate).
    ObjectiveId follow;
    REQUIRE(fx.manager().insertObjective(
                fx.world(), fx.alpha, defOf(ObjectiveType::kFollow),
                EntityTarget{EntityId(fx.beta)}, ObjectiveSource::kPlayer,
                0.5f, follow) == ObjectiveInsertResult::kInserted);
    fx.destroy(fx.beta);
    fx.resolveAll();
    fx.settle();

    const SelectionDecision decision =
        runDecisionSelection(fx.world(), fx.alpha);

    // The decision: nothing left to decide.
    REQUIRE(decision.reason == SelectionReason::kNoCandidates);
    fx.resolveAll();

    // The events: exactly one — the sweep's ObjectiveAbandoned
    // {kTargetInvalid} (the chain itself publishes nothing else;
    // kNoCandidates commits to nothing).
    REQUIRE(countEntries(fx.recorder()) == 1u);
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == follow);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kTargetInvalid);

    // The state: erase-on-empty — the agent holds nothing.
    REQUIRE(fx.manager().findSet(fx.world(), fx.alpha) == nullptr);
  }
}

} // namespace