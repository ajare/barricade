// ---------------------------------------------------------------------------
// SIM-029: the [diagnostics] suite.
//
// System-tier tests (proposal §6): real WorldStates with compiled
// blueprints, real holdings, real plans, and the FULL canonical
// installation — the recording is the ticket's subject, so the tests run
// the shipped loop and assert on the store it feeds. The cases follow the
// proposal's verification plan (T1-T15): the unexpected decision traced
// end to end, the score-breakdown arithmetic, the exclusion and suppression
// coverage, the sweep record, the planning-failure and action-outcome
// records, the hold record, the write-only pin, the determinism pin, the
// ring cap, the empty-turn honesty and the cadence/isolation pins.
//
// Driving posture: the end-to-end cases run the canonical turn through
// harness.runSteps or runDecisionLoop directly (the recording cases need
// the loop's per-turn records isolated from the turn's other systems, so
// they call runDecisionLoop directly with hand-built state — the
// test_decision_loop.cpp posture).
// ---------------------------------------------------------------------------

#include "barricade/world/decision_diagnostics.hpp"

#include <catch.hpp>

#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "barricade/world/action_executor.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/objective_generation.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/plan.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/world_state.hpp"
#include "support/event_recorder.hpp"
#include "support/sim_harness.hpp"

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

constexpr std::uint64_t kDiagnosticsSeed = 0x029DEC1D1A7EULL;

// ---------------------------------------------------------------------------
// Shape fixtures (the test_decision_loop.cpp shapes, programmatic)
// ---------------------------------------------------------------------------

/// CCW 10×10 square with its lower-left corner at (dx, dy).
std::vector<Vec2> roomSquare(float dx, float dy) {
  return {{dx, dy},
          {dx + 10.0f, dy},
          {dx + 10.0f, dy + 10.0f},
          {dx, dy + 10.0f}};
}

RoomId addRoom(WorldState &world, const std::vector<Vec2> &vertices,
               const std::string &name = "room") {
  auto def = RoomDefinition::tryCreate(name, vertices);
  REQUIRE(def.has_value());
  RoomId id;
  REQUIRE(world.blueprint().addRoom(std::move(*def), id) == Status::kOk);
  return id;
}

AgentDefinitionId addDefinition(WorldState &world,
                                const std::string &name = "Guard") {
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(CharacterDefinition{name, CharacterProperties{}},
                               id) == Status::kOk);
  return id;
}

CharacterId spawnGuard(WorldState &world, AgentDefinitionId def, RoomId room,
                       Vec2 position) {
  CharacterId id;
  REQUIRE(spawnCharacter(world, def, room, position, id) == Status::kOk);
  return id;
}

/// The builtin ActionId of \c kind, resolved from the registry (never
/// hard-coded — the builtin install order is documented but the test reads
/// it, so a reorder cannot silently retarget a step).
ActionId actionIdOf(const WorldState &world, ActionKind kind) {
  for (const auto &[id, def] : world.actions().definitions()) {
    if (def.kind == kind) {
      return id;
    }
  }
  return ActionId{}; // Unreachable for the builtin six; loud if it ever is.
}

/// A definition of the given type with the chosen persistence policy.
ObjectiveDefinition defOf(ObjectiveType type,
                          ObjectivePersistence persistence =
                              ObjectivePersistence::kPersistent) {
  ObjectiveDefinition def;
  def.type = type;
  def.persistence = persistence;
  return def;
}

// ---------------------------------------------------------------------------
// Event-stream rendering (the write-only pin)
// ---------------------------------------------------------------------------

