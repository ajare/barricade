// SIM-024: Action definitions and registry vocabulary tests.
//
// Pins the ticket's acceptance criteria at vocabulary level, per the §6
// verification plan of docs/proposals/sim-024-action-definitions.md:
// actions are represented independently of objectives (the include-level
// property — this file includes action.hpp and nothing else from the
// project); definitions can be registered and queried (the registry suite);
// preconditions and effects have a consistent representation (one mechanism,
// one table, pinned entry by entry for all six kinds); the kind↔parameter
// and kind↔predicate triangles agree (the header's static_asserts are the
// compile-time half — these REQUIREs and static_asserts pin the
// runtime-observable remainder). No SimHarness: there is no world
// interaction to harness — the WorldState integration pin (every world
// carries the builtin six) lives in the world-state suite, where the
// ownership contract it extends is pinned. Behavioural verification
// (planning, grounding, execution) belongs to SIM-025–027.

#include "barricade/world/action.hpp"

#include <catch.hpp>

#include <cstddef>
#include <type_traits>
#include <variant>

using namespace barricade;

namespace {

/// The parameter kind carried by a value, via the fail-closed visit — a
/// missing alternative or unregistered payload would be a compile error,
/// which is the point (the kindOf helper pattern, test_objective_definitions).
ActionParameterKind parameterKindOf(const ActionParameter &parameter) {
  return std::visit(
      [](const auto &payload) {
        return ActionParameterTraits<std::decay_t<decltype(payload)>>::kKind;
      },
      parameter);
}

/// The predicate kind carried by a value, via the fail-closed visit.
PredicateKind predicateKindOf(const Predicate &predicate) {
  return std::visit(
      [](const auto &payload) {
        return PredicateTraits<std::decay_t<decltype(payload)>>::kKind;
      },
      predicate);
}

/// Build a definition the way installBuiltinActions does — for the
/// registry/shape tests that must not depend on the install path itself.
ActionDefinition makeDefinition(ActionKind kind) {
  const std::size_t i = static_cast<std::size_t>(kind);
  ActionDefinition def;
  def.kind = kind;
  def.estimatedDuration = kActionDurationEstimates[i];
  def.estimatedCost = kActionCostEstimates[i];
  def.interruptionPolicy = kActionInterruptionPolicies[i];
  return def;
}

} // namespace

// ---------------------------------------------------------------------------
// Kind tables
// ---------------------------------------------------------------------------

TEST_CASE("Actions: the kind table covers every kind in declaration "
          "order", "[action]") {
  // kAllActionKinds: the operations, in enum declaration order (SIM-044
  // appends kAttack; SIM-045 appends the concealment pair kHide/kSearch).
  REQUIRE(std::size(kAllActionKinds) == 9);
  REQUIRE(kAllActionKinds[0] == ActionKind::kMove);
  REQUIRE(kAllActionKinds[1] == ActionKind::kOpenDoor);
  REQUIRE(kAllActionKinds[2] == ActionKind::kCloseDoor);
  REQUIRE(kAllActionKinds[3] == ActionKind::kWait);
  REQUIRE(kAllActionKinds[4] == ActionKind::kFollow);
  REQUIRE(kAllActionKinds[5] == ActionKind::kStop);
  REQUIRE(kAllActionKinds[6] == ActionKind::kAttack);
  REQUIRE(kAllActionKinds[7] == ActionKind::kHide);
  REQUIRE(kAllActionKinds[8] == ActionKind::kSearch);

  // kActionParameterKinds: the required ground parameter per kind (D2) —
  // move→room, open/close door→door, follow/attack→entity,
  // wait/stop/hide/search→none.
  REQUIRE(std::size(kActionParameterKinds) == 9);
  REQUIRE(kActionParameterKinds[0] == ActionParameterKind::kRoom);
  REQUIRE(kActionParameterKinds[1] == ActionParameterKind::kDoor);
  REQUIRE(kActionParameterKinds[2] == ActionParameterKind::kDoor);
  REQUIRE(kActionParameterKinds[3] == ActionParameterKind::kNone);
  REQUIRE(kActionParameterKinds[4] == ActionParameterKind::kEntity);
  REQUIRE(kActionParameterKinds[5] == ActionParameterKind::kNone);
  REQUIRE(kActionParameterKinds[6] == ActionParameterKind::kEntity);
  REQUIRE(kActionParameterKinds[7] == ActionParameterKind::kNone);
  REQUIRE(kActionParameterKinds[8] == ActionParameterKind::kNone);

  // kAllActionParameterKinds: the four parameter kinds in declaration order
  // (the enum has no sentinel — this array IS the enumeration; the header
  // guards its size and order).
  REQUIRE(std::size(kAllActionParameterKinds) == 4);
  REQUIRE(kAllActionParameterKinds[0] == ActionParameterKind::kRoom);
  REQUIRE(kAllActionParameterKinds[1] == ActionParameterKind::kDoor);
  REQUIRE(kAllActionParameterKinds[2] == ActionParameterKind::kEntity);
  REQUIRE(kAllActionParameterKinds[3] == ActionParameterKind::kNone);
}

