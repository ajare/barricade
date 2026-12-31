// SIM-047: Communication — the two channels (information and requests).
//
// The test shape follows the proposal §5: the gate and the novelty bound
// are pure functions (unit-tested without a world); the share pass and
// the request lifecycle are system-tested on the SimHarness fixture; the
// end-to-end walkthrough runs the canonical order. The fixtures mirror
// test_group_psychology.cpp (rooms, definitions, spawns, fear writes).

#include "barricade/world/communication.hpp"

#include "barricade/world/action_executor.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/world_state.hpp"

#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

using namespace barricade;
using test::EventRecorder;
using test::SimHarness;

namespace {

constexpr std::uint64_t kCommSeed = 0x51C047ULL;

// ---------------------------------------------------------------------------
// Fixtures and helpers (the test_group_psychology.cpp shapes)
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

/// An attribute array with every attribute at the neutral 50.
std::array<AttributeValue, kAttributeCount> neutralAttributes() {
  std::array<AttributeValue, kAttributeCount> values{};
  values.fill(50);
  return values;
}

/// Add a neutral character definition; returns its id.
AgentDefinitionId addNeutralDefinition(WorldState &world,
                                       const std::string &name) {
  AgentDefinitionId id;
  auto set = AttributeSet::tryCreate(neutralAttributes());
  REQUIRE(set.has_value());
  auto personality = PersonalityDefinition::tryCreate(
      std::array<PersonalityTendency, kPersonalityTraitCount>{});
  REQUIRE(personality.has_value());
  REQUIRE(world.catalog().add(
              CharacterDefinition{name, CharacterProperties{*set, *personality}},
              id) == Status::kOk);
  return id;
}

/// Add a character definition with one authored emotional stability (the
/// other traits neutral); returns its id. The gate's panic term reads
/// stability, so the panic tests need a sender that is NOT neutral.
AgentDefinitionId addStabilityDefinition(WorldState &world,
                                         const std::string &name,
                                         PersonalityTendency stability) {
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
    traits[i] = (kAllPersonalityTraits[i] ==
                 PersonalityTraitKind::kEmotionalStability)
                    ? stability
                    : 0;
  }
  AgentDefinitionId id;
  auto set = AttributeSet::tryCreate(neutralAttributes());
  REQUIRE(set.has_value());
  auto personality = PersonalityDefinition::tryCreate(traits);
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

/// Add an attacking threat definition (the test_threat_attacks.cpp shape);
/// returns its id.
AgentDefinitionId addAttackerDef(WorldState &world) {
  ThreatProperties props;
  props.senses.vision = true;
  props.senses.visionRange = 10.0f;
  props.capabilities.canAttack = true;
  props.capabilities.canRetreat = false;
  props.attack.damage = 10;
  props.attack.accuracy = 50;
  AgentDefinitionId id;
  REQUIRE(world.catalog().add(ThreatDefinition{"Attacker", props}, id) ==
          Status::kOk);
  return id;
}

/// Spawn a threat; REQUIREs kOk; returns its id.
ThreatId spawnThreatIn(WorldState &world, AgentDefinitionId def, RoomId room,
                       Vec2 position) {
  ThreatId id;
  REQUIRE(spawnThreat(world, def, room, position, id) == Status::kOk);
  return id;
}

/// Seed a belief through the real install path: publish a kSameRoom
/// observation and resolve it (the test_threat_attacks.cpp shape).
void seedBelief(WorldState &world, EntityId observer, EntityId observed,
                RoomId room, const Vec2 &pos) {
  world.events().publish(ObservationMade{Observation{
      observer, observed, room, pos, world.now(),
      kDefaultObservationConfidence, ObservationKind::kSameRoom}});
  world.events().resolve(world);
}

/// The agent's fear, asserting the component resolves.
PsychologyValue fearOf(const WorldState &world, CharacterId id) {
  const PsychologyState *state = findPsychologyState(world, EntityId(id));
  REQUIRE(state != nullptr);
  return state->get(PsychologyDimension::kFear);
}

/// Set a character's fear to an absolute value; REQUIREs kOk.
void setFear(WorldState &world, CharacterId id, PsychologyValue target) {
  const PsychologyValue current = fearOf(world, id);
  REQUIRE(applyPsychologyDelta(world, id, PsychologyDimension::kFear,
                               target - current) == Status::kOk);
}

/// Set a condition dimension to an absolute value; REQUIREs kOk.
void setCondition(WorldState &world, CharacterId id,
                  PhysicalDimension dimension, ConditionValue target) {
  const PhysicalCondition *condition =
      findPhysicalCondition(world, EntityId(id));
  REQUIRE(condition != nullptr);
  REQUIRE(applyConditionDelta(world, id, dimension,
                              target - condition->get(dimension)) ==
          Status::kOk);
}

/// The receiver's belief about \c subject, or null.
const KnownEntity *beliefAbout(const WorldState &world, CharacterId receiver,
                               EntityId subject) {
  const KnowledgeBase *kb = findKnowledge(world, EntityId(receiver));
  if (kb == nullptr) {
    return nullptr;
  }
  const auto it = kb->known.find(subject);
  return it == kb->known.end() ? nullptr : &it->second;
}

/// The sender's share diagnostics records, in append order.
std::vector<ShareRecord> shareRecords(const WorldState &world,
                                      CharacterId sender) {
  std::vector<ShareRecord> out;
  for (const auto &ref : world.diagnostics().history(sender)) {
    const DiagnosticRecord &record = ref.get();
    if (record.kind == DiagnosticKind::kShare && record.share.has_value()) {
      out.push_back(*record.share);
    }
  }
  return out;
}

/// The pending RequestProposed events in the recorder, in order.
std::vector<RequestProposed> requestedEvents(const EventRecorder &recorder) {
  std::vector<RequestProposed> out;
  for (const EventRecorder::Entry &entry : recorder.entries()) {
    if (const auto *event = std::get_if<RequestProposed>(&entry.event)) {
      out.push_back(*event);
    }
  }
  return out;
}

/// The entity the target carries, or null for any other alternative.
const EntityId *entityTargetOf(const ObjectiveTarget &target) {
  const auto *entity = std::get_if<EntityTarget>(&target);
  return entity == nullptr ? nullptr : &entity->entity;
}

/// True iff the target carries \c entity (the assertion shape — Catch2's
/// decomposer does not chain comparisons inside one assertion).
bool targetsEntity(const ObjectiveTarget &target, EntityId entity) {
  const EntityId *carried = entityTargetOf(target);
  return carried != nullptr && *carried == entity;
}

/// The held objective of \c type in \c owner's set, or \c nullptr (the
/// test_threat_attacks.cpp helper, local copy).
const ObjectiveEntry *findHeld(const WorldState &world, AgentId owner,
                               ObjectiveType type) {
  const ObjectiveSet *set = world.objectives().findSet(world, owner);
  if (set == nullptr) {
    return nullptr;
  }
  if (set->primary.has_value() &&
      set->primary->instance.definition.type == type) {
    return &*set->primary;
  }
  for (const std::optional<ObjectiveEntry> &secondary : set->secondaries) {
    if (secondary.has_value() &&
        secondary->instance.definition.type == type) {
      return &*secondary;
    }
  }
  return nullptr;
}

/// Bit-exact float equality (the test_objective_scoring.cpp shape).
bool bitsEqual(float a, float b) {
  std::uint32_t ua;
  std::uint32_t ub;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

/// \brief The lightweight world: one room (A), knowledge installed, no
/// doors, no compile — the unit/system tests never need them.
struct Fixture {
  SimHarness harness;
  RoomId roomA;

  Fixture() : harness(kCommSeed) {
    WorldState &world = harness.world();
    roomA = addRoom(world, roomARing(), "A");
    installKnowledge(world);
  }

  WorldState &world() { return harness.world(); }
  const WorldState &world() const { return harness.world(); }
};

// ---------------------------------------------------------------------------
// The share-gate vocabulary (pure — no world)
// ---------------------------------------------------------------------------

TEST_CASE("communication: the share gate admits a readable, calm, "
          "non-hostile sender",
          "[communication]") {
  ShareGateInput input;
  input.readable = true;
  input.badNews = false;
  input.hostility = 0;
  input.senderFearFraction = 0.1f;
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kNone);
}

TEST_CASE("communication: the share gate withholds on hostility — at or "
          "above the ceiling, every kind",
          "[communication]") {
  ShareGateInput input;
  input.readable = true;
  input.senderFearFraction = 0.0f;
  // Just below: admits.
  input.hostility = static_cast<RelationshipValue>(kShareHostilityCeiling - 1);
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kNone);
  // At the ceiling: withholds (the >= boundary).
  input.hostility = static_cast<RelationshipValue>(kShareHostilityCeiling);
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kHostile);
  // Well above: withholds, bad news too.
  input.hostility = static_cast<RelationshipValue>(kShareHostilityCeiling + 40);
  input.badNews = true;
  input.senderFearFraction = 0.9f;
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kHostile);
}