/// A deterministic rendering of the decision-, plan- and action-lifecycle
/// events in delivery order (the test_decision_loop.cpp rendering — the
/// write-only pin compares two runs' turn-2 streams).
std::string renderPipeline(const EventRecorder &recorder) {
  const auto num = [](auto id) { return std::to_string(id.raw()); };
  std::string out;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    const AnyEvent &event = entry.event;
    if (const auto *p = std::get_if<ObjectiveStarted>(&event)) {
      out += "ObjStarted(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveSelected>(&event)) {
      out += "ObjSelected(" + num(p->objective) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ObjectiveCompleted>(&event)) {
      out += "ObjCompleted(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<ObjectiveAbandoned>(&event)) {
      out += "ObjAbandoned(" + num(p->objective) + "," + num(p->owner) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ObjectiveSuspended>(&event)) {
      out += "ObjSuspended(" + num(p->objective) + "," + num(p->owner) + ")";
    } else if (const auto *p = std::get_if<PlanEngaged>(&event)) {
      out += "PlanEngaged(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanReplanned>(&event)) {
      out += "PlanReplanned(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanCompleted>(&event)) {
      out += "PlanCompleted(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanFailed>(&event)) {
      out += "PlanFailed(" + num(p->objective) + "," + num(p->agent) + ")";
    } else if (const auto *p = std::get_if<PlanInterrupted>(&event)) {
      out += "PlanInterrupted(" + num(p->objective) + "," + num(p->agent) +
             "," + std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ActionStarted>(&event)) {
      out += "ActStarted(" + num(p->action) + "," + num(p->actor) + ")";
    } else if (const auto *p = std::get_if<ActionCompleted>(&event)) {
      out += "ActCompleted(" + num(p->action) + "," + num(p->actor) + ")";
    } else if (const auto *p = std::get_if<ActionInterrupted>(&event)) {
      out += "ActInterrupted(" + num(p->action) + "," + num(p->actor) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<ActionFailed>(&event)) {
      out += "ActFailed(" + num(p->action) + "," + num(p->actor) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<MovementCompleted>(&event)) {
      out += "MoveCompleted(" + num(p->character) + "," + num(p->destination) +
             ")";
    } else if (const auto *p = std::get_if<MovementInterrupted>(&event)) {
      out += "MoveInterrupted(" + num(p->character) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else if (const auto *p = std::get_if<OrderRejected>(&event)) {
      out += "OrderRejected(" + num(p->character) + "," +
             std::to_string(static_cast<int>(p->reason)) + ")";
    } else {
      out += "Other"; // Any other catalog event (perception, generation...).
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// The diagnostics standing world: the chain A—(door AB)—B—(door BC)—C
/// with doors closed after compile, plus an isolated room D (no doors —
/// the unreachable-destination fixture). The blueprint is compiled and the
/// FULL canonical installation runs: installKnowledge, installActionExecutor
/// and installDecisionLoop (once per world, before the first resolve — the
/// outcome-record subscriptions ride installDecisionLoop), then
/// installSimulationSystems. The agent spawns in A.
struct DiagnosticWorld {
  SimHarness harness;
  RoomId a;
  RoomId b;
  RoomId c;
  RoomId isolated;
  AgentDefinitionId guard;
  CharacterId agent; // the pursuing agent (in A)

  DiagnosticWorld() : harness(kDiagnosticsSeed) {
    WorldState &world = harness.world();
    a = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    b = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    c = addRoom(world, roomSquare(20.0f, 0.0f), "C");
    isolated = addRoom(world, roomSquare(40.0f, 0.0f), "D");
    REQUIRE(world.blueprint().addDoor(a, 1, 0.5f, 1.0f) == Status::kOk);
    REQUIRE(world.blueprint().addDoor(b, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    // The world-level bus subscriptions, before the first resolve (the
    // once-before-first-resolve precondition).
    installKnowledge(world);
    installActionExecutor(world);
    installDecisionLoop(world);
    // The canonical system order (the decision loop is its sixth system).
    installSimulationSystems(harness.scheduler());
    guard = addDefinition(world);
    agent = spawnGuard(world, guard, a, {3.0f, 5.0f});
    // Flush the spawns' events: a clean baseline.
    world.events().resolve(world);
    harness.recorder().clear();
  }

  WorldState &world() noexcept { return harness.world(); }
  const WorldState &world() const noexcept { return harness.world(); }
  PlanManager &plans() noexcept { return world().plans(); }
  const PlanManager &plans() const noexcept { return world().plans(); }
  ObjectiveManager &objectives() noexcept { return world().objectives(); }
  const ObjectiveManager &objectives() const noexcept {
    return world().objectives();
  }
  EventRecorder &recorder() noexcept { return harness.recorder(); }
  const EventRecorder &recorder() const noexcept { return harness.recorder(); }
  DiagnosticsStore &diagnostics() noexcept { return world().diagnostics(); }
  const DiagnosticsStore &diagnostics() const noexcept {
    return world().diagnostics();
  }

  void resolveAll() { world().events().resolve(world()); }
  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    resolveAll();
    recorder().clear();
  }

  /// Insert an objective through the real manager; REQUIREs kInserted.
  ObjectiveId insert(ObjectiveType type, const ObjectiveTarget &objTarget,
                     ObjectivePersistence persistence, CharacterId who,
                     float priority = 1.0f) {
    ObjectiveId id;
    REQUIRE(objectives().insertObjective(
                world(), who, defOf(type, persistence), objTarget,
                ObjectiveSource::kPlayer, priority, id) ==
            ObjectiveInsertResult::kInserted);
    return id;
  }

  /// A step for \c kind carrying \c param, with its builtin ActionId.
  PlannedAction mkStep(ActionKind kind, ActionParameter param) const {
    PlannedAction step;
    step.action = actionIdOf(world(), kind);
    step.parameter = std::move(param);
    step.cost = 1.0f;
    return step;
  }

  /// Engage a hand-built plan (the executor's input); REQUIREs kEngaged.
  void engageManual(ObjectiveId objectiveId, CharacterId who,
                    std::vector<PlannedAction> steps) {
    Plan plan;
    plan.objective = objectiveId;
    plan.steps = std::move(steps);
    plan.totalCost = 0.0f;
    REQUIRE(plans().engage(world(), who, plan) == PlanEngageResult::kEngaged);
  }

  /// The agent's live room.
  RoomId agentRoom() const {
    const CharacterState *cs = findCharacter(world(), agent);
    REQUIRE(cs != nullptr);
    return cs->agent.room;
  }

  /// The held objective's id, or an invalid sentinel (the primary slot).
  ObjectiveId primaryId() const {
    const ObjectiveSet *set = objectives().findSet(world(), agent);
    if (set == nullptr || !set->primary.has_value()) {
      return ObjectiveId{};
    }
    return set->primary->instance.id;
  }

  /// The agent's history as pointers (convenience for the assertions).
  std::vector<const DiagnosticRecord *> history() const {
    std::vector<const DiagnosticRecord *> out;
    for (const std::reference_wrapper<const DiagnosticRecord> &ref :
         diagnostics().history(agent)) {
      out.push_back(&ref.get());
    }
    return out;
  }

  /// The agent's records of one kind, append order.
  std::vector<const DiagnosticRecord *>
  recordsOfKind(DiagnosticKind kind) const {
    std::vector<const DiagnosticRecord *> out;
    for (const DiagnosticRecord *rec : history()) {
      if (rec->kind == kind) {
        out.push_back(rec);
      }
    }
    return out;
  }
};

// ---------------------------------------------------------------------------
// Assertion helpers
// ---------------------------------------------------------------------------

/// The SIM-022 breakdown arithmetic, bit-exactly: every factor's raw ×
/// weight equals its contribution, and the contributions sum (enum order,
/// sequential accumulation — the scorer's own order) to the total.
void assertScoreArithmetic(const UtilityScore &score) {
  float sum = 0.0f;
  for (int i = 0; i < static_cast<int>(UtilityFactor::kCount); ++i) {
    const FactorTerm &term = score.factors[i];
    INFO("factor " << i << " raw=" << term.raw << " weight=" << term.weight);
    REQUIRE(term.raw * term.weight == term.weighted);
    sum += term.weighted;
  }
  INFO("sum=" << sum << " total=" << score.total);
  REQUIRE(sum == score.total);
}

// ---------------------------------------------------------------------------
// 1. (T1) The unexpected switch, traced: one kSelection record carries the
//    whole decision — evaluated entries, scores with breakdowns, the
//    decision's arithmetic — and the kPlanReconciliation row for the new
//    primary. AC1's end-to-end trace from one query.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: an unexpected switch traces through candidate "
          "generation, evaluation and selection in one record",
          "[diagnostics]") {
  DiagnosticWorld fx;

  // The scene: a follow target in B (believed there — the replan grounds
  // at the believed room), a kStay primary and a kFollow secondary held
  // beside it. The challenger's total strictly beats the incumbent's past
  // the margin (the switch-away shape — test_decision_loop #19's scene).
  const CharacterId target =
      spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
  fx.settle();
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, target, fx.b, {13.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  fx.settle();
  const ObjectiveId stayId =
      fx.insert(ObjectiveType::kStay, StayTarget{},
                ObjectivePersistence::kPersistent, fx.agent);
  const ObjectiveId followId =
      fx.insert(ObjectiveType::kFollow, EntityTarget{target},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();

  runDecisionLoop(fx.world());
  fx.resolveAll();

  // Exactly two records for the turn: the pipeline record, then the
  // reconciliation row (no outcome records: nothing failed).
  const std::vector<const DiagnosticRecord *> history = fx.history();
  REQUIRE(history.size() == 2u);
  REQUIRE(history[0]->kind == DiagnosticKind::kSelection);
  REQUIRE(history[1]->kind == DiagnosticKind::kPlanReconciliation);

  // -- The pipeline record: the whole decision (AC1) ----------------------
  const SelectionDiagnostics &diag = *history[0]->selection;
  REQUIRE(diag.collection.sweptInvalid.empty());
  REQUIRE(diag.collection.excludedHeld.empty());
  REQUIRE(diag.collection.excludedGenerated.empty());
  REQUIRE(diag.suppressed.empty());

  // Both held entries were evaluated — identity first, slot order.
  REQUIRE(diag.collection.evaluated.size() == 2u);
  REQUIRE_FALSE(diag.collection.evaluated[0].generated);
  REQUIRE(diag.collection.evaluated[0].heldId == stayId);
  REQUIRE(diag.collection.evaluated[0].slot == ObjectiveSlot::kPrimary);
  REQUIRE_FALSE(diag.collection.evaluated[1].generated);
  REQUIRE(diag.collection.evaluated[1].heldId == followId);
  REQUIRE(diag.collection.evaluated[1].slot == ObjectiveSlot::kSecondary);

  // Every score with its breakdown — and the arithmetic holds (T2's core,
  // exercised here on the live record).
  REQUIRE(diag.scores.size() == 2u);
  assertScoreArithmetic(diag.scores[0]);
  assertScoreArithmetic(diag.scores[1]);

  // The decision: the held challenger promoted; the comparison arithmetic
  // re-derives why (the margin applied, the challenger past it).
  REQUIRE(diag.decision.reason == SelectionReason::kPromoteHeld);
  REQUIRE(diag.decision.winner == followId);
  REQUIRE(diag.decision.incumbent == stayId);
  REQUIRE(diag.decision.margin == kDefaultSelectionTerms.switchMargin);
  INFO("incumbent=" << diag.decision.incumbentTotal
                    << " challenger=" << diag.decision.challengerTotal);
  REQUIRE(diag.decision.challengerTotal >
          diag.decision.incumbentTotal + diag.decision.margin);
  // The commit happened — the record says what the manager did (F1's pin:
  // the decision claims the commit, and the commit field confirms it).
  REQUIRE(diag.commit == SelectionCommitResult::kCommitted);

  // -- The reconciliation row: the new primary's initial plan -------------
  const PlanReconciliationRecord &plan = *history[1]->plan;
  REQUIRE(plan.primary == followId);
  REQUIRE(plan.outcome == ReconciliationOutcome::kInitialPlan);
  REQUIRE(plan.replan == PlanReplanResult::kReplanned);
  REQUIRE_FALSE(plan.validity.has_value());
}

// ---------------------------------------------------------------------------
// 2. (T2) The breakdown arithmetic, on a retained decision: every factor's
//    raw × weight equals its contribution; the contributions sum
//    bit-exactly to the total. AC4's "assertable in automated tests".
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: every recorded score's breakdown is arithmetically "
          "complete and bit-exact",
          "[diagnostics]") {
  DiagnosticWorld fx;
  const ObjectiveId stayId =
      fx.insert(ObjectiveType::kStay, StayTarget{},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();

  runDecisionLoop(fx.world());
  fx.resolveAll();

  const std::vector<const DiagnosticRecord *> selections =
      fx.recordsOfKind(DiagnosticKind::kSelection);
  REQUIRE(selections.size() == 1u);
  const SelectionDiagnostics &diag = *selections[0]->selection;
  REQUIRE(diag.scores.size() == 1u);
  assertScoreArithmetic(diag.scores[0]);
  // The retained decision carries the incumbent's id and totals.
  REQUIRE(diag.decision.reason == SelectionReason::kRetainPrimary);
  REQUIRE(diag.decision.winner == stayId);
  REQUIRE(diag.decision.incumbent == stayId);
  REQUIRE(diag.decision.incumbentTotal == diag.scores[0].total);
  REQUIRE(diag.commit == SelectionCommitResult::kRetained);
}

// ---------------------------------------------------------------------------
// 3. (T3) The suspended exclusion: a suspended secondary never enters
//    evaluation — the record lists it under excludedHeld with the filter
//    reason. D4's eligibility half.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: a suspended holding is excluded with the filter "
          "reason recorded",
          "[diagnostics]") {
  DiagnosticWorld fx;
  const ObjectiveId moveId =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  const ObjectiveId stayId =
      fx.insert(ObjectiveType::kStay, StayTarget{},
                ObjectivePersistence::kPersistent, fx.agent);
  REQUIRE(fx.objectives().suspendObjective(fx.world(), stayId) ==
          ObjectiveHoldResult::kApplied);
  fx.settle();

  const SelectionDiagnostics diag =
      runDecisionSelectionTraced(fx.world(), fx.agent);

  REQUIRE(diag.collection.excludedHeld.size() == 1u);
  REQUIRE(diag.collection.excludedHeld[0].reason ==
          CollectionFilterReason::kSuspended);
  REQUIRE(diag.collection.excludedHeld[0].entry.instance.id == stayId);
  REQUIRE_FALSE(diag.collection.excludedHeld[0].validity.has_value());
  REQUIRE(diag.collection.evaluated.size() == 1u);
  REQUIRE(diag.collection.evaluated[0].heldId == moveId);
  REQUIRE(diag.scores.size() == 1u);
  REQUIRE(diag.decision.reason == SelectionReason::kRetainPrimary);
}

// ---------------------------------------------------------------------------
// 4. (T4) The invalid-target exclusion, both tiers: the direct collection
//    records kTargetInvalid with the per-kind verdict; the loop's chain
//    ends the holding through the sweep first (sweptInvalid + the
//    ObjectiveAbandoned event — the sweep coverage, D4).
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: an invalid target is excluded with its validity "
          "verdict — direct tier — and swept on the loop tier",
          "[diagnostics]") {
  // -- Direct tier: the filter records the exclusion ----------------------
  {
    DiagnosticWorld fx;
    const CharacterId target =
        spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
    fx.settle();
    const ObjectiveId followId =
        fx.insert(ObjectiveType::kFollow, EntityTarget{target},
                  ObjectivePersistence::kPersistent, fx.agent);
    REQUIRE(fx.world().entities().destroy(target) == Status::kOk);
    fx.settle();

    const CollectionResult collected =
        collectObjectiveCandidatesDetailed(fx.world(), fx.agent);
    REQUIRE(collected.set.held.empty());
    REQUIRE(collected.excludedHeld.size() == 1u);
    REQUIRE(collected.excludedHeld[0].reason ==
            CollectionFilterReason::kTargetInvalid);
    REQUIRE(collected.excludedHeld[0].entry.instance.id == followId);
    REQUIRE(collected.excludedHeld[0].validity ==
            ObjectiveValidity::kEntityDestroyed);
  }

  // -- Loop tier: the sweep ends the holding before collection sees it ----
  {
    DiagnosticWorld fx;
    const CharacterId target =
        spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
    fx.settle();
    const ObjectiveId followId =
        fx.insert(ObjectiveType::kFollow, EntityTarget{target},
                  ObjectivePersistence::kPersistent, fx.agent);
    REQUIRE(fx.world().entities().destroy(target) == Status::kOk);
    fx.settle();

    const SelectionDiagnostics diag =
        runDecisionSelectionTraced(fx.world(), fx.agent);
    fx.resolveAll();

    // The sweep record: the holding the pre-collection step ended.
    REQUIRE(diag.collection.sweptInvalid.size() == 1u);
    REQUIRE(diag.collection.sweptInvalid[0] == followId);
    // The exclusion lists stay empty: collection never saw the holding
    // (defensive totality — the sweep ran first).
    REQUIRE(diag.collection.excludedHeld.empty());
    REQUIRE(diag.collection.evaluated.empty());
    REQUIRE(diag.decision.reason == SelectionReason::kNoCandidates);
    // The reason rides the record channel (SIM-026 D8).
    const std::vector<ObjectiveAbandoned> abandoned =
        fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == followId);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kTargetInvalid);
  }
}

// ---------------------------------------------------------------------------
// 5. (T5) The premise exclusion: a pooled candidate whose rule premise no
//    longer holds (its target died) is excluded with the reason recorded —
//    the pool keeps the candidate (the premise is collection's filter, not
//    the pool's). D4's premise half.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: a generated candidate whose premise fails is "
          "excluded with the reason recorded",
          "[diagnostics]") {
  DiagnosticWorld fx;
  // A companion in the agent's own room, believed there: the generation
  // rule (kRemainWithGroup) produces a kFollow candidate for it.
  const CharacterId companion =
      spawnGuard(fx.world(), fx.guard, fx.a, {6.0f, 5.0f});
  fx.settle();
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, companion, fx.a, {6.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  fx.settle();

  // All three slots filled with other types first: generation commits a
  // candidate into a free slot, so the pool only ever sees what a full
  // set rejected (SIM-020's hand-off). The candidate lands in the pool.
  fx.insert(ObjectiveType::kStay, StayTarget{},
            ObjectivePersistence::kPersistent, fx.agent);
  fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
            ObjectivePersistence::kPersistent, fx.agent);
  fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
            ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();
  generatePersonalObjectives(fx.world());
  fx.settle();
  REQUIRE_FALSE(fx.world().candidatePool().empty());

  // The premise dies: the companion is destroyed. The pool keeps the
  // candidate (the pool is the generator's hand-off, not a live query).
  REQUIRE(fx.world().entities().destroy(companion) == Status::kOk);
  fx.settle();

  const CollectionResult collected =
      collectObjectiveCandidatesDetailed(fx.world(), fx.agent);
  REQUIRE(collected.set.generated.empty());
  REQUIRE(collected.set.held.size() == 3u);
  REQUIRE(collected.excludedGenerated.size() == 1u);
  REQUIRE(collected.excludedGenerated[0].reason ==
          CollectionFilterReason::kPremiseFails);
  REQUIRE(collected.excludedGenerated[0].candidate.rule ==
          GenerationRuleId::kRemainWithGroup);
  REQUIRE(std::holds_alternative<EntityTarget>(
      collected.excludedGenerated[0].candidate.target));
  REQUIRE(std::get<EntityTarget>(collected.excludedGenerated[0].candidate.target)
              .entity == EntityTarget{companion}.entity);
}