TEST_CASE("Actions: the parameter triangle agrees for every kind",
          "[action]") {
  // Kind→payload registrations (the ActionParameterOf side of D2's
  // triangle) — static, so a mis-registration fails this TU's build.
  static_assert(
      std::is_same_v<ActionParameterOf<ActionKind::kMove>::Type,
                     RoomParameter>);
  static_assert(
      std::is_same_v<ActionParameterOf<ActionKind::kOpenDoor>::Type,
                     DoorParameter>);
  static_assert(
      std::is_same_v<ActionParameterOf<ActionKind::kCloseDoor>::Type,
                     DoorParameter>);
  static_assert(
      std::is_same_v<ActionParameterOf<ActionKind::kWait>::Type,
                     NoParameter>);
  static_assert(
      std::is_same_v<ActionParameterOf<ActionKind::kFollow>::Type,
                     EntityParameter>);
  static_assert(
      std::is_same_v<ActionParameterOf<ActionKind::kStop>::Type,
                     NoParameter>);

  // Payload→kind traits (the payload side).
  REQUIRE(ActionParameterTraits<RoomParameter>::kKind ==
          ActionParameterKind::kRoom);
  REQUIRE(ActionParameterTraits<DoorParameter>::kKind ==
          ActionParameterKind::kDoor);
  REQUIRE(ActionParameterTraits<EntityParameter>::kKind ==
          ActionParameterKind::kEntity);
  REQUIRE(ActionParameterTraits<NoParameter>::kKind ==
          ActionParameterKind::kNone);

  // The variant constructs, holds and visits each payload — and the visit
  // agrees with the kind the payload was built for (the triangle's runtime
  // half; the compile-time half is the header's generative folds).
  const ActionParameter room{RoomParameter{RoomId{7}}};
  const ActionParameter door{DoorParameter{DoorRef{RoomId{3}, 1, 0.5f}}};
  const ActionParameter entity{EntityParameter{EntityId{9}}};
  const ActionParameter none{NoParameter{}};

  REQUIRE(parameterKindOf(room) == ActionParameterKind::kRoom);
  REQUIRE(parameterKindOf(door) == ActionParameterKind::kDoor);
  REQUIRE(parameterKindOf(entity) == ActionParameterKind::kEntity);
  REQUIRE(parameterKindOf(none) == ActionParameterKind::kNone);

  // Payload values survive the round trip (value semantics, no drift).
  REQUIRE(std::get<RoomParameter>(room).room == RoomId{7});
  REQUIRE(std::get<DoorParameter>(door).door.edgeIndex == 1);
  REQUIRE(std::get<EntityParameter>(entity).entity == EntityId{9});
}

// ---------------------------------------------------------------------------
// Predicate vocabulary
// ---------------------------------------------------------------------------