TEST_CASE("communication: the share gate withholds bad news from a "
          "panicked sender only — fear over the ceiling AND stability "
          "below the floor",
          "[communication]") {
  ShareGateInput input;
  input.readable = true;
  input.hostility = 0;
  // Bad news, sender over the fear ceiling and unstable: withholds.
  input.badNews = true;
  input.senderFearFraction = 0.71f;
  input.senderStabilityFraction = -1.0f;
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kPanicked);
  // At the fear ceiling: admits (the > boundary), even unstable.
  input.senderFearFraction = 0.7f;
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kNone);
  // Over the ceiling but STABLE: admits — "a calm one shares" (D3's
  // second term: stability gates the panic, not fear alone).
  input.senderFearFraction = 0.99f;
  input.senderStabilityFraction = 1.0f;
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kNone);
  // At the stability floor (0, neutral): admits — the term is strict.
  input.senderFearFraction = 0.99f;
  input.senderStabilityFraction = 0.0f;
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kNone);
  // Good news, the panicked sender: admits — the panic term gates bad
  // news only ("may not want to give another character bad news").
  input.badNews = false;
  input.senderFearFraction = 0.99f;
  input.senderStabilityFraction = -1.0f;
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kNone);
}

TEST_CASE("communication: the share gate fails closed — an unreadable "
          "sender withholds regardless",
          "[communication]") {
  ShareGateInput input;
  input.readable = false;
  input.badNews = false;
  input.hostility = 0;
  input.senderFearFraction = 0.0f;
  REQUIRE(evaluateShareGate(input) == ShareWithholdReason::kUnreadable);
}

TEST_CASE("communication: the bad-news classification is kDanger and "
          "kCondition only",
          "[communication]") {
  REQUIRE_FALSE(isBadNewsContent(ContentKind::kSighting));
  REQUIRE(isBadNewsContent(ContentKind::kDanger));
  REQUIRE(isBadNewsContent(ContentKind::kCondition));
}