// ---------------------------------------------------------------------------
// 6. (T6) Same-type suppression visible: a generated kFollow candidate
//    beside a held kFollow is declined at selection — the record lists the
//    decline with the matching held id, and the decision retains.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: a same-type suppressed challenger is recorded with "
          "its matching held entry",
          "[diagnostics]") {
  DiagnosticWorld fx;
  const CharacterId companion =
      spawnGuard(fx.world(), fx.guard, fx.a, {6.0f, 5.0f});
  fx.settle();
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, companion, fx.a, {6.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  fx.settle();

  // All three slots filled, then generate: the kFollow candidate pools
  // (the full set rejected it). Generation's own dedup never pools a
  // candidate whose type is already held (SIM-020 D2), so the held
  // same-type entry arrives after the pool does — suspend the secondaries
  // (excluded from evaluation and from the challenger pool), free the
  // primary, hold the type: the shape selection's same-type policy exists
  // for, with the suppressed candidate as the ONLY challenger source.
  fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
            ObjectivePersistence::kPersistent, fx.agent); // primary
  const ObjectiveId moveCId =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
                ObjectivePersistence::kPersistent, fx.agent);
  const ObjectiveId stayId =
      fx.insert(ObjectiveType::kStay, StayTarget{},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();
  generatePersonalObjectives(fx.world());
  fx.settle();
  REQUIRE_FALSE(fx.world().candidatePool().empty());
  REQUIRE(fx.objectives().suspendObjective(fx.world(), moveCId) ==
          ObjectiveHoldResult::kApplied);
  REQUIRE(fx.objectives().suspendObjective(fx.world(), stayId) ==
          ObjectiveHoldResult::kApplied);
  fx.settle();
  // Abandon the primary (frees the primary slot; the suspended secondaries
  // stay held).
  REQUIRE(fx.objectives().abandonObjective(
              fx.world(), fx.primaryId(),
              ObjectiveAbandonReason::kExplicit) ==
          ObjectiveHoldResult::kApplied);
  fx.settle();
  const ObjectiveId heldFollowId =
      fx.insert(ObjectiveType::kFollow, EntityTarget{companion},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();

  const SelectionDiagnostics diag =
      runDecisionSelectionTraced(fx.world(), fx.agent);

  // The held primary and the pooled generated candidate were evaluated
  // (the suspended secondaries are excluded — T3's filter).
  REQUIRE(diag.collection.evaluated.size() == 2u);
  REQUIRE(diag.collection.evaluated[0].heldId == heldFollowId);
  REQUIRE(diag.collection.evaluated[1].generated);
  REQUIRE(diag.collection.excludedHeld.size() == 2u); // The suspended pair.
  // The decline is recorded: the generated candidate matched the held
  // entry's type (SIM-023 §3.6's policy, re-applied at the composition
  // tier — the pin that the derivation tracks the selector).
  REQUIRE(diag.suppressed.size() == 1u);
  REQUIRE(diag.suppressed[0].matchedHeld == heldFollowId);
  REQUIRE(diag.suppressed[0].candidate.definition.type == ObjectiveType::kFollow);
  // The suppressed candidate cannot challenge — and nothing else can
  // (the secondaries are suspended): the decision retains, deterministically.
  REQUIRE(diag.decision.reason == SelectionReason::kRetainPrimary);
  REQUIRE(diag.decision.winner == heldFollowId);
}

// ---------------------------------------------------------------------------
// 6b. The commit the manager rejected is recorded as rejected, not claimed
//     (bug hunt round 2, F1): a full set answers kSlotsFull at the direct
//     tier — the decision claims the commit, and the commit field tells
//     the truth. The loop tier cannot reach this shape (the hold guard
//     skips a suspended primary).
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: a commit the manager rejected is recorded as "
          "rejected, not claimed",
          "[diagnostics]") {
  DiagnosticWorld fx;
  const CharacterId companion =
      spawnGuard(fx.world(), fx.guard, fx.a, {6.0f, 5.0f});
  fx.settle();
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, companion, fx.a, {6.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();

  // The full set: the primary suspended — the slot stays occupied (the
  // direct tier has no hold guard; the loop's would skip this agent).
  const ObjectiveId stayId =
      fx.insert(ObjectiveType::kStay, StayTarget{},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
            ObjectivePersistence::kPersistent, fx.agent);
  fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
            ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();
  REQUIRE(fx.objectives().suspendObjective(fx.world(), stayId) ==
          ObjectiveHoldResult::kApplied);
  fx.settle();

  // A hand-built kFollow candidate in the pool — the generator's shape:
  // a full set rejected it, and it waits there.
  ObjectiveCandidate cand;
  cand.definition.type = ObjectiveType::kFollow;
  cand.definition.persistence = ObjectivePersistence::kPersistent;
  cand.target = EntityTarget{companion};
  cand.priority = 1.0f;
  cand.rule = GenerationRuleId::kRemainWithGroup;
  fx.world().candidatePool().add(fx.agent, cand);
  fx.settle();

  // Custom terms force the candidate's win deterministically: kFollow's
  // benefit prior carries it past the held moves (the probe's shape —
  // every other type's priors zeroed, the weights uniform).
  EvaluationTerms terms = kDefaultEvaluationTerms;
  for (auto &row : terms.byType) {
    row = PerTypeTerms{0.0f, 0.0f, 0.0f};
  }
  terms.byType[static_cast<std::size_t>(ObjectiveType::kFollow)] =
      PerTypeTerms{1.0f, 0.0f, 0.0f};
  for (float &w : terms.weights) {
    w = 1.0f;
  }

  const SelectionDiagnostics diag =
      runDecisionSelectionTraced(fx.world(), fx.agent, terms);

  // The decision claims the commit — and the record tells the truth: the
  // full set rejected the insert, nothing changed, nothing published.
  REQUIRE(diag.decision.reason == SelectionReason::kCommitNew);
  REQUIRE(diag.decision.challenger.has_value());
  REQUIRE(diag.commit == SelectionCommitResult::kFailed);

  const ObjectiveSet *set = fx.objectives().findSet(fx.world(), fx.agent);
  REQUIRE(set != nullptr);
  std::size_t heldCount = 0;
  if (set->primary.has_value()) {
    ++heldCount;
  }
  for (const std::optional<ObjectiveEntry> &sec : set->secondaries) {
    if (sec.has_value()) {
      ++heldCount;
    }
  }
  REQUIRE(heldCount == 3u); // Unchanged: the commit was rejected.

  // The rejection published nothing (the manager's posture — rejections
  // are silent): no ObjectiveSelected for the phantom commit.
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<ObjectiveSelected>().empty());
}

