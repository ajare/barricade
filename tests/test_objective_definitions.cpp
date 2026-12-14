// SIM-017: Objective definitions vocabulary tests.
//
// Pins the ticket's acceptance criteria at vocabulary level, per the §6
// verification plan of docs/proposals/sim-017-objective-definitions.md:
// objectives are represented independently of actions (the include-level
// property — this file includes objective.hpp and nothing else from the
// project); the kind table is complete and correct; the type↔kind↔payload
// triangle agrees (the header's static_asserts are the compile-time half —
// these REQUIREs pin the runtime-observable remainder); definitions carry
// the ticket's fields with value semantics; source and persistence are
// distinct closed vocabularies. No SimHarness: there is no world
// interaction to harness. Behavioural verification (instance creation,
// validity, lifecycle) belongs to SIM-018.

#include "barricade/world/objective.hpp"

#include <catch.hpp>

#include <cstddef>
#include <type_traits>
#include <variant>

using namespace barricade;

namespace {

/// The kind carried by a target value, via the fail-closed visit — a
/// missing alternative would be a compile error, which is the point.
ObjectiveTargetKind kindOf(const ObjectiveTarget &target) {
  return std::visit(
      [](const auto &payload) {
        return ObjectiveTargetTraits<std::decay_t<decltype(payload)>>::kKind;
      },
      target);
}

} // namespace

TEST_CASE("Objectives: the kind table covers every type in declaration "
          "order", "[objective]") {
  // kAllObjectiveTypes: the five plan kinds, in enum declaration order.
  REQUIRE(std::size(kAllObjectiveTypes) == 5);
  REQUIRE(kAllObjectiveTypes[0] == ObjectiveType::kMoveToLocation);
  REQUIRE(kAllObjectiveTypes[1] == ObjectiveType::kFollow);
  REQUIRE(kAllObjectiveTypes[2] == ObjectiveType::kStay);
  REQUIRE(kAllObjectiveTypes[3] == ObjectiveType::kInvestigate);
  REQUIRE(kAllObjectiveTypes[4] == ObjectiveType::kAvoidArea);

  // kObjectiveTargetKinds: the required target kind per type — the M2
  // list from the plan (move-to-location, follow, stay, investigate,
  // avoid-area) with the proposal's target shapes (D4–D6).
  REQUIRE(std::size(kObjectiveTargetKinds) == 5);
  REQUIRE(kObjectiveTargetKinds[0] == ObjectiveTargetKind::kRoom);
  REQUIRE(kObjectiveTargetKinds[1] == ObjectiveTargetKind::kEntity);
  REQUIRE(kObjectiveTargetKinds[2] == ObjectiveTargetKind::kNone);
  REQUIRE(kObjectiveTargetKinds[3] == ObjectiveTargetKind::kPoint);
  REQUIRE(kObjectiveTargetKinds[4] == ObjectiveTargetKind::kArea);

  // Every required kind is distinct (the bijection's type side; the
  // compile-time half lives in the header's kObjectiveKindsBijective).
  for (std::size_t i = 0; i < std::size(kObjectiveTargetKinds); ++i) {
    for (std::size_t j = i + 1; j < std::size(kObjectiveTargetKinds); ++j) {
      REQUIRE(kObjectiveTargetKinds[i] != kObjectiveTargetKinds[j]);
    }
  }
}