// ---------------------------------------------------------------------------
// The novelty gate (pure — no world)
// ---------------------------------------------------------------------------

TEST_CASE("communication: entity novelty is content novelty — missing or "
          "differently-placed beliefs admit, a matching belief ends the "
          "loop",
          "[communication]") {
  const RoomId room = RoomId{7};
  const Vec2 position{3.0f, 4.0f};
  KnownEntity belief;
  belief.lastKnownRoom = room;
  belief.lastKnownPosition = position;

  // No receiver belief: admits.
  REQUIRE(noveltyAdmitsEntity(nullptr, room, position));
  // Same room, same position: up to date — the re-observation loop ends
  // (continuous perception re-stamps the sender's belief every turn; a
  // time comparison would re-share forever).
  REQUIRE_FALSE(noveltyAdmitsEntity(&belief, room, position));
  // A moved subject: a new position IS new information — admits.
  REQUIRE(noveltyAdmitsEntity(&belief, room, Vec2{3.0f, 9.0f}));
  // A subject in another room: admits.
  REQUIRE(noveltyAdmitsEntity(&belief, RoomId{8}, position));
}

// ---------------------------------------------------------------------------
// The install path: message records become beliefs with provenance
// ---------------------------------------------------------------------------

TEST_CASE("communication: a message record installs the belief with the "
          "sender as source",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId sender = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  // The communication pass's published record shape, verbatim: observer =
  // receiver, observed = subject, reason kMessage, source = sender.
  world.events().publish(ObservationMade{Observation{
      EntityId(receiver), EntityId(sender), fx.roomA, Vec2{6.0f, 7.0f},
      world.now(), kDefaultObservationConfidence, ObservationKind::kMessage,
      EntityId(sender)}});
  world.events().resolve(world);

  const KnownEntity *belief = beliefAbout(world, receiver, EntityId(sender));
  REQUIRE(belief != nullptr);
  REQUIRE(belief->source == EntityId(sender));
  REQUIRE(belief->lastKnownRoom == fx.roomA);
  REQUIRE(bitsEqual(belief->lastKnownPosition.x, 6.0f));
  REQUIRE(bitsEqual(belief->lastKnownPosition.y, 7.0f));
  REQUIRE(belief->confidence == kDefaultObservationConfidence);
  // The belief carries the message's time (owner ruling Q5): the record
  // was stamped at the world's current instant.
  REQUIRE(belief->lastObserved == world.now());
  // Trust shapes who speaks, not how much is believed (D5): confidence
  // is unconditional in v1.
}

TEST_CASE("communication: a stale message record does not overwrite a "
          "fresher belief (the install handler's monotonicity guard)",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId sender = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  // The fresh belief first (via the real path).
  seedBelief(world, EntityId(receiver), EntityId(sender), fx.roomA,
             Vec2{6.0f, 7.0f});
  REQUIRE(beliefAbout(world, receiver, EntityId(sender)) != nullptr);
  const SimTimePoint fresh = beliefAbout(world, receiver, EntityId(sender))
                                 ->lastObserved;

  // An older message (a late delivery) must not move the belief back.
  world.events().publish(ObservationMade{Observation{
      EntityId(receiver), EntityId(sender), fx.roomA, Vec2{1.0f, 1.0f},
      SimTimePoint{fresh - std::chrono::seconds{5}},
      kDefaultObservationConfidence, ObservationKind::kMessage,
      EntityId(sender)}});
  world.events().resolve(world);

  const KnownEntity *belief = beliefAbout(world, receiver, EntityId(sender));
  REQUIRE(belief != nullptr);
  REQUIRE(belief->lastObserved == fresh);
  REQUIRE(bitsEqual(belief->lastKnownPosition.x, 6.0f));
}

// ---------------------------------------------------------------------------
// The share pass (system level)
// ---------------------------------------------------------------------------

TEST_CASE("communication: the share pass installs the sender's fresh "
          "belief into a same-room receiver, with provenance and a "
          "diagnostics record",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId sender = spawnIn(world, def, fx.roomA, {2.0f, 2.0f});
  const CharacterId subject = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  // The sender holds a fresh belief about the subject (the real path).
  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 5.0f});

  updateCommunication(world);

  // The receiver now holds the belief, sourced to the sender (D5).
  const KnownEntity *belief =
      beliefAbout(world, receiver, EntityId(subject));
  REQUIRE(belief != nullptr);
  REQUIRE(belief->source == EntityId(sender));
  REQUIRE(belief->lastKnownRoom == fx.roomA);
  REQUIRE(bitsEqual(belief->lastKnownPosition.x, 4.0f));
  REQUIRE(bitsEqual(belief->lastKnownPosition.y, 5.0f));

  // The sender's why-log carries the admitted share (owner ruling Q3).
  const std::vector<ShareRecord> records = shareRecords(world, sender);
  REQUIRE(records.size() == 1);
  REQUIRE(records[0].content == ContentKind::kSighting);
  REQUIRE(records[0].subject == EntityId(subject));
  REQUIRE(records[0].receiver == EntityId(receiver));
  REQUIRE(records[0].admitted);
  REQUIRE(records[0].reason == ShareWithholdReason::kNone);
}