// ---------------------------------------------------------------------------
// 7. (T7) The planning failure, traced: the unreachable goal's reconcile
//    row carries kPlannerNoPlan — and honestly, no kPlanFailure record
//    exists (no plan existed to fail — the event was never published).
//    The execution-failure path: the failed step and the plan failure
//    both land as records, and the next reconcile retries (kFailedRetry).
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: a planning failure records its class — and the "
          "store stays honest about what was never published",
          "[diagnostics]") {
  DiagnosticWorld fx;
  // The unreachable goal: room D has no doors (the isolated fixture).
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.isolated},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();

  runDecisionLoop(fx.world());
  fx.resolveAll();

  // The reconcile row: the initial-plan attempt, the planner's no-plan
  // result — the failure class (AC2).
  const std::vector<const DiagnosticRecord *> recons =
      fx.recordsOfKind(DiagnosticKind::kPlanReconciliation);
  REQUIRE(recons.size() == 1u);
  {
    const PlanReconciliationRecord &plan = *recons[0]->plan;
    REQUIRE(plan.primary == obj);
    REQUIRE(plan.outcome == ReconciliationOutcome::kInitialPlan);
    REQUIRE(plan.replan == PlanReplanResult::kPlannerNoPlan);
  }
  // Honest recording: no kPlanFailure record — replan over a nonexistent
  // plan publishes nothing (nothing existed to fail), so there is nothing
  // to record. The store does not invent events.
  REQUIRE(fx.recordsOfKind(DiagnosticKind::kPlanFailure).empty());

  // The silent retry (SIM-028 D7): the next turn attempts again, the same
  // honest shape, the recorder stays quiet.
  fx.settle();
  runDecisionLoop(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recorder().ofType<PlanFailed>().empty());
  REQUIRE(fx.recordsOfKind(DiagnosticKind::kPlanReconciliation).size() == 2u);
  REQUIRE(fx.recordsOfKind(DiagnosticKind::kPlanFailure).empty());
}

