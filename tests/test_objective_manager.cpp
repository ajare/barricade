// SIM-019: Objective manager tests.
//
// Covers the ticket's acceptance criteria and the §6 verification plan
// of docs/proposals/sim-019-objective-manager.md: agents hold one
// primary plus up to two secondary objectives (AC1); priorities are
// explicit and finite-guarded (AC2); replacement is make-before-break,
// so a failed replacement cannot corrupt unrelated objectives (AC3,
// unreachable by construction); the rules are deterministic and tested
// (AC4 — fixed check orders, a total promotion order, bit-identical
// state on identical inputs); and the manager's queries answer current
// and eligible holdings with dead-owner invisibility. Also pins the
// reserved kSuperseded append (SIM-018 D7), the erase-on-empty storage
// fact, and the auto-promotion cascade as a postcondition of the whole
// API (§3.9b). SIM-023 added promoteObjective (§3.9 of
// docs/proposals/sim-023-decision-selection.md — the reservation's
// anticipated first consumer); its pins live at the file's end. See
// docs/systems/objectives.md.

#include "barricade/world/objective_manager.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/room.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <catch.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

/// Named seed for the manager suite (committed tests use explicit
/// named seeds, per the harness convention).
constexpr std::uint64_t kObjectiveManagerSeed = 0x0B5EEDC0DEULL;

// ---------------------------------------------------------------------------
// Structural asserts (the SIM-017/018 pattern continued; §6 case 10)
// ---------------------------------------------------------------------------

static_assert(std::is_trivially_copyable_v<ObjectiveEntry>,
              "ObjectiveEntry must be trivially copyable (§6 case 10)");
static_assert(std::is_aggregate_v<ObjectiveEntry>,
              "ObjectiveEntry must be an aggregate (§6 case 10)");
static_assert(std::is_aggregate_v<ObjectiveSet>,
              "ObjectiveSet must be an aggregate (§6 case 10)");
static_assert(!std::is_copy_constructible_v<ObjectiveManager>,
              "ObjectiveManager must be non-copyable (a copy would "
              "duplicate the issuance counter)");
static_assert(!std::is_copy_assignable_v<ObjectiveManager>,
              "ObjectiveManager must be non-copy-assignable");
static_assert(!std::is_move_constructible_v<ObjectiveManager>,
              "ObjectiveManager must be non-movable");
static_assert(!std::is_move_assignable_v<ObjectiveManager>,
              "ObjectiveManager must be non-move-assignable");

// ---------------------------------------------------------------------------
// Shape fixtures (the instance suite's shapes, programmatic)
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

/// A definition of the given type with the SIM-017 member defaults.
ObjectiveDefinition defOf(ObjectiveType type,
                          ObjectivePersistence persistence =
                              ObjectivePersistence::kPersistent) {
  ObjectiveDefinition def;
  def.type = type;
  def.persistence = persistence;
  return def;
}

// ---------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------

/// Two 10×10 rooms sharing an edge with one door, the blueprint compiled,
/// two characters spawned (owner in A, other in B) — the manager suite's
/// standing world. No movement system: the manager moves nothing.
struct ManagerWorld {
  SimHarness harness;
  RoomId roomA; // [0,10]×[0,10]
  RoomId roomB; // [10,20]×[0,10]
  AgentDefinitionId guard;
  CharacterId owner;
  CharacterId other;

  ManagerWorld() : harness(kObjectiveManagerSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomSquare(0.0f, 0.0f), "A");
    roomB = addRoom(world, roomSquare(10.0f, 0.0f), "B");
    REQUIRE(world.blueprint().addDoor(roomA, 1, 0.5f, 1.0f) == Status::kOk);
    world.environment().compile(world.blueprint());
    guard = addDefinition(world);
    CharacterId id;
    REQUIRE(spawnCharacter(world, guard, roomA, {5.0f, 5.0f}, id) ==
            Status::kOk);
    owner = id;
    REQUIRE(spawnCharacter(world, guard, roomB, {15.0f, 5.0f}, id) ==
            Status::kOk);
    other = id;
    // Flush the spawns' EntityCreated so pending() == 0 is a clean
    // baseline for "nothing was published".
    resolveAll();
  }

  WorldState &world() { return harness.world(); }
  const EventRecorder &recorder() const { return harness.recorder(); }
  ObjectiveManager &manager() { return harness.world().objectives(); }
  const ObjectiveManager &manager() const {
    return harness.world().objectives();
  }

  /// Flush every queued event so `pending() == 0` is a clean baseline.
  void resolveAll() { world().events().resolve(world()); }

  /// Resolve and drop the log — the "zero events" baseline.
  void settle() {
    resolveAll();
    harness.recorder().clear();
  }

  /// Insert a kStay objective; REQUIREs kInserted; returns the id.
  ObjectiveId insertStay(CharacterId who, float priority,
                         ObjectiveSource source = ObjectiveSource::kPlayer) {
    ObjectiveId id;
    REQUIRE(manager().insertObjective(world(), who,
                                      defOf(ObjectiveType::kStay), StayTarget{},
                                      source, priority, id) ==
            ObjectiveInsertResult::kInserted);
    return id;
  }
};

// ---------------------------------------------------------------------------
// Snapshot helpers (AC3's "unchanged" comparisons)
// ---------------------------------------------------------------------------

/// One slot's observable facts — enough to pin "byte-identical" for the
/// set-comparison checks (ids are unique, so a swapped slot cannot hide).
struct SlotSnap {
  bool held = false;
  ObjectiveId id{};
  float priority = 0.0f;
  ObjectiveStatus status = ObjectiveStatus::kActive;
  float progress = 0.0f;
  ObjectiveSlot slot = ObjectiveSlot::kPrimary;
};

/// The agent's whole holding as three slot snapshots (storage order:
/// primary, secondary[0], secondary[1]).
std::array<SlotSnap, 3> snapshotSet(const ObjectiveManager &mgr,
                                    const WorldState &world,
                                    CharacterId owner) {
  std::array<SlotSnap, 3> out{};
  const ObjectiveSet *set = mgr.findSet(world, owner);
  if (set == nullptr) {
    return out;
  }
  const std::optional<ObjectiveEntry> *slots[3] = {
      &set->primary, &set->secondaries[0], &set->secondaries[1]};
  for (std::size_t i = 0; i < 3; ++i) {
    if (slots[i]->has_value()) {
      const ObjectiveEntry &entry = **slots[i];
      out[i] = SlotSnap{true, entry.instance.id, entry.priority,
                        entry.instance.status, entry.instance.progress,
                        entry.slot};
    }
  }
  return out;
}

/// Count the recorder's delivered entries — the "published nothing" pin's
/// arithmetic (SIM-023's promote pins; the recorder reads delivered
/// events only, so a post-settle count of zero means nothing arrived).
std::size_t countEntries(const EventRecorder &recorder) {
  std::size_t count = 0;
  for ([[maybe_unused]] const EventRecorder::Entry &entry : recorder.entries()) {
    ++count;
  }
  return count;
}

/// Bit-identity for floats (the -0.0/0.0 pair and denormals included —
/// == would call them equal).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// REQUIRE helper: two snapshots equal, field by field.
void requireSnapshotEq(const std::array<SlotSnap, 3> &actual,
                       const std::array<SlotSnap, 3> &expected) {
  for (std::size_t i = 0; i < 3; ++i) {
    REQUIRE(actual[i].held == expected[i].held);
    if (!expected[i].held) {
      continue;
    }
    REQUIRE(actual[i].id == expected[i].id);
    REQUIRE(bitsEqual(actual[i].priority, expected[i].priority));
    REQUIRE(actual[i].status == expected[i].status);
    REQUIRE(bitsEqual(actual[i].progress, expected[i].progress));
    REQUIRE(actual[i].slot == expected[i].slot);
  }
}

/// Position of the first event of type T in the recorded log (-1 if
/// none) — for the replacement event-order pin (§3.7).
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