TEST_CASE("Objectives: type, required kind and payload agree for every "
          "kind", "[objective]") {
  // Payload→kind traits (D3's payload side).
  REQUIRE(ObjectiveTargetTraits<RoomTarget>::kKind ==
          ObjectiveTargetKind::kRoom);
  REQUIRE(ObjectiveTargetTraits<EntityTarget>::kKind ==
          ObjectiveTargetKind::kEntity);
  REQUIRE(ObjectiveTargetTraits<StayTarget>::kKind ==
          ObjectiveTargetKind::kNone);
  REQUIRE(ObjectiveTargetTraits<PointTarget>::kKind ==
          ObjectiveTargetKind::kPoint);
  REQUIRE(ObjectiveTargetTraits<AreaTarget>::kKind ==
          ObjectiveTargetKind::kArea);

  // Type→payload mapping (D3's type side), via the same fail-closed
  // traits chain the header's static_asserts use.
  REQUIRE(ObjectiveTargetTraits<
              ObjectiveTargetOf<ObjectiveType::kMoveToLocation>::Type>::kKind ==
          kObjectiveTargetKinds[static_cast<std::size_t>(ObjectiveType::kMoveToLocation)]);
  REQUIRE(ObjectiveTargetTraits<
              ObjectiveTargetOf<ObjectiveType::kFollow>::Type>::kKind ==
          kObjectiveTargetKinds[static_cast<std::size_t>(ObjectiveType::kFollow)]);
  REQUIRE(ObjectiveTargetTraits<
              ObjectiveTargetOf<ObjectiveType::kStay>::Type>::kKind ==
          kObjectiveTargetKinds[static_cast<std::size_t>(ObjectiveType::kStay)]);
  REQUIRE(ObjectiveTargetTraits<
              ObjectiveTargetOf<ObjectiveType::kInvestigate>::Type>::kKind ==
          kObjectiveTargetKinds[static_cast<std::size_t>(ObjectiveType::kInvestigate)]);
  REQUIRE(ObjectiveTargetTraits<
              ObjectiveTargetOf<ObjectiveType::kAvoidArea>::Type>::kKind ==
          kObjectiveTargetKinds[static_cast<std::size_t>(ObjectiveType::kAvoidArea)]);

  // One payload per type (the variant's extent).
  REQUIRE(std::variant_size_v<ObjectiveTarget> == 5);

  // kObjectivePayloadKinds: the derived mirror table — entry i is the kind
  // of the variant's i-th alternative. The header's generative alignment
  // assert guards it at compile time; these REQUIREs pin it from the test
  // side (it had no coverage at all before).
  REQUIRE(std::size(kObjectivePayloadKinds) == 5);
  REQUIRE(kObjectivePayloadKinds[0] == ObjectiveTargetKind::kRoom);
  REQUIRE(kObjectivePayloadKinds[1] == ObjectiveTargetKind::kEntity);
  REQUIRE(kObjectivePayloadKinds[2] == ObjectiveTargetKind::kNone);
  REQUIRE(kObjectivePayloadKinds[3] == ObjectiveTargetKind::kPoint);
  REQUIRE(kObjectivePayloadKinds[4] == ObjectiveTargetKind::kArea);

  // The sum is total and round-trips: each payload constructs, holds and
  // visits back to its required kind.
  const ObjectiveTarget targets[] = {
      RoomTarget{RoomId{3}},
      EntityTarget{EntityId{7}},
      StayTarget{},
      PointTarget{Vec2{1.0f, 2.0f}},
      AreaTarget{Vec2{4.0f, 5.0f}, 2.5f}};
  const ObjectiveTargetKind expected[] = {
      ObjectiveTargetKind::kRoom, ObjectiveTargetKind::kEntity,
      ObjectiveTargetKind::kNone, ObjectiveTargetKind::kPoint,
      ObjectiveTargetKind::kArea};
  for (std::size_t i = 0; i < std::size(targets); ++i) {
    CAPTURE(i);
    REQUIRE(kindOf(targets[i]) == expected[i]);
  }

  // Payload field round-trips (pure value data).
  REQUIRE(std::get<RoomTarget>(targets[0]).room == RoomId{3});
  REQUIRE(std::get<EntityTarget>(targets[1]).entity == EntityId{7});
  REQUIRE(std::get<PointTarget>(targets[3]).point.x == Approx(1.0f));
  REQUIRE(std::get<PointTarget>(targets[3]).point.y == Approx(2.0f));
  REQUIRE(std::get<AreaTarget>(targets[4]).center.x == Approx(4.0f));
  REQUIRE(std::get<AreaTarget>(targets[4]).center.y == Approx(5.0f));
  REQUIRE(std::get<AreaTarget>(targets[4]).radius == Approx(2.5f));
}

TEST_CASE("Objectives: definitions carry the ticket's fields with value "
          "semantics", "[objective]") {
  // Aggregate construction: type + member-initialiser defaults.
  ObjectiveDefinition def{ObjectiveType::kMoveToLocation};
  REQUIRE(def.type == ObjectiveType::kMoveToLocation);
  REQUIRE(def.priorityDefault == Approx(0.0f));
  REQUIRE(def.urgencyDefault == Approx(0.0f));
  REQUIRE(def.persistence == ObjectivePersistence::kPersistent);

  // Explicit fields for every kind (the ticket's five types construct).
  const ObjectiveType allTypes[] = {
      ObjectiveType::kMoveToLocation, ObjectiveType::kFollow,
      ObjectiveType::kStay, ObjectiveType::kInvestigate,
      ObjectiveType::kAvoidArea};
  for (ObjectiveType type : allTypes) {
    ObjectiveDefinition d{type, 2.5f, 1.5f, ObjectivePersistence::kTransient};
    CAPTURE(static_cast<int>(type));
    REQUIRE(d.type == type);
    REQUIRE(d.priorityDefault == Approx(2.5f));
    REQUIRE(d.urgencyDefault == Approx(1.5f));
    REQUIRE(d.persistence == ObjectivePersistence::kTransient);
  }

  // Value semantics (the immutability guarantee): a copy is independent —
  // mutating it touches nothing else, field for field.
  ObjectiveDefinition original{ObjectiveType::kAvoidArea, 2.5f, 1.5f,
                               ObjectivePersistence::kTransient};
  ObjectiveDefinition copy = original;
  copy.priorityDefault = 9.0f;
  copy.urgencyDefault = 7.0f;
  copy.persistence = ObjectivePersistence::kPersistent;
  REQUIRE(original.priorityDefault == Approx(2.5f));
  REQUIRE(original.urgencyDefault == Approx(1.5f));
  REQUIRE(original.persistence == ObjectivePersistence::kTransient);
  REQUIRE(copy.type == original.type);
  REQUIRE(copy.priorityDefault == Approx(9.0f));
}

TEST_CASE("Objectives: source and persistence are distinct closed "
          "vocabularies", "[objective]") {
  // Both origins the ticket requires exist and are distinguishable
  // (recording on instances is SIM-018's — D1).
  REQUIRE(ObjectiveSource::kPlayer != ObjectiveSource::kInternal);

  // Persistence policy: default and the provisional alternative (D7).
  REQUIRE(ObjectivePersistence::kPersistent !=
          ObjectivePersistence::kTransient);

  // Scoped enums: no implicit conversion to int (a static_assert-style
  // compile property — an unscoped enum would flip is_convertible_v).
  static_assert(!std::is_convertible_v<ObjectiveSource, int>,
                "ObjectiveSource must be a scoped enum");
  static_assert(!std::is_convertible_v<ObjectivePersistence, int>,
                "ObjectivePersistence must be a scoped enum");
}