TEST_CASE("Diagnostics: an action failure and its plan failure land as "
          "records, and the next reconcile retries the failed plan",
          "[diagnostics]") {
  DiagnosticWorld fx;
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.c},
                ObjectivePersistence::kPersistent, fx.agent);
  // A hand-built plan whose step fails at start: the agent is in A, the
  // step opens the B—C door — kAtDoor fails closed (the
  // test_action_execution #2 shape).
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kOpenDoor,
                             ActionParameter{DoorParameter{
                                 DoorRef{fx.b, 1, 0.5f}}})});
  fx.settle();

  // The executor fails the step: ActionFailed → PlanFailed (the bridge),
  // both delivered in phase 5 → both records.
  updateActions(fx.world());
  fx.resolveAll();

  const std::vector<const DiagnosticRecord *> failures =
      fx.recordsOfKind(DiagnosticKind::kActionFailed);
  REQUIRE(failures.size() == 1u);
  REQUIRE(failures[0]->actionFailed->reason ==
          ActionFailureReason::kPreconditionFailed);
  REQUIRE(failures[0]->actionFailed->action ==
          actionIdOf(fx.world(), ActionKind::kOpenDoor));

  const std::vector<const DiagnosticRecord *> planFailures =
      fx.recordsOfKind(DiagnosticKind::kPlanFailure);
  REQUIRE(planFailures.size() == 1u);
  REQUIRE(planFailures[0]->planFailure->objective == obj);
  REQUIRE(planFailures[0]->planFailure->reason ==
          PlanFailureReason::kExecutionFailed);

  // The next reconcile: the failed plan's retry row (the persistent
  // objective survives the differential; the planner re-plans the real
  // goal — a route through the AB door exists).
  runDecisionLoop(fx.world());
  fx.resolveAll();
  const std::vector<const DiagnosticRecord *> recons =
      fx.recordsOfKind(DiagnosticKind::kPlanReconciliation);
  REQUIRE(recons.size() == 1u);
  REQUIRE((*recons[0]->plan).outcome == ReconciliationOutcome::kFailedRetry);
  REQUIRE((*recons[0]->plan).replan == PlanReplanResult::kReplanned);
}