/// A compact delivery-order digest of a recorded event stream: the
/// variant index plus the objective, owner and (for the abandoned
/// payload) reason of each event, in delivery order. Compares two
/// worlds' streams as ONE interleaved sequence — same types, same
/// payloads, same order — which is what §3.12's fixed-order discipline
/// and §6 case 10's determinism claim are about; per-type lists would
/// miss a different global interleaving with identical per-type
/// sequences. The reason slot is 0 for events that carry none (the type
/// index disambiguates, so no collision is possible).
std::vector<std::tuple<int, std::uint64_t, std::uint64_t, std::uint64_t>>
eventDigest(const EventRecorder &recorder) {
  std::vector<std::tuple<int, std::uint64_t, std::uint64_t, std::uint64_t>>
      out;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    std::uint64_t objectiveRaw = 0;
    std::uint64_t ownerRaw = 0;
    std::uint64_t reasonRaw = 0;
    std::visit(
        [&](const auto &payload) {
          if constexpr (requires { payload.objective; }) {
            objectiveRaw = payload.objective.raw();
          }
          if constexpr (requires { payload.owner; }) {
            ownerRaw = payload.owner.raw();
          }
          if constexpr (requires { payload.reason; }) {
            reasonRaw = static_cast<std::uint64_t>(payload.reason);
          }
        },
        entry.event);
    out.emplace_back(static_cast<int>(entry.event.index()), objectiveRaw,
                     ownerRaw, reasonRaw);
  }
  return out;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Insertion places and publishes
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: insertion places and publishes",
          "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();
  fx.settle();

  SECTION("first insert lands in primary, id 1, one ObjectiveStarted") {
    ObjectiveId id1;
    REQUIRE(mgr.insertObjective(world, fx.owner, defOf(ObjectiveType::kStay),
                                StayTarget{}, ObjectiveSource::kPlayer, 1.0f,
                                id1) == ObjectiveInsertResult::kInserted);
    REQUIRE(id1 == ObjectiveId(1)); // issuance starts at 1 (D4)
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 1u);
    REQUIRE(set->eligibleCount() == 1u);
    REQUIRE(set->primary.has_value());
    REQUIRE(set->primary->instance.id == id1);
    REQUIRE(set->primary->slot == ObjectiveSlot::kPrimary);
    REQUIRE(set->primary->priority == 1.0f);
    REQUIRE(set->primary->instance.status == ObjectiveStatus::kActive);
    REQUIRE(set->primary->instance.source == ObjectiveSource::kPlayer);
    REQUIRE(world.events().pending() == 1u); // exactly the ObjectiveStarted
    fx.resolveAll();
    const auto started = fx.recorder().ofType<ObjectiveStarted>();
    REQUIRE(started.size() == 1u);
    REQUIRE(started[0].objective == id1);
    REQUIRE(started[0].owner == fx.owner);
  }

  SECTION("next two inserts fill secondaries in insertion order") {
    const ObjectiveId id1 = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId id2 = fx.insertStay(fx.owner, 2.0f);
    const ObjectiveId id3 = fx.insertStay(fx.owner, 3.0f);
    REQUIRE(id2 == ObjectiveId(2)); // ids ascend (D4)
    REQUIRE(id3 == ObjectiveId(3));
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 3u);
    REQUIRE(set->eligibleCount() == 3u);
    REQUIRE(set->primary->instance.id == id1);
    REQUIRE(set->secondaries[0].has_value());
    REQUIRE(set->secondaries[0]->instance.id == id2);
    REQUIRE(set->secondaries[0]->slot == ObjectiveSlot::kSecondary);
    REQUIRE(set->secondaries[1].has_value());
    REQUIRE(set->secondaries[1]->instance.id == id3);
    REQUIRE(set->secondaries[1]->slot == ObjectiveSlot::kSecondary);
  }

  SECTION("the fourth insert is rejected, consuming nothing") {
    const ObjectiveId id1 = fx.insertStay(fx.owner, 1.0f);
    fx.insertStay(fx.owner, 2.0f);
    fx.insertStay(fx.owner, 3.0f);
    fx.settle();

    ObjectiveId probe(999); // a valid id: "untouched" is observable
    REQUIRE(mgr.insertObjective(world, fx.owner, defOf(ObjectiveType::kStay),
                                StayTarget{}, ObjectiveSource::kPlayer, 9.0f,
                                probe) == ObjectiveInsertResult::kSlotsFull);
    REQUIRE(probe == ObjectiveId(999)); // out untouched on rejection
    REQUIRE(world.events().pending() == 0u); // nothing published

    // No id consumed: free a slot, and the next insert takes the id the
    // rejected one *would* have taken (4 — not 5).
    REQUIRE(mgr.completeObjective(world, id1) == ObjectiveHoldResult::kApplied);
    fx.settle();
    ObjectiveId nextId;
    REQUIRE(mgr.insertObjective(world, fx.owner, defOf(ObjectiveType::kStay),
                                StayTarget{}, ObjectiveSource::kPlayer, 4.0f,
                                nextId) == ObjectiveInsertResult::kInserted);
    REQUIRE(nextId == ObjectiveId(4));
  }
}

// ---------------------------------------------------------------------------
// 2. Insertion rejections, in the fixed order
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: insertion rejections follow the fixed order",
          "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();
  fx.settle();

  SECTION("invalid owner: default, never-issued, and destroyed tokens") {
    const std::array<SlotSnap, 3> before = snapshotSet(mgr, world, fx.owner);
    ObjectiveId probe(999);
    REQUIRE(mgr.insertObjective(world, CharacterId{}, defOf(ObjectiveType::kStay),
                                StayTarget{}, ObjectiveSource::kPlayer, 1.0f,
                                probe) == ObjectiveInsertResult::kInvalidOwner);
    REQUIRE(mgr.insertObjective(
                world, CharacterId(12345), defOf(ObjectiveType::kStay),
                StayTarget{}, ObjectiveSource::kPlayer, 1.0f, probe) ==
            ObjectiveInsertResult::kInvalidOwner);
    // A destroyed character's token is unresolvable (generational):
    // the editor's removeAgent shape.
    REQUIRE(world.entities().destroy(fx.other) == Status::kOk);
    fx.settle();
    REQUIRE(mgr.insertObjective(
                world, fx.other, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, 1.0f, probe) ==
            ObjectiveInsertResult::kInvalidOwner);
    // A live entity that is not a character (§6 case 2's "non-character
    // owner"): the registry issues tokens across domains, but
    // findCharacter resolves only characters — a bare entity's raw bits
    // reinterpreted as a CharacterId are foreign, not stale (the
    // instance suite pins the same shape one layer down).
    const EntityId plain = world.entities().create();
    fx.settle(); // deliver the EntityCreated so pending() stays clean
    REQUIRE(mgr.insertObjective(
                world, CharacterId(plain.raw()), defOf(ObjectiveType::kStay),
                StayTarget{}, ObjectiveSource::kPlayer, 1.0f, probe) ==
            ObjectiveInsertResult::kInvalidOwner);
    REQUIRE(probe == ObjectiveId(999)); // untouched on every rejection
    REQUIRE(world.events().pending() == 0u);
    const std::array<SlotSnap, 3> after = snapshotSet(mgr, world, fx.owner);
    requireSnapshotEq(after, before);
  }

  SECTION("owner is checked before capacity (order pinned)") {
    fx.insertStay(fx.owner, 1.0f);
    fx.insertStay(fx.owner, 2.0f);
    fx.insertStay(fx.owner, 3.0f);
    fx.settle();
    ObjectiveId probe(999);
    // Full set AND invalid owner: owner wins (step 1 before step 2).
    REQUIRE(mgr.insertObjective(
                world, CharacterId(12345), defOf(ObjectiveType::kStay),
                StayTarget{}, ObjectiveSource::kPlayer, 1.0f, probe) ==
            ObjectiveInsertResult::kInvalidOwner);
  }

  SECTION("capacity is checked before priority (order pinned)") {
    fx.insertStay(fx.owner, 1.0f);
    fx.insertStay(fx.owner, 2.0f);
    fx.insertStay(fx.owner, 3.0f);
    fx.settle();
    ObjectiveId probe(999);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    // Full set AND NaN priority: capacity wins (step 2 before step 3).
    REQUIRE(mgr.insertObjective(
                world, fx.owner, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, nan, probe) ==
            ObjectiveInsertResult::kSlotsFull);
  }

  SECTION("non-finite priorities are rejected") {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    ObjectiveId probe(999);
    REQUIRE(mgr.insertObjective(
                world, fx.owner, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, nan, probe) ==
            ObjectiveInsertResult::kInvalidPriority);
    REQUIRE(mgr.insertObjective(
                world, fx.owner, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, inf, probe) ==
            ObjectiveInsertResult::kInvalidPriority);
    REQUIRE(mgr.insertObjective(
                world, fx.owner, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, -inf, probe) ==
            ObjectiveInsertResult::kInvalidPriority);
    REQUIRE(probe == ObjectiveId(999));
    REQUIRE(mgr.findSet(world, fx.owner) == nullptr); // nothing held
    REQUIRE(world.events().pending() == 0u);
  }

  SECTION("creation rejections pass through startObjective's values") {
    // Kind mismatch: kMoveToLocation demands a RoomTarget.
    ObjectiveId probe(999);
    REQUIRE(mgr.insertObjective(world, fx.owner,
                                defOf(ObjectiveType::kMoveToLocation),
                                EntityTarget{fx.other},
                                ObjectiveSource::kPlayer, 1.0f, probe) ==
            ObjectiveInsertResult::kTargetKindMismatch);
    // Invalid target: a follow target that is no longer a live agent.
    REQUIRE(world.entities().destroy(fx.other) == Status::kOk);
    fx.settle();
    REQUIRE(mgr.insertObjective(
                world, fx.owner, defOf(ObjectiveType::kFollow),
                EntityTarget{fx.other}, ObjectiveSource::kPlayer, 1.0f,
                probe) == ObjectiveInsertResult::kTargetInvalid);
    // Invalid target: a room not in the blueprint.
    REQUIRE(mgr.insertObjective(
                world, fx.owner, defOf(ObjectiveType::kMoveToLocation),
                RoomTarget{RoomId(777)}, ObjectiveSource::kPlayer, 1.0f,
                probe) == ObjectiveInsertResult::kTargetInvalid);
    // Invalid target: malformed geometry (non-finite radius).
    const float nan = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(mgr.insertObjective(
                world, fx.owner, defOf(ObjectiveType::kAvoidArea),
                AreaTarget{{0.0f, 0.0f}, nan}, ObjectiveSource::kPlayer, 1.0f,
                probe) == ObjectiveInsertResult::kTargetInvalid);
    REQUIRE(probe == ObjectiveId(999)); // untouched on every rejection
    REQUIRE(mgr.findSet(world, fx.owner) == nullptr); // nothing held
    REQUIRE(world.events().pending() == 0u);
  }

  SECTION("a rejection after issuance consumes its id (documented gap)") {
    // The invalid target passes creation's checks (step 5) — the id was
    // already issued (step 4). The gap is never reused (D4).
    ObjectiveId rejected;
    REQUIRE(mgr.insertObjective(world, fx.owner,
                                defOf(ObjectiveType::kMoveToLocation),
                                RoomTarget{RoomId(777)},
                                ObjectiveSource::kPlayer, 1.0f,
                                rejected) ==
            ObjectiveInsertResult::kTargetInvalid);
    const ObjectiveId first = fx.insertStay(fx.owner, 1.0f);
    REQUIRE(first == ObjectiveId(2)); // id 1 was consumed by the gap
  }

  SECTION("capacity counts held, not eligible (bug-hunt pin)") {
    // The other kSlotsFull pins use all-active sets, so an
    // "eligible-only capacity" mutant would pass. Suspending a holding
    // drops eligibleCount but NOT heldCount: capacity is three *held*
    // intentions (§3.4), so the fourth insert must still be refused —
    // and the refusal precedes issuance (check order), consuming no id.
    WorldState &world = fx.world();
    ObjectiveManager &mgr = fx.manager();
    fx.settle(); // clear the fixture's spawn events → pending == 0
    fx.insertStay(fx.owner, 1.0f); // primary
    const ObjectiveId suspended = fx.insertStay(fx.owner, 2.0f); // sec[0]
    fx.insertStay(fx.owner, 3.0f); // sec[1]
    REQUIRE(mgr.suspendObjective(world, suspended) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.findSet(world, fx.owner)->eligibleCount() == 2u);
    REQUIRE(mgr.findSet(world, fx.owner)->heldCount() == 3u);
    REQUIRE(world.events().pending() == 4u); // 3 started + 1 suspended
    ObjectiveId probe(999);
    REQUIRE(mgr.insertObjective(world, fx.owner, defOf(ObjectiveType::kStay),
                                StayTarget{}, ObjectiveSource::kPlayer, 4.0f,
                                probe) == ObjectiveInsertResult::kSlotsFull);
    REQUIRE(probe == ObjectiveId(999)); // untouched: rejection precedes issuance
    REQUIRE(world.events().pending() == 4u); // the refusal published nothing
  }
}