TEST_CASE("communication: the share pass withholds from a hostile "
          "receiver and records the reason",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId sender = spawnIn(world, def, fx.roomA, {2.0f, 2.0f});
  const CharacterId subject = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 5.0f});
  // The sender → receiver hostility above the ceiling (the lazy entry is
  // created by the write that moves a value).
  REQUIRE(applyRelationshipDelta(world, EntityId(sender), EntityId(receiver),
                                 RelationshipDimension::kHostility, 80) ==
          Status::kOk);

  updateCommunication(world);

  // The receiver learned nothing.
  REQUIRE(beliefAbout(world, receiver, EntityId(subject)) == nullptr);
  // The why-log carries the withheld share with the gate's reason.
  const std::vector<ShareRecord> records = shareRecords(world, sender);
  REQUIRE(records.size() == 1);
  REQUIRE_FALSE(records[0].admitted);
  REQUIRE(records[0].reason == ShareWithholdReason::kHostile);
}

TEST_CASE("communication: a panicked sender withholds bad news but "
          "shares good news",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  // The sender is unstable: the panic term needs fear over the ceiling
  // AND stability below the floor (D3).
  const AgentDefinitionId unstable =
      addStabilityDefinition(world, "Unstable", -50);
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId sender = spawnIn(world, unstable, fx.roomA, {2.0f, 2.0f});
  const CharacterId subject = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 5.0f});
  // The sender is in need (the kCondition premise) and panicked.
  setCondition(world, sender, PhysicalDimension::kHealth, 10);
  setFear(world, sender, 90); // fraction 0.9 > kBadNewsFearCeiling.

  updateCommunication(world);

  // The good news (kSighting about the subject) reached the receiver...
  REQUIRE(beliefAbout(world, receiver, EntityId(subject)) != nullptr);
  // ...the bad news (the sender's own condition) did not: no belief about
  // the sender arrived.
  REQUIRE(beliefAbout(world, receiver, EntityId(sender)) == nullptr);

  // The why-log carries every gate evaluation: the admitted sighting
  // (to the receiver) and the withheld conditions (owner ruling Q3 —
  // both recorded). The subject character is also nearby, so it carries
  // one withheld condition evaluation too.
  const std::vector<ShareRecord> records = shareRecords(world, sender);
  std::size_t admittedSightings = 0;
  std::size_t withheldConditions = 0;
  for (const ShareRecord &record : records) {
    if (record.content == ContentKind::kSighting) {
      REQUIRE(record.admitted);
      REQUIRE(record.receiver == EntityId(receiver));
      ++admittedSightings;
    } else if (record.content == ContentKind::kCondition) {
      REQUIRE_FALSE(record.admitted);
      REQUIRE(record.reason == ShareWithholdReason::kPanicked);
      REQUIRE(record.subject == EntityId(sender));
      ++withheldConditions;
    }
  }
  REQUIRE(admittedSightings == 1);
  REQUIRE(withheldConditions == 2); // both nearby receivers, both withheld
}

TEST_CASE("communication: an admitted danger share nudges the receiver's "
          "fear through the single write path — the exact damped delta",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const AgentDefinitionId attacker = addAttackerDef(world);
  const CharacterId sender = spawnIn(world, def, fx.roomA, {2.0f, 2.0f});
  // The subject is a threat: the v1 grounding of "X is dangerous" (the
  // threat requirement keeps the warning honest — a scared sender never
  // broadcasts danger about innocents).
  const ThreatId subject = spawnThreatIn(world, attacker, fx.roomA,
                                         {4.0f, 5.0f});
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 5.0f});
  // The sender fears the subject: fear at/above the kDanger floor, below
  // the panic ceiling, so the danger share admits.
  setFear(world, sender, 50); // fraction 0.5 >= 0.3, <= 0.7.
  const PsychologyValue receiverFearBefore = fearOf(world, receiver);

  updateCommunication(world);

  // The receiver's fear rose by the exact damped delta (D6): the signal
  // 15 through accumulateFearDelta with the receiver's neutral fractions
  // (bravery 50 -> fraction 0.5, stability 0): 15 × (1 − 0.5 × 0.75) ×
  // (1 − 0 × 0.5) = 9.375 → lround → 9. Bits, not vibes.
  REQUIRE(fearOf(world, receiver) == receiverFearBefore + 9);
  // The why-log carries the admitted danger share.
  const std::vector<ShareRecord> records = shareRecords(world, sender);
  bool sawDanger = false;
  for (const ShareRecord &record : records) {
    if (record.content == ContentKind::kDanger) {
      REQUIRE(record.admitted);
      REQUIRE(record.subject == EntityId(subject));
      sawDanger = true;
    }
  }
  REQUIRE(sawDanger);
}

TEST_CASE("communication: a sender below the fear floor shares no "
          "danger item — even about a threat",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const AgentDefinitionId attacker = addAttackerDef(world);
  const CharacterId sender = spawnIn(world, def, fx.roomA, {2.0f, 2.0f});
  const ThreatId subject = spawnThreatIn(world, attacker, fx.roomA,
                                         {4.0f, 5.0f});
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 5.0f});
  // Fear 0: the sender holds no danger assessment — only the sighting
  // shares (the threat requirement is satisfied, so the floor is the only
  // gate left — the test isolates it).
  updateCommunication(world);

  const std::vector<ShareRecord> records = shareRecords(world, sender);
  for (const ShareRecord &record : records) {
    REQUIRE(record.content != ContentKind::kDanger);
  }
  // The sighting still landed (the belief about the subject arrived).
  REQUIRE(beliefAbout(world, receiver, EntityId(subject)) != nullptr);
}