TEST_CASE("Actions: the predicate vocabulary corresponds kind to payload "
          "for every kind", "[action]") {
  // Kind→payload registrations (the PredicateOf side of D3's triangle).
  static_assert(std::is_same_v<PredicateOf<PredicateKind::kInRoom>::Type,
                               InRoomPredicate>);
  static_assert(
      std::is_same_v<PredicateOf<PredicateKind::kDoorPassable>::Type,
                     DoorPassablePredicate>);
  static_assert(
      std::is_same_v<PredicateOf<PredicateKind::kDoorBlocked>::Type,
                     DoorBlockedPredicate>);
  static_assert(std::is_same_v<PredicateOf<PredicateKind::kAtDoor>::Type,
                               AtDoorPredicate>);
  static_assert(std::is_same_v<PredicateOf<PredicateKind::kMoving>::Type,
                               MovingPredicate>);
  static_assert(
      std::is_same_v<PredicateOf<PredicateKind::kKnowsAgent>::Type,
                     KnowsAgentPredicate>);

  // The three door payloads are distinct types sharing one field shape —
  // variant alternatives must be distinct, and each door proposition needs
  // its own kind registration (the header's alignment check enforces the
  // correspondence).
  static_assert(!std::is_same_v<DoorPassablePredicate, DoorBlockedPredicate>);
  static_assert(!std::is_same_v<DoorBlockedPredicate, AtDoorPredicate>);
  static_assert(!std::is_same_v<DoorPassablePredicate, AtDoorPredicate>);

  // Payload→kind traits.
  REQUIRE(PredicateTraits<InRoomPredicate>::kKind == PredicateKind::kInRoom);
  REQUIRE(PredicateTraits<DoorPassablePredicate>::kKind ==
          PredicateKind::kDoorPassable);
  REQUIRE(PredicateTraits<DoorBlockedPredicate>::kKind ==
          PredicateKind::kDoorBlocked);
  REQUIRE(PredicateTraits<AtDoorPredicate>::kKind == PredicateKind::kAtDoor);
  REQUIRE(PredicateTraits<MovingPredicate>::kKind == PredicateKind::kMoving);
  REQUIRE(PredicateTraits<KnowsAgentPredicate>::kKind ==
          PredicateKind::kKnowsAgent);
  REQUIRE(PredicateTraits<SameRoomAsPredicate>::kKind ==
          PredicateKind::kSameRoomAs);
  REQUIRE(PredicateTraits<AttackedPredicate>::kKind ==
          PredicateKind::kAttacked);

  // Every predicate kind appears in the enumeration, in declaration order
  // (SIM-044 appends the position predicate and the attack's effect;
  // SIM-045 appends the concealment pair).
  REQUIRE(std::size(kAllPredicateKinds) == 10);
  REQUIRE(kAllPredicateKinds[0] == PredicateKind::kInRoom);
  REQUIRE(kAllPredicateKinds[1] == PredicateKind::kDoorPassable);
  REQUIRE(kAllPredicateKinds[2] == PredicateKind::kDoorBlocked);
  REQUIRE(kAllPredicateKinds[3] == PredicateKind::kAtDoor);
  REQUIRE(kAllPredicateKinds[4] == PredicateKind::kMoving);
  REQUIRE(kAllPredicateKinds[5] == PredicateKind::kKnowsAgent);
  REQUIRE(kAllPredicateKinds[6] == PredicateKind::kSameRoomAs);
  REQUIRE(kAllPredicateKinds[7] == PredicateKind::kAttacked);
  REQUIRE(kAllPredicateKinds[8] == PredicateKind::kHidden);
  REQUIRE(kAllPredicateKinds[9] == PredicateKind::kSearched);

  // The variant constructs, holds and visits each alternative — the visit
  // agrees with the kind the payload was built for.
  const DoorRef someDoor{RoomId{3}, 1, 0.5f};
  const Predicate inRoom{InRoomPredicate{RoomId{7}}};
  const Predicate passable{DoorPassablePredicate{someDoor}};
  const Predicate blocked{DoorBlockedPredicate{someDoor}};
  const Predicate atDoor{AtDoorPredicate{someDoor}};
  const Predicate moving{MovingPredicate{}};
  const Predicate knows{KnowsAgentPredicate{EntityId{9}}};
  const Predicate sameRoomAs{SameRoomAsPredicate{EntityId{11}}};
  const Predicate attacked{AttackedPredicate{EntityId{12}}};

  REQUIRE(predicateKindOf(inRoom) == PredicateKind::kInRoom);
  REQUIRE(predicateKindOf(passable) == PredicateKind::kDoorPassable);
  REQUIRE(predicateKindOf(blocked) == PredicateKind::kDoorBlocked);
  REQUIRE(predicateKindOf(atDoor) == PredicateKind::kAtDoor);
  REQUIRE(predicateKindOf(moving) == PredicateKind::kMoving);
  REQUIRE(predicateKindOf(knows) == PredicateKind::kKnowsAgent);
  REQUIRE(predicateKindOf(sameRoomAs) == PredicateKind::kSameRoomAs);
  REQUIRE(predicateKindOf(attacked) == PredicateKind::kAttacked);

  // Payload values survive the round trip.
  REQUIRE(std::get<InRoomPredicate>(inRoom).room == RoomId{7});
  REQUIRE(std::get<AtDoorPredicate>(atDoor).door.t == 0.5f);
  REQUIRE(std::get<KnowsAgentPredicate>(knows).agent == EntityId{9});
  REQUIRE(std::get<SameRoomAsPredicate>(sameRoomAs).agent == EntityId{11});
  REQUIRE(std::get<AttackedPredicate>(attacked).target == EntityId{12});
}