// ---------------------------------------------------------------------------
// 3. Priority is explicit and finite-guarded
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: priority is explicit and stored bit-identically",
          "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();
  fx.settle();

  SECTION("the stored priority is the passed value, never the seed") {
    // The definition's priorityDefault is a seed (SIM-017 D8); the
    // manager never reads it (D3) — a different seed changes nothing.
    ObjectiveDefinition seeded = defOf(ObjectiveType::kStay);
    seeded.priorityDefault = 3.0f;
    ObjectiveId id1;
    REQUIRE(mgr.insertObjective(world, fx.owner, seeded, StayTarget{},
                                ObjectiveSource::kInternal, 7.5f, id1) ==
            ObjectiveInsertResult::kInserted);
    const ObjectiveEntry *entry = mgr.find(world, id1);
    REQUIRE(entry != nullptr);
    REQUIRE(bitsEqual(entry->priority, 7.5f)); // not 3.0f

    // The inverse: a zero priority is stored as zero even when the seed
    // says otherwise.
    ObjectiveDefinition zeroSeeded = defOf(ObjectiveType::kStay);
    zeroSeeded.priorityDefault = 99.0f;
    const ObjectiveId id2 = fx.insertStay(fx.owner, 0.0f);
    const ObjectiveEntry *entry2 = mgr.find(world, id2);
    REQUIRE(entry2 != nullptr);
    REQUIRE(bitsEqual(entry2->priority, 0.0f)); // not 99.0f
    // (The seed-carrying definition was only used for id1; id2's insert
    // above used the default definition — the point is the manager
    // ignores seeds entirely, so re-verify with the seeded one:)
    ObjectiveId id3;
    REQUIRE(mgr.insertObjective(world, fx.owner, zeroSeeded, StayTarget{},
                                ObjectiveSource::kPlayer, -2.25f, id3) ==
            ObjectiveInsertResult::kInserted);
    REQUIRE(bitsEqual(mgr.find(world, id3)->priority, -2.25f));
  }

  SECTION("the full finite range stores bit-identically") {
    // Two agents → six slots: extremes, the sign pair, denormals.
    const std::array<float, 3> ownerValues = {
        -std::numeric_limits<float>::max(), -0.0f,
        std::numeric_limits<float>::denorm_min()};
    const std::array<float, 3> otherValues = {
        0.0f, 1.0e-30f, std::numeric_limits<float>::max()};
    std::array<ObjectiveId, 3> ownerIds{};
    std::array<ObjectiveId, 3> otherIds{};
    for (std::size_t i = 0; i < 3; ++i) {
      ObjectiveId id;
      REQUIRE(mgr.insertObjective(world, fx.owner, defOf(ObjectiveType::kStay),
                                  StayTarget{}, ObjectiveSource::kPlayer,
                                  ownerValues[i], id) ==
              ObjectiveInsertResult::kInserted);
      ownerIds[i] = id;
      REQUIRE(mgr.insertObjective(world, fx.other, defOf(ObjectiveType::kStay),
                                  StayTarget{}, ObjectiveSource::kInternal,
                                  otherValues[i], id) ==
              ObjectiveInsertResult::kInserted);
      otherIds[i] = id;
    }
    for (std::size_t i = 0; i < 3; ++i) {
      REQUIRE(bitsEqual(mgr.find(world, ownerIds[i])->priority,
                        ownerValues[i]));
      REQUIRE(bitsEqual(mgr.find(world, otherIds[i])->priority,
                        otherValues[i]));
    }
    // The sign pair is stored as given — -0.0f and 0.0f are distinct
    // bit patterns even though == calls them equal.
    REQUIRE(std::signbit(mgr.find(world, ownerIds[1])->priority));
    REQUIRE(!std::signbit(mgr.find(world, otherIds[0])->priority));
  }
}