TEST_CASE("communication: a scared sender shares no danger about a "
          "character subject — the threat requirement keeps warnings "
          "honest",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId sender = spawnIn(world, def, fx.roomA, {2.0f, 2.0f});
  const CharacterId subject = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 5.0f});
  // The sender fears — but the subject is a character, not a threat: no
  // danger item (the misattribution guard: global fear alone never
  // brands innocents dangerous).
  setFear(world, sender, 50);

  updateCommunication(world);

  const std::vector<ShareRecord> records = shareRecords(world, sender);
  for (const ShareRecord &record : records) {
    REQUIRE(record.content != ContentKind::kDanger);
  }
  // The sighting still shared (the belief arrived).
  REQUIRE(beliefAbout(world, receiver, EntityId(subject)) != nullptr);
}

TEST_CASE("communication: the share pass warns about a threat — the "
          "proposal §4.2 chain's shape at pass level",
          "[communication]") {
  // The design's headline scenario: B holds a fresh belief about threat T
  // and fears it; B warns A; A's KnowledgeBase gains a sourced belief
  // about T (source B), and A's fear is nudged. (The attack itself that
  // produced B's fear is SIM-044's tested machinery — this test pins the
  // communication half of the chain.)
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const AgentDefinitionId attacker = addAttackerDef(world);
  const CharacterId sender = spawnIn(world, def, fx.roomA, {2.0f, 2.0f});
  const ThreatId threat = spawnThreatIn(world, attacker, fx.roomA,
                                        {8.0f, 8.0f});
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  seedBelief(world, EntityId(sender), EntityId(threat), fx.roomA,
             Vec2{8.0f, 8.0f});
  setFear(world, sender, 50); // The sender fears the threat (post-attack).

  updateCommunication(world);

  // A holds the warning: a belief about the threat, sourced to B (D5).
  const KnownEntity *belief =
      beliefAbout(world, receiver, EntityId(threat));
  REQUIRE(belief != nullptr);
  REQUIRE(belief->source == EntityId(sender));
  REQUIRE(bitsEqual(belief->lastKnownPosition.x, 8.0f));
  REQUIRE(bitsEqual(belief->lastKnownPosition.y, 8.0f));
  // The why-log carries the admitted danger share (subject = the threat,
  // receiver = A).
  const std::vector<ShareRecord> records = shareRecords(world, sender);
  bool sawDanger = false;
  for (const ShareRecord &record : records) {
    if (record.content == ContentKind::kDanger) {
      REQUIRE(record.admitted);
      REQUIRE(record.subject == EntityId(threat));
      REQUIRE(record.receiver == EntityId(receiver));
      sawDanger = true;
    }
  }
  REQUIRE(sawDanger);
  // A's fear rose from the warning (the nudge, damped at neutral).
  REQUIRE(fearOf(world, receiver) == 9);
}

TEST_CASE("communication: a stale sender belief shares nothing — the "
          "premise gate drops it (D4)",
          "[communication]") {
  // The sender's belief about the subject ages out (no perception to
  // refresh it): the sender no longer holds it, so there is nothing to
  // share.
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId sender = spawnIn(world, def, fx.roomA, {2.0f, 2.0f});
  const CharacterId subject = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 5.0f});
  // Age the belief past the staleness window (time moves; the belief
  // does not — no perception runs in this fixture).
  fx.harness.advanceBy(kKnowledgeStaleDuration + std::chrono::seconds{1});

  updateCommunication(world);

  REQUIRE(beliefAbout(world, receiver, EntityId(subject)) == nullptr);
  REQUIRE(shareRecords(world, sender).empty());
}

TEST_CASE("communication: the share pass reaches same-room agents only "
          "(D9)",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const RoomId roomB = addRoom(world, roomBRing(), "B");
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId sender = spawnIn(world, def, fx.roomA, {2.0f, 2.0f});
  const CharacterId subject = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId outsider = spawnIn(world, def, roomB, {14.0f, 5.0f});

  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 5.0f});

  updateCommunication(world);

  // The outsider learned nothing, and the sender recorded nothing for
  // them (the receiver walk skips before the gate).
  REQUIRE(beliefAbout(world, outsider, EntityId(subject)) == nullptr);
  for (const ShareRecord &record : shareRecords(world, sender)) {
    REQUIRE(record.receiver != EntityId(outsider));
  }
}

TEST_CASE("communication: the novelty gate ends the re-share loop — a "
          "stationary subject shares once; a moved subject re-shares",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId sender = spawnIn(world, def, fx.roomA, {2.0f, 2.0f});
  const CharacterId subject = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId receiver = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 5.0f});

  updateCommunication(world);
  const std::size_t firstRound = shareRecords(world, sender).size();
  REQUIRE(firstRound > 0);
  const KnownEntity *afterFirst =
      beliefAbout(world, receiver, EntityId(subject));
  REQUIRE(afterFirst != nullptr);
  const SimTimePoint sharedAt = afterFirst->lastObserved;

  // The sender's belief is unchanged (same content): the receiver's
  // belief now carries the same room and position — content novelty
  // withholds, nothing re-shares (the loop ends even though continuous
  // perception would re-stamp the sender's belief every turn).
  world.diagnostics().clear(sender);
  updateCommunication(world);
  REQUIRE(shareRecords(world, sender).empty());
  const KnownEntity *afterSecond =
      beliefAbout(world, receiver, EntityId(subject));
  REQUIRE(afterSecond != nullptr);
  REQUIRE(afterSecond->lastObserved == sharedAt);

  // The subject moved: a new position IS new information — the pass
  // re-shares (the belief walk reads the sender's fresh belief; the
  // seed's upsert moves the belief's content at the same instant).
  seedBelief(world, EntityId(sender), EntityId(subject), fx.roomA,
             Vec2{4.0f, 8.0f});
  world.diagnostics().clear(sender);
  updateCommunication(world);
  const std::vector<ShareRecord> moved = shareRecords(world, sender);
  REQUIRE_FALSE(moved.empty());
  const KnownEntity *afterMove =
      beliefAbout(world, receiver, EntityId(subject));
  REQUIRE(afterMove != nullptr);
  REQUIRE(bitsEqual(afterMove->lastKnownPosition.y, 8.0f));
}