// ---------------------------------------------------------------------------
// Declaration tables (the consistency AC)
// ---------------------------------------------------------------------------

TEST_CASE("Actions: declarations are complete and pinned per kind",
          "[action]") {
  REQUIRE(std::size(kActionPreconditions) == 9);
  REQUIRE(std::size(kActionEffects) == 9);

  // kMove: no preconditions (goal-driven); effects establish movement and
  // occupancy — the old room needs no removal (the functional ruling).
  REQUIRE(kActionPreconditions[0].empty());
  REQUIRE(kActionEffects[0].size() == 2);
  REQUIRE(kActionEffects[0][0].kind == PredicateKind::kMoving);
  REQUIRE(kActionEffects[0][0].polarity == EffectPolarity::kAdd);
  REQUIRE(kActionEffects[0][1].kind == PredicateKind::kInRoom);
  REQUIRE(kActionEffects[0][1].polarity == EffectPolarity::kAdd);

  // kOpenDoor: be at a blocked door; it becomes passable and ceases to be
  // blocked (the exclusive pair, declared in both directions).
  REQUIRE(kActionPreconditions[1].size() == 2);
  REQUIRE(kActionPreconditions[1][0] == PredicateKind::kAtDoor);
  REQUIRE(kActionPreconditions[1][1] == PredicateKind::kDoorBlocked);
  REQUIRE(kActionEffects[1].size() == 2);
  REQUIRE(kActionEffects[1][0].kind == PredicateKind::kDoorPassable);
  REQUIRE(kActionEffects[1][0].polarity == EffectPolarity::kAdd);
  REQUIRE(kActionEffects[1][1].kind == PredicateKind::kDoorBlocked);
  REQUIRE(kActionEffects[1][1].polarity == EffectPolarity::kRemove);

  // kCloseDoor: the mirror.
  REQUIRE(kActionPreconditions[2].size() == 2);
  REQUIRE(kActionPreconditions[2][0] == PredicateKind::kAtDoor);
  REQUIRE(kActionPreconditions[2][1] == PredicateKind::kDoorPassable);
  REQUIRE(kActionEffects[2].size() == 2);
  REQUIRE(kActionEffects[2][0].kind == PredicateKind::kDoorBlocked);
  REQUIRE(kActionEffects[2][0].polarity == EffectPolarity::kAdd);
  REQUIRE(kActionEffects[2][1].kind == PredicateKind::kDoorPassable);
  REQUIRE(kActionEffects[2][1].polarity == EffectPolarity::kRemove);

  // kWait: empty both ways — the timing sink; its duration estimate is its
  // whole planner-visible content.
  REQUIRE(kActionPreconditions[3].empty());
  REQUIRE(kActionEffects[3].empty());

  // kFollow: the target must be known; the agent keeps moving (provisional
  // — the room-level outcome is grounding's, SIM-025).
  REQUIRE(kActionPreconditions[4].size() == 1);
  REQUIRE(kActionPreconditions[4][0] == PredicateKind::kKnowsAgent);
  REQUIRE(kActionEffects[4].size() == 1);
  REQUIRE(kActionEffects[4][0].kind == PredicateKind::kMoving);
  REQUIRE(kActionEffects[4][0].polarity == EffectPolarity::kAdd);

  // kStop: planned only while moving; movement ends (the one M2 consumer
  // that makes kRemove polarity non-speculative).
  REQUIRE(kActionPreconditions[5].size() == 1);
  REQUIRE(kActionPreconditions[5][0] == PredicateKind::kMoving);
  REQUIRE(kActionEffects[5].size() == 1);
  REQUIRE(kActionEffects[5][0].kind == PredicateKind::kMoving);
  REQUIRE(kActionEffects[5][0].polarity == EffectPolarity::kRemove);

  // kAttack (SIM-044): the target must be known AND in the same room —
  // the pair is explicit redundancy by design (the planner's knowledge
  // lens subsumes kKnowsAgent in kSameRoomAs; the executor's authoritative
  // lens splits them). The effect is the attack's planner-facing goal.
  REQUIRE(kActionPreconditions[6].size() == 2);
  REQUIRE(kActionPreconditions[6][0] == PredicateKind::kKnowsAgent);
  REQUIRE(kActionPreconditions[6][1] == PredicateKind::kSameRoomAs);
  REQUIRE(kActionEffects[6].size() == 1);
  REQUIRE(kActionEffects[6][0].kind == PredicateKind::kAttacked);
  REQUIRE(kActionEffects[6][0].polarity == EffectPolarity::kAdd);

  // kHide / kSearch (SIM-045): no preconditions (goal-driven); the
  // planner-facing effects are the concealment pair (the decision side's
  // half — the kAttacked shape: one add each). Hide's already-hidden skip
  // lives in the executor's satisfaction check; search's goal is achieved
  // by resolution.
  REQUIRE(kActionPreconditions[7].empty());
  REQUIRE(kActionEffects[7].size() == 1);
  REQUIRE(kActionEffects[7][0].kind == PredicateKind::kHidden);
  REQUIRE(kActionEffects[7][0].polarity == EffectPolarity::kAdd);
  REQUIRE(kActionPreconditions[8].empty());
  REQUIRE(kActionEffects[8].size() == 1);
  REQUIRE(kActionEffects[8][0].kind == PredicateKind::kSearched);
  REQUIRE(kActionEffects[8][0].polarity == EffectPolarity::kAdd);

  // The policies and estimates tables are complete and pinned per kind
  // (placeholder values, D5/D6 — the pin makes a silent value change a
  // test failure, which is the point of pinning placeholders).
  REQUIRE(std::size(kActionInterruptionPolicies) == 9);
  REQUIRE(kActionInterruptionPolicies[0] ==
          ActionInterruptionPolicy::kInterruptible); // kMove
  REQUIRE(kActionInterruptionPolicies[1] ==
          ActionInterruptionPolicy::kUninterruptible); // kOpenDoor (D6)
  REQUIRE(kActionInterruptionPolicies[2] ==
          ActionInterruptionPolicy::kUninterruptible); // kCloseDoor (D6)
  REQUIRE(kActionInterruptionPolicies[3] ==
          ActionInterruptionPolicy::kInterruptible); // kWait
  REQUIRE(kActionInterruptionPolicies[4] ==
          ActionInterruptionPolicy::kInterruptible); // kFollow
  REQUIRE(kActionInterruptionPolicies[5] ==
          ActionInterruptionPolicy::kInterruptible); // kStop
  REQUIRE(kActionInterruptionPolicies[6] ==
          ActionInterruptionPolicy::kInterruptible); // kAttack (SIM-044)
  REQUIRE(kActionInterruptionPolicies[7] ==
          ActionInterruptionPolicy::kInterruptible); // kHide (SIM-045)
  REQUIRE(kActionInterruptionPolicies[8] ==
          ActionInterruptionPolicy::kInterruptible); // kSearch (SIM-045)

  REQUIRE(std::size(kActionDurationEstimates) == 9);
  REQUIRE(kActionDurationEstimates[0] == SimDuration{1});
  REQUIRE(kActionDurationEstimates[1] == SimDuration{1});
  REQUIRE(kActionDurationEstimates[2] == SimDuration{1});
  REQUIRE(kActionDurationEstimates[3] == SimDuration{1});
  REQUIRE(kActionDurationEstimates[4] == SimDuration{1});
  REQUIRE(kActionDurationEstimates[5] == SimDuration{0}); // kStop: instantaneous
  REQUIRE(kActionDurationEstimates[6] == SimDuration{1}); // kAttack (SIM-044)
  REQUIRE(kActionDurationEstimates[7] == SimDuration{1}); // kHide (SIM-045)
  REQUIRE(kActionDurationEstimates[8] == SimDuration{1}); // kSearch (SIM-045)

  REQUIRE(std::size(kActionCostEstimates) == 9);
  REQUIRE(kActionCostEstimates[0] == 1.0f);
  REQUIRE(kActionCostEstimates[1] == 1.0f);
  REQUIRE(kActionCostEstimates[2] == 1.0f);
  REQUIRE(kActionCostEstimates[3] == 1.0f);
  REQUIRE(kActionCostEstimates[4] == 1.0f);
  REQUIRE(kActionCostEstimates[5] == 0.0f); // kStop: instantaneous
  REQUIRE(kActionCostEstimates[6] == 1.0f); // kAttack (SIM-044)
  REQUIRE(kActionCostEstimates[7] == 1.0f); // kHide (SIM-045)
  REQUIRE(kActionCostEstimates[8] == 1.0f); // kSearch (SIM-045)
}