// ---------------------------------------------------------------------------
// 4. Replacement: make-before-break (AC3)
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: replacement is make-before-break",
          "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();
  fx.settle();

  SECTION("replace the primary: new in primary, displaced kSuperseded, "
          "Started before Abandoned") {
    const ObjectiveId oldId = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId other1 = fx.insertStay(fx.owner, 2.0f);
    const ObjectiveId other2 = fx.insertStay(fx.owner, 3.0f);
    fx.settle();

    ObjectiveId newId;
    REQUIRE(mgr.replaceObjective(
                world, oldId, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, 5.0f, newId) ==
            ObjectiveReplaceResult::kReplaced);
    REQUIRE(newId == ObjectiveId(4));

    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 3u);
    REQUIRE(set->primary.has_value());
    REQUIRE(set->primary->instance.id == newId); // new in primary
    REQUIRE(set->primary->slot == ObjectiveSlot::kPrimary);
    REQUIRE(bitsEqual(set->primary->priority, 5.0f));
    // Every other slot untouched (AC3, success side).
    REQUIRE(set->secondaries[0]->instance.id == other1);
    REQUIRE(bitsEqual(set->secondaries[0]->priority, 2.0f));
    REQUIRE(set->secondaries[1]->instance.id == other2);
    REQUIRE(bitsEqual(set->secondaries[1]->priority, 3.0f));
    // The old instance is gone from storage (terminal instances are
    // ended events, not state).
    REQUIRE(mgr.find(world, oldId) == nullptr);

    fx.resolveAll();
    // Hard-pin the Started side first: firstPositionOf returns -1 for an
    // absent type, so the order check alone would pass vacuously (-1 < 0)
    // if the publication were dropped.
    const auto started = fx.recorder().ofType<ObjectiveStarted>();
    REQUIRE(started.size() == 1u);
    REQUIRE(started[0].objective == newId);
    REQUIRE(started[0].owner == fx.owner);
    // Event order: ObjectiveStarted (new) THEN ObjectiveAbandoned
    // (displaced, kSuperseded) — the successor exists before the
    // predecessor formally ends (§3.7).
    REQUIRE(firstPositionOf<ObjectiveStarted>(fx.recorder()) <
            firstPositionOf<ObjectiveAbandoned>(fx.recorder()));
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == oldId);
    REQUIRE(abandoned[0].owner == fx.owner);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kSuperseded);
  }

  SECTION("replace a secondary: only that slot changes") {
    const ObjectiveId primaryId = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId sec0 = fx.insertStay(fx.owner, 2.0f);
    const ObjectiveId sec1 = fx.insertStay(fx.owner, 3.0f);
    fx.settle();

    ObjectiveId newId;
    REQUIRE(mgr.replaceObjective(
                world, sec0, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, 9.0f, newId) ==
            ObjectiveReplaceResult::kReplaced);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->primary->instance.id == primaryId); // untouched
    REQUIRE(bitsEqual(set->primary->priority, 1.0f));
    REQUIRE(set->secondaries[0]->instance.id == newId); // the new one
    REQUIRE(set->secondaries[0]->slot == ObjectiveSlot::kSecondary);
    REQUIRE(set->secondaries[1]->instance.id == sec1); // untouched
    REQUIRE(bitsEqual(set->secondaries[1]->priority, 3.0f));
  }

  SECTION("replacing a suspended holding is allowed") {
    const ObjectiveId suspended = fx.insertStay(fx.owner, 1.0f);
    REQUIRE(mgr.suspendObjective(world, suspended) ==
            ObjectiveHoldResult::kApplied);
    fx.settle();
    ObjectiveId newId;
    REQUIRE(mgr.replaceObjective(
                world, suspended, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, 2.0f, newId) ==
            ObjectiveReplaceResult::kReplaced);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->primary->instance.id == newId);
    REQUIRE(set->primary->instance.status == ObjectiveStatus::kActive);
  }

  SECTION("failures leave the whole set unchanged (AC3, failure side)") {
    const ObjectiveId primaryId = fx.insertStay(fx.owner, 1.0f);
    fx.insertStay(fx.owner, 2.0f); // a second holding, compared by snapshot
    // A suspended holding elsewhere, with progress, to prove even the
    // subtle fields survive a failed replacement.
    const ObjectiveId suspended = fx.insertStay(fx.owner, 3.0f);
    mgr.find(world, suspended)->instance.progress = 0.42f;
    REQUIRE(mgr.suspendObjective(world, suspended) ==
            ObjectiveHoldResult::kApplied);
    fx.settle();
    const std::array<SlotSnap, 3> before = snapshotSet(mgr, world, fx.owner);

    ObjectiveId probe(999);
    // Unknown id.
    REQUIRE(mgr.replaceObjective(
                world, ObjectiveId(42), defOf(ObjectiveType::kStay),
                StayTarget{}, ObjectiveSource::kPlayer, 1.0f, probe) ==
            ObjectiveReplaceResult::kUnknownObjective);
    // A dead owner's holding: invisible (D12) → kUnknownObjective, and
    // no separate dead-owner rejection exists.
    const ObjectiveId deadHolding = fx.insertStay(fx.other, 1.0f);
    REQUIRE(world.entities().destroy(fx.other) == Status::kOk);
    fx.settle();
    REQUIRE(mgr.replaceObjective(
                world, deadHolding, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, 1.0f, probe) ==
            ObjectiveReplaceResult::kUnknownObjective);
    // Bad priority.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(mgr.replaceObjective(
                world, primaryId, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, nan, probe) ==
            ObjectiveReplaceResult::kInvalidPriority);
    // Invalid target.
    REQUIRE(mgr.replaceObjective(
                world, primaryId, defOf(ObjectiveType::kMoveToLocation),
                RoomTarget{RoomId(777)}, ObjectiveSource::kPlayer, 1.0f,
                probe) == ObjectiveReplaceResult::kTargetInvalid);
    // Kind mismatch.
    REQUIRE(mgr.replaceObjective(
                world, primaryId, defOf(ObjectiveType::kStay),
                EntityTarget{fx.owner}, ObjectiveSource::kPlayer, 1.0f,
                probe) == ObjectiveReplaceResult::kTargetKindMismatch);

    REQUIRE(probe == ObjectiveId(999)); // untouched on every failure
    const std::array<SlotSnap, 3> after = snapshotSet(mgr, world, fx.owner);
    requireSnapshotEq(after, before);
    REQUIRE(world.events().pending() == 0u); // nothing published
  }

  SECTION("replace a suspended secondary while the primary is empty: "
          "the cascade decides the slot (§3.9b)") {
    // The sanctioned all-suspended state: abandon the primary while the
    // secondaries stay suspended — nothing eligible, primary stays empty.
    fx.insertStay(fx.owner, 1.0f);                    // primary
    const ObjectiveId suspended = fx.insertStay(fx.owner, 2.0f); // sec[0]
    fx.insertStay(fx.owner, 3.0f);                    // sec[1]
    REQUIRE(mgr.suspendObjective(world, suspended) == ObjectiveHoldResult::kApplied);
    // Suspend the rest, then end the primary: the set is all-suspended
    // with an empty primary slot.
    const ObjectiveSet *full = mgr.findSet(world, fx.owner);
    REQUIRE(full != nullptr);
    const ObjectiveId primaryId = full->primary->instance.id;
    const ObjectiveId sec1 = full->secondaries[1]->instance.id;
    REQUIRE(mgr.suspendObjective(world, primaryId) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.suspendObjective(world, sec1) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.completeObjective(world, primaryId) ==
            ObjectiveHoldResult::kWrongStatus); // suspended: not completable
    REQUIRE(mgr.abandonObjective(world, primaryId,
                                 ObjectiveAbandonReason::kExplicit) ==
            ObjectiveHoldResult::kApplied);
    fx.settle();
    const ObjectiveSet *empty = mgr.findSet(world, fx.owner);
    REQUIRE(empty != nullptr);
    REQUIRE(!empty->primary.has_value()); // primary slot empty, sanctioned

    // Replace the suspended secondary: the new active entry lands in
    // its slot — and the cascade promotes it into the empty primary.
    ObjectiveId newId;
    REQUIRE(mgr.replaceObjective(
                world, suspended, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, 7.0f, newId) ==
            ObjectiveReplaceResult::kReplaced);
    const ObjectiveSet *final = mgr.findSet(world, fx.owner);
    REQUIRE(final != nullptr);
    REQUIRE(final->primary.has_value());
    REQUIRE(final->primary->instance.id == newId); // promoted, not in sec[0]
    REQUIRE(final->primary->slot == ObjectiveSlot::kPrimary);
    REQUIRE(!final->secondaries[0].has_value()); // the displaced slot vacated
  }
}