TEST_CASE("communication: the share pass is deterministic — two "
          "identical worlds yield bit-identical beliefs, diagnostics "
          "and events",
          "[communication]") {
  // The SIM-034/SIM-042 two-run pattern, at the house's bits discipline:
  // the same fixture twice, the same pass, every compared field bit-
  // identical (not existence bools).
  struct RunOutcome {
    std::size_t eventCount = 0;
    std::vector<ShareRecord> records;
    // The receiver's beliefs about the subject and the sender (the
    // condition report rides the publication and lands too), field by
    // field.
    bool subjectBeliefExists = false;
    RoomId subjectBeliefRoom{};
    float subjectX = 0.0f;
    float subjectY = 0.0f;
    std::uint64_t subjectTime = 0;
    std::uint64_t subjectSource = 0;
    bool senderBeliefExists = false;
    RoomId senderBeliefRoom{};
    float senderX = 0.0f;
    float senderY = 0.0f;
    std::uint64_t senderTime = 0;
    std::uint64_t senderSource = 0;
  };

  auto runOnce = [](std::uint64_t seed) {
    SimHarness harness(seed);
    WorldState &world = harness.world();
    const RoomId roomA = addRoom(world, roomARing(), "A");
    installKnowledge(world);
    const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
    const CharacterId sender = spawnIn(world, def, roomA, {2.0f, 2.0f});
    const CharacterId subject = spawnIn(world, def, roomA, {4.0f, 5.0f});
    const CharacterId receiver = spawnIn(world, def, roomA, {6.0f, 7.0f});
    seedBelief(world, EntityId(sender), EntityId(subject), roomA,
               Vec2{4.0f, 5.0f});
    setFear(world, sender, 50);
    setCondition(world, sender, PhysicalDimension::kFatigue, 95);
    updateCommunication(world);
    world.events().resolve(world);

    RunOutcome outcome;
    outcome.eventCount = harness.recorder().entries().size();
    outcome.records = shareRecords(world, sender);
    const KnownEntity *subjectBelief =
        beliefAbout(world, receiver, EntityId(subject));
    if (subjectBelief != nullptr) {
      outcome.subjectBeliefExists = true;
      outcome.subjectBeliefRoom = subjectBelief->lastKnownRoom;
      outcome.subjectX = subjectBelief->lastKnownPosition.x;
      outcome.subjectY = subjectBelief->lastKnownPosition.y;
      outcome.subjectTime =
          static_cast<std::uint64_t>(subjectBelief->lastObserved.time_since_epoch().count());
      outcome.subjectSource = subjectBelief->source.raw();
    }
    const KnownEntity *senderBelief =
        beliefAbout(world, receiver, EntityId(sender));
    if (senderBelief != nullptr) {
      outcome.senderBeliefExists = true;
      outcome.senderBeliefRoom = senderBelief->lastKnownRoom;
      outcome.senderX = senderBelief->lastKnownPosition.x;
      outcome.senderY = senderBelief->lastKnownPosition.y;
      outcome.senderTime =
          static_cast<std::uint64_t>(senderBelief->lastObserved.time_since_epoch().count());
      outcome.senderSource = senderBelief->source.raw();
    }
    return outcome;
  };

  const RunOutcome first = runOnce(kCommSeed);
  const RunOutcome second = runOnce(kCommSeed);

  REQUIRE(first.eventCount == second.eventCount);
  REQUIRE(first.subjectBeliefExists);
  REQUIRE(first.subjectBeliefExists == second.subjectBeliefExists);
  REQUIRE(first.subjectBeliefRoom == second.subjectBeliefRoom);
  REQUIRE(bitsEqual(first.subjectX, second.subjectX));
  REQUIRE(bitsEqual(first.subjectY, second.subjectY));
  REQUIRE(first.subjectTime == second.subjectTime);
  REQUIRE(first.subjectSource == second.subjectSource);
  REQUIRE(first.senderBeliefExists);
  REQUIRE(first.senderBeliefExists == second.senderBeliefExists);
  REQUIRE(first.senderBeliefRoom == second.senderBeliefRoom);
  REQUIRE(bitsEqual(first.senderX, second.senderX));
  REQUIRE(bitsEqual(first.senderY, second.senderY));
  REQUIRE(first.senderTime == second.senderTime);
  REQUIRE(first.senderSource == second.senderSource);
  const std::vector<ShareRecord> &a = first.records;
  const std::vector<ShareRecord> &b = second.records;
  REQUIRE(a.size() == b.size());
  for (std::size_t i = 0; i < a.size(); ++i) {
    REQUIRE(a[i].content == b[i].content);
    REQUIRE(a[i].subject == b[i].subject);
    REQUIRE(a[i].receiver == b[i].receiver);
    REQUIRE(a[i].admitted == b[i].admitted);
    REQUIRE(a[i].reason == b[i].reason);
  }
}