// ---------------------------------------------------------------------------
// The definition
// ---------------------------------------------------------------------------

TEST_CASE("Actions: definitions carry the ticket's fields with value "
          "semantics", "[action]") {
  // Aggregate construction per kind: every field supplied by the creator
  // (the immutability asserts are the header's — is_aggregate,
  // is_trivially_copyable).
  const ActionDefinition moveDef{ActionKind::kMove, SimDuration{1}, 1.0f,
                                 ActionInterruptionPolicy::kInterruptible};
  REQUIRE(moveDef.kind == ActionKind::kMove);
  REQUIRE(moveDef.estimatedDuration == SimDuration{1});
  REQUIRE(moveDef.estimatedCost == 1.0f);
  REQUIRE(moveDef.interruptionPolicy ==
          ActionInterruptionPolicy::kInterruptible);

  // Member defaults: value-initialisation is well-formed (a seemingly valid
  // kMove — documented in the header; the registry's add is the gate).
  const ActionDefinition defaulted{};
  REQUIRE(defaulted.kind == ActionKind::kMove);
  REQUIRE(defaulted.estimatedDuration == SimDuration::zero());
  REQUIRE(defaulted.estimatedCost == 0.0f);
  REQUIRE(defaulted.interruptionPolicy ==
          ActionInterruptionPolicy::kInterruptible);

  // Copy semantics: a copy equals its source field-for-field; mutating the
  // copy — including the estimate fields — touches nothing else (the
  // immutability guarantee's observable half).
  ActionDefinition copy = moveDef;
  REQUIRE(copy.kind == moveDef.kind);
  REQUIRE(copy.estimatedDuration == moveDef.estimatedDuration);
  REQUIRE(copy.estimatedCost == moveDef.estimatedCost);
  REQUIRE(copy.interruptionPolicy == moveDef.interruptionPolicy);
  copy.estimatedCost = 42.0f;
  copy.kind = ActionKind::kStop;
  REQUIRE(moveDef.estimatedCost == 1.0f);
  REQUIRE(moveDef.kind == ActionKind::kMove);
}