// ---------------------------------------------------------------------------
// 8. (T8) The stale-assumption trace: the engaged row records the validity
//    verdict (kStaleAssumption + the assumption index) and the replan
//    result — AC2's constraint detail for the staleness path.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: a stale plan's reconcile row records the validity "
          "verdict and the replan",
          "[diagnostics]") {
  DiagnosticWorld fx;
  // The follow target in B, believed there; the plan grounds at the
  // believed room and records the entity assumption (test_decision_loop
  // #13's scene).
  const CharacterId target =
      spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
  fx.settle();
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, target, fx.b, {13.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  fx.settle();
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kFollow, EntityTarget{target},
                ObjectivePersistence::kPersistent, fx.agent);

  runDecisionLoop(fx.world()); // The initial plan engages.
  fx.resolveAll();
  fx.settle();
  fx.diagnostics().clear(fx.agent); // Isolate the stale turn's records.

  // The belief moves: a second observation places the target in the
  // agent's own room. The assumption (target in B) is stale.
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, target, fx.a, {5.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  fx.settle();

  runDecisionLoop(fx.world());
  fx.resolveAll();

  const std::vector<const DiagnosticRecord *> recons =
      fx.recordsOfKind(DiagnosticKind::kPlanReconciliation);
  REQUIRE(recons.size() == 1u);
  const PlanReconciliationRecord &plan = *recons[0]->plan;
  REQUIRE(plan.primary == obj);
  REQUIRE(plan.outcome == ReconciliationOutcome::kStaleReplan);
  // The validity verdict — the constraint class (AC2).
  REQUIRE(plan.validity.has_value());
  REQUIRE(plan.validity->validity == PlanValidity::kStaleAssumption);
  REQUIRE(plan.validity->assumption == 0u);
  REQUIRE(plan.replan == PlanReplanResult::kReplanned);
}

// ---------------------------------------------------------------------------
// 8b. The planner's reason detail, pinned: a stale replan that FAILS
//     publishes PlanFailed with the sub-reason — and the kPlanFailure
//     record carries it (AC2's "relevant constraints" on the failure
//     path; the field-copy pin T7's deviation left open).
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: a stale replan that fails records the planner's "
          "reason detail in the plan-failure record",
          "[diagnostics]") {
  DiagnosticWorld fx;
  // The follow target in B, believed there: the initial plan grounds at
  // B and engages (the assumption recorded).
  const CharacterId target =
      spawnGuard(fx.world(), fx.guard, fx.b, {13.0f, 5.0f});
  fx.settle();
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, target, fx.b, {13.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  fx.settle();
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kFollow, EntityTarget{target},
                ObjectivePersistence::kPersistent, fx.agent);

  runDecisionLoop(fx.world()); // The initial plan engages.
  fx.resolveAll();
  fx.settle();
  fx.diagnostics().clear(fx.agent); // Isolate the stale turn's records.

  // The belief moves to the isolated room (no doors — unreachable): the
  // assumption (target in B) is stale, and the replan's grounding finds
  // no route.
  fx.world().events().publish(ObservationMade{Observation{
      fx.agent, target, fx.isolated, {43.0f, 5.0f}, fx.world().now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  fx.resolveAll();
  fx.settle();

  runDecisionLoop(fx.world()); // Stale → replan → kNoRoute → the plan
                               // fails (a plan existed to fail).
  fx.resolveAll();

  // The reconcile row: the stale verdict and the planner's no-plan result.
  const std::vector<const DiagnosticRecord *> recons =
      fx.recordsOfKind(DiagnosticKind::kPlanReconciliation);
  REQUIRE(recons.size() == 1u);
  REQUIRE((*recons[0]->plan).outcome == ReconciliationOutcome::kStaleReplan);
  REQUIRE((*recons[0]->plan).replan == PlanReplanResult::kPlannerNoPlan);

  // The plan-failure record: the planner's sub-reason rides the record
  // (the field-copy pin — the subscription copies noPlan through).
  const std::vector<const DiagnosticRecord *> planFailures =
      fx.recordsOfKind(DiagnosticKind::kPlanFailure);
  REQUIRE(planFailures.size() == 1u);
  REQUIRE(planFailures[0]->planFailure->objective == obj);
  REQUIRE(planFailures[0]->planFailure->reason ==
          PlanFailureReason::kPlannerNoPlan);
  REQUIRE(planFailures[0]->planFailure->noPlan == NoPlanReason::kNoRoute);
  // The invalid-context field stays at its default (the event's own
  // pairing — the copy is field-faithful).
  REQUIRE(planFailures[0]->planFailure->invalidContext ==
          InvalidContextReason{});
}

// ---------------------------------------------------------------------------
// 9. (T9) The hold record: during a suspended primary the loop skips the
//    agent — and records why (SIM-028's guard semantics unchanged; the
//    kHold record is additive). The guard's regression pin: no selection
//    record is ever produced during the hold.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: a held agent produces a kHold record — no "
          "selection, no reconciliation",
          "[diagnostics]") {
  DiagnosticWorld fx;
  // Pursue B, let the pipeline engage a plan, then StayPut: cancel,
  // suspend, set aside (test_decision_loop #4's scene).
  REQUIRE(interpretOrder(fx.world(), fx.agent, MoveToRoom{fx.b}) ==
          OrderResult::kOk);
  const ObjectiveId obj = fx.primaryId();
  REQUIRE(obj.valid());
  REQUIRE(fx.harness.runSteps(4) == Status::kOk);
  fx.resolveAll();
  fx.settle();
  REQUIRE(interpretOrder(fx.world(), fx.agent, StayPut{}) ==
          OrderResult::kOk);
  fx.resolveAll();
  fx.settle();
  fx.diagnostics().clear(fx.agent); // Isolate the hold turns.

  // The hold turns: one kHold record per loop run, nothing else — the
  // guard's regression pin (no selection record during the hold: the
  // SIM-028 Finding 1 shape stays inverted nowhere).
  runDecisionLoop(fx.world());
  fx.resolveAll();
  {
    const std::vector<const DiagnosticRecord *> history = fx.history();
    REQUIRE(history.size() == 1u);
    REQUIRE(history[0]->kind == DiagnosticKind::kHold);
    REQUIRE(history[0]->hold->suspendedPrimary == obj);
  }
  runDecisionLoop(fx.world());
  fx.resolveAll();
  {
    const std::vector<const DiagnosticRecord *> history = fx.history();
    REQUIRE(history.size() == 2u);
    REQUIRE(history[1]->kind == DiagnosticKind::kHold);
    REQUIRE(fx.recordsOfKind(DiagnosticKind::kSelection).empty());
    REQUIRE(fx.recordsOfKind(DiagnosticKind::kPlanReconciliation).empty());
  }

  // The agent holds (the guard still works — the SIM-028 pin).
  const RoomId heldRoom = fx.agentRoom();
  REQUIRE(fx.harness.runSteps(4) == Status::kOk);
  REQUIRE(fx.agentRoom() == heldRoom);
}

// ---------------------------------------------------------------------------
// 10. (T10) The action-interruption record: an interrupted in-flight
//      action lands in the store with its closed reason (AC3). The failure
//      half is pinned in T7's second case (kPreconditionFailed).
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: an interrupted action lands as a record with its "
          "reason",
          "[diagnostics]") {
  DiagnosticWorld fx;
  const ObjectiveId obj =
      fx.insert(ObjectiveType::kMoveToLocation, RoomTarget{fx.b},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.engageManual(obj, fx.agent,
                  {fx.mkStep(ActionKind::kMove,
                             ActionParameter{RoomParameter{fx.b}})});
  fx.settle();
  REQUIRE(fx.harness.runSteps(1) == Status::kOk); // The kMove starts.
  REQUIRE(fx.world().executions().find(fx.world(), fx.agent) != nullptr);
  fx.settle();
  fx.diagnostics().clear(fx.agent); // Isolate the interrupt turn.

  // The caller-facing interrupt: ActionInterrupted{kExplicit} publishes,
  // phase 5 delivers, the store records.
  REQUIRE(fx.world().executions().interruptAction(fx.world(), fx.agent) ==
          ActionInterruptResult::kInterrupted);
  fx.resolveAll();

  const std::vector<const DiagnosticRecord *> interrupts =
      fx.recordsOfKind(DiagnosticKind::kActionInterrupted);
  REQUIRE(interrupts.size() == 1u);
  REQUIRE(interrupts[0]->agent == fx.agent);
  REQUIRE(interrupts[0]->actionInterrupted->action ==
          actionIdOf(fx.world(), ActionKind::kMove));
  REQUIRE(interrupts[0]->actionInterrupted->reason ==
          ActionInterruptReason::kExplicit);
}

// ---------------------------------------------------------------------------
// 11. (T11) The write-only pin (D7): clearing the store changes no future
//      behaviour — two identically-seeded worlds, one cleared mid-run,
//      produce identical turn-2 event streams.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: the store is write-only — clearing it changes no "
          "future decision or event",
          "[diagnostics]") {
  auto buildTurn2Stream = [](bool clearMidRun) {
    DiagnosticWorld fx;
    fx.insert(ObjectiveType::kStay, StayTarget{},
              ObjectivePersistence::kPersistent, fx.agent);
    fx.settle();

    runDecisionLoop(fx.world()); // Turn 1.
    fx.resolveAll();
    fx.settle();
    if (clearMidRun) {
      fx.diagnostics().clear();
    }

    runDecisionLoop(fx.world()); // Turn 2 — the measured run.
    fx.resolveAll();
    return renderPipeline(fx.recorder());
  };

  const std::string withStore = buildTurn2Stream(false);
  const std::string cleared = buildTurn2Stream(true);
  INFO("withStore=" << withStore);
  INFO("cleared=" << cleared);
  // The comparison is meaningful: the turn-2 stream is non-empty (the
  // retain publishes ObjectiveSelected — T15's parity).
  REQUIRE_FALSE(withStore.empty());
  REQUIRE(cleared == withStore);

  // Recording survived the clear (the store is usable after one).
  DiagnosticWorld fx;
  fx.insert(ObjectiveType::kStay, StayTarget{},
            ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();
  fx.diagnostics().clear();
  runDecisionLoop(fx.world());
  fx.resolveAll();
  REQUIRE_FALSE(fx.diagnostics().history(fx.agent).empty());
  REQUIRE(fx.primaryId().valid());
}

// ---------------------------------------------------------------------------
// 12. (T12) The determinism pin: two identically-seeded worlds produce
//      bit-identical record histories — scores included — and agent
//      isolation holds (one agent's history never carries another's).
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: identical worlds produce bit-identical histories "
          "and agent-isolated records",
          "[diagnostics]") {
  // Two identical worlds (the same seed): agent 1 holds a kStay primary,
  // a second agent holds nothing; three loop turns each, resolved per
  // turn. The fixture's constructor is deterministic (the same spawns,
  // the same compile), so the two worlds are byte-identical at epoch.
  DiagnosticWorld w1;
  DiagnosticWorld w2;
  const CharacterId second1 =
      spawnGuard(w1.world(), w1.guard, w1.b, {13.0f, 5.0f});
  const CharacterId second2 =
      spawnGuard(w2.world(), w2.guard, w2.b, {13.0f, 5.0f});
  w1.settle();
  w2.settle();
  w1.insert(ObjectiveType::kStay, StayTarget{},
            ObjectivePersistence::kPersistent, w1.agent);
  w2.insert(ObjectiveType::kStay, StayTarget{},
            ObjectivePersistence::kPersistent, w2.agent);
  w1.settle();
  w2.settle();
  for (int turn = 0; turn < 3; ++turn) {
    runDecisionLoop(w1.world());
    w1.resolveAll();
    runDecisionLoop(w2.world());
    w2.resolveAll();
  }

  // Bit-identical histories, record by record, field by field.
  const std::vector<const DiagnosticRecord *> h1 = w1.history();
  const std::vector<const DiagnosticRecord *> h2 = w2.history();
  REQUIRE(h1.size() == h2.size());
  REQUIRE_FALSE(h1.empty());
  for (std::size_t i = 0; i < h1.size(); ++i) {
    INFO("record " << i);
    REQUIRE(h1[i]->agent == h2[i]->agent);
    REQUIRE(h1[i]->time == h2[i]->time);
    REQUIRE(h1[i]->kind == h2[i]->kind);
    if (h1[i]->selection.has_value()) {
      const SelectionDiagnostics &d1 = *h1[i]->selection;
      const SelectionDiagnostics &d2 = *h2[i]->selection;
      REQUIRE(d1.collection.sweptInvalid == d2.collection.sweptInvalid);
      REQUIRE(d1.collection.evaluated.size() == d2.collection.evaluated.size());
      for (std::size_t e = 0; e < d1.collection.evaluated.size(); ++e) {
        REQUIRE(d1.collection.evaluated[e].generated ==
                d2.collection.evaluated[e].generated);
        REQUIRE(d1.collection.evaluated[e].heldId ==
                d2.collection.evaluated[e].heldId);
        REQUIRE(d1.collection.evaluated[e].slot ==
                d2.collection.evaluated[e].slot);
      }
      REQUIRE(d1.scores.size() == d2.scores.size());
      for (std::size_t s = 0; s < d1.scores.size(); ++s) {
        REQUIRE(d1.scores[s].total == d2.scores[s].total);
        for (int f = 0; f < static_cast<int>(UtilityFactor::kCount); ++f) {
          REQUIRE(d1.scores[s].factors[f].raw == d2.scores[s].factors[f].raw);
          REQUIRE(d1.scores[s].factors[f].weight ==
                  d2.scores[s].factors[f].weight);
          REQUIRE(d1.scores[s].factors[f].weighted ==
                  d2.scores[s].factors[f].weighted);
        }
      }
      REQUIRE(d1.suppressed.size() == d2.suppressed.size());
      REQUIRE(d1.decision.reason == d2.decision.reason);
      REQUIRE(d1.decision.winner == d2.decision.winner);
      REQUIRE(d1.decision.incumbent == d2.decision.incumbent);
      REQUIRE(d1.decision.incumbentTotal == d2.decision.incumbentTotal);
      REQUIRE(d1.decision.challengerTotal == d2.decision.challengerTotal);
      REQUIRE(d1.decision.margin == d2.decision.margin);
    }
    if (h1[i]->plan.has_value()) {
      REQUIRE(h1[i]->plan->outcome == h2[i]->plan->outcome);
      REQUIRE(h1[i]->plan->primary == h2[i]->plan->primary);
      REQUIRE(h1[i]->plan->replan == h2[i]->plan->replan);
    }
  }

  // Agent isolation: every record in each agent's history carries that
  // agent's id (the second agent's records never leak in).
  for (const DiagnosticRecord *rec : w1.history()) {
    REQUIRE(rec->agent == w1.agent);
  }
  for (const std::reference_wrapper<const DiagnosticRecord> &ref :
       w1.diagnostics().history(second1)) {
    REQUIRE(ref.get().agent == second1);
  }
  for (const std::reference_wrapper<const DiagnosticRecord> &ref :
       w2.diagnostics().history(second2)) {
    REQUIRE(ref.get().agent == second2);
  }
}

// ---------------------------------------------------------------------------
// 13. (T13) The ring cap: history is bounded per agent — the oldest
//      records evict, the newest stay, and the cap is the documented one.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: the per-agent ring is capped — oldest evicted, "
          "newest kept",
          "[diagnostics]") {
  DiagnosticWorld fx;
  // No holdings: each loop run appends exactly two records (the kNoCandidates
  // selection + the kNoHoldings reconciliation) — 40 runs append 80.
  for (int turn = 0; turn < 40; ++turn) {
    runDecisionLoop(fx.world());
  }
  fx.resolveAll();

  REQUIRE(fx.diagnostics().recordCap() == kDefaultDiagnosticRecordCap);
  const std::vector<const DiagnosticRecord *> history = fx.history();
  REQUIRE(history.size() == kDefaultDiagnosticRecordCap);
  // The newest record is the last turn's reconciliation row.
  REQUIRE(history.back()->kind == DiagnosticKind::kPlanReconciliation);
  REQUIRE(history.back()->plan->outcome == ReconciliationOutcome::kNoHoldings);
  // latest() is the same record — the non-null query path (D10).
  REQUIRE(fx.diagnostics().latest(fx.agent) == history.back());
  // Clearing empties the ring (idempotent).
  fx.diagnostics().clear(fx.agent);
  REQUIRE(fx.history().empty());
  REQUIRE(fx.diagnostics().latest(fx.agent) == nullptr);
  fx.diagnostics().clear(fx.agent); // Idempotent — no throw, no crash.
}