// ---------------------------------------------------------------------------
// The request channel
// ---------------------------------------------------------------------------

TEST_CASE("communication: an in-need character publishes one request "
          "proposal and dedups while the premise holds",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId hurt = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});

  // The premise: health below the shipped action-feasibility threshold.
  setCondition(world, hurt, PhysicalDimension::kHealth, 10);

  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 1);
  const RequestProposal &proposal = world.pendingRequests().all().front();
  REQUIRE(proposal.requester == EntityId(hurt));
  REQUIRE(proposal.kind == RequestKind::kRequestHelp);

  // A healthy character publishes nothing.
  const CharacterId healthy = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});
  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 1);
  (void)healthy;

  // The injured sender does not re-publish while the premise holds.
  updateCommunication(world);
  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 1);

  // The publication event fired exactly once.
  world.events().resolve(world);
  const std::vector<RequestProposed> events =
      requestedEvents(fx.harness.recorder());
  REQUIRE(events.size() == 1);
  REQUIRE(events[0].requester == EntityId(hurt));
  REQUIRE(events[0].kind == RequestKind::kRequestHelp);
}

TEST_CASE("communication: collection admits a pending request as a live "
          "candidate for same-room agents only",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const RoomId roomB = addRoom(world, roomBRing(), "B");
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId hurt = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId nearby = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});
  const CharacterId outsider = spawnIn(world, def, roomB, {14.0f, 5.0f});

  setCondition(world, hurt, PhysicalDimension::kHealth, 10);
  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 1);

  // The nearby agent's set carries the request: kFollow on the requester
  // (the v1 grounding), at the rule row's priority.
  const CollectionResult nearbyResult =
      collectObjectiveCandidatesDetailed(world, nearby);
  bool foundNearby = false;
  for (const ObjectiveCandidate &candidate : nearbyResult.set.generated) {
    const EntityId *target = entityTargetOf(candidate.target);
    if (target != nullptr && *target == EntityId(hurt) &&
        candidate.definition.type == ObjectiveType::kFollow) {
      foundNearby = true;
      REQUIRE(candidate.priority == kRequestRules[0].priority);
      REQUIRE(candidate.rule == GenerationRuleId::kCount);
    }
  }
  REQUIRE(foundNearby);

  // The outsider's set carries nothing from the request (D9).
  const CollectionResult outsiderResult =
      collectObjectiveCandidatesDetailed(world, outsider);
  for (const ObjectiveCandidate &candidate : outsiderResult.set.generated) {
    REQUIRE_FALSE(targetsEntity(candidate.target, EntityId(hurt)));
  }

  // The requester's own set excludes self (a help request is never its
  // own candidate).
  const CollectionResult selfResult =
      collectObjectiveCandidatesDetailed(world, hurt);
  for (const ObjectiveCandidate &candidate : selfResult.set.generated) {
    REQUIRE_FALSE(targetsEntity(candidate.target, EntityId(hurt)));
  }
}

TEST_CASE("communication: a resolved premise drops the request with a "
          "recorded exclusion",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId hurt = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});
  const CharacterId nearby = spawnIn(world, def, fx.roomA, {6.0f, 7.0f});

  setCondition(world, hurt, PhysicalDimension::kHealth, 10);
  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 1);

  // The premise resolves: the requester recovers above the threshold.
  setCondition(world, hurt, PhysicalDimension::kHealth, 80);

  // Collection drops the request — recorded as a premise failure, not
  // silently vanished (the pool's exclusion discipline).
  const CollectionResult result =
      collectObjectiveCandidatesDetailed(world, nearby);
  bool foundExclusion = false;
  for (const ExcludedGenerated &excluded : result.excludedGenerated) {
    const EntityId *target = entityTargetOf(excluded.candidate.target);
    if (excluded.reason == CollectionFilterReason::kPremiseFails &&
        target != nullptr && *target == EntityId(hurt)) {
      foundExclusion = true;
    }
  }
  REQUIRE(foundExclusion);
  for (const ObjectiveCandidate &candidate : result.set.generated) {
    REQUIRE_FALSE(targetsEntity(candidate.target, EntityId(hurt)));
  }
}

TEST_CASE("communication: the store sweep drops a resolved proposal and "
          "a recovered sender re-publishes on re-injury",
          "[communication]") {
  // The zombie-proposal guard (the SIM-014 EntityDestroyed-cleanup
  // precedent the proposal §4.4 cites): the sweep runs every pass, so
  // the store never carries a dead premise — and a sender that recovers
  // and re-injures publishes again (a second episode, a second event).
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId hurt = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});

  setCondition(world, hurt, PhysicalDimension::kHealth, 10);
  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 1);

  // The premise resolves: the sweep drops the proposal on the next pass.
  setCondition(world, hurt, PhysicalDimension::kHealth, 80);
  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 0);

  // The sender re-injures: a fresh episode publishes again.
  setCondition(world, hurt, PhysicalDimension::kHealth, 10);
  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 1);
  REQUIRE(world.pendingRequests().all().front().requester ==
          EntityId(hurt));

  // Two episodes, two publication events (the trail reports the life of
  // the request, not just its first breath).
  world.events().resolve(world);
  const std::vector<RequestProposed> events =
      requestedEvents(fx.harness.recorder());
  REQUIRE(events.size() == 2);
}