// ---------------------------------------------------------------------------
// The registry (the registered-and-queried AC)
// ---------------------------------------------------------------------------

TEST_CASE("Actions: the registry registers and queries", "[action]") {
  ActionRegistry registry;
  REQUIRE(registry.definitionCount() == 0);

  // Ids issue from 1 (0 is never issued — the AgentCatalog precedent) and
  // are monotonic.
  ActionId firstId;
  REQUIRE(registry.add(makeDefinition(ActionKind::kMove), firstId) ==
          Status::kOk);
  REQUIRE(firstId.valid());
  REQUIRE(firstId.raw() == 1);

  ActionId secondId;
  REQUIRE(registry.add(makeDefinition(ActionKind::kWait), secondId) ==
          Status::kOk);
  REQUIRE(secondId.raw() == 2);

  // get resolves stored definitions; unknown and invalid ids do not.
  REQUIRE(registry.has(firstId));
  REQUIRE(registry.has(secondId));
  REQUIRE(registry.get(firstId)->kind == ActionKind::kMove);
  REQUIRE(registry.get(secondId)->kind == ActionKind::kWait);

  const ActionId unknown{999};
  REQUIRE_FALSE(registry.has(unknown));
  REQUIRE(registry.get(unknown) == nullptr);
  REQUIRE_FALSE(registry.has(ActionId{})); // the invalid sentinel
  REQUIRE(registry.get(ActionId{}) == nullptr);

  // Iteration is id-ordered (deterministic discovery): insert out of order,
  // read in issuance order.
  ActionId thirdId;
  REQUIRE(registry.add(makeDefinition(ActionKind::kStop), thirdId) ==
          Status::kOk);
  std::size_t position = 0;
  ActionKind expected[] = {ActionKind::kMove, ActionKind::kWait,
                           ActionKind::kStop};
  for (const auto &[id, def] : registry.definitions()) {
    REQUIRE(id.raw() == static_cast<std::uint64_t>(position + 1));
    REQUIRE(def.kind == expected[position]);
    ++position;
  }
  REQUIRE(position == 3);
  REQUIRE(registry.definitionCount() == 3);

  // Two registries are independent — no shared state (the world-independence
  // posture at registry scale). Ids are registry-local values: raw reuse
  // across registries is inherent to id-as-data semantics (the ObjectiveId
  // precedent — no registry stands behind objective ids either), so the pin
  // is on state, not on cross-registry resolution.
  ActionRegistry other;
  ActionId otherId;
  REQUIRE(other.add(makeDefinition(ActionKind::kFollow), otherId) ==
          Status::kOk);
  REQUIRE(otherId.raw() == 1); // its own issuance starts fresh
  REQUIRE(other.definitionCount() == 1);
  REQUIRE(other.get(otherId)->kind == ActionKind::kFollow);
  REQUIRE(registry.definitionCount() == 3); // untouched by `other`
  REQUIRE(registry.get(firstId)->kind == ActionKind::kMove); // untouched
}