// ---------------------------------------------------------------------------
// 5. Suspension and resume
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: suspension is slot-retaining; resume "
          "enforces the invariant",
          "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();
  fx.settle();

  SECTION("suspend: slot and priority retained, eligibility drops") {
    const ObjectiveId id = fx.insertStay(fx.owner, 2.5f);
    mgr.find(world, id)->instance.progress = 0.42f;
    fx.settle();

    REQUIRE(mgr.suspendObjective(world, id) == ObjectiveHoldResult::kApplied);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 1u); // still held
    REQUIRE(set->eligibleCount() == 0u); // no longer eligible
    REQUIRE(set->primary.has_value()); // the slot keeps its occupant
    REQUIRE(set->primary->instance.id == id);
    REQUIRE(set->primary->instance.status == ObjectiveStatus::kSuspended);
    REQUIRE(bitsEqual(set->primary->priority, 2.5f)); // priority retained
    REQUIRE(set->primary->slot == ObjectiveSlot::kPrimary);
    fx.resolveAll();
    const auto suspended = fx.recorder().ofType<ObjectiveSuspended>();
    REQUIRE(suspended.size() == 1u);
    REQUIRE(suspended[0].objective == id);
    REQUIRE(suspended[0].owner == fx.owner);
  }

  SECTION("resume: active again, progress untouched") {
    const ObjectiveId id = fx.insertStay(fx.owner, 1.0f);
    mgr.find(world, id)->instance.progress = 0.42f;
    REQUIRE(mgr.suspendObjective(world, id) == ObjectiveHoldResult::kApplied);
    fx.settle();

    REQUIRE(mgr.resumeObjective(world, id) == ObjectiveHoldResult::kApplied);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->primary->instance.status == ObjectiveStatus::kActive);
    REQUIRE(set->eligibleCount() == 1u);
    // Progress survives the interruption cycle (instance-layer contract,
    // inherited — resume does not reset it).
    REQUIRE(bitsEqual(mgr.find(world, id)->instance.progress, 0.42f));
    fx.resolveAll();
    const auto resumed = fx.recorder().ofType<ObjectiveResumed>();
    REQUIRE(resumed.size() == 1u);
    REQUIRE(resumed[0].objective == id);
  }

  SECTION("unknown ids: kUnknownObjective, nothing changed") {
    REQUIRE(mgr.suspendObjective(world, ObjectiveId(42)) ==
            ObjectiveHoldResult::kUnknownObjective);
    REQUIRE(mgr.resumeObjective(world, ObjectiveId(42)) ==
            ObjectiveHoldResult::kUnknownObjective);
    REQUIRE(mgr.findSet(world, fx.owner) == nullptr);
    REQUIRE(world.events().pending() == 0u);
  }

  SECTION("suspending the primary promotes nothing (D7)") {
    fx.insertStay(fx.owner, 1.0f);                    // primary
    const ObjectiveId secondary = fx.insertStay(fx.owner, 5.0f); // higher
    fx.settle();

    const ObjectiveSet *before = mgr.findSet(world, fx.owner);
    const ObjectiveId primaryId = before->primary->instance.id;
    REQUIRE(mgr.suspendObjective(world, primaryId) ==
            ObjectiveHoldResult::kApplied);
    const ObjectiveSet *after = mgr.findSet(world, fx.owner);
    REQUIRE(after != nullptr);
    // The primary slot still holds the suspended objective; the active
    // secondary stays secondary — an interruption cycle is never a
    // hidden promotion path.
    REQUIRE(after->primary.has_value());
    REQUIRE(after->primary->instance.id == primaryId);
    REQUIRE(after->primary->instance.status == ObjectiveStatus::kSuspended);
    REQUIRE(after->secondaries[0].has_value());
    REQUIRE(after->secondaries[0]->instance.id == secondary);
    REQUIRE(after->secondaries[0]->instance.status == ObjectiveStatus::kActive);
    REQUIRE(after->eligibleCount() == 1u); // only the secondary
  }

  SECTION("resume with an empty primary promotes (§3.8 — the M1 fix)") {
    // Suspend all three, end the primary (nothing eligible → the primary
    // stays empty, sanctioned), then resume: the resumed entry promotes
    // itself into the empty primary slot.
    const ObjectiveId primaryId = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId sec0 = fx.insertStay(fx.owner, 2.0f);
    const ObjectiveId sec1 = fx.insertStay(fx.owner, 3.0f);
    REQUIRE(mgr.suspendObjective(world, primaryId) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.suspendObjective(world, sec0) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.suspendObjective(world, sec1) == ObjectiveHoldResult::kApplied);
    // End the primary while everything is suspended: no eligible
    // holding exists, so the cascade leaves the primary empty.
    REQUIRE(mgr.abandonObjective(world, primaryId,
                                 ObjectiveAbandonReason::kExplicit) ==
            ObjectiveHoldResult::kApplied);
    fx.settle();
    const ObjectiveSet *empty = mgr.findSet(world, fx.owner);
    REQUIRE(empty != nullptr);
    REQUIRE(!empty->primary.has_value());
    REQUIRE(empty->eligibleCount() == 0u);

    // Resume one: it is the only eligible holding → it promotes.
    REQUIRE(mgr.resumeObjective(world, sec0) == ObjectiveHoldResult::kApplied);
    const ObjectiveSet *promoted = mgr.findSet(world, fx.owner);
    REQUIRE(promoted != nullptr);
    REQUIRE(promoted->primary.has_value());
    REQUIRE(promoted->primary->instance.id == sec0);
    REQUIRE(promoted->primary->slot == ObjectiveSlot::kPrimary);
    REQUIRE(promoted->secondaries[0] == std::nullopt); // vacated
    REQUIRE(promoted->secondaries[1]->instance.id == sec1);
    REQUIRE(promoted->secondaries[1]->instance.status ==
            ObjectiveStatus::kSuspended);
    REQUIRE(promoted->eligibleCount() == 1u);

    // Resume the rest: the primary is occupied now, so the second
    // resumed holding stays a secondary (the invariant holds after
    // every step — the full interruption cycle lands consistent).
    REQUIRE(mgr.resumeObjective(world, sec1) == ObjectiveHoldResult::kApplied);
    const ObjectiveSet *final = mgr.findSet(world, fx.owner);
    REQUIRE(final->primary->instance.id == sec0);
    REQUIRE(final->secondaries[1]->instance.id == sec1);
    REQUIRE(final->secondaries[1]->instance.status ==
            ObjectiveStatus::kActive);
    REQUIRE(final->eligibleCount() == 2u);
    REQUIRE(final->heldCount() == 2u);
  }

  SECTION("wrong-status passes through, the holding stays") {
    const ObjectiveId id = fx.insertStay(fx.owner, 1.0f);
    // Suspending an active holding is fine; suspending it again is not.
    REQUIRE(mgr.suspendObjective(world, id) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.suspendObjective(world, id) == ObjectiveHoldResult::kWrongStatus);
    REQUIRE(mgr.resumeObjective(world, id) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.resumeObjective(world, id) == ObjectiveHoldResult::kWrongStatus);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 1u); // never erased by a rejection
  }

  SECTION("resume with an occupied primary promotes nothing (bug-hunt pin)") {
    // The complement of the empty-primary resume test: a suspended
    // secondary resumes into an OCCUPIED primary and stays put — the
    // cascade only fires when the primary slot is empty (§3.8 step 3).
    // The resumed holding outranks the primary (5.0 > 1.0), so a
    // "resume always promotes" mutant would wrongly move it up.
    const ObjectiveId primary = fx.insertStay(fx.owner, 1.0f); // primary
    const ObjectiveId secondary = fx.insertStay(fx.owner, 5.0f); // sec[0]
    REQUIRE(mgr.suspendObjective(world, secondary) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.resumeObjective(world, secondary) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.find(world, secondary)->slot == ObjectiveSlot::kSecondary);
    REQUIRE(mgr.find(world, secondary)->instance.status ==
            ObjectiveStatus::kActive);
    REQUIRE(mgr.find(world, primary)->slot == ObjectiveSlot::kPrimary);
    REQUIRE(mgr.findSet(world, fx.owner)->heldCount() == 2u);
  }
}