TEST_CASE("communication: the store sweep drops a proposal whose "
          "requester was destroyed",
          "[communication]") {
  Fixture fx;
  WorldState &world = fx.world();
  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId hurt = spawnIn(world, def, fx.roomA, {4.0f, 5.0f});

  setCondition(world, hurt, PhysicalDimension::kHealth, 10);
  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 1);

  // The requester is destroyed: the sweep drops the proposal (the store
  // never carries a dead requester into collection's why-log).
  REQUIRE(world.entities().destroy(EntityId(hurt)) == Status::kOk);
  updateCommunication(world);
  REQUIRE(world.pendingRequests().size() == 0);
}

TEST_CASE("communication: the pending store evicts the oldest proposal "
          "at the cap",
          "[communication]") {
  // The bounded-store discipline (kMaxPendingRequests): FIFO eviction,
  // the candidate-pool pattern.
  PendingRequestStore store;
  for (std::uint32_t i = 0; i < kMaxPendingRequests + 1; ++i) {
    store.append(
        RequestProposal{EntityId{i + 1}, RequestKind::kRequestHelp, {}});
  }
  REQUIRE(store.size() == kMaxPendingRequests);
  // The oldest was evicted; the newest is in.
  REQUIRE_FALSE(store.containsRequester(EntityId{1}));
  REQUIRE(store.containsRequester(
      EntityId{kMaxPendingRequests + 1}));
}

// ---------------------------------------------------------------------------
// The end-to-end walkthrough (canonical order)
// ---------------------------------------------------------------------------

TEST_CASE("communication: end to end — an injured character's request "
          "reaches a nearby character through the canonical turn",
          "[communication][walkthrough]") {
  // The full recipe (the test_group_psychology.cpp T15 shape): the
  // world-level subscriptions plus the canonical order, now eleven
  // systems — WITH a compiled environment, so perception is live (the
  // walkthrough's job is the full chain: perception → belief → pass →
  // generation; an uncompiled fixture would make the share assertions
  // artifacts of dead perception).
  SimHarness harness(kCommSeed);
  WorldState &world = harness.world();
  const RoomId roomA = addRoom(world, roomARing(), "A");
  installKnowledge(world);
  installActionExecutor(world);
  installDecisionLoop(world);
  installSimulationSystems(harness.scheduler());
  world.environment().compile(world.blueprint());

  const AgentDefinitionId def = addNeutralDefinition(world, "Neutral");
  const CharacterId hurt = spawnIn(world, def, roomA, {4.0f, 5.0f});
  const CharacterId nearby = spawnIn(world, def, roomA, {6.0f, 7.0f});
  setCondition(world, hurt, PhysicalDimension::kHealth, 10);
  harness.recorder().clear();
  SIM_HARNESS_CONTEXT(harness);

  // One canonical turn: perception installs the neighbours' beliefs
  // (source = observer), the communication pass publishes the request and
  // the condition report rides it, the decision loop considers the
  // request.
  REQUIRE(harness.step() == Status::kOk);

  // The request is pending, published exactly once.
  REQUIRE(world.pendingRequests().size() == 1);
  REQUIRE(world.pendingRequests().all().front().requester ==
          EntityId(hurt));
  std::size_t requestEvents = 0;
  for (const EventRecorder::Entry &entry : harness.recorder().entries()) {
    if (std::holds_alternative<RequestProposed>(entry.event)) {
      ++requestEvents;
    }
  }
  REQUIRE(requestEvents == 1);

  // Perception ran and stamped its observations (the source = observer
  // pin, proposal §5.3): hurt's belief about nearby came from hurt's own
  // perception — the pass never overwrites it (the subject-skip keeps
  // "I saw you" from landing on you, and the condition report rides to
  // nearby, not back to hurt).
  const KnownEntity *hurtBelief =
      beliefAbout(world, hurt, EntityId(nearby));
  REQUIRE(hurtBelief != nullptr);
  REQUIRE(hurtBelief->source == EntityId(hurt));

  // The condition report reached nearby with provenance (source = hurt):
  // the information-channel companion of the request.
  const KnownEntity *nearbyBelief =
      beliefAbout(world, nearby, EntityId(hurt));
  REQUIRE(nearbyBelief != nullptr);
  REQUIRE(nearbyBelief->source == EntityId(hurt));

  // The nearby character holds a follow objective on the requester — the
  // request reached consideration and won selection (the v1 grounding:
  // kFollow on the requester).
  const ObjectiveEntry *follow =
      findHeld(world, nearby, ObjectiveType::kFollow);
  REQUIRE(follow != nullptr);
  const EntityId *followTarget = entityTargetOf(follow->instance.target);
  REQUIRE(followTarget != nullptr);
  REQUIRE(*followTarget == EntityId(hurt));

  // The pass ran for the sender: the why-log carries its evaluations
  // (the condition report's gate evaluation at least).
  REQUIRE_FALSE(shareRecords(world, hurt).empty());

  // Further turns do not re-publish the request (the dedup holds under
  // the canonical loop too) — and the condition report does not re-share
  // (it rides the publication turn only).
  harness.runSteps(3);
  REQUIRE(world.pendingRequests().size() == 1);
  std::size_t conditionShares = 0;
  for (const ShareRecord &record : shareRecords(world, hurt)) {
    if (record.content == ContentKind::kCondition) {
      ++conditionShares;
    }
  }
  REQUIRE(conditionShares == 1);
}

} // namespace