// ---------------------------------------------------------------------------
// The builtin install
// ---------------------------------------------------------------------------

TEST_CASE("Actions: installBuiltinActions registers the builtin nine",
          "[action]") {
  ActionRegistry registry;
  installBuiltinActions(registry);

  // Exactly nine (SIM-044 appends kAttack; SIM-045 appends kHide/kSearch),
  // ids 1..9, in declaration order (fixed install order -> fixed ids:
  // the determinism pin at registry scale).
  REQUIRE(registry.definitionCount() == 9);
  ActionKind expected[] = {ActionKind::kMove,   ActionKind::kOpenDoor,
                           ActionKind::kCloseDoor, ActionKind::kWait,
                           ActionKind::kFollow, ActionKind::kStop,
                           ActionKind::kAttack, ActionKind::kHide,
                           ActionKind::kSearch};
  for (std::size_t i = 0; i < 9; ++i) {
    const ActionId id(i + 1);
    REQUIRE(registry.has(id));
    const ActionDefinition *def = registry.get(id);
    REQUIRE(def != nullptr);
    REQUIRE(def->kind == expected[i]);
    // Estimates and policy are the table values (the install is the single
    // place builtin values are spelled — pinning it pins the tables onto
    // the ids).
    REQUIRE(def->estimatedDuration ==
            kActionDurationEstimates[i]);
    REQUIRE(def->estimatedCost == kActionCostEstimates[i]);
    REQUIRE(def->interruptionPolicy == kActionInterruptionPolicies[i]);
    // The parameter requirement rides the kind (D2's table).
    REQUIRE(kActionParameterKinds[i] ==
            kActionParameterKinds[static_cast<std::size_t>(def->kind)]);
  }

  // Registration extends, never renumbers: the next add issues id 10
  // (the M6 scenario-action extension path, D9).
  ActionDefinition custom;
  custom.kind = ActionKind::kWait; // any kind; the registry stores data
  ActionId customId;
  REQUIRE(registry.add(custom, customId) == Status::kOk);
  REQUIRE(customId.raw() == 10);
  REQUIRE(registry.definitionCount() == 10);

  // The install-once posture is documented, not policed: a second install
  // duplicates every kind under new ids (pinned so the posture's
  // consequence is on file).
  installBuiltinActions(registry);
  REQUIRE(registry.definitionCount() == 19);
  REQUIRE(registry.get(ActionId{11})->kind == ActionKind::kMove);
}