// ---------------------------------------------------------------------------
// 6. Terminals erase and cascade
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: terminals erase and the cascade promotes",
          "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();
  fx.settle();

  SECTION("complete the primary: the higher-priority secondary promotes") {
    const ObjectiveId primaryId = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId low = fx.insertStay(fx.owner, 2.0f);
    const ObjectiveId high = fx.insertStay(fx.owner, 9.0f);
    mgr.find(world, high)->instance.progress = 0.25f;
    fx.settle();

    REQUIRE(mgr.completeObjective(world, primaryId) ==
            ObjectiveHoldResult::kApplied);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 2u);
    REQUIRE(set->primary.has_value());
    REQUIRE(set->primary->instance.id == high); // auto-promoted
    REQUIRE(set->primary->slot == ObjectiveSlot::kPrimary);
    REQUIRE(bitsEqual(set->primary->priority, 9.0f)); // every field intact
    REQUIRE(bitsEqual(set->primary->instance.progress, 0.25f));
    REQUIRE(set->secondaries[0]->instance.id == low); // the other stayed
    REQUIRE(mgr.find(world, primaryId) == nullptr); // the completed is gone
    fx.resolveAll();
    // No promotion event (D11): exactly the ObjectiveCompleted.
    REQUIRE(fx.recorder().ofType<ObjectiveCompleted>().size() == 1u);
    REQUIRE(fx.recorder().ofType<ObjectiveStarted>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveAbandoned>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveResumed>().empty());
    REQUIRE(fx.recorder().ofType<ObjectiveSuspended>().empty());
  }

  SECTION("promotion ties break to the lowest id — the -0.0/0.0 pair included") {
    // Equal priorities (IEEE equality puts -0.0 and 0.0 in a tie): the
    // lowest id wins, so the outcome never depends on slot order.
    fx.insertStay(fx.owner, 1.0f);                 // primary, id 1
    const ObjectiveId first = fx.insertStay(fx.owner, -0.0f);  // id 2
    const ObjectiveId second = fx.insertStay(fx.owner, 0.0f);  // id 3
    fx.settle();
    REQUIRE(mgr.completeObjective(world, ObjectiveId(1)) ==
            ObjectiveHoldResult::kApplied);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->primary->instance.id == first); // lower id, despite the
                                                 // sign pair ordering
    REQUIRE(std::signbit(set->primary->priority)); // -0.0 stored as given
    REQUIRE(first < second); // the pin: first really is the lower id
  }

  SECTION("suspended secondaries never promote; all-suspended stays empty") {
    fx.insertStay(fx.owner, 1.0f); // primary
    const ObjectiveId sec0 = fx.insertStay(fx.owner, 2.0f);
    const ObjectiveId sec1 = fx.insertStay(fx.owner, 3.0f);
    REQUIRE(mgr.suspendObjective(world, sec0) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.suspendObjective(world, sec1) == ObjectiveHoldResult::kApplied);
    fx.settle();

    REQUIRE(mgr.completeObjective(world, ObjectiveId(1)) ==
            ObjectiveHoldResult::kApplied);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr); // the set survives (two holdings)
    REQUIRE(!set->primary.has_value()); // and the primary stays empty:
                                        // nothing eligible exists
    REQUIRE(set->heldCount() == 2u);
    REQUIRE(set->eligibleCount() == 0u);
    REQUIRE(set->secondaries[0]->instance.id == sec0);
    REQUIRE(set->secondaries[1]->instance.id == sec1);
  }

  SECTION("complete from suspended: kWrongStatus, the holding stays") {
    const ObjectiveId id = fx.insertStay(fx.owner, 1.0f);
    REQUIRE(mgr.suspendObjective(world, id) == ObjectiveHoldResult::kApplied);
    fx.settle();
    REQUIRE(mgr.completeObjective(world, id) == ObjectiveHoldResult::kWrongStatus);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 1u); // not erased: a rejected transition
                                     // ends nothing
    REQUIRE(set->primary->instance.status == ObjectiveStatus::kSuspended);
    REQUIRE(world.events().pending() == 0u); // the rejection published
                                              // nothing (the strong form)
  }

  SECTION("abandon wrapper: same erase + cascade, the reason rides the event") {
    fx.insertStay(fx.owner, 1.0f); // primary
    const ObjectiveId secondary = fx.insertStay(fx.owner, 4.0f);
    fx.settle();
    REQUIRE(mgr.abandonObjective(world, ObjectiveId(1),
                                 ObjectiveAbandonReason::kTargetInvalid) ==
            ObjectiveHoldResult::kApplied);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->primary->instance.id == secondary); // promoted
    fx.resolveAll();
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == ObjectiveId(1));
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kTargetInvalid);
  }

  SECTION("unknown-id terminals and erase-on-empty") {
    REQUIRE(mgr.completeObjective(world, ObjectiveId(42)) ==
            ObjectiveHoldResult::kUnknownObjective);
    REQUIRE(mgr.abandonObjective(world, ObjectiveId(42),
                                 ObjectiveAbandonReason::kExplicit) ==
            ObjectiveHoldResult::kUnknownObjective);
    // The last holding leaves: the agent's entry is erased (§3.4) —
    // "holds nothing" and "no entry" are one fact.
    const ObjectiveId only = fx.insertStay(fx.owner, 1.0f);
    fx.settle();
    REQUIRE(mgr.completeObjective(world, only) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.findSet(world, fx.owner) == nullptr);
    REQUIRE(mgr.find(world, only) == nullptr);
    fx.resolveAll(); // deliver before reading the log
    REQUIRE(fx.recorder().ofType<ObjectiveCompleted>().size() == 1u);
  }

  SECTION("cascade tie-break is by id, not slot order (bug-hunt pin)") {
    // The suite's other tie pair sits in id/slot order, so a "ties ->
    // first-slot-wins" or "no id comparison" mutant would pass. This
    // forces the LOWER-id eligible secondary into the LATER slot.
    WorldState &world = fx.world();
    ObjectiveManager &mgr = fx.manager();
    // P(id1, p0) primary, B(id2, p5) sec[0], C(id3, p5) sec[1].
    const ObjectiveId p = fx.insertStay(fx.owner, 0.0f);
    const ObjectiveId b = fx.insertStay(fx.owner, 5.0f);
    const ObjectiveId c = fx.insertStay(fx.owner, 5.0f);
    REQUIRE(p < b);
    REQUIRE(b < c);
    // Complete the primary: B and C tie at 5.0; the lowest id (B) wins.
    REQUIRE(mgr.completeObjective(world, p) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.find(world, b)->slot == ObjectiveSlot::kPrimary);
    // Insert D(id4, p5) into the now-empty sec[0]: primary=B, sec[0]=D,
    // sec[1]=C.
    const ObjectiveId d = fx.insertStay(fx.owner, 5.0f);
    REQUIRE(c < d); // D is issued after C (later id)
    REQUIRE(mgr.find(world, d)->slot == ObjectiveSlot::kSecondary);
    // Complete B: D(id4, sec[0]) and C(id3, sec[1]) tie at 5.0. The
    // LOWER id (C, id3) must win even though it sits in the later slot —
    // a first-slot-wins mutant would pick D instead.
    REQUIRE(mgr.completeObjective(world, b) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.find(world, c)->slot == ObjectiveSlot::kPrimary);
    REQUIRE(mgr.find(world, d)->slot == ObjectiveSlot::kSecondary);
    REQUIRE(mgr.findSet(world, fx.owner)->heldCount() == 2u);
  }
}

// ---------------------------------------------------------------------------
// 7. Multi-agent isolation
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: agents hold independent sets", "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();
  fx.settle();

  SECTION("findSet: null for a never-held agent, null again after the last "
          "holding leaves") {
    REQUIRE(mgr.findSet(world, fx.other) == nullptr); // never held
    const ObjectiveId id = fx.insertStay(fx.other, 1.0f);
    REQUIRE(mgr.findSet(world, fx.other) != nullptr);
    REQUIRE(mgr.completeObjective(world, id) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.findSet(world, fx.other) == nullptr); // erased (erase-on-empty)
  }

  SECTION("one agent's operations never touch the other's holdings") {
    const ObjectiveId myPrimary = fx.insertStay(fx.owner, 1.0f);
    fx.insertStay(fx.owner, 2.0f);
    const ObjectiveId theirPrimary = fx.insertStay(fx.other, 7.0f);
    fx.insertStay(fx.other, 8.0f);
    fx.settle();
    const std::array<SlotSnap, 3> theirBefore =
        snapshotSet(mgr, world, fx.other);

    // A battery of operations on the owner's set.
    REQUIRE(mgr.suspendObjective(world, myPrimary) ==
            ObjectiveHoldResult::kApplied);
    ObjectiveId replacement;
    REQUIRE(mgr.replaceObjective(
                world, myPrimary, defOf(ObjectiveType::kStay), StayTarget{},
                ObjectiveSource::kPlayer, 3.0f, replacement) ==
            ObjectiveReplaceResult::kReplaced);
    REQUIRE(mgr.completeObjective(world, replacement) ==
            ObjectiveHoldResult::kApplied);
    fx.resolveAll(); // deliver the battery's events (do NOT clear — the
                      // owner-field check below reads them)

    const std::array<SlotSnap, 3> theirAfter =
        snapshotSet(mgr, world, fx.other);
    requireSnapshotEq(theirAfter, theirBefore);
    // The owner's set changed as expected; the other's did not. After
    // the completion the cascade promoted the surviving secondary into
    // the primary slot — one holding, not two.
    const ObjectiveSet *mine = mgr.findSet(world, fx.owner);
    REQUIRE(mine != nullptr);
    REQUIRE(mine->heldCount() == 1u);
    REQUIRE(mine->primary->instance.id != theirPrimary);
    // Event payloads carry the right owner field throughout.
    for (const ObjectiveAbandoned &event :
         fx.recorder().ofType<ObjectiveAbandoned>()) {
      REQUIRE(event.owner == fx.owner);
    }
  }

  SECTION("purging one agent leaves the other intact") {
    fx.insertStay(fx.owner, 1.0f);
    const std::array<SlotSnap, 3> myBefore = snapshotSet(mgr, world, fx.owner);
    fx.insertStay(fx.other, 2.0f);
    fx.insertStay(fx.other, 3.0f);
    fx.settle();

    mgr.purgeAgent(world, fx.other);
    fx.settle();

    const std::array<SlotSnap, 3> myAfter = snapshotSet(mgr, world, fx.owner);
    requireSnapshotEq(myAfter, myBefore);
    REQUIRE(mgr.findSet(world, fx.other) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// 8. purgeAgent
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: purgeAgent reclaims, dead owners included",
          "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();
  fx.settle();

  SECTION("every holding abandoned kExplicit, in slot order, then erased") {
    const ObjectiveId primaryId = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId sec0 = fx.insertStay(fx.owner, 2.0f);
    const ObjectiveId sec1 = fx.insertStay(fx.owner, 3.0f);
    fx.settle();

    mgr.purgeAgent(world, fx.owner);
    fx.resolveAll();

    // One ObjectiveAbandoned per held objective (the record channel
    // stays total), in slot order: primary, secondary[0], secondary[1].
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 3u);
    REQUIRE(abandoned[0].objective == primaryId);
    REQUIRE(abandoned[1].objective == sec0);
    REQUIRE(abandoned[2].objective == sec1);
    for (const ObjectiveAbandoned &event : abandoned) {
      REQUIRE(event.owner == fx.owner);
      REQUIRE(event.reason == ObjectiveAbandonReason::kExplicit);
    }
    // The set is gone.
    REQUIRE(mgr.findSet(world, fx.owner) == nullptr);
    REQUIRE(mgr.find(world, primaryId) == nullptr);
    REQUIRE(mgr.find(world, sec0) == nullptr);
    REQUIRE(mgr.find(world, sec1) == nullptr);
  }

  SECTION("purge works on a dead owner (the editor's removeAgent shape)") {
    const ObjectiveId held = fx.insertStay(fx.other, 5.0f);
    fx.settle();
    // Destroy the character first — the entries must still be reclaimable.
    REQUIRE(world.entities().destroy(fx.other) == Status::kOk);
    fx.settle();
    // The dead owner's holdings are invisible to the queries…
    REQUIRE(mgr.findSet(world, fx.other) == nullptr);
    REQUIRE(mgr.find(world, held) == nullptr);
    // …but the purge reclaims them anyway (its primary job, D8c/D12).
    mgr.purgeAgent(world, fx.other);
    fx.resolveAll();
    const auto abandoned = fx.recorder().ofType<ObjectiveAbandoned>();
    REQUIRE(abandoned.size() == 1u);
    REQUIRE(abandoned[0].objective == held);
    REQUIRE(abandoned[0].owner == fx.other);
    REQUIRE(abandoned[0].reason == ObjectiveAbandonReason::kExplicit);
  }

  SECTION("purge of an unknown owner is a no-op") {
    fx.insertStay(fx.owner, 1.0f);
    fx.settle();
    mgr.purgeAgent(world, CharacterId(555)); // never issued
    mgr.purgeAgent(world, CharacterId{});    // the invalid sentinel
    REQUIRE(world.events().pending() == 0u); // zero events
    REQUIRE(mgr.findSet(world, fx.owner) != nullptr); // the set survives
  }
}

