// Observation view: the simulation session. See sim_session.hpp.

#include "barricade_editor/sim_session.hpp"

#include "barricade/world/room.hpp"

#include <map>
#include <utility>

namespace barricade {
namespace editor {

// ---------------------------------------------------------------------------
// ObservationCollector
// ---------------------------------------------------------------------------

void ObservationCollector::subscribe(EventBus &bus) {
  // The handler captures `this`. The subscription lives in the bus (inside the
  // world), so it dies with the world; SimSession subscribes exactly once per
  // fresh world. The collector is declared before world_ in SimSession, so it
  // is destroyed after it — the collector always outlives the bus it was
  // subscribed to.
  bus.subscribe<ObservationMade>(
      [this](const ObservationMade &event, WorldState & /*world*/) {
        observations_.push_back(event.observation);
      });
}

// ---------------------------------------------------------------------------
// TurnEventCollector
// ---------------------------------------------------------------------------

void TurnEventCollector::subscribe(EventBus &bus) {
  // The turn-relevant catalogue types (SIM-015/016 integration): the events
  // that make a turn readable. Same lifetime rule as
  // ObservationCollector::subscribe (handlers capture `this`; the collector
  // outlives the bus by SimSession's declaration order). The payloads are
  // stored by value — the shell formats them with its label maps.
  subscribeTo<MovementCompleted>(bus);
  subscribeTo<MovementInterrupted>(bus);
  subscribeTo<CharacterEnteredRoom>(bus);
  // The objective lifecycle family (SIM-018–025 integration): the decision
  // log. Every type a decision-surface call can publish — issuance
  // (ObjectiveStarted), the decision record (ObjectiveSelected), endings
  // (sweep, supersede, abandon) — so whatever the editor does, the log says
  // so. The lifecycle transitions nothing publishes yet are subscribed too:
  // an absent event reads honestly as an absent entry.
  subscribeTo<ObjectiveStarted>(bus);
  subscribeTo<ObjectiveSuspended>(bus);
  subscribeTo<ObjectiveResumed>(bus);
  subscribeTo<ObjectiveCompleted>(bus);
  subscribeTo<ObjectiveAbandoned>(bus);
  subscribeTo<ObjectiveSelected>(bus);
}

// ---------------------------------------------------------------------------
// SimSession
// ---------------------------------------------------------------------------

void SimSession::apply(const EditBuffer &buffer) {
  // Rebuild the buffer into a fresh blueprint + report (rooms 1..n in buffer
  // order, invalid rings skipped and flagged).
  report_ = rebuildBlueprint(buffer);

  // A fresh world per compile: WorldState is non-movable and Blueprint only
  // grows, so the session rebuilds rather than mutates. The default seed is
  // fine — perception, spawn, movement and knowledge consume no
  // randomness, so runs are deterministic regardless of the seed (the
  // SIM-016 reproducibility criterion holds editor-side).
  world_ = std::make_unique<WorldState>();

  // Replay the report's blueprint into the world's blueprint. Rooms are
  // replayed in ascending id order, so the world re-issues the same ids
  // (1..n) and report().roomIds stays valid for the world. The old→new map is
  // the identity in practice; remapping the doors through it keeps the replay
  // correct even if that ever stopped holding.
  std::map<RoomId, RoomId> roomIdMap;
  for (const auto &entry : report_.blueprint.rooms()) {
    RoomId issued;
    if (!ok(world_->blueprint().addRoom(entry.second, issued))) {
      continue; // Practically unreachable (id-space exhaustion); skip.
    }
    roomIdMap.emplace(entry.first, issued);
  }
  for (const DoorDefinition &door : report_.blueprint.doors()) {
    const auto it = roomIdMap.find(door.room);
    if (it == roomIdMap.end()) {
      continue; // Defensive: the door's room was skipped by the rebuild.
    }
    // addDoor re-validates (shared edge, duplicate t); identical rooms mean
    // identical acceptance, so an accepted report door is accepted again.
    world_->blueprint().addDoor(it->second, door.edgeIndex, door.t, door.width);
  }

  // Compile the world's environment from the world's own blueprint.
  world_->environment().compile(world_->blueprint());

  // The shared observer definition: every placed agent is a character of this
  // one definition (all carry the kSameRoom capability; per-definition senses
  // arrive with SIM-039/040).
  observerDef_ = invalidId<AgentDefinitionId>();
  AgentDefinitionId defId;
  if (ok(world_->catalog().add<CharacterDefinition>(
          CharacterDefinition{"Observer", CharacterProperties{}}, defId))) {
    observerDef_ = defId;
  }

  // Authored character definitions (SIM-074): registered into the fresh
  // catalog in session order — deterministic ids, and the Observer stays
  // first, so its id is what it has always been. A definition added since
  // the last apply is not in this world yet either (definitionIds_ answers
  // invalid for it until the next apply); tombstoned definitions issue no
  // world id at all.
  definitionIds_.assign(definitions_.size(), invalidId<AgentDefinitionId>());
  for (std::size_t i = 0; i < definitions_.size(); ++i) {
    if (definitions_[i].deleted) {
      continue;
    }
    AgentDefinitionId authoredId;
    if (ok(world_->catalog().add<CharacterDefinition>(
            CharacterDefinition{
                definitions_[i].name,
                CharacterProperties{definitions_[i].attributes,
                                    definitions_[i].personality}},
            authoredId))) {
      definitionIds_[i] = authoredId;
    }
  }

  // Subscribe the collectors to the fresh bus and reset the per-step state.
  collector_.subscribe(world_->events());
  collector_.clear();
  generation_ = 0;
  turnLog_.subscribe(world_->events());
  turnLog_.clear();
  turnCount_ = 0;
  // The turn phase walk starts fresh with the world: no walk in progress,
  // and the cursor detached (any old one borrowed the previous scheduler,
  // which is replaced below — a live cursor would dangle).
  turnWalkStarted_ = false;
  turnCursor_ = Scheduler::StepCursor{};

  // Install the knowledge subscriber (SIM-014) on the fresh bus, before the
  // first resolve: every step's observations then become the observing
  // agents' durable KnowledgeBase, which the observation view displays for
  // the selected agent. Same one-world-level-subscriber design as the
  // systems (agents never subscribe individually).
  installKnowledge(*world_);

  // Install the relationship cleanup subscriber (SIM-035) on the fresh
  // bus, before the first resolve: the same one-world-level-subscriber
  // design and once-before-first-resolve precondition as the knowledge
  // subscriber. Destroyed agents are erased from every holder's
  // RelationshipMap; without the install the queries stay honest anyway
  // (findRelationship re-validates the target's liveness).
  installRelationships(*world_);

  // Install the action executor's stamping handlers (SIM-027) on the fresh
  // bus, before the first resolve — the same one-world-level-subscriber
  // design and once-before-first-resolve precondition as the knowledge
  // subscriber (the setup recipe, simulation.hpp). Without them a delegated
  // action's movement outcome is never stamped and its record waits forever.
  installActionExecutor(*world_);

  // Install the decision loop's discard handlers (SIM-028) on the fresh
  // bus, before the first resolve — the same recipe. The systems join the
  // session automatically (installSimulationSystems registers the loop as
  // the seventh system); without this the loop's completed/abandoned
  // objectives would leave their plans orphaned in the plan manager for
  // the lifetime of the applied world.
  installDecisionLoop(*world_);

  // The navigation graph of the fresh world (SIM-011): the planner's
  // route/cost source. Built from the compiled environment, exactly like
  // every other world-derived view; rebuilt per apply, never stale.
  nav_ = std::make_unique<NavigationGraph>(
      NavigationGraph::build(world_->environment()));

  // A fresh scheduler per world, with the canonical systems installed
  // (SIM-016's setup recipe): the scheduler is rebuilt here rather than kept
  // across applies because installSimulationSystems *registers* systems —
  // re-registering on a kept scheduler would double-run them (the system list
  // is not a set). The systems themselves are stateless free functions, so a
  // fresh scheduler steps the fresh world identically.
  scheduler_ = std::make_unique<Scheduler>();
  installSimulationSystems(*scheduler_);

  // Re-apply the transient placements against the fresh world.
  reapplyPlacements();
}

void SimSession::reset() noexcept {
  world_.reset();
  scheduler_.reset();
  nav_.reset();
  placements_.clear();
  // Authored definitions are session state too (SIM-074): New / Load drops
  // them — a new session starts from the shared Observer alone.
  definitions_.clear();
  definitionIds_.clear();
  report_ = RebuildReport{};
  observerDef_ = invalidId<AgentDefinitionId>();
  generation_ = 0;
  turnCount_ = 0;
  // The turn phase walk drops with the world: no walk, cursor detached.
  turnWalkStarted_ = false;
  turnCursor_ = Scheduler::StepCursor{};
  collector_.clear();
  turnLog_.clear();
}

void SimSession::reapplyPlacements() {
  for (AgentPlacement &placement : placements_) {
    placement.character = invalidId<CharacterId>();
    placement.spawned = false;
    placement.error.clear();

    if (world_ == nullptr) {
      placement.error = "no world";
      continue;
    }
    if (placement.bufferRoom >= report_.roomIds.size()) {
      placement.error = "room index out of range";
      continue;
    }
    const RoomId roomId = report_.roomIds[placement.bufferRoom];
    if (!roomId.valid()) {
      placement.error = "room was skipped (invalid ring)";
      continue;
    }
    // The definition the spec spawns from (SIM-074): the shared Observer by
    // default, the authored definition by session index. A live placement
    // never carries a deleted index (deletion refuses while in use), so
    // the invalid-id branch is a belt-and-braces guard — a future API that
    // dropped definitions without the guard would flag here, keep-and-flag
    // like every other broken spec.
    AgentDefinitionId spawnDef = observerDef_;
    if (placement.definition == kNoCharacterDefinition) {
      if (!spawnDef.valid()) {
        placement.error = "no observer definition";
        continue;
      }
    } else {
      if (placement.definition >= definitionIds_.size() ||
          !definitionIds_[placement.definition].valid()) {
        placement.error = "character definition no longer exists";
        continue;
      }
      spawnDef = definitionIds_[placement.definition];
    }

    CharacterId character;
    const Status s = spawnCharacter(*world_, spawnDef, roomId,
                                    placement.position, character);
    if (ok(s)) {
      placement.character = character;
      placement.spawned = true;
      // Re-seed (SIM-075): the spec's seed is part of the fresh-run model —
      // agents return to their seed values like they return to their spec
      // positions. Controlled write paths only (the runner's pattern).
      applySeed(*world_, character, placement.seed);
    } else {
      // spawnCharacter's only runtime failure here is validation: the
      // position is no longer strictly inside the (possibly edited) room.
      placement.error = "position is not strictly inside the room";
    }
  }
}

Status SimSession::placeAgent(std::size_t bufferRoom, const Vec2 &position,
                              std::string label, std::size_t definition) {
  if (world_ == nullptr) {
    return Status::kFailure;
  }
  if (bufferRoom >= report_.roomIds.size() ||
      !report_.roomIds[bufferRoom].valid() || !observerDef_.valid()) {
    return Status::kFailure;
  }
  // The definition is session state: an authored index must exist and not
  // be tombstoned. (Deletion refuses while in use, so a *live* placement
  // never carries a deleted index — this guards the placement call itself.
  // A definition added since the last apply is not in the current world
  // yet either: definitionIds_ predates it, so the lookup answers invalid
  // and spawnCharacter rejects it, honestly — Apply & compile first.)
  if (definition != kNoCharacterDefinition &&
      (definition >= definitions_.size() ||
       definitions_[definition].deleted)) {
    return Status::kFailure;
  }
  const AgentDefinitionId spawnDef =
      definition == kNoCharacterDefinition
          ? observerDef_
          : (definition < definitionIds_.size()
                 ? definitionIds_[definition]
                 : invalidId<AgentDefinitionId>());
  CharacterId character;
  const Status s = spawnCharacter(*world_, spawnDef,
                                  report_.roomIds[bufferRoom], position,
                                  character);
  if (!ok(s)) {
    return s; // Validation failure: nothing appended.
  }
  placements_.push_back(AgentPlacement{std::move(label), bufferRoom, position,
                                       definition, AgentStateSeed{},
                                       character, true, std::string()});
  // Apply the seed at initial spawn too (SIM-075): a no-op today — the
  // default seed equals the fresh-spawn component values (calm/healthy),
  // so every delta is zero and nothing publishes — but it keeps the
  // invariant unconditional: after placeAgent returns, the live state
  // matches the spec's seed, exactly as reapplyPlacements guarantees after
  // every recompile. If the seed defaults ever diverge from
  // PsychologyState::calm()/PhysicalCondition::healthy(), this is what
  // keeps spec and live honest without a recompile.
  applySeed(*world_, character, placements_.back().seed);
  return Status::kOk;
}

Status SimSession::seedState(std::size_t placementIndex,
                             const AgentStateSeed &seed) {
  if (placementIndex >= placements_.size()) {
    return Status::kFailure;
  }
  const AgentPlacement &placement = placements_[placementIndex];
  // The seed applies to a live character: an unspawned placement (a broken
  // room or position — kept and flagged) refuses without world contact,
  // spec untouched (the fail-safe convention: rejection leaves the
  // instance exactly as it was). Fix the room, recompile, then seed.
  if (!placement.spawned || !placement.character.valid() || world_ == nullptr) {
    return Status::kFailure;
  }
  // Validate-once, the definition-side posture: one out-of-range value
  // rejects the whole seed, never clamped, nothing changes.
  if (seed.fear < kMinPsychologyValue || seed.fear > kMaxPsychologyValue ||
      seed.health < kMinConditionValue || seed.health > kMaxConditionValue ||
      seed.fatigue < kMinConditionValue || seed.fatigue > kMaxConditionValue) {
    return Status::kFailure;
  }
  placements_[placementIndex].seed = seed;
  applySeed(*world_, placement.character, seed);
  return Status::kOk;
}

void SimSession::applySeed(WorldState &world, CharacterId character,
                           const AgentStateSeed &seed) {
  // The scenario runner's seeding pattern (scenario_runner.cpp): (target −
  // current) deltas through the controlled write paths — clamped,
  // announced, never a direct component write. A zero delta writes nothing
  // (and publishes nothing): a seed equal to the live value is an honest
  // no-op.
  if (const PsychologyState *psychology =
          findPsychologyState(world, character)) {
    const PsychologyValue delta =
        seed.fear - psychology->get(PsychologyDimension::kFear);
    if (delta != 0) {
      applyPsychologyDelta(world, character, PsychologyDimension::kFear,
                           delta);
    }
  }
  if (const PhysicalCondition *condition =
          findPhysicalCondition(world, character)) {
    const ConditionValue healthDelta =
        seed.health - condition->get(PhysicalDimension::kHealth);
    const ConditionValue fatigueDelta =
        seed.fatigue - condition->get(PhysicalDimension::kFatigue);
    if (healthDelta != 0) {
      applyConditionDelta(world, character, PhysicalDimension::kHealth,
                          healthDelta);
    }
    if (fatigueDelta != 0) {
      applyConditionDelta(world, character, PhysicalDimension::kFatigue,
                          fatigueDelta);
    }
  }
}

Status SimSession::removeAgent(std::size_t placementIndex) {
  if (placementIndex >= placements_.size()) {
    return Status::kFailure;
  }
  AgentPlacement &placement = placements_[placementIndex];
  if (placement.spawned && world_ != nullptr && placement.character.valid()) {
    // CharacterId upcasts to EntityId; destroy removes every component on the
    // entity (including Senses) and fires EntityDestroyed.
    world_->entities().destroy(placement.character);
  }
  placements_.erase(placements_.begin() +
                    static_cast<std::ptrdiff_t>(placementIndex));
  return Status::kOk;
}

void SimSession::onRoomRemoved(std::size_t removedRoomIndex) {
  // Mirror EditBuffer::removeRoom's door rule: drop the removed room's
  // placements, decrement later rooms'. Specs only — the world's entities are
  // rebuilt on the next apply (the buffer is dirty by then, so stepping
  // perception is gated off until a recompile).
  std::vector<AgentPlacement> kept;
  kept.reserve(placements_.size());
  for (AgentPlacement &placement : placements_) {
    if (placement.bufferRoom == removedRoomIndex) {
      continue; // Dropped with its room.
    }
    if (placement.bufferRoom > removedRoomIndex) {
      placement.bufferRoom -= 1;
    }
    kept.push_back(std::move(placement));
  }
  placements_ = std::move(kept);
}

// --- Authored character definitions (SIM-074) -------------------------------

std::optional<std::size_t>
SimSession::addCharacterDefinition(
    std::string name,
    const std::array<AttributeValue, kAttributeCount> &attributes,
    const std::array<PersonalityTendency, kPersonalityTraitCount> &traits) {
  if (name.empty()) {
    return std::nullopt;
  }
  // Validate-once (AttributeSet/PersonalityDefinition's posture): one
  // out-of-range value rejects the whole definition — never clamped, never
  // half-stored. The stored instances are valid for the list's lifetime.
  const std::optional<AttributeSet> set = AttributeSet::tryCreate(attributes);
  const std::optional<PersonalityDefinition> personality =
      PersonalityDefinition::tryCreate(traits);
  if (!set.has_value() || !personality.has_value()) {
    return std::nullopt;
  }
  definitions_.push_back(
      CharacterDefinitionSpec{std::move(name), *set, *personality, false});
  return definitions_.size() - 1;
}

bool SimSession::updateCharacterDefinition(
    std::size_t index, std::string name,
    const std::array<AttributeValue, kAttributeCount> &attributes,
    const std::array<PersonalityTendency, kPersonalityTraitCount> &traits) {
  if (index >= definitions_.size() || definitions_[index].deleted ||
      name.empty()) {
    return false;
  }
  const std::optional<AttributeSet> set = AttributeSet::tryCreate(attributes);
  const std::optional<PersonalityDefinition> personality =
      PersonalityDefinition::tryCreate(traits);
  if (!set.has_value() || !personality.has_value()) {
    return false; // Rejected: the old definition stays untouched.
  }
  definitions_[index].name = std::move(name);
  definitions_[index].attributes = *set;
  definitions_[index].personality = *personality;
  return true;
}

Status SimSession::removeCharacterDefinition(std::size_t index) {
  if (index >= definitions_.size() || definitions_[index].deleted) {
    return Status::kFailure;
  }
  if (characterDefinitionUseCount(index) != 0) {
    // In use: remove or re-place its agents first. Refusing keeps the
    // placement invariant clean — no spec ever references a deleted
    // definition — so no keep-and-flag path is needed here.
    return Status::kFailure;
  }
  // Tombstone, not erasure: the slot stays (placements' indices never
  // shift), no world definition is issued (apply skips it), and placeAgent
  // rejects the index.
  definitions_[index].deleted = true;
  return Status::kOk;
}

std::size_t SimSession::characterDefinitionUseCount(
    std::size_t index) const noexcept {
  std::size_t count = 0;
  for (const AgentPlacement &placement : placements_) {
    if (placement.definition == index) {
      ++count;
    }
  }
  return count;
}

void SimSession::stepPerception() {
  if (world_ == nullptr) {
    return;
  }
  collector_.clear();
  updatePerception(*world_);
  // resolve() delivers the queued ObservationMade events to the collector
  // (and to the knowledge subscriber — observations become belief here) and
  // drains the other queued events (EntityCreated from spawning, and
  // EntityDestroyed from removals, which the knowledge subscriber acts on
  // per D1); anything no one subscribes to evaporates.
  world_->events().resolve(*world_);
  ++generation_;
}

void SimSession::stepTurn() {
  if (world_ == nullptr) {
    return;
  }
  // One canonical turn (SIM-016) = the phase walk run to event resolution.
  // If a walk is already in progress this **completes that turn** (the
  // remaining phases); otherwise it starts a fresh one. Either way one call
  // is one turn's worth of work and never two drivers on one world.
  runUntilPhase(5);
}

// ---------------------------------------------------------------------------
// Turn phase walk (the editor's turn-mechanics view)
// ---------------------------------------------------------------------------

void SimSession::ensureTurnStarted() {
  if (world_ == nullptr || scheduler_ == nullptr) {
    return;
  }
  // An active walk is the current turn: never restart it. Idle (never
  // started since apply) or complete (every substep ran) begins the next.
  if (turnWalkStarted_ && !turnCursor_.done()) {
    return;
  }
  // Clear first so the collectors hold exactly this turn's deliveries: the
  // turn's events are resolved in phase 5 and land here during the walk.
  collector_.clear();
  turnLog_.clear();
  turnCursor_ = scheduler_->beginStep();
  turnWalkStarted_ = true;
  ++turnCount_;
}

int SimSession::walkPhase() const noexcept {
  if (!turnWalkStarted_) {
    return 0; // idle: no walk since apply.
  }
  if (turnCursor_.done()) {
    return 6; // complete.
  }
  return static_cast<int>(turnCursor_.nextPhase()) + 1; // 1..5.
}

bool SimSession::walkActive() const noexcept {
  return turnWalkStarted_ && !turnCursor_.done();
}

bool SimSession::walkComplete() const noexcept {
  return turnWalkStarted_ && turnCursor_.done();
}

std::size_t SimSession::walkSystemCount() const noexcept {
  return scheduler_ != nullptr ? scheduler_->systemCount() : 0;
}

std::size_t SimSession::walkSystemsDone() const noexcept {
  if (!turnWalkStarted_) {
    return 0;
  }
  const StepPhase phase = turnCursor_.nextPhase();
  if (static_cast<int>(phase) < static_cast<int>(StepPhase::kSystemUpdate)) {
    return 0; // before phase 4.
  }
  if (phase == StepPhase::kSystemUpdate) {
    return turnCursor_.nextSystemIndex(); // 0..count-1 have run.
  }
  return turnCursor_.systemCount(); // past phase 4 (or done): all ran.
}

std::vector<Scheduler::ScheduledTaskInfo> SimSession::dueScheduledTasks()
    const {
  if (world_ == nullptr || scheduler_ == nullptr) {
    return {};
  }
  return scheduler_->dueTasks(world_->now());
}

Status SimSession::runNextSubstep() {
  if (world_ == nullptr || scheduler_ == nullptr) {
    return Status::kFailure;
  }
  // ensureTurnStarted guarantees an active cursor (it keeps an in-progress
  // walk or begins a new turn), and StepCursor::runNext guards a spent one,
  // so the walk only ever moves forward — it never rewinds.
  ensureTurnStarted();
  return turnCursor_.runNext(*world_);
}

Status SimSession::runUntilPhase(int phase) {
  if (world_ == nullptr || scheduler_ == nullptr) {
    return Status::kFailure;
  }
  if (phase < 1 || phase > 5) {
    return Status::kFailure;
  }
  ensureTurnStarted();
  while (!turnCursor_.done()) {
    const int next = static_cast<int>(turnCursor_.nextPhase()) + 1;
    if (next > phase) {
      break; // target reached or passed — no rewind.
    }
    const Status status = turnCursor_.runNext(*world_);
    if (status != Status::kOk) {
      return status; // a phase-2 failure spends the walk.
    }
  }
  return Status::kOk;
}

Status SimSession::runSystemThrough(int index) {
  if (world_ == nullptr || scheduler_ == nullptr) {
    return Status::kFailure;
  }
  ensureTurnStarted();
  if (index < 0 ||
      static_cast<std::size_t>(index) >= turnCursor_.systemCount()) {
    return Status::kFailure;
  }
  while (!turnCursor_.done()) {
    const StepPhase phase = turnCursor_.nextPhase();
    if (static_cast<int>(phase) <
        static_cast<int>(StepPhase::kSystemUpdate)) {
      // Before phase 4: run the substeps that reach it.
      const Status status = turnCursor_.runNext(*world_);
      if (status != Status::kOk) {
        return status;
      }
    } else if (phase == StepPhase::kSystemUpdate) {
      const std::size_t systemIndex = turnCursor_.nextSystemIndex();
      if (static_cast<int>(systemIndex) > index) {
        break; // target already ran — no rewind.
      }
      const Status status = turnCursor_.runNext(*world_);
      if (status != Status::kOk) {
        return status;
      }
    } else {
      break; // kEventResolution (or done): phase 4 is past.
    }
  }
  return Status::kOk;
}

// ---------------------------------------------------------------------------
// The M2 decision surface (SIM-018–025)
// ---------------------------------------------------------------------------

namespace {

/// \brief The live character of a placement, or an invalid token.
///
/// The one resolution every method below shares: out-of-range, unspawned or
/// character-less placements answer the invalid token, and every underlying
/// API (the planner's context validation, the manager's owner check, the
/// collect's fail-safe query) answers the invalid token honestly. No method
/// duplicates the check — the core APIs are already fail-safe; the session
/// only guarantees a character to hand them.
CharacterId placementCharacter(const std::vector<AgentPlacement> &placements,
                               std::size_t index) {
  if (index >= placements.size()) {
    return invalidId<CharacterId>();
  }
  const AgentPlacement &placement = placements[index];
  if (!placement.spawned || !placement.character.valid()) {
    return invalidId<CharacterId>();
  }
  return placement.character;
}

} // namespace

const NavigationGraph &SimSession::nav() const noexcept {
  static const NavigationGraph kEmpty;
  return nav_ != nullptr ? *nav_ : kEmpty;
}

PlanResult SimSession::planFor(std::size_t placementIndex, ObjectiveType type,
                               const ObjectiveTarget &target,
                               ObjectiveId objectiveId,
                               PlanningBounds bounds) {
  if (world_ == nullptr) {
    return PlanResult{}; // kInvalidContext / kUnknownAgent: the fail-safe.
  }
  const CharacterId character =
      placementCharacter(placements_, placementIndex);
  if (!character.valid()) {
    return PlanResult{}; // The same answer the planner gives an invalid token.
  }
  const PlanningContext context{*world_, *nav_, character, type, target,
                                objectiveId, bounds};
  return GOAPPlanner::plan(context);
}

void SimSession::runGeneration(std::size_t placementIndex) {
  if (world_ == nullptr) {
    return;
  }
  // Per-agent, like the rest of the pipeline: the core entry point's
  // fail-safe answers an invalid token honestly (placementCharacter hands
  // it one for an out-of-range or unspawned placement).
  generatePersonalObjectives(
      *world_, placementCharacter(placements_, placementIndex));
}

std::vector<ObjectiveCandidate> SimSession::generatedCandidates(
    std::size_t placementIndex) const {
  std::vector<ObjectiveCandidate> copied;
  if (world_ == nullptr) {
    return copied;
  }
  const CharacterId character =
      placementCharacter(placements_, placementIndex);
  if (!character.valid()) {
    return copied;
  }
  // The pool's pointers die with the next generation run; copy within the
  // window so the shell can hold the result across frames.
  if (const std::vector<ObjectiveCandidate> *found =
          findGeneratedCandidates(*world_, character)) {
    copied = *found;
  }
  return copied;
}

ObjectiveCandidateSet SimSession::collectCandidates(
    std::size_t placementIndex) const {
  ObjectiveCandidateSet empty{};
  if (world_ == nullptr) {
    return empty;
  }
  const CharacterId character =
      placementCharacter(placements_, placementIndex);
  if (!character.valid()) {
    return empty;
  }
  return collectObjectiveCandidates(*world_, character);
}

ObjectiveScoreSet SimSession::scoreCandidates(
    const ObjectiveCandidateSet &set) const {
  // Pure over the value (SIM-022): no world, no session state.
  return scoreObjectiveSet(set);
}

SelectionDecision SimSession::selectCandidates(
    const ObjectiveCandidateSet &set, const ObjectiveScoreSet &scored) const {
  // Pure over the values (SIM-023): no world, no session state.
  return selectObjective(set, scored);
}

SelectionCommitResult SimSession::commitDecision(
    std::size_t placementIndex, const SelectionDecision &decision) {
  if (world_ == nullptr) {
    return SelectionCommitResult::kFailed;
  }
  const CharacterId character =
      placementCharacter(placements_, placementIndex);
  if (!character.valid()) {
    return SelectionCommitResult::kFailed;
  }
  return commitSelection(*world_, character, decision);
}

SelectionDecision SimSession::runDecisionChain(
    std::size_t placementIndex) {
  if (world_ == nullptr) {
    return SelectionDecision{};
  }
  // The core composition is fail-safe over an invalid agent: it collects to
  // the empty set and answers kNoCandidates — let it answer.
  return runDecisionSelection(
      *world_, placementCharacter(placements_, placementIndex));
}

ObjectiveInsertResult SimSession::issueObjective(
    std::size_t placementIndex, const ObjectiveDefinition &definition,
    const ObjectiveTarget &target, float priority, ObjectiveId &out) {
  if (world_ == nullptr) {
    return ObjectiveInsertResult::kInvalidOwner;
  }
  const CharacterId character =
      placementCharacter(placements_, placementIndex);
  // The manager validates the owner (kInvalidOwner for the invalid token),
  // the kind/target pairing and the target's kind validity; out stays
  // untouched unless the insert succeeds.
  return world_->objectives().insertObjective(*world_, character, definition,
                                              target, ObjectiveSource::kPlayer,
                                              priority, out);
}

const ObjectiveSet *SimSession::holdings(std::size_t placementIndex) const {
  if (world_ == nullptr) {
    return nullptr;
  }
  const CharacterId character =
      placementCharacter(placements_, placementIndex);
  if (!character.valid()) {
    return nullptr;
  }
  return world_->objectives().findSet(*world_, character);
}

// ---------------------------------------------------------------------------
// planRoutePreview
// ---------------------------------------------------------------------------

std::vector<Vec2> planRoutePreview(const WorldState &world,
                                   const NavigationGraph &nav,
                                   const Plan &plan, CharacterId agent) {
  std::vector<Vec2> points;
  const AgentState *as = findAgent(world, agent);
  if (as == nullptr) {
    return points; // Defensive: no location, no route.
  }
  const Environment &env = world.environment();
  const std::vector<WallRuntime> &walls = env.walls();

  RoomId from = as->room;
  bool moved = false;   ///< Did any move step route?
  bool routed = true;   ///< Did every move step route (the full chain)?
  RoomId destination{}; ///< The last routed step's destination room.
  // The hops' door positions, in travel order. Collected separately: a plan
  // with no move step (kStay) draws no route at all — not even the agent's
  // own position.
  std::vector<Vec2> doorPoints;

  for (const PlannedAction &step : plan.steps) {
    const ActionDefinition *def = world.actions().get(step.action);
    if (def == nullptr || def->kind != ActionKind::kMove) {
      continue; // Not a move step (open/close door, wait, …): no route leg.
    }
    const RoomParameter *p = std::get_if<RoomParameter>(&step.parameter);
    if (p == nullptr) {
      continue; // Defensive: a move step without a room target.
    }
    if (p->room == from) {
      continue; // Already there: no hop, no door, nothing to draw.
    }
    std::vector<RoomId> path;
    std::vector<NavigationEdge> edges;
    if (nav.shortestPath(env, from, p->room, path, edges) !=
        PathResult::kOk) {
      routed = false;
      break; // The route ends where navigation gives up.
    }
    for (const NavigationEdge &edge : edges) {
      const DoorRuntime *door = env.doorByIndex(edge.doorIndex);
      if (door == nullptr || door->wallIndex >= walls.size()) {
        continue; // Defensive; compile keeps indices in range.
      }
      const WallRuntime &wall = walls[door->wallIndex];
      doorPoints.push_back(
          wall.start + (wall.end - wall.start) * door->wallT);
    }
    from = p->room;
    destination = from;
    moved = true;
  }

  // No move route, or the chain broke: draw nothing rather than a partial
  // polyline with a false arrival — the planner only proposes rooms it
  // routed at plan time and the result is compile-bound, so this is purely
  // defensive.
  if (!moved || !routed) {
    return points; // Still empty: no route, nothing to draw.
  }

  // The full route: the agent's live position, then every hop's door in
  // travel order (the first leg runs from wherever the agent stands to the
  // first door), then the destination's centre.
  points.push_back(as->position);
  points.insert(points.end(), doorPoints.begin(), doorPoints.end());

  // The arrival point: the destination room's centre — the mean of its
  // authored vertex ring (the blueprint's room; the runtime wall list can
  // store a wall flipped relative to ring order, so the ring is the honest
  // source). The preview's honest approximation of where the agent lands;
  // the movement system's own arrival geometry is execution-time state the
  // preview cannot see.
  if (const RoomDefinition *def = world.blueprint().room(destination)) {
    const std::vector<Vec2> &ring = def->vertices();
    if (!ring.empty()) {
      float sx = 0.0f;
      float sy = 0.0f;
      for (const Vec2 &v : ring) {
        sx += v.x;
        sy += v.y;
      }
      const float count = static_cast<float>(ring.size());
      points.emplace_back(sx / count, sy / count);
    }
  }
  return points;
}

} // namespace editor
} // namespace barricade