// ---------------------------------------------------------------------------
// Independence from objectives (the AC, structural)
// ---------------------------------------------------------------------------

TEST_CASE("Actions: the vocabulary is independent of objectives",
          "[action]") {
  // The structural half is the include list: action.hpp includes only
  // ids/status/time/door.hpp plus standard headers, so it cannot name an
  // ObjectiveType — this file includes action.hpp and nothing else from the
  // project, and the build is the proof (the SIM-017 §6.5 pattern, mirrored
  // from the other side). The objective-target → goal-predicate mapping is
  // SIM-025's, planner-side (proposal D8).

  // The runtime-observable half: the action id domain is separated from
  // every other domain — cross-domain mixing does not compile (SIM-001's
  // guarantee, pinned for the M2 additions).
  static_assert(!std::is_convertible_v<ActionId, ObjectiveId>);
  static_assert(!std::is_convertible_v<ActionId, EntityId>);
  static_assert(!std::is_convertible_v<ActionId, CharacterId>);
  static_assert(!std::is_convertible_v<ActionId, RoomId>);
  static_assert(!std::is_convertible_v<ActionId, AgentDefinitionId>);
  static_assert(!std::is_convertible_v<ObjectiveId, ActionId>);

  // The vocabulary functions with core data alone: a definition, its
  // parameter requirement and a grounded predicate value are all pure
  // value data — no objective, movement, order or event type is needed to
  // construct, visit or compare them.
  const ActionDefinition def = makeDefinition(ActionKind::kMove);
  const ActionParameter param{
      RoomParameter{RoomId{7}}}; // the binding rule's worked example
  const Predicate goal{InRoomPredicate{RoomId{7}}};

  REQUIRE(def.kind == ActionKind::kMove);
  REQUIRE(parameterKindOf(param) == ActionParameterKind::kRoom);
  REQUIRE(predicateKindOf(goal) == PredicateKind::kInRoom);
  REQUIRE(std::get<InRoomPredicate>(goal).room ==
          std::get<RoomParameter>(param).room);
}