// ---------------------------------------------------------------------------
// 9. Queries: current and eligible
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: queries answer current and eligible",
          "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();
  fx.settle();

  SECTION("the mutable find is the SIM-027 progress-write path") {
    const ObjectiveId id = fx.insertStay(fx.owner, 1.0f);
    ObjectiveEntry *mutableEntry = mgr.find(world, id);
    REQUIRE(mutableEntry != nullptr);
    mutableEntry->instance.progress = 0.66f; // consumer-owned write
    const ObjectiveEntry *constEntry = mgr.find(world, id);
    REQUIRE(constEntry != nullptr);
    REQUIRE(bitsEqual(constEntry->instance.progress, 0.66f)); // visible
    // The const overload really is const:
    const ObjectiveManager &constMgr = fx.manager();
    REQUIRE(constMgr.find(world, id) != nullptr);
    REQUIRE(constMgr.find(world, ObjectiveId(42)) == nullptr);
  }

  SECTION("dead-owner holdings are invisible to find and findSet") {
    const ObjectiveId theirId = fx.insertStay(fx.other, 1.0f);
    const ObjectiveId myId = fx.insertStay(fx.owner, 2.0f);
    fx.settle();
    REQUIRE(world.entities().destroy(fx.other) == Status::kOk);
    fx.settle();
    REQUIRE(mgr.find(world, theirId) == nullptr); // invisible
    REQUIRE(mgr.findSet(world, fx.other) == nullptr);
    REQUIRE(mgr.find(world, myId) != nullptr); // the live agent is fine
    // And the id-addressed wrappers see the same invisibility:
    REQUIRE(mgr.suspendObjective(world, theirId) ==
            ObjectiveHoldResult::kUnknownObjective);
    REQUIRE(mgr.completeObjective(world, theirId) ==
            ObjectiveHoldResult::kUnknownObjective);
  }

  SECTION("heldCount/eligibleCount over mixed statuses") {
    fx.insertStay(fx.owner, 1.0f); // active primary
    const ObjectiveId suspended = fx.insertStay(fx.owner, 2.0f);
    fx.insertStay(fx.owner, 3.0f); // active secondary
    REQUIRE(mgr.suspendObjective(world, suspended) ==
            ObjectiveHoldResult::kApplied);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 3u);    // any status
    REQUIRE(set->eligibleCount() == 2u); // held ∧ kActive (D9)
    // Eligibility is the status field, pinned explicitly:
    REQUIRE(set->primary->instance.status == ObjectiveStatus::kActive);
    REQUIRE(set->secondaries[0]->instance.status ==
            ObjectiveStatus::kSuspended);
    REQUIRE(set->secondaries[1]->instance.status == ObjectiveStatus::kActive);
  }

  SECTION("pointer stability: survives unrelated operations, dies on erase") {
    const ObjectiveId mine = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveEntry *entry = mgr.find(world, mine);
    REQUIRE(entry != nullptr);
    // An unrelated operation — another agent's insert. std::map node
    // stability keeps the owner's set (and this pointer) in place.
    fx.insertStay(fx.other, 9.0f);
    REQUIRE(mgr.find(world, mine) == entry); // same storage
    REQUIRE(bitsEqual(entry->priority, 1.0f)); // still readable
    // Erase the holding: the pointer's window is over (find says so;
    // dereferencing the old pointer is out of contract, §3.11).
    REQUIRE(mgr.completeObjective(world, mine) == ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.find(world, mine) == nullptr);
  }
}

// ---------------------------------------------------------------------------
// 10. Determinism and plain values
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: deterministic and plain values",
          "[objective]") {
  SECTION("the same operation sequence yields identical state and events") {
    // One scripted sequence, run on two independent worlds: the results
    // must be bit-identical (AC4 — determinism, tested).
    ManagerWorld a;
    ManagerWorld b;
    a.settle();
    b.settle();

    auto script = [](ManagerWorld &fx) {
      WorldState &world = fx.world();
      ObjectiveManager &mgr = fx.manager();
      CharacterId owner = fx.owner;
      CharacterId other = fx.other;
      // Insert three for the owner, two for the other.
      const ObjectiveId a1 = fx.insertStay(owner, 1.0f, ObjectiveSource::kPlayer);
      const ObjectiveId a2 = fx.insertStay(owner, 2.0f, ObjectiveSource::kInternal);
      const ObjectiveId a3 = fx.insertStay(owner, -0.0f);
      const ObjectiveId b1 = fx.insertStay(other, 5.0f);
      const ObjectiveId b2 = fx.insertStay(other, 5.0f); // tie with b1
      // Mixed statuses and a progress write.
      REQUIRE(mgr.suspendObjective(world, a2) == ObjectiveHoldResult::kApplied);
      mgr.find(world, a3)->instance.progress = 0.125f;
      REQUIRE(mgr.suspendObjective(world, b2) == ObjectiveHoldResult::kApplied);
      // A progress write on a SURVIVING entry: b2 stays in the other
      // agent's set through the owner's purge, so the final snapshot's
      // progress bit-identity is non-vacuous (§6 case 10 names progress;
      // the a3 write above is purged away before the snapshots).
      mgr.find(world, b2)->instance.progress = 0.375f;
      // End the owner's primary: the cascade promotes (a3 ties with
      // nothing eligible… a1's removal promotes the best active
      // secondary — a2 is suspended, a3 is active).
      REQUIRE(mgr.completeObjective(world, a1) == ObjectiveHoldResult::kApplied);
      // A replacement on the other agent's set.
      ObjectiveId replacement;
      REQUIRE(mgr.replaceObjective(
                  world, b1, defOf(ObjectiveType::kStay), StayTarget{},
                  ObjectiveSource::kInternal, 6.0f, replacement) ==
              ObjectiveReplaceResult::kReplaced);
      // Purge the owner's whole set.
      mgr.purgeAgent(world, owner);
      return std::make_tuple(a1, a2, a3, b1, b2, replacement);
    };

    const auto idsA = script(a);
    const auto idsB = script(b);
    // Ids issued identically (per-world counters, same sequence).
    REQUIRE(std::get<0>(idsA) == std::get<0>(idsB));
    REQUIRE(std::get<1>(idsA) == std::get<1>(idsB));
    REQUIRE(std::get<2>(idsA) == std::get<2>(idsB));
    REQUIRE(std::get<3>(idsA) == std::get<3>(idsB));
    REQUIRE(std::get<4>(idsA) == std::get<4>(idsB));
    REQUIRE(std::get<5>(idsA) == std::get<5>(idsB));
    // Final state bit-identical (the owner was purged; the other's set
    // carries the replacement).
    const std::array<SlotSnap, 3> stateA = snapshotSet(a.manager(), a.world(), a.other);
    const std::array<SlotSnap, 3> stateB = snapshotSet(b.manager(), b.world(), b.other);
    requireSnapshotEq(stateA, stateB);
    REQUIRE(a.manager().findSet(a.world(), a.owner) == nullptr);
    REQUIRE(b.manager().findSet(b.world(), b.owner) == nullptr);
    // Event streams identical as ONE interleaved sequence (§3.12's
    // fixed-order discipline): same types, same payloads, same delivery
    // order — not merely same per-type counts, which would miss a
    // different global interleaving. (Resolve first — the recorder reads
    // deliveries, not the queue.)
    a.resolveAll();
    b.resolveAll();
    const auto digestA = eventDigest(a.recorder());
    const auto digestB = eventDigest(b.recorder());
    REQUIRE(digestA.size() > 0u); // the script must have produced events
    REQUIRE(digestA == digestB);
  }

  SECTION("a copied entry is independent") {
    ManagerWorld fx;
    WorldState &world = fx.world();
    ObjectiveManager &mgr = fx.manager();
    const ObjectiveId id = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveEntry original = *mgr.find(world, id);
    ObjectiveEntry copy = original; // trivially copyable: a plain copy
    copy.priority = 99.0f;
    copy.instance.progress = 0.5f;
    copy.slot = ObjectiveSlot::kSecondary;
    // The stored entry is untouched by writes to the copy.
    const ObjectiveEntry *stored = mgr.find(world, id);
    REQUIRE(bitsEqual(stored->priority, 1.0f));
    REQUIRE(bitsEqual(stored->instance.progress, 0.0f));
    REQUIRE(stored->slot == ObjectiveSlot::kPrimary);
    // And the copy carries its own values.
    REQUIRE(bitsEqual(copy.priority, 99.0f));
    REQUIRE(bitsEqual(copy.instance.progress, 0.5f));
  }

  SECTION("the manager default-constructs empty") {
    ObjectiveManager standalone; // the empty state, counter at 1
    ManagerWorld fx;
    REQUIRE(standalone.findSet(fx.world(), fx.owner) == nullptr);
    REQUIRE(standalone.find(fx.world(), ObjectiveId(1)) == nullptr);
    // After a world's manager has issued ids, a fresh manager starts at 1
    // again — issuance is per-world (D4), not global.
    fx.insertStay(fx.owner, 1.0f);
    ObjectiveId firstFromStandalone;
    REQUIRE(standalone.insertObjective(fx.world(), fx.owner,
                                       defOf(ObjectiveType::kStay),
                                       StayTarget{}, ObjectiveSource::kPlayer,
                                       1.0f, firstFromStandalone) ==
            ObjectiveInsertResult::kInserted);
    REQUIRE(firstFromStandalone == ObjectiveId(1));
  }

  SECTION("ids are never reused after a purge (the counter does not rewind)") {
    ManagerWorld fx;
    WorldState &world = fx.world();
    ObjectiveManager &mgr = fx.manager();
    fx.insertStay(fx.owner, 1.0f);
    fx.insertStay(fx.owner, 2.0f);
    fx.insertStay(fx.owner, 3.0f);
    mgr.purgeAgent(world, fx.owner);
    fx.settle();
    const ObjectiveId after = fx.insertStay(fx.owner, 4.0f);
    REQUIRE(after == ObjectiveId(4)); // 1-3 are gone forever
  }
}