// ---------------------------------------------------------------------------
// 14. (T14) Empty honesty: an agent with nothing to offer records the
//      no-candidates decision and the no-holdings reconciliation — "nothing
//      was decidable" is recorded, not silent.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: an empty turn records the no-candidates decision "
          "honestly",
          "[diagnostics]") {
  DiagnosticWorld fx; // No holdings, no pool.

  runDecisionLoop(fx.world());
  fx.resolveAll();

  const std::vector<const DiagnosticRecord *> selections =
      fx.recordsOfKind(DiagnosticKind::kSelection);
  REQUIRE(selections.size() == 1u);
  const SelectionDiagnostics &diag = *selections[0]->selection;
  REQUIRE(diag.collection.evaluated.empty());
  REQUIRE(diag.collection.sweptInvalid.empty());
  REQUIRE(diag.collection.excludedHeld.empty());
  REQUIRE(diag.collection.excludedGenerated.empty());
  REQUIRE(diag.scores.empty());
  REQUIRE(diag.suppressed.empty());
  REQUIRE(diag.decision.reason == SelectionReason::kNoCandidates);
  REQUIRE_FALSE(diag.decision.winner.has_value());
  REQUIRE_FALSE(diag.decision.incumbent.has_value());
  REQUIRE(diag.commit == SelectionCommitResult::kNoCandidates);

  const std::vector<const DiagnosticRecord *> recons =
      fx.recordsOfKind(DiagnosticKind::kPlanReconciliation);
  REQUIRE(recons.size() == 1u);
  REQUIRE((*recons[0]->plan).outcome == ReconciliationOutcome::kNoHoldings);
  REQUIRE_FALSE((*recons[0]->plan).primary.has_value());
}