// ---------------------------------------------------------------------------
// SIM-023: promoteObjective — the slot movement (fill-or-swap, no event,
// no cascade). The reserve SIM-019 §5.1 left to its first consumer; see
// docs/proposals/sim-023-decision-selection.md §3.9.
//
// Note on the FILL branch: the manager's invariants make an empty
// primary slot with held entries structurally unreachable through the
// public API (the cascade's postcondition fills it on every emptying,
// insertion places into an empty primary) — the fill branch is a
// defensive total, and the SWAP is the live path. The pins below cover
// the reachable states.
// ---------------------------------------------------------------------------

TEST_CASE("Objectives manager: promoteObjective moves a held objective to "
          "the primary slot — fill-or-swap, no event, no cascade",
          "[objective]") {
  ManagerWorld fx;
  WorldState &world = fx.world();
  ObjectiveManager &mgr = fx.manager();

  SECTION("swap with an eligible secondary occupant — fields survive") {
    const ObjectiveId primary = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId secondary = fx.insertStay(fx.owner, 2.0f);
    // A consumer-owned write through the mutable find (SIM-018 D8's
    // sanctioned channel): progress must survive the swap.
    ObjectiveEntry *primaryEntry = mgr.find(world, primary);
    REQUIRE(primaryEntry != nullptr);
    primaryEntry->instance.progress = 0.3f;
    fx.settle();

    REQUIRE(mgr.promoteObjective(world, secondary) ==
            ObjectiveHoldResult::kApplied);
    fx.resolveAll();

    // The swap: winner primary (fields intact), occupant relocated to
    // the winner's old slot (progress included). Zero events — slot
    // movement is queryable state (D11); SIM-023's decision record is
    // published by the commit composition above the manager.
    REQUIRE(countEntries(fx.recorder()) == 0u);
    const auto snap = snapshotSet(mgr, world, fx.owner);
    const std::array<SlotSnap, 3> expected = {
        SlotSnap{true, secondary, 2.0f, ObjectiveStatus::kActive, 0.0f,
                 ObjectiveSlot::kPrimary},
        SlotSnap{true, primary, 1.0f, ObjectiveStatus::kActive, 0.3f,
                 ObjectiveSlot::kSecondary},
        SlotSnap{}};
    requireSnapshotEq(snap, expected);
  }

  SECTION("swap with a suspended primary occupant — the live case") {
    const ObjectiveId primary = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId secondary = fx.insertStay(fx.owner, 2.0f);
    REQUIRE(mgr.suspendObjective(world, primary) ==
            ObjectiveHoldResult::kApplied);
    fx.settle();

    REQUIRE(mgr.promoteObjective(world, secondary) ==
            ObjectiveHoldResult::kApplied);
    fx.resolveAll();

    // The occupant (the suspended primary) exchanges positions and KEEPS
    // its suspended status — promotion ends, suspends and re-orders
    // nothing; the swap is the demote-free shape. Zero events.
    REQUIRE(countEntries(fx.recorder()) == 0u);
    const auto snap = snapshotSet(mgr, world, fx.owner);
    const std::array<SlotSnap, 3> expected = {
        SlotSnap{true, secondary, 2.0f, ObjectiveStatus::kActive, 0.0f,
                 ObjectiveSlot::kPrimary},
        SlotSnap{true, primary, 1.0f, ObjectiveStatus::kSuspended, 0.0f,
                 ObjectiveSlot::kSecondary},
        SlotSnap{}};
    requireSnapshotEq(snap, expected);
  }

  SECTION("already primary: idempotent no-op") {
    const ObjectiveId primary = fx.insertStay(fx.owner, 1.0f);
    fx.settle();

    REQUIRE(mgr.promoteObjective(world, primary) ==
            ObjectiveHoldResult::kApplied);
    fx.resolveAll();

    // Nothing changed, nothing published (the state is not a status
    // error — the transition "become primary" from primary is satisfied).
    REQUIRE(countEntries(fx.recorder()) == 0u);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 1u);
    REQUIRE(set->primary.has_value());
    REQUIRE(set->primary->instance.id == primary);
    REQUIRE(set->primary->slot == ObjectiveSlot::kPrimary);
  }

  SECTION("guards: suspended, unknown and dead-owner ids reject") {
    // Suspended → kWrongStatus (the holding stays on rejection, as every
    // wrapper's): a suspended entry is not eligible (D9).
    const ObjectiveId primary = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId secondary = fx.insertStay(fx.owner, 2.0f);
    REQUIRE(mgr.suspendObjective(world, secondary) ==
            ObjectiveHoldResult::kApplied);
    fx.settle();

    REQUIRE(mgr.promoteObjective(world, secondary) ==
            ObjectiveHoldResult::kWrongStatus);
    // Unknown id → kUnknownObjective.
    REQUIRE(mgr.promoteObjective(world, ObjectiveId(9999)) ==
            ObjectiveHoldResult::kUnknownObjective);
    // Dead owner's holding → invisible (D12's filtering) →
    // kUnknownObjective, not a separate rejection.
    const ObjectiveId otherHolding = fx.insertStay(fx.other, 3.0f);
    REQUIRE(world.entities().destroy(EntityId(fx.other)) == Status::kOk);
    fx.settle();
    REQUIRE(mgr.promoteObjective(world, otherHolding) ==
            ObjectiveHoldResult::kUnknownObjective);
    fx.resolveAll();

    // The rejections changed nothing and published nothing (the
    // EntityDestroyed from the destroy was flushed by settle()).
    REQUIRE(countEntries(fx.recorder()) == 0u);
    const ObjectiveSet *set = mgr.findSet(world, fx.owner);
    REQUIRE(set != nullptr);
    REQUIRE(set->heldCount() == 2u);
    REQUIRE(set->primary.has_value());
    REQUIRE(set->primary->instance.id == primary);
  }

  SECTION("the cascade never fires — the swapped set lands consistent") {
    // Suspend the primary, promote the secondary (swap), then resume the
    // relocated occupant: resume's cascade postcondition finds the
    // primary OCCUPIED (promotion never empties it) and promotes
    // nothing — the set is consistent, and the invariant "a set with
    // eligible holdings and an empty primary slot does not exist" holds
    // throughout.
    const ObjectiveId primary = fx.insertStay(fx.owner, 1.0f);
    const ObjectiveId secondary = fx.insertStay(fx.owner, 2.0f);
    REQUIRE(mgr.suspendObjective(world, primary) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.promoteObjective(world, secondary) ==
            ObjectiveHoldResult::kApplied);
    REQUIRE(mgr.resumeObjective(world, primary) ==
            ObjectiveHoldResult::kApplied);
    fx.resolveAll();

    const auto snap = snapshotSet(mgr, world, fx.owner);
    const std::array<SlotSnap, 3> expected = {
        SlotSnap{true, secondary, 2.0f, ObjectiveStatus::kActive, 0.0f,
                 ObjectiveSlot::kPrimary},
        SlotSnap{true, primary, 1.0f, ObjectiveStatus::kActive, 0.0f,
                 ObjectiveSlot::kSecondary},
        SlotSnap{}};
    requireSnapshotEq(snap, expected);
  }
}