// ---------------------------------------------------------------------------
// 15. (T15) The cadence and the record-channel parity: one kSelection
//      record per agent per loop run; a retain publishes its
//      ObjectiveSelected event exactly as it records its decision; agent
//      isolation holds across the walk.
// ---------------------------------------------------------------------------

TEST_CASE("Diagnostics: one pipeline record per agent per run — a retain "
          "records exactly what its event records",
          "[diagnostics]") {
  DiagnosticWorld fx;
  const CharacterId second = spawnGuard(fx.world(), fx.guard, fx.b,
                                        {13.0f, 5.0f});
  fx.settle();
  const ObjectiveId stayId =
      fx.insert(ObjectiveType::kStay, StayTarget{},
                ObjectivePersistence::kPersistent, fx.agent);
  fx.settle();

  runDecisionLoop(fx.world());
  fx.resolveAll();

  // The parity: the retain published ObjectiveSelected{kRetainPrimary},
  // and the record carries the same decision.
  const std::vector<ObjectiveSelected> selected =
      fx.recorder().ofType<ObjectiveSelected>();
  REQUIRE(selected.size() == 1u);
  REQUIRE(selected[0].objective == stayId);
  REQUIRE(selected[0].reason == SelectionReason::kRetainPrimary);
  const std::vector<const DiagnosticRecord *> selections =
      fx.recordsOfKind(DiagnosticKind::kSelection);
  REQUIRE(selections.size() == 1u);
  REQUIRE(selections[0]->selection->decision.reason ==
          SelectionReason::kRetainPrimary);
  REQUIRE(selections[0]->selection->decision.winner == stayId);

  // The second agent: its own records, nothing of the first's.
  std::vector<const DiagnosticRecord *> secondRecords;
  for (const std::reference_wrapper<const DiagnosticRecord> &ref :
       fx.diagnostics().history(second)) {
    REQUIRE(ref.get().agent == second);
    secondRecords.push_back(&ref.get());
  }
  REQUIRE(secondRecords.size() == 2u); // The kNoCandidates pair.

  // The cadence: a second run appends one more selection record per
  // agent — the event-log parity (one retain per agent per run).
  fx.settle();
  runDecisionLoop(fx.world());
  fx.resolveAll();
  REQUIRE(fx.recordsOfKind(DiagnosticKind::kSelection).size() == 2u);
  std::size_t secondSelections = 0;
  for (const std::reference_wrapper<const DiagnosticRecord> &ref :
       fx.diagnostics().history(second)) {
    if (ref.get().kind == DiagnosticKind::kSelection) {
      ++secondSelections;
    }
  }
  REQUIRE(secondSelections == 2u);

  // The whole-world clear empties every ring (D10's query surface — the
  // per-agent clear is pinned in T13).
  fx.diagnostics().clear();
  REQUIRE(fx.history().empty());
  REQUIRE(fx.diagnostics().latest(fx.agent) == nullptr);
  REQUIRE(fx.diagnostics().history(second).empty());
  REQUIRE(fx.diagnostics().latest(second) == nullptr);
}

} // namespace