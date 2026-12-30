// Observation view: the simulation session. See sim_session.hpp.

#include "barricade_editor/sim_session.hpp"

#include "barricade/world/orders.hpp"
#include "barricade/world/room.hpp"

#include <filesystem>
#include <limits>
#include <map>
#include <utility>

namespace barricade {
namespace editor {

namespace {

/// \brief The live character of a placement, or an invalid token.
///
/// The one resolution every resolving method shares: out-of-range, unspawned
/// or character-less placements answer the invalid token, and every underlying
/// API (the planner's context validation, the manager's owner check, the
/// collect's fail-safe query, the relationship read-back's fail-safe answer)
/// answers the invalid token honestly. No method duplicates the check — the
/// core APIs are already fail-safe; the session only guarantees a character
/// to hand them.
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

/// \brief The placement's character when it is live in \c world, else the
/// invalid token (SIM-077's read battery).
///
/// \c placementCharacter's token-sentinel answer plus the **registry's**
/// liveness check (the SIM-076 audit's contract): a stale \c spawned flag
/// with a destroyed entity — reachable only by an external producer, the
/// session's own removal path drops the spec in the same call — refuses
/// world contact here too, so a read never answers from a dead entity's
/// ghosts.
CharacterId liveCharacter(const std::vector<AgentPlacement> &placements,
                          std::size_t index, const WorldState &world) {
  const CharacterId character = placementCharacter(placements, index);
  if (!character.valid() || !world.entities().valid(character)) {
    return invalidId<CharacterId>();
  }
  return character;
}

/// \brief The placement's live agent token, or the invalid token (SIM-106).
///
/// The kind-agnostic resolution every kind-agnostic seam shares: the
/// placement's live character or threat token (the \c isThreat arm), both
/// upcasting to \c AgentId — so the objectives manager, the candidate
/// stores and the planner's context read both kinds through one token.
/// Out-of-range, unspawned or token-less placements answer the invalid
/// token, and the core APIs behind these surfaces answer it honestly (the
/// placementCharacter contract, extended to the agent domain).
AgentId placementAgent(const std::vector<AgentPlacement> &placements,
                       std::size_t index) {
  if (index >= placements.size()) {
    return invalidId<AgentId>();
  }
  const AgentPlacement &placement = placements[index];
  if (!placement.spawned) {
    return invalidId<AgentId>();
  }
  if (placement.isThreat) {
    return placement.threat; // ThreatId upcasts to AgentId.
  }
  return placement.character;
}

/// \brief The placement's agent when it is live in \c world, else the
/// invalid token (SIM-106's read contract, the agent-domain mirror of \c
/// liveCharacter).
AgentId liveAgent(const std::vector<AgentPlacement> &placements,
                  std::size_t index, const WorldState &world) {
  const AgentId agent = placementAgent(placements, index);
  if (!agent.valid() || !world.entities().valid(agent)) {
    return invalidId<AgentId>();
  }
  return agent;
}

/// \brief The relationship toward a candidate's target (SIM-084's mirror).
///
/// The chain tier's resolver (objective_selection.cpp) is \c .cpp-local, so
/// \c editor_lib mirrors it over the same public query: an \c EntityTarget's
/// agent resolves through \c findRelationship — the holder's live map entry,
/// fail-safe to null on a dead or absent target — and every other target
/// payload (and every miss) answers \c Relationship::neutral(). The
/// invariant being mirrored — "absence *is* neutral" (the lazy-entry rule) —
/// is documented core contract (\c EvaluationContext::towardTarget), not an
/// implementation detail, so the mirror is honest by construction.
///
/// The holder parameter is agent-domain (SIM-106): a character holder
/// converts implicitly, and a threat holder answers the neutral fill — the
/// holder's kind guard in \c findRelationship fails it to null honestly
/// (threats own no \c RelationshipMap).
Relationship relationshipTowardTarget(const WorldState &world,
                                      AgentId agent,
                                      const ObjectiveTarget &target) {
  if (const EntityTarget *entity = std::get_if<EntityTarget>(&target)) {
    if (const Relationship *rel =
            findRelationship(world, agent, entity->entity)) {
      return *rel;
    }
  }
  return Relationship::neutral();
}

// --- Scenario reflection helpers (SIM-089) -----------------------------------
//
// The format-side conversions live at each client's edge (the document
// header's rule: no engine types in the format), so the runner has its own
// copies (scenario_runner.cpp) and so does the session. The mappings are
// one-to-one: the loader's executable subset (D2) mirrors the engine's
// executable vocabulary exactly.

/// \brief Map a scenario objective kind onto the engine's objective type.
ObjectiveType scenarioEngineType(scenario::ObjectiveKind kind) {
  switch (kind) {
  case scenario::ObjectiveKind::kMoveToLocation:
    return ObjectiveType::kMoveToLocation;
  case scenario::ObjectiveKind::kFollow:
    return ObjectiveType::kFollow;
  case scenario::ObjectiveKind::kStay:
    return ObjectiveType::kStay;
  case scenario::ObjectiveKind::kInvestigate:
    return ObjectiveType::kInvestigate;
  case scenario::ObjectiveKind::kHide:
    return ObjectiveType::kHide;
  }
  // The loader never emits one (the closed D2 vocabulary); the belt-and-
  // braces answer mirrors the runner's helper.
  return ObjectiveType::kMoveToLocation;
}

/// \brief Map a priority-scale name onto the engine's objective type
/// (SIM-105/106): the executable vocabulary's eight names (the loader's
/// priority-scale keys, mirrored — \c avoidArea is refused by the loader,
/// so it never arrives here); the sentinel answers anything else. The
/// runner keeps its own copy (objectiveTypeByName) — the per-consumer
/// recipe posture, the same as scenarioEngineType's.
ObjectiveType scenarioPriorityScaleType(const std::string &name) {
  if (name == "moveToLocation") {
    return ObjectiveType::kMoveToLocation;
  }
  if (name == "follow") {
    return ObjectiveType::kFollow;
  }
  if (name == "stay") {
    return ObjectiveType::kStay;
  }
  if (name == "investigate") {
    return ObjectiveType::kInvestigate;
  }
  if (name == "attack") {
    return ObjectiveType::kAttack;
  }
  if (name == "retreat") {
    return ObjectiveType::kRetreat;
  }
  if (name == "hide") {
    return ObjectiveType::kHide;
  }
  if (name == "searchArea") {
    return ObjectiveType::kSearchArea;
  }
  return ObjectiveType::kCount;
}

/// \brief The inverse of \c scenarioPriorityScaleType: the executable
/// vocabulary's name for a type, or the empty string for the non-executable
/// ones (\c kAvoidArea — the deferred type — and the sentinel). The export
/// emits the eight names and skips the empty answers (the format refuses
/// the \c avoidArea scale by name).
const char *scenarioPriorityScaleName(ObjectiveType type) {
  switch (type) {
  case ObjectiveType::kMoveToLocation:
    return "moveToLocation";
  case ObjectiveType::kFollow:
    return "follow";
  case ObjectiveType::kStay:
    return "stay";
  case ObjectiveType::kInvestigate:
    return "investigate";
  case ObjectiveType::kAttack:
    return "attack";
  case ObjectiveType::kRetreat:
    return "retreat";
  case ObjectiveType::kHide:
    return "hide";
  case ObjectiveType::kSearchArea:
    return "searchArea";
  case ObjectiveType::kAvoidArea:
  case ObjectiveType::kCount:
    return "";
  }
  return ""; // Unreachable (the switch is total); belt-and-braces.
}

/// \brief Pack a scenario attribute set into the engine's complete-array
/// form — \c AttributeKind declaration order (the document header's field
/// order mirrors it exactly).
std::array<AttributeValue, kAttributeCount>
scenarioAttributeArray(const scenario::Attributes &attributes) {
  return {{static_cast<AttributeValue>(attributes.bravery),
           static_cast<AttributeValue>(attributes.intelligence),
           static_cast<AttributeValue>(attributes.awareness),
           static_cast<AttributeValue>(attributes.strength),
           static_cast<AttributeValue>(attributes.agility),
           static_cast<AttributeValue>(attributes.stealth),
           static_cast<AttributeValue>(attributes.leadership)}};
}

/// \brief Pack a scenario personality into the engine's complete-array
/// form — \c PersonalityTraitKind order (same mirror as above).
std::array<PersonalityTendency, kPersonalityTraitCount>
scenarioPersonalityArray(const scenario::Personality &personality) {
  return {{static_cast<PersonalityTendency>(personality.riskPreference),
           static_cast<PersonalityTendency>(personality.sociability),
           static_cast<PersonalityTendency>(personality.caution),
           static_cast<PersonalityTendency>(personality.emotionalStability)}};
}

/// \brief Unpack an engine attribute set into the scenario's form (SIM-091)
/// — the inverse of \c scenarioAttributeArray, kind by kind (the enum's
/// declaration order is the format's field order, so the mapping never
/// drifts from the packing side).
scenario::Attributes scenarioAttributesOf(const AttributeSet &attributes) {
  return scenario::Attributes{
      static_cast<int>(attributes.get(AttributeKind::kBravery)),
      static_cast<int>(attributes.get(AttributeKind::kIntelligence)),
      static_cast<int>(attributes.get(AttributeKind::kAwareness)),
      static_cast<int>(attributes.get(AttributeKind::kStrength)),
      static_cast<int>(attributes.get(AttributeKind::kAgility)),
      static_cast<int>(attributes.get(AttributeKind::kStealth)),
      static_cast<int>(attributes.get(AttributeKind::kLeadership))};
}

/// \brief Unpack an engine personality into the scenario's form (SIM-091) —
/// the inverse of \c scenarioPersonalityArray.
scenario::Personality scenarioPersonalityOf(
    const PersonalityDefinition &personality) {
  return scenario::Personality{
      static_cast<int>(
          personality.get(PersonalityTraitKind::kRiskPreference)),
      static_cast<int>(
          personality.get(PersonalityTraitKind::kSociability)),
      static_cast<int>(personality.get(PersonalityTraitKind::kCaution)),
      static_cast<int>(
          personality.get(PersonalityTraitKind::kEmotionalStability))};
}

/// \brief The blueprint reference an exported scenario carries (SIM-091):
/// \c blueprintPath expressed relative to \c savePath's directory — the D6
/// inverse of the loader's resolution (the loader joins the scenario file's
/// directory with \c blueprint.file and lexically normalises; the writer
/// runs the same path algebra backwards, so the exported file resolves
/// back to the same blueprint from any cwd).
///
/// Both paths are made absolute first (against the process's current
/// directory when relative — the open document's path may be either, and a
/// bare save name resolves against the cwd: the save directory is the
/// parent of the *absolute* save path, so an empty parent_path() never
/// reaches \c absolute). A target that cannot be made relative (a different
/// Windows drive, say) yields an empty string and the caller records the
/// refusal — the fail-closed posture, never a mangled reference. (The
/// loader resolves against the scenario file's path as given: a caller
/// passing a relative scenario path gets a relative resolution — the GUI
/// always passes the dialog's absolute path.)
///
/// \return the reference, or an empty string when the paths cannot be
///   resolved (the caller records the refusal).
std::string scenarioBlueprintReference(const std::string &savePath,
                                       const std::string &blueprintPath) {
  try {
    const std::filesystem::path saveDirectory =
        std::filesystem::absolute(std::filesystem::path(savePath))
            .parent_path();
    const std::filesystem::path target =
        std::filesystem::absolute(blueprintPath);
    return std::filesystem::relative(target, saveDirectory)
        .lexically_normal()
        .string();
  } catch (const std::filesystem::filesystem_error &) {
    return std::string();
  }
}

/// \brief Flag the first objective failure on a placement (SIM-089): first
/// wins — the note names one objective — and the remaining objectives still
/// attempt (a partial objective set is inspectable, never dropped
/// silently).
void flagObjectiveError(AgentPlacement &placement,
                        const std::string &message) {
  if (placement.objectiveError.empty()) {
    placement.objectiveError = message;
  }
}

} // namespace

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
  // The action-execution family: the executor's own lifecycle — what each
  // agent started, finished, lost and failed this turn. The play window's
  // action log reads them (the shell formats the payloads like the rest of
  // the catalogue); the Turn panel's log carries them too.
  subscribeTo<ActionStarted>(bus);
  subscribeTo<ActionCompleted>(bus);
  subscribeTo<ActionInterrupted>(bus);
  subscribeTo<ActionFailed>(bus);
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
  // The plan-failure signal (SIM-090): the verdict evidence — a scenario's
  // planFailed expectation reads this event (the runner's own evidence,
  // SIM-038 §5.2), so the turn log carries it too: whatever the editor
  // does, the log says so (the lifecycle family's rule).
  subscribeTo<PlanFailed>(bus);
  // The M3 state family (SIM-077): the dynamics the turn now makes visible
  // — fear recovery and group spread (PsychologyChanged), condition deltas
  // (PhysicalConditionChanged) and relationship movement
  // (RelationshipChanged). The payloads store by value like the rest of
  // the catalogue; the shell formats them with its name tables (the core
  // keeps no name tables).
  subscribeTo<PsychologyChanged>(bus);
  subscribeTo<PhysicalConditionChanged>(bus);
  subscribeTo<RelationshipChanged>(bus);
  // The M4 outcome family (SIM-106): the threats' own channels — a threat
  // detecting a character (the recognition channel, SIM-040 D8), an attack
  // resolving hit-or-miss (SIM-044) and a search resolving
  // found/missed/no-concealed (SIM-045). These events ran in the simulation
  // but were invisible to the editor until now: the play window's action log
  // and the Turn panel read them like the rest of the catalogue (the shell
  // formats the payloads with its name tables).
  subscribeTo<ThreatDetected>(bus);
  subscribeTo<AttackResolved>(bus);
  subscribeTo<SearchResolved>(bus);
}

// ---------------------------------------------------------------------------
// SimSession
// ---------------------------------------------------------------------------

void SimSession::apply(const EditBuffer &buffer) {
  // Rebuild the buffer into a fresh blueprint + report (rooms 1..n in buffer
  // order, invalid rings skipped and flagged).
  report_ = rebuildBlueprint(buffer);

  // A fresh world per compile: WorldState is non-movable and Blueprint only
  // grows, so the session rebuilds rather than mutates. The master seed is
  // the session's (SIM-089): the loaded scenario's seed while one is held —
  // recorded fidelity (SIM-038 §8.2: perception, spawn, movement and
  // knowledge consume no randomness today, so runs are deterministic
  // regardless of the seed — the SIM-016 reproducibility criterion holds
  // editor-side; it matters the moment randomness lands) — and
  // kDefaultSimulationSeed otherwise.
  world_ = std::make_unique<WorldState>(worldSeed_);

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

  // Authored threat definitions (SIM-106): the threat analogue of the block
  // above — registered as the catalog's ThreatDefinition variant (the one
  // spawnThreat validates against), in session order, deterministic ids.
  // The ThreatDefinition's properties mirror the runner's registration: the
  // validated attribute set, the capability flags, the senses, the priority
  // scales (the spec's per-type array rides as-is — the kAvoidArea slot
  // stays neutral, the format never authors it) and the attack pair.
  threatDefinitionIds_.assign(threatDefinitions_.size(),
                              invalidId<AgentDefinitionId>());
  for (std::size_t i = 0; i < threatDefinitions_.size(); ++i) {
    if (threatDefinitions_[i].deleted) {
      continue;
    }
    const ThreatDefinitionSpec &spec = threatDefinitions_[i];
    ThreatProperties properties;
    properties.attributes = spec.attributes;
    properties.capabilities = spec.capabilities;
    properties.senses = spec.senses;
    properties.objectives.priorityScale = spec.priorityScale;
    properties.attack = spec.attack;
    AgentDefinitionId authoredId;
    if (ok(world_->catalog().add<ThreatDefinition>(
            ThreatDefinition{spec.name, properties}, authoredId))) {
      threatDefinitionIds_[i] = authoredId;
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
  // The scenario run evidence (SIM-090) is compile-bound: a recompile is a
  // fresh run (the fresh-run model the placements live by), so the harvested
  // event accumulators clear and the tracker re-sizes to the document's
  // instances — the runner's recorder discipline, per world.
  completedEvents_.clear();
  planFailedEvents_.clear();
  tracking_.reset();
  if (scenario_.has_value()) {
    tracking_.emplace(scenario_->instances.size());
  }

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

  // Install the fear producers (SIM-107) on the fresh bus, before the
  // first resolve — the same one-world-level-subscriber design and
  // precondition as the knowledge subscriber. The detection→fear feed:
  // ThreatDetected events raise the spotted character's fear through
  // accumulateFear at the ruled magnitude (kThreatDetectedFearSignal).
  // Without the install the recognition channel ends at the event again
  // (SIM-040 D9's old posture) — the editor's runs would silently
  // diverge from the scenario runner's, which installs the same producer.
  installFearProducers(*world_);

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

  // Re-apply the transient placements against the fresh world — and, for
  // the scenario placements, re-resolve their rooms and re-issue their
  // objectives (SIM-089; the buffer carries the room names).
  reapplyPlacements(buffer);

  // Re-apply the authored relationships (SIM-076) — after every placement
  // re-spawns, so both endpoints resolve to this world's fresh tokens.
  reapplyRelationships();
}

void SimSession::reset() noexcept {
  world_.reset();
  scheduler_.reset();
  nav_.reset();
  placements_.clear();
  // Authored relationships are session state too (SIM-076): New / Load drops
  // them — pairs only exist between placements, and the placements are gone.
  relationships_.clear();
  // Authored definitions are session state too (SIM-074): New / Load drops
  // them — a new session starts from the shared Observer alone. Threat
  // definitions drop with them (SIM-106) — threats have no shared fallback.
  definitions_.clear();
  definitionIds_.clear();
  threatDefinitions_.clear();
  threatDefinitionIds_.clear();
  // The loaded scenario and its seed drop too (SIM-089): New / Load starts
  // from the default seed — the scenario is session state, not a document.
  // So does its run evidence (SIM-090): the accumulators and the tracker
  // describe the run the scenario drove, and the run is gone with the world.
  scenario_.reset();
  completedEvents_.clear();
  planFailedEvents_.clear();
  tracking_.reset();
  worldSeed_ = kDefaultSimulationSeed;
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

scenario::LoadResult SimSession::loadScenario(const std::string &path) {
  // The one door into the format (SIM-088): parse + validate, fail-closed.
  scenario::LoadResult result = scenario::loadScenarioFile(path);
  if (!result.ok()) {
    return result; // Rejected: the session is untouched.
  }
  const scenario::ScenarioDocument &document = result.document;

  // Validate the cast and pack the definitions before committing anything
  // (atomic: a rejection leaves the session exactly as it was). The checks
  // are the definition surface's own (SIM-074's validate-once posture,
  // kept in step with addCharacterDefinition); the loader's range checks
  // (0..100 / -100..+100) make the tryCreate rejections unreachable in
  // practice — the check is made explicit anyway.
  std::vector<CharacterDefinitionSpec> definitions;
  definitions.reserve(document.characters.size());
  std::map<std::string, std::size_t> definitionIndexByName;
  for (std::size_t i = 0; i < document.characters.size(); ++i) {
    const scenario::CharacterType &character = document.characters[i];
    if (character.name.empty()) {
      result.errors.push_back("characters[" + std::to_string(i) +
                              "]: empty character name");
      continue;
    }
    const std::optional<AttributeSet> attributeSet =
        AttributeSet::tryCreate(scenarioAttributeArray(character.attributes));
    const std::optional<PersonalityDefinition> personality =
        PersonalityDefinition::tryCreate(
            scenarioPersonalityArray(character.personality));
    if (!attributeSet.has_value() || !personality.has_value()) {
      result.errors.push_back("character \"" + character.name + "\": invalid " +
                              (!attributeSet.has_value()
                                   ? "attribute set"
                                   : "personality"));
      continue;
    }
    definitions.push_back(CharacterDefinitionSpec{
        character.name, *attributeSet, *personality, false});
    // The loader refuses duplicate character names, so the first insert
    // wins (the house resolution rule).
    definitionIndexByName.emplace(character.name, i);
  }
  // The threat types (SIM-105/106) validate the same way: the loader's
  // checks make the rejections unreachable in practice — the check is made
  // explicit anyway (the character block's posture). The priority scales
  // convert from the document's map form onto the engine's per-type array:
  // the neutral factory first, the authored entries overwriting their
  // slots (the runner's registration pattern, mirrored).
  std::vector<ThreatDefinitionSpec> threatSpecs;
  threatSpecs.reserve(document.threats.size());
  std::map<std::string, std::size_t> threatIndexByName;
  for (std::size_t i = 0; i < document.threats.size(); ++i) {
    const scenario::ThreatType &threat = document.threats[i];
    if (threat.name.empty()) {
      result.errors.push_back("threats[" + std::to_string(i) +
                              "]: empty threat name");
      continue;
    }
    const std::optional<AttributeSet> attributeSet =
        AttributeSet::tryCreate(scenarioAttributeArray(threat.attributes));
    if (!attributeSet.has_value()) {
      result.errors.push_back("threat \"" + threat.name +
                              "\": invalid attribute set");
      continue;
    }
    ThreatDefinitionSpec spec;
    spec.name = threat.name;
    spec.attributes = *attributeSet;
    // The engine's type-pool structs (the editor namespace resolves the
    // unqualified names to barricade::'s — the scenario document's
    // same-named structs live behind scenario::).
    spec.capabilities = ThreatCapabilities{
        threat.capabilities.canAttack, threat.capabilities.canHide,
        threat.capabilities.canRetreat, threat.capabilities.canSearch,
        threat.capabilities.canGuard};
    spec.senses = ThreatSenses{
        threat.senses.vision, static_cast<float>(threat.senses.visionRange),
        threat.senses.hearing,
        static_cast<float>(threat.senses.hearingRange)};
    spec.priorityScale = makeNeutralPriorityScale();
    for (const auto &entry : threat.priorityScales) {
      const ObjectiveType type = scenarioPriorityScaleType(entry.first);
      if (type != ObjectiveType::kCount) {
        spec.priorityScale[static_cast<std::size_t>(type)] =
            static_cast<float>(entry.second);
      }
    }
    spec.attack = ThreatAttackProperties{
        static_cast<ConditionValue>(threat.attack.damage),
        static_cast<float>(threat.attack.accuracy)};
    threatSpecs.push_back(std::move(spec));
    // The loader refuses duplicate threat names, so the first insert wins.
    threatIndexByName.emplace(threat.name, i);
  }
  // An instance must reference a character type of the same document. The
  // loader validates this already (validateReferences) — the guard is
  // defense-in-depth, the session's belt-and-braces posture, and it mirrors
  // the runner's check (which records the same class of error and drops the
  // instance; the editor would refuse the load — a dangling cast reference
  // is not a world-mapping mismatch; those keep-and-flag at apply time).
  // Since SIM-105 an instance is a threat as much as a character: the kind
  // branch reads the type-pool key the instance names (the loader enforces
  // exactly one), and each pool validates against its own definitions.
  for (const scenario::Instance &instance : document.instances) {
    if (!instance.threat.empty()) {
      if (threatIndexByName.count(instance.threat) == 0) {
        result.errors.push_back("instance \"" + instance.name +
                                "\": unknown threat \"" + instance.threat +
                                "\"");
      }
      continue;
    }
    if (definitionIndexByName.count(instance.character) == 0) {
      result.errors.push_back("instance \"" + instance.name +
                              "\": unknown character \"" +
                              instance.character + "\"");
    }
  }
  if (!result.errors.empty()) {
    return result; // Rejected: nothing committed, the session untouched.
  }

  // Commit: the scenario replaces the session's cast (the fresh-run model —
  // everything above re-applies from these specs at every apply). The
  // reflection cannot fail past this point: the checks above are total.
  reset();
  definitions_ = std::move(definitions);
  threatDefinitions_ = std::move(threatSpecs);
  scenario_ = document;
  worldSeed_ = document.seed;
  // The run evidence starts here (SIM-090): the shared tracker sizes to
  // the document's instances (reset() cleared the accumulators and the old
  // tracker). The world builds at the next apply — apply re-sizes the
  // tracker for the fresh world (a no-op re-size while the instance count
  // holds; the evidence is compile-bound either way).
  tracking_.emplace(document.instances.size());
  for (const scenario::Instance &instance : document.instances) {
    AgentPlacement placement;
    placement.label = instance.name;
    placement.roomName = instance.room;
    placement.position =
        Vec2(static_cast<float>(instance.x), static_cast<float>(instance.y));
    if (!instance.threat.empty()) {
      // The threat placement (SIM-105/106): the kind flag picks the
      // definition pool and the spawn arm; the seed carries health and
      // fatigue only (the format's threat state — fear is not applicable,
      // and the loader refuses the key, so the field is zero by contract;
      // the assignment says so explicitly).
      placement.isThreat = true;
      placement.definition = threatIndexByName.at(instance.threat);
      placement.seed = AgentStateSeed{
          /*fear=*/0,
          static_cast<ConditionValue>(instance.state.health),
          static_cast<ConditionValue>(instance.state.fatigue)};
    } else {
      placement.definition = definitionIndexByName.at(instance.character);
      placement.seed = AgentStateSeed{
          static_cast<PsychologyValue>(instance.state.fear),
          static_cast<ConditionValue>(instance.state.health),
          static_cast<ConditionValue>(instance.state.fatigue)};
    }
    placement.objectives = instance.objectives;
    placement.fromScenario = true;
    placements_.push_back(std::move(placement));
  }
  // The world builds at the next apply — with the scenario's seed and the
  // whole cast re-applied from these specs (recompile discipline).
  return result;
}

/// The turn limit a freshly begun authoring session holds (SIM-092): the
/// bundled scenarios' value — inside the loader's 1..1000000 range, so a
/// from-scratch export round-trips without the author touching it.
constexpr int kAuthoringDefaultTurnLimit = 300;

void SimSession::beginScenarioAuthoring() {
  // Authoring starts from nothing but the document: the world, the cast,
  // the definitions, the relationships, the run evidence, the seed, the
  // walk, the collector and the turn log all drop (SIM-092's rule — the
  // geometry is the shell's buffer, not the session's, and survives).
  reset();
  scenario::ScenarioDocument document;
  document.seed = kDefaultSimulationSeed;
  document.turnLimit = kAuthoringDefaultTurnLimit;
  scenario_ = document;
  // The recorded-fidelity pairing loadScenario makes: the document's seed
  // and the session's world seed move together.
  worldSeed_ = document.seed;
  // The tracker sizes to the (zero) instances, like the load path —
  // apply re-sizes it for the fresh world as the cast arrives.
  tracking_.emplace(document.instances.size());
}

void SimSession::reapplyPlacements(const EditBuffer &buffer) {
  // The scenario room-name map (SIM-089): buffer room name → buffer room
  // index, first match (the house resolution rule — the buffer permits
  // duplicate names; the runner errors on them, the editor resolves the
  // first). Every buffer room maps; a room the rebuild skipped answers an
  // invalid id in report_.roomIds, and the placement's own flag says so.
  std::map<std::string, std::size_t> roomIndexByName;
  for (std::size_t i = 0; i < buffer.rooms().size(); ++i) {
    roomIndexByName.emplace(buffer.rooms()[i].name, i); // First wins.
  }

  // Pass 1 — spawn and seed every spec.
  for (AgentPlacement &placement : placements_) {
    placement.character = invalidId<CharacterId>();
    placement.threat = invalidId<ThreatId>();
    placement.spawned = false;
    placement.error.clear();
    placement.objectiveError.clear();
    // The issued-id record (SIM-090) resets with the run: every slot starts
    // invalid, and pass 2 fills the ids it issues (a refused issuance — or
    // an unspawned placement's skipped pass — reads invalid: the bindings
    // never bind a dead id).
    placement.objectiveIds.assign(placement.objectives.size(),
                                  invalidId<ObjectiveId>());

    if (world_ == nullptr) {
      placement.error = "no world";
      continue;
    }
    // Scenario placements (SIM-089) re-resolve their room by name against
    // the current buffer; manual placements keep the index discipline. A
    // name that no longer resolves keeps the placement flagged — the
    // editor's philosophy over the runner's fail-loud: in the editor a
    // partial world is inspectable.
    if (!placement.roomName.empty()) {
      const auto roomIt = roomIndexByName.find(placement.roomName);
      if (roomIt == roomIndexByName.end()) {
        placement.error = "unknown room \"" + placement.roomName + "\"";
        continue;
      }
      placement.bufferRoom = roomIt->second;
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
    // The definition the spec spawns from (SIM-074/106): the kind picks
    // the pool. A character placement reads definitionIds_ and falls back
    // to the shared Observer; a threat placement reads
    // threatDefinitionIds_ and has no fallback (threats have no shared
    // definition — the sentinel is refused at placement, and a spec that
    // carries one flags here, keep-and-flag like every other broken spec).
    // A live placement never carries a deleted index (deletion refuses
    // while in use), so the invalid-id branch is a belt-and-braces guard —
    // a future API that dropped definitions without the guard would flag
    // here.
    AgentDefinitionId spawnDef;
    if (placement.isThreat) {
      if (placement.definition >= threatDefinitionIds_.size() ||
          !threatDefinitionIds_[placement.definition].valid()) {
        placement.error = "threat definition no longer exists";
        continue;
      }
      spawnDef = threatDefinitionIds_[placement.definition];
    } else if (placement.definition == kNoCharacterDefinition) {
      spawnDef = observerDef_;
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

    if (placement.isThreat) {
      ThreatId threat;
      const Status s = spawnThreat(*world_, spawnDef, roomId,
                                   placement.position, threat);
      if (ok(s)) {
        placement.threat = threat;
        placement.spawned = true;
        // Re-seed (SIM-075/106): the spec's seed is part of the fresh-run
        // model. Kind-agnostic — applySeed's psychology path is
        // character-domain and skips a threat placement; the condition
        // path lands health and fatigue (the threat's whole state).
        applySeed(*world_, placement);
      } else {
        // spawnThreat's only runtime failure here is validation: the
        // position is no longer strictly inside the (possibly edited) room.
        placement.error = "position is not strictly inside the room";
      }
    } else {
      CharacterId character;
      const Status s = spawnCharacter(*world_, spawnDef, roomId,
                                      placement.position, character);
      if (ok(s)) {
        placement.character = character;
        placement.spawned = true;
        // Re-seed (SIM-075): the spec's seed is part of the fresh-run model —
        // agents return to their seed values like they return to their spec
        // positions. Controlled write paths only (the runner's pattern).
        applySeed(*world_, placement);
      } else {
        // spawnCharacter's only runtime failure here is validation: the
        // position is no longer strictly inside the (possibly edited) room.
        placement.error = "position is not strictly inside the room";
      }
    }
  }

  // Pass 2 — re-issue the scenario objectives (SIM-089), after every spawn
  // so a follow objective can name an instance that is already in the
  // world, whatever the declaration order (the runner's §6→§7 ordering).
  // The first failure is flagged on the placement (objectiveError — first
  // wins) and the rest still attempt: a partial objective set is
  // inspectable, never dropped silently. Unspawned placements skip — their
  // room/position flag already stands. Since SIM-106 the label map carries
  // the agent-domain token: a follow target resolves across kinds (a
  // character may follow a threat and a threat a character — the
  // agent-domain target pool).
  std::map<std::string, AgentId> agentByLabel;
  for (std::size_t p = 0; p < placements_.size(); ++p) {
    const AgentId agent = placementAgent(placements_, p);
    if (agent.valid()) {
      agentByLabel.emplace(placements_[p].label, agent);
    }
  }
  for (std::size_t i = 0; i < placements_.size(); ++i) {
    AgentPlacement &placement = placements_[i];
    if (placement.objectives.empty() || !placement.spawned ||
        !placementAgent(placements_, i).valid() || world_ == nullptr) {
      continue;
    }
    for (std::size_t o = 0; o < placement.objectives.size(); ++o) {
      const scenario::Objective &objective = placement.objectives[o];
      ObjectiveTarget target;
      switch (objective.target.kind) {
      case scenario::TargetKind::kRoom: {
        // The runner's roomByName held only rooms the world actually
        // handed ids for; a skipped room reads as unknown here too.
        const auto roomIt = roomIndexByName.find(objective.target.room);
        const bool resolved =
            roomIt != roomIndexByName.end() &&
            roomIt->second < report_.roomIds.size() &&
            report_.roomIds[roomIt->second].valid();
        if (!resolved) {
          flagObjectiveError(
              placement, "objective \"" + objective.label +
                             "\": unknown target room \"" +
                             objective.target.room + "\"");
          continue;
        }
        target = RoomTarget{report_.roomIds[roomIt->second]};
        break;
      }
      case scenario::TargetKind::kPoint:
        target = PointTarget{
            Vec2(static_cast<float>(objective.target.x),
                 static_cast<float>(objective.target.y))};
        break;
      case scenario::TargetKind::kInstance: {
        const auto targetIt = agentByLabel.find(objective.target.instance);
        if (targetIt == agentByLabel.end()) {
          flagObjectiveError(
              placement,
              "objective \"" + objective.label + "\": unknown follow target \"" +
                  objective.target.instance + "\"");
          continue;
        }
        target = EntityTarget{targetIt->second};
        break;
      }
      case scenario::TargetKind::kNone:
        // stay and hide both author as "no target" (the format's kNone),
        // but the engine keeps one payload type per objective type —
        // the split rides the objective's own kind (SIM-108), exactly
        // as the runner's insertion path does.
        target = objective.type == scenario::ObjectiveKind::kHide
                     ? ObjectiveTarget{HideTarget{}}
                     : ObjectiveTarget{StayTarget{}};
        break;
      }
      ObjectiveDefinition definition;
      definition.type = scenarioEngineType(objective.type);
      ObjectiveId objectiveId;
      // The session's own issuance path — the player source, the runner's
      // priority (the manager's capacity rule reads it: a full set refuses
      // rather than evicting).
      const ObjectiveInsertResult inserted = issueObjective(
          i, definition, target, kPlayerOrderPriority, objectiveId);
      if (inserted != ObjectiveInsertResult::kInserted) {
        flagObjectiveError(
            placement, "objective \"" + objective.label +
                           "\": insertion failed");
      } else {
        // The issued id (SIM-090): the index-parallel slot pass 1 reset —
        // the bindings the evaluator resolves assertions against read it,
        // and the failure branch leaves the invalid token, so a refused
        // objective never binds (the runner binds exactly its inserted
        // objectives; this mirrors that).
        placement.objectiveIds[o] = objectiveId;
      }
    }
  }
}

void SimSession::reapplyRelationships() {
  // The relationship specs re-apply like seeds (SIM-075/076): every
  // recompile is a fresh run, and the authored pairs re-apply — the
  // fresh-run model, kept honest. Specs whose endpoint is unspawned (a
  // broken room or position — kept and flagged) skip: the spec stays, and
  // applies once the endpoint spawns again (the keep-and-flag rule's pair
  // mirror — setRelationship's strict contract keeps authoring to spawned
  // pairs, so this is the only unspawned path left). Both endpoints resolve
  // through the just-respawned placements, so the characters are this
  // world's fresh tokens.
  for (const RelationshipSpec &spec : relationships_) {
    if (spec.fromPlacement >= placements_.size() ||
        spec.toPlacement >= placements_.size()) {
      continue; // Belt-and-braces: removals re-index specs; cannot fire.
    }
    const AgentPlacement &from = placements_[spec.fromPlacement];
    const AgentPlacement &to = placements_[spec.toPlacement];
    // The holder is a character (only characters own a RelationshipMap —
    // setRelationship refuses threat holders, so the guard simply skips
    // anything anomalous); the target may be a character or a threat
    // (SIM-106: SIM-103 widened the core's target guard to the agent
    // domain). Each endpoint resolves to its kind's live token.
    const EntityId toToken =
        to.isThreat ? static_cast<EntityId>(to.threat)
                    : static_cast<EntityId>(to.character);
    if (!from.spawned || !to.spawned || !from.character.valid() ||
        !toToken.valid()) {
      continue;
    }
    applyRelationship(*world_, from.character, toToken, spec.dimension,
                      spec.value);
  }
}

// ---------------------------------------------------------------------------
// Scenario run and verdicts (SIM-090)
// ---------------------------------------------------------------------------

std::vector<scenario::InstanceBindings> SimSession::scenarioBindings() const {
  std::vector<scenario::InstanceBindings> bindings;
  if (!scenario_.has_value()) {
    return bindings;
  }
  bindings.resize(scenario_->instances.size());
  for (std::size_t i = 0; i < scenario_->instances.size(); ++i) {
    const scenario::Instance &instance = scenario_->instances[i];
    // The instance binds to the first placement carrying its name (the
    // house resolution rule — the same first-match the evaluator applies
    // to instance names): a scenario placement is created in instance
    // order, so the scenario's own placement wins while it stands; a
    // removed one leaves a same-label manual placement (added later) to
    // bind honestly — its empty objective record answers "objective not
    // found" for every assertion naming the instance.
    for (std::size_t p = 0; p < placements_.size(); ++p) {
      if (placements_[p].label != instance.name) {
        continue;
      }
      bindings[i].character = placementCharacter(placements_, p);
      // SIM-106: the agent-domain token for the kind-agnostic surfaces (the
      // committed-primary sampling). A threat placement binds its threat
      // token (the character token stays invalid — the diagnostics-keyed
      // noPlan scan skips it honestly, and the loader refuses noPlan on
      // threat instances anyway); a character placement's agent is its
      // character (the upcast). The kind branch is explicit because the
      // two token types share no common type for a ternary to find.
      if (placements_[p].isThreat) {
        bindings[i].agent = placements_[p].threat; // ThreatId → AgentId.
      } else {
        bindings[i].agent = bindings[i].character;
      }
      for (std::size_t o = 0;
           o < placements_[p].objectives.size() &&
           o < placements_[p].objectiveIds.size();
           ++o) {
        // Only issued objectives bind (the runner binds exactly its
        // inserted ones): a refused issuance keeps the invalid token and
        // reads "objective not found" — the evaluator's own honest answer.
        if (placements_[p].objectiveIds[o].valid()) {
          bindings[i].objectives[placements_[p].objectives[o].label] =
              placements_[p].objectiveIds[o];
        }
      }
      break; // First match wins.
    }
  }
  return bindings;
}

void SimSession::harvestCompletedTurn() {
  if (world_ == nullptr || !scenario_.has_value() || !turnWalkStarted_ ||
      !turnCursor_.done()) {
    return;
  }
  // The two event families the evaluator reads (SIM-090): the turn log
  // clears per turn, the accumulators live as long as the run — the
  // runner's recorder spans the run, this mirrors it turn by turn. The
  // payloads are copied by value (the Entry's own discipline).
  for (const TurnEventCollector::Entry &entry : turnLog_.entries()) {
    if (const ObjectiveCompleted *event =
            std::get_if<ObjectiveCompleted>(&entry.event)) {
      completedEvents_.push_back(*event);
    } else if (const PlanFailed *event =
                   std::get_if<PlanFailed>(&entry.event)) {
      planFailedEvents_.push_back(*event);
    }
  }
  // The committed-set sampling (SIM-088's shared tracker — no client may
  // drift it): after the step resolved, the runner's loop body. The
  // bindings are world facts, rebuilt on demand (characters and issued ids
  // are stable within a world; a re-apply re-issues both).
  if (tracking_.has_value()) {
    tracking_->observe(*world_, scenarioBindings());
  }
}

Status SimSession::runScenarioToLimit() {
  if (world_ == nullptr || !scenario_.has_value()) {
    return Status::kFailure; // Fail-safe: nothing run, nothing touched.
  }
  // Turns already run count against the limit (the limit is the scenario's
  // run length, not an increment). The stepTurn path — runUntilPhase(5) —
  // whose Status the step-failure report needs (stepTurn itself answers
  // void); a failed step stops the run and the evidence collected up to it
  // stands (the runner evaluates what it has).
  //
  // The open walk joins the condition: turnCount_ counts turns STARTED,
  // but the evidence harvests on turn COMPLETION (phase 5's resolve
  // delivers the turn's events — harvestCompletedTurn's gate). A turn
  // walked partway through the Turn panel (phase 4 run, phase 5 pending)
  // with the limit already reached would otherwise no-op past its
  // unharvested final-turn evidence while answering kOk — silently
  // falsifying the verdicts. Finishing the open walk first is the honest
  // read: each runUntilPhase(5) completes the in-progress turn (no new
  // turn starts while a walk is active) before the limit check binds.
  while (turnCount_ < scenario_->turnLimit || walkActive()) {
    const Status status = runUntilPhase(5);
    if (status != Status::kOk) {
      return status;
    }
  }
  return Status::kOk;
}

std::vector<scenario::AssertionResult> SimSession::evaluateScenario() {
  std::vector<scenario::AssertionResult> verdicts;
  if (world_ == nullptr || !scenario_.has_value()) {
    return verdicts; // Fail-safe: an empty list, nothing touched.
  }
  // Belt-and-braces: tracking_ is always built alongside scenario_ (the
  // load and every apply size it); a size-0 tracker bounds-checks to
  // "never seen" — the honest answer for a run nothing sampled.
  const scenario::PrimaryTracker none(0);
  return scenario::evaluateVerdicts(*world_, *scenario_, scenarioBindings(),
                                    completedEvents_, planFailedEvents_,
                                    tracking_.has_value() ? *tracking_ : none);
}

// ---------------------------------------------------------------------------
// Scenario export (SIM-091)
// ---------------------------------------------------------------------------

Status SimSession::addScenarioAssertion(const scenario::Assertion &assertion) {
  if (!scenario_.has_value()) {
    return Status::kFailure; // Fail-safe: nothing touched.
  }
  // The references resolve against the session's current placements — the
  // first match on the instance name (the house resolution rule the run
  // and evaluate surfaces use), and the objective a label that placement
  // holds. An assertion the placements cannot ground would only earn a
  // refusal at export time (the loader's dangling-reference checks);
  // refusing here keeps the list honest as it is authored.
  const AgentPlacement *placement = nullptr;
  for (const AgentPlacement &candidate : placements_) {
    if (candidate.label == assertion.instance) {
      placement = &candidate;
      break;
    }
  }
  if (placement == nullptr) {
    return Status::kFailure;
  }
  for (const scenario::Objective &objective : placement->objectives) {
    if (objective.label == assertion.objective) {
      scenario_->assertions.push_back(assertion);
      return Status::kOk;
    }
  }
  return Status::kFailure;
}

Status SimSession::removeScenarioAssertion(std::size_t index) {
  if (!scenario_.has_value() || index >= scenario_->assertions.size()) {
    return Status::kFailure; // Nothing removed.
  }
  scenario_->assertions.erase(scenario_->assertions.begin() +
                              static_cast<std::ptrdiff_t>(index));
  return Status::kOk;
}

Status SimSession::setScenarioSeed(std::uint64_t seed) {
  if (!scenario_.has_value()) {
    return Status::kFailure; // Fail-safe: nothing touched.
  }
  // The scenario format reads the seed back as a *signed* 64-bit integer,
  // so a value above INT64_MAX would round-trip to a negative number and
  // be rejected on load. Refuse it here rather than store a seed that
  // cannot be reloaded (the widget surfaces the refusal).
  constexpr std::uint64_t kMaxSeed =
      static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  if (seed > kMaxSeed) {
    return Status::kFailure; // Fail-safe: nothing touched.
  }
  // The recorded-fidelity pairing loadScenario makes: the document's seed
  // and the session's world seed move together — the next apply builds the
  // world at the new seed (today's runs are seed-independent; SIM-038
  // §8.2's note — it matters the moment randomness lands).
  scenario_->seed = seed;
  worldSeed_ = seed;
  return Status::kOk;
}

Status SimSession::setScenarioTurnLimit(int turnLimit) {
  if (!scenario_.has_value()) {
    return Status::kFailure; // Fail-safe: nothing touched.
  }
  // Validate-once, the loader's range (requireInt's 1..1000000): the
  // writer emits what the loader accepts, and out-of-range input rejects
  // the whole write, never clamped (the definition-side posture).
  if (turnLimit < 1 || turnLimit > 1000000) {
    return Status::kFailure;
  }
  scenario_->turnLimit = turnLimit;
  return Status::kOk;
}

Status SimSession::setScenarioName(std::string name) {
  if (!scenario_.has_value()) {
    return Status::kFailure; // Fail-safe: nothing touched.
  }
  scenario_->name = std::move(name);
  return Status::kOk;
}

Status SimSession::setScenarioNotes(std::string notes) {
  if (!scenario_.has_value()) {
    return Status::kFailure; // Fail-safe: nothing touched.
  }
  scenario_->notes = std::move(notes);
  return Status::kOk;
}

ScenarioExportResult SimSession::exportScenario(const std::string &savePath,
                                                const std::string &blueprintPath)
    const {
  ScenarioExportResult result;
  if (!scenario_.has_value()) {
    // The format's expectation side is scenario-side content: objectives
    // (every instance holds at least one), assertions and the turn limit
    // all live on the loaded document. Without one there is nothing to
    // export — the manual-placement workflow (no objectives) cannot fill
    // the format.
    result.errors.push_back(
        "no loaded scenario - the format requires objectives, assertions "
        "and a turn limit (open a scenario first)");
    return result;
  }
  if (blueprintPath.empty()) {
    result.errors.push_back(
        "no blueprint file - save the blueprint first (the scenario "
        "references the open document's file)");
  }
  if (!relationships_.empty()) {
    // The format carries no relationship field, and D8's rule is that a
    // scenario is self-contained evidence — reading the file tells the
    // whole experiment. A file that silently dropped the pair specs would
    // misrepresent the run, so the export refuses rather than truncates.
    // The advice names the only removal paths: pairs drop with their
    // agents (there is no pair-level removal API — SIM-076's surface).
    result.errors.push_back(
        "the scenario format carries no relationships - the export cannot "
        "carry " + std::to_string(relationships_.size()) +
        " authored pair(s) (remove the agents holding them, or New)");
  }

  const scenario::ScenarioDocument &source = *scenario_;

  // characters[] — every non-deleted definition, in session order (the
  // loader permits an unreferenced character type, and the round-trip
  // keeps the whole cast; tombstoned definitions are never referenced —
  // deletion refuses while in use — and never export).
  std::map<std::string, bool> characterNameSeen;
  for (const CharacterDefinitionSpec &definition : definitions_) {
    if (definition.deleted) {
      continue;
    }
    if (!characterNameSeen.emplace(definition.name, true).second) {
      // The session allows duplicate definition names; the format refuses
      // them (the loader's check, mirrored — rename one first).
      result.errors.push_back("characters: duplicate character name \"" +
                              definition.name + "\"");
      continue;
    }
    result.document.characters.push_back(
        scenario::CharacterType{definition.name,
                                scenarioAttributesOf(definition.attributes),
                                scenarioPersonalityOf(definition.personality)});
  }

  // threats[] — every non-deleted threat definition, in session order
  // (SIM-106): the threat analogue of the block above, and the same
  // duplicate-name rule the loader enforces (the session allows duplicate
  // definition names; the format refuses them). The priority scales read
  // back out of the engine's per-type array by name — the eight executable
  // slots; the kAvoidArea slot stays home (the format refuses that scale).
  std::map<std::string, bool> threatNameSeen;
  for (const ThreatDefinitionSpec &definition : threatDefinitions_) {
    if (definition.deleted) {
      continue;
    }
    if (!threatNameSeen.emplace(definition.name, true).second) {
      result.errors.push_back("threats: duplicate threat name \"" +
                              definition.name + "\"");
      continue;
    }
    scenario::ThreatType threat;
    threat.name = definition.name;
    threat.attributes = scenarioAttributesOf(definition.attributes);
    threat.capabilities.canAttack = definition.capabilities.canAttack;
    threat.capabilities.canHide = definition.capabilities.canHide;
    threat.capabilities.canRetreat = definition.capabilities.canRetreat;
    threat.capabilities.canSearch = definition.capabilities.canSearch;
    threat.capabilities.canGuard = definition.capabilities.canGuard;
    threat.senses.vision = definition.senses.vision;
    threat.senses.visionRange =
        static_cast<double>(definition.senses.visionRange);
    threat.senses.hearing = definition.senses.hearing;
    threat.senses.hearingRange =
        static_cast<double>(definition.senses.hearingRange);
    for (std::size_t type = 0; type < kObjectiveTypeCount; ++type) {
      const char *name =
          scenarioPriorityScaleName(static_cast<ObjectiveType>(type));
      if (name[0] != '\0') {
        threat.priorityScales[name] = definition.priorityScale[type];
      }
    }
    threat.attack.damage = definition.attack.damage;
    threat.attack.accuracy = static_cast<double>(definition.attack.accuracy);
    result.document.threats.push_back(std::move(threat));
  }

  // instances[] — the placements, in placement order, in the format's
  // authored form (room names, positions, seeded state, objectives).
  std::map<std::string, bool> instanceNameSeen;
  for (const AgentPlacement &placement : placements_) {
    const std::string where = "instance \"" + placement.label + "\"";
    scenario::Instance instance;
    instance.name = placement.label;
    if (!instanceNameSeen.emplace(instance.name, true).second) {
      result.errors.push_back("instances: duplicate instance name \"" +
                              instance.name + "\"");
      // The name still rides (the format's reference surface reads it; the
      // error stands alongside — the loader reports every problem it sees).
    }
    if (placement.roomName.empty()) {
      // Writer-side, stricter than the loader: the loader's requireString
      // accepts an empty room (it checks the type only); the format's
      // semantics require one, so the export refuses.
      result.errors.push_back(where +
                              ": no room name (the format requires one)");
    }
    if (!placement.isThreat && placement.objectives.empty()) {
      // Belt-and-braces (house convention): the loader refuses a character
      // instance that holds no objective ("must hold at least one
      // objective"). placeAgent seeds a default "stay", so a hand-placed
      // agent always holds at least one, and a scenario placement always
      // carries the document's — the guard fires only if every objective is
      // removed. The exported-file-always-loads guarantee should rest on
      // this guard, not on another check happening to catch it. Threat
      // instances are exempt (SIM-105/106): the format carries their
      // objectives as optional — threats also self-generate.
      result.errors.push_back(
          where + ": no objectives (the format requires at least one)");
    }
    instance.room = placement.roomName;
    instance.x = static_cast<double>(placement.position.x);
    instance.y = static_cast<double>(placement.position.y);
    // The export always writes a state (full explicitness, D8): the
    // session's seed is always present, so every instance carries one —
    // hasState records that for the document's own readers.
    instance.hasState = true;
    if (placement.isThreat) {
      // A threat's state carries health and fatigue only (SIM-105/106):
      // threats have no fear, and the writer omits the key for threat
      // instances (the loader refuses it there).
      instance.state = scenario::State{
          /*fear=*/0,
          static_cast<int>(placement.seed.health),
          static_cast<int>(placement.seed.fatigue)};
    } else {
      instance.state = scenario::State{
          static_cast<int>(placement.seed.fear),
          static_cast<int>(placement.seed.health),
          static_cast<int>(placement.seed.fatigue)};
    }

    // The type reference: the authored definition's name (the format's
    // D7 split — the placement names the type it spawns from), kind-branched
    // (SIM-106). An Observer placement (no authored definition) cannot fill
    // a character instance: the format has no fallback character, and the
    // writer never invents one. A threat placement names its threat
    // definition the same way — and threats have no fallback at all (the
    // sentinel is refused at placement, so the no-definition branch below
    // is belt-and-braces for a threat placement too).
    if (placement.isThreat) {
      if (placement.definition == kNoCharacterDefinition) {
        result.errors.push_back(
            where +
            ": no authored definition (the format requires every threat "
            "instance a threat type)");
      } else if (placement.definition >= threatDefinitions_.size() ||
                 threatDefinitions_[placement.definition].deleted) {
        // Belt-and-braces: deletion refuses while in use, so a live
        // placement never carries a dead index — the flag is the honest
        // answer if a future API ever broke that.
        result.errors.push_back(where +
                                ": threat definition no longer exists");
      } else {
        instance.threat = threatDefinitions_[placement.definition].name;
      }
    } else if (placement.definition == kNoCharacterDefinition) {
      result.errors.push_back(
          where +
          ": no authored definition (the format requires every instance a "
          "character type)");
    } else if (placement.definition >= definitions_.size() ||
               definitions_[placement.definition].deleted) {
      // Belt-and-braces: deletion refuses while in use, so a live placement
      // never carries a dead index — the flag is the honest answer if a
      // future API ever broke that.
      result.errors.push_back(where +
                              ": character definition no longer exists");
    } else {
      instance.character = definitions_[placement.definition].name;
    }

    // The objectives ride in the format's authored form. The checks mirror
    // the loader's: labels unique within the instance, the target paired
    // with the type (the engine's ObjectiveTargetOf table), a follow never
    // targeting its own instance — and the follow-target reference the
    // loader does not check but the runner's world-build enforces (an
    // unknown follow target errors the build, so the writer never emits
    // one). addPlacementObjective validates the label and the pairing at
    // authoring (SIM-093), so the label and pairing checks are now
    // belt-and-braces nets; the follow-target check is the live one —
    // removeAgent can dangle it.
    std::map<std::string, bool> labelSeen;
    for (const scenario::Objective &objective : placement.objectives) {
      scenario::Objective exported = objective;
      if (!labelSeen.emplace(objective.label, true).second) {
        result.errors.push_back(where +
                                ": duplicate objective label \"" +
                                objective.label + "\"");
        continue;
      }
      const bool paired =
          (objective.type == scenario::ObjectiveKind::kMoveToLocation &&
           objective.target.kind == scenario::TargetKind::kRoom) ||
          (objective.type == scenario::ObjectiveKind::kFollow &&
           objective.target.kind == scenario::TargetKind::kInstance) ||
          (objective.type == scenario::ObjectiveKind::kStay &&
           objective.target.kind == scenario::TargetKind::kNone) ||
          (objective.type == scenario::ObjectiveKind::kInvestigate &&
           objective.target.kind == scenario::TargetKind::kPoint) ||
          (objective.type == scenario::ObjectiveKind::kHide &&
           objective.target.kind == scenario::TargetKind::kNone);
      if (!paired) {
        result.errors.push_back(where + ": objective \"" + objective.label +
                                "\": target does not pair with type");
        continue;
      }
      if (objective.type == scenario::ObjectiveKind::kFollow) {
        if (objective.target.instance == placement.label) {
          result.errors.push_back(where + ": objective \"" + objective.label +
                                  "\" follows its own instance");
          continue;
        }
        bool targetExists = false;
        for (const AgentPlacement &other : placements_) {
          if (other.label == objective.target.instance) {
            targetExists = true;
            break;
          }
        }
        if (!targetExists) {
          // Reachable through removeAgent: the followed placement is gone,
          // the following spec keeps its (now dangling) reference. The
          // runner's build errors on it ("unknown follow target"), so the
          // export refuses rather than emit a scenario the suite cannot
          // run. (The distinction from the room checks' keep-and-flag
          // posture: a follow target is checked against the placements
          // the export itself emits — an internal-consistency check the
          // writer can make from its own state; a room dangling against
          // the blueprint is an external fact the writer cannot cheaply
          // know, and the runner validates it.)
          result.errors.push_back(where + ": objective \"" +
                                  objective.label +
                                  "\": unknown follow target \"" +
                                  objective.target.instance + "\"");
          continue;
        }
      }
      instance.objectives.push_back(std::move(exported));
    }
    result.document.instances.push_back(std::move(instance));
  }

  // assertions[] — the held document's list, the loader's reference checks
  // mirrored against the session's placements (the instance names a
  // placement, the objective a label that placement holds). Dangling
  // references are reachable through removeAgent (the placements go, the
  // document does not — the held-document posture), and the loader refuses
  // them, so the export refuses too.
  for (std::size_t i = 0; i < source.assertions.size(); ++i) {
    const scenario::Assertion &assertion = source.assertions[i];
    const std::string where = "assertions[" + std::to_string(i) + "]";
    const AgentPlacement *placement = nullptr;
    for (const AgentPlacement &candidate : placements_) {
      if (candidate.label == assertion.instance) {
        placement = &candidate;
        break;
      }
    }
    if (placement == nullptr) {
      result.errors.push_back(where + ": instance \"" + assertion.instance +
                              "\" matches no placement");
      continue;
    }
    // The loader's noPlan-on-threat refusal, mirrored (SIM-106): the
    // verdict is observable through the decision diagnostics, and the
    // diagnostics store is character-keyed until SIM-066 — the writer never
    // emits a file the fail-closed loader would refuse.
    if (assertion.expect == scenario::Outcome::kNoPlan && placement->isThreat) {
      result.errors.push_back(
          where + ": noPlan expectations cannot be observed for threat "
                  "instance \"" + assertion.instance +
                  "\" — the decision diagnostics are character-keyed until "
                  "SIM-066");
      continue;
    }
    bool labelFound = false;
    for (const scenario::Objective &objective : placement->objectives) {
      if (objective.label == assertion.objective) {
        labelFound = true;
        break;
      }
    }
    if (!labelFound) {
      result.errors.push_back(where + ": instance \"" + assertion.instance +
                              "\" holds no objective labelled \"" +
                              assertion.objective + "\"");
      continue;
    }
    result.document.assertions.push_back(assertion);
  }

  // The expectation side: name/notes ride when present (the format's only
  // optional fields — an empty string would only be noise), seed and turn
  // limit always. The turn-limit range check is belt-and-braces (the
  // loader and setScenarioTurnLimit keep the held document in range).
  result.document.name = source.name;
  result.document.notes = source.notes;
  result.document.seed = source.seed;
  result.document.turnLimit = source.turnLimit;
  if (source.turnLimit < 1 || source.turnLimit > 1000000) {
    result.errors.push_back("run: turn limit " +
                            std::to_string(source.turnLimit) +
                            " is out of range (1..1000000)");
  }
  if (result.document.characters.empty()) {
    // Belt-and-braces: deletion refuses while in use, so a placed cast
    // always carries its definitions — the check guards a future API that
    // dropped that rule.
    result.errors.push_back("the format requires at least one character");
  }
  if (result.document.instances.empty()) {
    result.errors.push_back("the format requires at least one instance");
  }
  if (result.document.assertions.empty()) {
    result.errors.push_back("the format requires at least one assertion");
  }

  // The blueprint reference: the D6 inverse, computed here at the save
  // site's request (relative to the exported file's directory). An empty
  // answer is the path-resolution failure — the refusal above already
  // names the cause; the field rides empty rather than mangled.
  if (!blueprintPath.empty()) {
    const std::string reference =
        scenarioBlueprintReference(savePath, blueprintPath);
    if (reference.empty()) {
      result.errors.push_back("cannot resolve the blueprint path \"" +
                              blueprintPath + "\" against \"" + savePath +
                              "\"");
    }
    result.document.blueprintPath = reference;
  }
  return result;
}

Status SimSession::placeAgent(std::size_t bufferRoom, const Vec2 &position,
                              std::string label, std::size_t definition,
                              bool asThreat) {
  if (world_ == nullptr) {
    return Status::kFailure;
  }
  if (bufferRoom >= report_.roomIds.size() ||
      !report_.roomIds[bufferRoom].valid()) {
    return Status::kFailure;
  }
  // The definition guard, kind-branched (SIM-106): a character placement
  // accepts the sentinel (the shared Observer — whose validity it needs)
  // or an existing, live character-definition index; a threat placement
  // must name a threat definition (threats have no shared fallback — the
  // sentinel is refused there) and the Observer is irrelevant to it.
  if (asThreat) {
    if (definition == kNoCharacterDefinition ||
        definition >= threatDefinitions_.size() ||
        threatDefinitions_[definition].deleted) {
      return Status::kFailure;
    }
  } else {
    if (!observerDef_.valid()) {
      return Status::kFailure;
    }
    if (definition != kNoCharacterDefinition &&
        (definition >= definitions_.size() ||
         definitions_[definition].deleted)) {
      return Status::kFailure;
    }
  }
  // The definition is session state: an authored index must exist and not
  // be tombstoned. (Deletion refuses while in use, so a *live* placement
  // never carries a deleted index — this guards the placement call itself.
  // A definition added since the last apply is not in the current world
  // yet either: the id list predates it, so the lookup answers invalid and
  // the spawn rejects it, honestly — Apply & compile first.)
  AgentDefinitionId spawnDef;
  if (asThreat) {
    spawnDef = definition < threatDefinitionIds_.size()
                   ? threatDefinitionIds_[definition]
                   : invalidId<AgentDefinitionId>();
  } else {
    spawnDef = definition == kNoCharacterDefinition
                   ? observerDef_
                   : (definition < definitionIds_.size()
                          ? definitionIds_[definition]
                          : invalidId<AgentDefinitionId>());
  }
  CharacterId character;
  ThreatId threat;
  const Status s = asThreat
                       ? spawnThreat(*world_, spawnDef,
                                     report_.roomIds[bufferRoom], position,
                                     threat)
                       : spawnCharacter(*world_, spawnDef,
                                        report_.roomIds[bufferRoom], position,
                                        character);
  if (!ok(s)) {
    return s; // Validation failure: nothing appended.
  }
  // A manual placement: the room name is derived from the compiled
  // blueprint (SIM-096). Export refuses an instance without a room name
  // and the scenario loader matches instances to rooms by name, so a
  // placement must carry the name the blueprint issued for that room —
  // otherwise a from-scratch scenario could never export. Objectives are
  // not loaded from a document here (scenario loading fills those,
  // SIM-089); the placement instead starts with a default "stay"
  // objective, so a hand-placed agent is never objective-less (both kinds —
  // a hand-placed threat holds the idle objective like any other agent;
  // its self-generated wants join at the next generation run).
  const RoomDefinition *roomDef =
      report_.blueprint.room(report_.roomIds[bufferRoom]);
  placements_.push_back(AgentPlacement{
      std::move(label), bufferRoom,
      roomDef != nullptr ? roomDef->name() : std::string(), position,
      definition, AgentStateSeed{}, std::vector<scenario::Objective>{},
      std::vector<ObjectiveId>{}, character, asThreat, threat, true,
      std::string(), std::string(), false});
  // The default idle objective: a hand-placed agent starts holding a
  // "stay" objective, so it is never objective-less — the scenario
  // format's ≥1-objective rule, honored at the authoring layer. It joins
  // the spec like any authored objective and is re-issued at the next
  // compile; the id slot starts invalid (pass 1 resets it, pass 2 fills
  // it). kStay pairs with a kNone target, so no resolution is needed.
  placements_.back().objectives.push_back(scenario::Objective{
      /*label=*/"stay", /*type=*/scenario::ObjectiveKind::kStay,
      /*target=*/scenario::Target{}});
  placements_.back().objectiveIds.push_back(invalidId<ObjectiveId>());
  // Apply the seed at initial spawn too (SIM-075/106): a no-op today — the
  // default seed equals the fresh-spawn component values (calm/healthy),
  // so every delta is zero and nothing publishes — but it keeps the
  // invariant unconditional: after placeAgent returns, the live state
  // matches the spec's seed, exactly as reapplyPlacements guarantees after
  // every recompile. If the seed defaults ever diverge from
  // PsychologyState::calm()/PhysicalCondition::healthy(), this is what
  // keeps spec and live honest without a recompile. The placement carries
  // the kind (SIM-106): a threat's seed is health and fatigue only — the
  // psychology path is character-domain and skips it.
  applySeed(*world_, placements_.back());
  return Status::kOk;
}

Status SimSession::setPlacementLabel(std::size_t placementIndex,
                                     std::string label) {
  if (placementIndex >= placements_.size()) {
    return Status::kFailure;
  }
  // Pure spec edit: the label is a display name read back for rendering
  // (the agent list, the logs). No world contact, no recompile — the next
  // frame's list reads the new label. Empty is allowed (the list renders
  // it as "<agent>"), matching the diagnostic-label posture.
  placements_[placementIndex].label = std::move(label);
  return Status::kOk;
}

Status SimSession::setPlacementDefinition(std::size_t placementIndex,
                                          std::size_t definition) {
  if (placementIndex >= placements_.size()) {
    return Status::kFailure;
  }
  // The same guard placeAgent applies to its definition argument, and
  // kind-branched like it (SIM-106): the index reads the placement's own
  // kind's pool. kNoCharacterDefinition (the shared Observer) is a
  // character-placement answer only — a threat placement must name a
  // threat definition (threats have no shared fallback).
  const AgentPlacement &placement = placements_[placementIndex];
  if (placement.isThreat) {
    if (definition == kNoCharacterDefinition ||
        definition >= threatDefinitions_.size() ||
        threatDefinitions_[definition].deleted) {
      return Status::kFailure;
    }
  } else if (definition != kNoCharacterDefinition &&
             (definition >= definitions_.size() ||
              definitions_[definition].deleted)) {
    return Status::kFailure;
  }
  // Pure spec edit: the live agent keeps its spawn-time definition until
  // the next apply re-spawns from the new one (the compile-bound
  // discipline — the catalog is immutable per world). The use-count that
  // guards definition deletion counts specs, so it follows automatically.
  placements_[placementIndex].definition = definition;
  return Status::kOk;
}

Status SimSession::seedState(std::size_t placementIndex,
                             const AgentStateSeed &seed) {
  if (placementIndex >= placements_.size()) {
    return Status::kFailure;
  }
  const AgentPlacement &placement = placements_[placementIndex];
  // The seed applies to a live agent: an unspawned placement (a broken
  // room or position — kept and flagged) refuses without world contact,
  // spec untouched (the fail-safe convention: rejection leaves the
  // instance exactly as it was). Fix the room, recompile, then seed.
  // The liveness check is the registry's, not the token sentinel's: an
  // external destroy (the session's own removal path drops the spec in the
  // same call) can leave a spawned flag with a dead entity, and the write
  // paths reject dead entities — refusing here keeps "stored and applied"
  // from ever becoming "stored, apply silently failed". Kind-branched
  // (SIM-106): each kind's own live token.
  const EntityId liveToken =
      placement.isThreat ? static_cast<EntityId>(placement.threat)
                         : static_cast<EntityId>(placement.character);
  if (!placement.spawned || !liveToken.valid() || world_ == nullptr ||
      !world_->entities().valid(liveToken)) {
    return Status::kFailure;
  }
  // Validate-once, the definition-side posture: one out-of-range value
  // rejects the whole seed, never clamped, nothing changes.
  if (seed.fear < kMinPsychologyValue || seed.fear > kMaxPsychologyValue ||
      seed.health < kMinConditionValue || seed.health > kMaxConditionValue ||
      seed.fatigue < kMinConditionValue || seed.fatigue > kMaxConditionValue) {
    return Status::kFailure;
  }
  // Per-kind (SIM-106): a threat placement carries health and fatigue only
  // — threats have no PsychologyState, so a non-zero fear would apply to a
  // component that does not exist. The honest answer is the rejection (the
  // fail-safe convention: nothing stored, nothing changed); the authoring
  // surface presents threats the health/fatigue pair alone.
  if (placements_[placementIndex].isThreat && seed.fear != 0) {
    return Status::kFailure;
  }
  placements_[placementIndex].seed = seed;
  applySeed(*world_, placements_[placementIndex]);
  return Status::kOk;
}

Status SimSession::addPlacementObjective(const EditBuffer &buffer,
                                         std::size_t placementIndex,
                                         scenario::Objective objective) {
  if (placementIndex >= placements_.size()) {
    return Status::kFailure; // Fail-safe: nothing touched.
  }
  AgentPlacement &placement = placements_[placementIndex];

  // Validation mirrors the loader (SIM-093's contract): the label
  // non-empty and unique within the instance, the type from the closed
  // five-kind vocabulary (the enum's declared range — a cast garbage
  // value cannot ride), and the target paired with the type exactly
  // (targetPairsWithType — the engine's ObjectiveTargetOf table). The
  // UI cannot emit a mismatch; the check is defence in depth, and a
  // rejection leaves the spec exactly as it was.
  if (objective.label.empty()) {
    return Status::kFailure;
  }
  for (const scenario::Objective &existing : placement.objectives) {
    if (existing.label == objective.label) {
      return Status::kFailure;
    }
  }
  if (objective.type < scenario::ObjectiveKind::kMoveToLocation ||
      objective.type > scenario::ObjectiveKind::kHide) {
    return Status::kFailure;
  }
  const bool paired =
      (objective.type == scenario::ObjectiveKind::kMoveToLocation &&
       objective.target.kind == scenario::TargetKind::kRoom) ||
      (objective.type == scenario::ObjectiveKind::kFollow &&
       objective.target.kind == scenario::TargetKind::kInstance) ||
      (objective.type == scenario::ObjectiveKind::kStay &&
       objective.target.kind == scenario::TargetKind::kNone) ||
      (objective.type == scenario::ObjectiveKind::kInvestigate &&
       objective.target.kind == scenario::TargetKind::kPoint) ||
      (objective.type == scenario::ObjectiveKind::kHide &&
       objective.target.kind == scenario::TargetKind::kNone);
  if (!paired) {
    return Status::kFailure;
  }

  // The spec is the source of truth: the objective joins it first —
  // export writes instances[] from it, and every compile re-issues it.
  placement.objectives.push_back(std::move(objective));

  // The world mirror (SIM-093): a spawned placement's new objective
  // inserts into the manager now, through the session's own issuance
  // path — the same target resolution as pass 2, so the live set and
  // the spec agree immediately. An unspawned placement is spec-only:
  // the objective lands at the next compile, like the definition edits.
  if (placement.spawned && placement.character.valid() && world_ != nullptr) {
    // objectiveIds stays index-parallel (pass 1's discipline, applied at
    // the edit): the new slot starts invalid and fills on success.
    placement.objectiveIds.resize(placement.objectives.size(),
                                  invalidId<ObjectiveId>());
    const std::size_t slot = placement.objectives.size() - 1;
    const scenario::Objective &authored = placement.objectives[slot];

    // The room-name map and the label map, built exactly as pass 2
    // builds them (first wins; the house resolution rule — the buffer
    // permits duplicate names, the editor resolves the first). The label
    // map carries the agent-domain token (SIM-106): follow targets resolve
    // across kinds.
    std::map<std::string, std::size_t> roomIndexByName;
    for (std::size_t i = 0; i < buffer.rooms().size(); ++i) {
      roomIndexByName.emplace(buffer.rooms()[i].name, i);
    }
    std::map<std::string, AgentId> agentByLabel;
    for (std::size_t p = 0; p < placements_.size(); ++p) {
      const AgentId agent = placementAgent(placements_, p);
      if (agent.valid()) {
        agentByLabel.emplace(placements_[p].label, agent);
      }
    }

    ObjectiveTarget target;
    bool resolved = true;
    switch (authored.target.kind) {
    case scenario::TargetKind::kRoom: {
      // The runner's roomByName held only rooms the world actually
      // handed ids for; a skipped room reads as unknown here too.
      const auto roomIt = roomIndexByName.find(authored.target.room);
      const bool roomKnown =
          roomIt != roomIndexByName.end() &&
          roomIt->second < report_.roomIds.size() &&
          report_.roomIds[roomIt->second].valid();
      if (!roomKnown) {
        flagObjectiveError(
            placement, "objective \"" + authored.label +
                           "\": unknown target room \"" +
                           authored.target.room + "\"");
        resolved = false;
      } else {
        target = RoomTarget{report_.roomIds[roomIt->second]};
      }
      break;
    }
    case scenario::TargetKind::kPoint:
      target = PointTarget{
          Vec2(static_cast<float>(authored.target.x),
               static_cast<float>(authored.target.y))};
      break;
    case scenario::TargetKind::kInstance: {
      const auto targetIt = agentByLabel.find(authored.target.instance);
      if (targetIt == agentByLabel.end()) {
        flagObjectiveError(
            placement,
            "objective \"" + authored.label + "\": unknown follow target \"" +
                authored.target.instance + "\"");
        resolved = false;
      } else {
        target = EntityTarget{targetIt->second};
      }
      break;
    }
    case scenario::TargetKind::kNone:
      // stay and hide both author as "no target" (the format's kNone),
      // but the engine keeps one payload type per objective type —
      // the split rides the objective's own kind (SIM-108), exactly
      // as the runner's and the live-issuance paths do.
      target = authored.type == scenario::ObjectiveKind::kHide
                   ? ObjectiveTarget{HideTarget{}}
                   : ObjectiveTarget{StayTarget{}};
      break;
    }

    if (resolved) {
      ObjectiveDefinition definition;
      definition.type = scenarioEngineType(authored.type);
      ObjectiveId issued;
      // The session's own issuance path — the player source, the runner's
      // priority (the manager's capacity rule reads it: a full set
      // refuses rather than evicting).
      const ObjectiveInsertResult inserted = issueObjective(
          placementIndex, definition, target, kPlayerOrderPriority, issued);
      if (inserted != ObjectiveInsertResult::kInserted) {
        // Keep-and-flag: the spec holds the objective, the flag names
        // why it is not live. First failure wins (flagObjectiveError's
        // rule); the remaining objectives still attempt at the next
        // compile.
        flagObjectiveError(placement,
                           "objective \"" + authored.label +
                               "\": insertion failed");
      } else {
        placement.objectiveIds[slot] = issued;
      }
    }
  }
  return Status::kOk;
}

Status SimSession::removePlacementObjective(std::size_t placementIndex,
                                            std::size_t objectiveIndex) {
  if (placementIndex >= placements_.size()) {
    return Status::kFailure; // Fail-safe: nothing touched.
  }
  AgentPlacement &placement = placements_[placementIndex];
  if (objectiveIndex >= placement.objectives.size()) {
    return Status::kFailure;
  }
  const scenario::Objective removed = placement.objectives[objectiveIndex];

  // The world mirror: abandon the issued holding (kExplicit — the
  // holder, the session, ended it deliberately; the manager erases the
  // holding). Best-effort: an id the manager no longer holds (a refused
  // issuance's invalid token, a dead owner) has nothing to remove — the
  // spec drop is authoritative, and the next compile re-issues from the
  // spec either way.
  if (placement.spawned && placement.character.valid() && world_ != nullptr &&
      objectiveIndex < placement.objectiveIds.size() &&
      placement.objectiveIds[objectiveIndex].valid()) {
    world_->objectives().abandonObjective(
        *world_, placement.objectiveIds[objectiveIndex],
        ObjectiveAbandonReason::kExplicit);
  }

  placement.objectives.erase(placement.objectives.begin() +
                             static_cast<std::ptrdiff_t>(objectiveIndex));
  if (objectiveIndex < placement.objectiveIds.size()) {
    placement.objectiveIds.erase(placement.objectiveIds.begin() +
                                 static_cast<std::ptrdiff_t>(objectiveIndex));
  }

  // The flag is a compile record: clear it when it named the removed
  // objective (every flag site's message starts "objective \"<label>\":"),
  // or when nothing is held anymore (the struct's documented invariant).
  const std::string named = "objective \"" + removed.label + "\":";
  if (!placement.objectiveError.empty() &&
      placement.objectiveError.compare(0, named.size(), named) == 0) {
    placement.objectiveError.clear();
  }
  if (placement.objectives.empty()) {
    placement.objectiveError.clear();
  }
  return Status::kOk;
}

void SimSession::applySeed(WorldState &world, const AgentPlacement &placement) {
  // The scenario runner's seeding pattern (scenario_runner.cpp): (target −
  // current) deltas through the controlled write paths — clamped,
  // announced, never a direct component write. A zero delta writes nothing
  // (and publishes nothing): a seed equal to the live value is an honest
  // no-op. The placement carries the kind (SIM-106) because the two write
  // paths are domain-split at the core: applyConditionDelta is agent-domain
  // (both kinds carry a PhysicalCondition — the threat's whole state),
  // applyPsychologyDelta is character-domain (only characters own a
  // PsychologyState; a threat placement's seed never carries fear — the
  // loader refuses the key and seedState rejects a non-zero one).
  if (!placement.isThreat) {
    if (const PsychologyState *psychology =
            findPsychologyState(world, placement.character)) {
      const PsychologyValue delta =
          placement.seed.fear - psychology->get(PsychologyDimension::kFear);
      if (delta != 0) {
        applyPsychologyDelta(world, placement.character,
                             PsychologyDimension::kFear, delta);
      }
    }
  }
  // The condition owner is the agent domain (applyConditionDelta's
  // signature; both kinds' tokens upcast to AgentId, and AgentId upcasts
  // to EntityId for the query).
  const AgentId conditionOwner = placement.isThreat
                                     ? static_cast<AgentId>(placement.threat)
                                     : static_cast<AgentId>(placement.character);
  if (const PhysicalCondition *condition =
          findPhysicalCondition(world, conditionOwner)) {
    const ConditionValue healthDelta =
        placement.seed.health - condition->get(PhysicalDimension::kHealth);
    const ConditionValue fatigueDelta =
        placement.seed.fatigue - condition->get(PhysicalDimension::kFatigue);
    if (healthDelta != 0) {
      applyConditionDelta(world, conditionOwner, PhysicalDimension::kHealth,
                          healthDelta);
    }
    if (fatigueDelta != 0) {
      applyConditionDelta(world, conditionOwner, PhysicalDimension::kFatigue,
                          fatigueDelta);
    }
  }
}

void SimSession::applyRelationship(WorldState &world, EntityId from,
                                   EntityId to,
                                   RelationshipDimension dimension,
                                   RelationshipValue value) {
  // The module's single write path (relationship.hpp): (target − current)
  // deltas through applyRelationshipDelta — clamped, announced, never a
  // direct map write. On a fresh world the pair is absent, so the delta is
  // the authored value itself ("a delta from neutral", the ticket's
  // wording); on a live pair the delta lands exactly on the authored value.
  // A zero delta writes nothing (and publishes nothing): absence stays
  // neutral rather than materialising a stored zero (the lazy-entry rule).
  const Relationship *current = findRelationship(world, from, to);
  const RelationshipValue currentValue =
      current != nullptr ? current->get(dimension) : kMinRelationshipValue;
  const RelationshipValue delta = value - currentValue;
  if (delta != 0) {
    applyRelationshipDelta(world, from, to, dimension, delta);
  }
}

Status SimSession::removeAgent(std::size_t placementIndex) {
  if (placementIndex >= placements_.size()) {
    return Status::kFailure;
  }
  AgentPlacement &placement = placements_[placementIndex];
  if (placement.spawned && world_ != nullptr) {
    // The kind's live token (SIM-106); both upcast to EntityId — destroy
    // removes every component on the entity (including Senses) and fires
    // EntityDestroyed.
    if (placement.isThreat) {
      if (placement.threat.valid()) {
        world_->entities().destroy(placement.threat);
      }
    } else if (placement.character.valid()) {
      world_->entities().destroy(placement.character);
    }
  }
  placements_.erase(placements_.begin() +
                    static_cast<std::ptrdiff_t>(placementIndex));
  // The relationship specs re-index like the placements (SIM-076): pairs
  // touching the removed placement drop — the keep-and-flag rule's "drop"
  // arm, mirrored library-side — and later indices decrement. The survivor's
  // live map is cleaned by the relationship cleanup subscriber
  // (installRelationships) at the next resolve; until then the stale entry
  // is inert: findRelationship's target-liveness re-check answers null for
  // it, and a reused slot mints a different versioned token, so it can never
  // alias the new occupant.
  std::vector<RelationshipSpec> kept;
  kept.reserve(relationships_.size());
  for (RelationshipSpec &spec : relationships_) {
    if (spec.fromPlacement == placementIndex ||
        spec.toPlacement == placementIndex) {
      continue;
    }
    if (spec.fromPlacement > placementIndex) {
      --spec.fromPlacement;
    }
    if (spec.toPlacement > placementIndex) {
      --spec.toPlacement;
    }
    kept.push_back(spec);
  }
  relationships_ = std::move(kept);
  return Status::kOk;
}

void SimSession::onRoomRemoved(std::size_t removedRoomIndex) {
  // Mirror EditBuffer::removeRoom's door rule: drop the removed room's
  // placements, decrement later rooms'. Specs only — the world's entities are
  // rebuilt on the next apply (the buffer is dirty by then, so stepping
  // perception is gated off until a recompile).
  // Old placement index -> new index; dropped placements keep the not-found
  // marker. The relationship specs (SIM-076) re-index through it exactly
  // like the placements themselves.
  constexpr std::size_t kDropped = static_cast<std::size_t>(-1);
  std::vector<AgentPlacement> kept;
  kept.reserve(placements_.size());
  std::vector<std::size_t> oldToNew(placements_.size(), kDropped);
  for (std::size_t i = 0; i < placements_.size(); ++i) {
    AgentPlacement &placement = placements_[i];
    // Scenario placements (SIM-089) re-resolve their room by name at every
    // apply — the index-based drop/decrement rule is the manual
    // placement's discipline. A scenario placement whose room was removed
    // flags ("unknown room") at the next apply instead of dropping: no
    // piece of the scenario's cast vanishes silently.
    if (placement.fromScenario) {
      oldToNew[i] = kept.size();
      kept.push_back(std::move(placement));
      continue;
    }
    if (placement.bufferRoom == removedRoomIndex) {
      continue; // Dropped with its room.
    }
    if (placement.bufferRoom > removedRoomIndex) {
      placement.bufferRoom -= 1;
    }
    oldToNew[i] = kept.size();
    kept.push_back(std::move(placement));
  }
  placements_ = std::move(kept);

  // The relationship specs re-index like the placements (SIM-076): pairs
  // touching a dropped placement drop; later indices remap.
  std::vector<RelationshipSpec> keptRelationships;
  keptRelationships.reserve(relationships_.size());
  for (RelationshipSpec &spec : relationships_) {
    if (spec.fromPlacement >= oldToNew.size() ||
        spec.toPlacement >= oldToNew.size() ||
        oldToNew[spec.fromPlacement] == kDropped ||
        oldToNew[spec.toPlacement] == kDropped) {
      continue; // Dropped with its endpoint (the size check is
                // belt-and-braces: specs are re-indexed on every removal).
    }
    spec.fromPlacement = oldToNew[spec.fromPlacement];
    spec.toPlacement = oldToNew[spec.toPlacement];
    keptRelationships.push_back(spec);
  }
  relationships_ = std::move(keptRelationships);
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
    // The kind guard (SIM-106): a threat placement's index reads the
    // threat pool, never this one (the pools are index-parallel but
    // distinct — counting both would let a threat placement block a
    // character definition's deletion).
    if (!placement.isThreat && placement.definition == index) {
      ++count;
    }
  }
  return count;
}

// --- Authored threat definitions (SIM-106) ------------------------------------

std::optional<std::size_t>
SimSession::addThreatDefinition(
    std::string name,
    const std::array<AttributeValue, kAttributeCount> &attributes,
    const ThreatCapabilities &capabilities, const ThreatSenses &senses,
    const std::array<float, kObjectiveTypeCount> &priorityScale,
    const ThreatAttackProperties &attack) {
  if (name.empty()) {
    return std::nullopt;
  }
  // Validate-once (the character trio's posture, extended to the threat's
  // fields): one invalid value rejects the whole definition — never
  // clamped, never half-stored. The attribute set through tryCreate
  // (0..100); the sense ranges finite and non-negative (the loader's
  // bounds — a threat that authors a negative range authors garbage); the
  // priority scales finite (the kAvoidArea slot is checked like the rest —
  // the authoring surface never edits it, and a hand-built spec keeping it
  // non-finite would poison the generation priority); the attack damage
  // inside the condition channel's bounds and the accuracy finite and
  // non-negative (the format's reading of the pair).
  const std::optional<AttributeSet> set = AttributeSet::tryCreate(attributes);
  if (!set.has_value()) {
    return std::nullopt;
  }
  if (!std::isfinite(senses.visionRange) || senses.visionRange < 0.0f ||
      !std::isfinite(senses.hearingRange) || senses.hearingRange < 0.0f) {
    return std::nullopt;
  }
  for (const float scale : priorityScale) {
    if (!std::isfinite(scale)) {
      return std::nullopt;
    }
  }
  if (attack.damage < kMinConditionValue ||
      attack.damage > kMaxConditionValue || !std::isfinite(attack.accuracy) ||
      attack.accuracy < 0.0f) {
    return std::nullopt;
  }
  ThreatDefinitionSpec spec;
  spec.name = std::move(name);
  spec.attributes = *set;
  spec.capabilities = capabilities;
  spec.senses = senses;
  spec.priorityScale = priorityScale;
  spec.attack = attack;
  threatDefinitions_.push_back(std::move(spec));
  return threatDefinitions_.size() - 1;
}

bool SimSession::updateThreatDefinition(
    std::size_t index, std::string name,
    const std::array<AttributeValue, kAttributeCount> &attributes,
    const ThreatCapabilities &capabilities, const ThreatSenses &senses,
    const std::array<float, kObjectiveTypeCount> &priorityScale,
    const ThreatAttackProperties &attack) {
  if (index >= threatDefinitions_.size() || threatDefinitions_[index].deleted ||
      name.empty()) {
    return false;
  }
  const std::optional<AttributeSet> set = AttributeSet::tryCreate(attributes);
  if (!set.has_value()) {
    return false;
  }
  if (!std::isfinite(senses.visionRange) || senses.visionRange < 0.0f ||
      !std::isfinite(senses.hearingRange) || senses.hearingRange < 0.0f) {
    return false; // Rejected: the old definition stays untouched.
  }
  for (const float scale : priorityScale) {
    if (!std::isfinite(scale)) {
      return false;
    }
  }
  if (attack.damage < kMinConditionValue ||
      attack.damage > kMaxConditionValue || !std::isfinite(attack.accuracy) ||
      attack.accuracy < 0.0f) {
    return false;
  }
  threatDefinitions_[index].name = std::move(name);
  threatDefinitions_[index].attributes = *set;
  threatDefinitions_[index].capabilities = capabilities;
  threatDefinitions_[index].senses = senses;
  threatDefinitions_[index].priorityScale = priorityScale;
  threatDefinitions_[index].attack = attack;
  return true;
}

Status SimSession::removeThreatDefinition(std::size_t index) {
  if (index >= threatDefinitions_.size() || threatDefinitions_[index].deleted) {
    return Status::kFailure;
  }
  if (threatDefinitionUseCount(index) != 0) {
    // In use: remove or re-place its threats first (the character-side
    // guard's threat analogue — refusing keeps the placement invariant
    // clean: no spec ever references a deleted definition).
    return Status::kFailure;
  }
  // Tombstone, not erasure: the slot stays (placements' indices never
  // shift), no world definition is issued (apply skips it), and placeAgent
  // rejects the index.
  threatDefinitions_[index].deleted = true;
  return Status::kOk;
}

std::size_t SimSession::threatDefinitionUseCount(std::size_t index)
    const noexcept {
  std::size_t count = 0;
  for (const AgentPlacement &placement : placements_) {
    // The kind guard: a character placement's index reads the character
    // pool, never this one (the pools are index-parallel but distinct).
    if (placement.isThreat && placement.definition == index) {
      ++count;
    }
  }
  return count;
}

// --- Authored relationships (SIM-076) ----------------------------------------

Status SimSession::setRelationship(std::size_t fromPlacement,
                                   std::size_t toPlacement,
                                   RelationshipDimension dimension,
                                   RelationshipValue value) {
  if (world_ == nullptr || fromPlacement >= placements_.size() ||
      toPlacement >= placements_.size()) {
    return Status::kFailure;
  }
  // Both endpoints must be placed and live — the strict contract SIM-075
  // established, extended to pairs: an unspawned endpoint refuses without
  // world contact, spec untouched (the fail-safe convention: rejection
  // leaves the instance exactly as it was). Fix the room, recompile, then
  // author. The liveness check is the registry's, not the token sentinel's:
  // an external destroy (the session's own removal path drops the spec in
  // the same call) can leave a spawned flag with a dead entity, and
  // applyRelationshipDelta rejects dead entities — refusing here keeps
  // "stored and applied" from ever becoming "stored, apply silently
  // failed". With every check below passing, the post-upsert apply's own
  // validation battery (non-self, the character-kind and component guards)
  // cannot fail: a live spawned character carries them all.
  const AgentPlacement &from = placements_[fromPlacement];
  const AgentPlacement &to = placements_[toPlacement];
  // The holder must be a character (SIM-106: only characters own a
  // RelationshipMap — the core's holder guard rejects a threat holder;
  // refusing here keeps the spec list free of entries that could never
  // apply). The target may be a character or a threat (SIM-103 widened
  // the core's target guard to the agent domain). Each endpoint resolves
  // to its kind's live token.
  const EntityId toToken =
      to.isThreat ? static_cast<EntityId>(to.threat)
                  : static_cast<EntityId>(to.character);
  if (!from.spawned || !from.character.valid() || !to.spawned ||
      !toToken.valid() || !world_->entities().valid(from.character) ||
      !world_->entities().valid(toToken)) {
    return Status::kFailure;
  }
  // A self-relationship is rejected here and by applyRelationshipDelta
  // alike (the module's own validation battery): refuse before storing, so
  // the spec list never holds an entry that could never apply.
  if (fromPlacement == toPlacement) {
    return Status::kFailure;
  }
  // The sentinel dimension (kCount) is never a real dimension — the same
  // runtime-trust check as the psychology/condition write paths.
  if (static_cast<std::size_t>(dimension) >= kRelationshipDimensionCount) {
    return Status::kFailure;
  }
  // Validate-once, the definition-side posture: one out-of-range value
  // rejects the whole write, never clamped, nothing changes.
  if (value < kMinRelationshipValue || value > kMaxRelationshipValue) {
    return Status::kFailure;
  }
  // Upsert: one spec per (from, to, dimension) triple — the list never
  // holds two specs for the same triple, and re-applies stay deterministic.
  bool found = false;
  for (RelationshipSpec &spec : relationships_) {
    if (spec.fromPlacement == fromPlacement &&
        spec.toPlacement == toPlacement && spec.dimension == dimension) {
      spec.value = value;
      found = true;
      break;
    }
  }
  if (!found) {
    relationships_.push_back(
        RelationshipSpec{fromPlacement, toPlacement, dimension, value});
  }
  applyRelationship(*world_, from.character, toToken, dimension, value);
  return Status::kOk;
}

std::optional<RelationshipValue> SimSession::relationshipValue(
    std::size_t fromPlacement, std::size_t toPlacement,
    RelationshipDimension dimension) const {
  if (world_ == nullptr) {
    return std::nullopt;
  }
  // The sentinel dimension is never a real dimension: the core's get()
  // treats it as a programming error (its documented precondition), and
  // this public surface fails safe instead — the honest nullopt, so every
  // fail-safe step in the contract answers nullopt literally.
  if (static_cast<std::size_t>(dimension) >= kRelationshipDimensionCount) {
    return std::nullopt;
  }
  // The shared resolution: out-of-range or unspawned endpoints answer the
  // invalid token, and findRelationship answers it honestly (fail-safe).
  // The holder is the character-domain answer (a threat placement holds
  // nothing — invalid token, honest nullopt); the target is kind-aware
  // (SIM-106: a threat target reads through the same query — SIM-103
  // widened the core's target guard).
  const CharacterId from = placementCharacter(placements_, fromPlacement);
  const AgentId to = placementAgent(placements_, toPlacement);
  if (!from.valid() || !to.valid()) {
    return std::nullopt;
  }
  const Relationship *relationship = findRelationship(*world_, from, to);
  if (relationship == nullptr) {
    // Absence is neutral (the lazy-entry rule): the read-back answers
    // nullopt rather than dressing the neutral up as a stored value (the
    // findRelationship posture — callers that want the neutral construct
    // Relationship::neutral()).
    return std::nullopt;
  }
  return relationship->get(dimension);
}

// --- M3 state reads (SIM-077) -----------------------------------------------

std::optional<AgentPsychologyReadout> SimSession::agentPsychology(
    std::size_t placementIndex) const {
  if (world_ == nullptr || placementIndex >= placements_.size()) {
    return std::nullopt;
  }
  // Threats (SIM-106): threats carry no PsychologyState — fear is not
  // applicable to the kind, and the honest answer is nullopt, never a
  // dressed-up zero.
  if (placements_[placementIndex].isThreat) {
    return std::nullopt;
  }
  const CharacterId character =
      liveCharacter(placements_, placementIndex, *world_);
  if (!character.valid()) {
    return std::nullopt;
  }
  const PsychologyState *state = findPsychologyState(*world_, character);
  if (state == nullptr) {
    // Unreachable for a spawned character (the component is attached at
    // spawn) — the honest fail-safe, never a dressed-up zero.
    return std::nullopt;
  }
  AgentPsychologyReadout readout;
  readout.fear = state->get(PsychologyDimension::kFear);
  readout.fearFraction = fearFraction(*world_, character);
  return readout;
}

std::optional<AgentConditionReadout> SimSession::agentCondition(
    std::size_t placementIndex) const {
  if (world_ == nullptr) {
    return std::nullopt;
  }
  // Kind-agnostic (SIM-106): both agent kinds carry a PhysicalCondition,
  // so the agent-domain resolution reads a threat's condition exactly as
  // a character's — health and fatigue are the threat's whole state.
  const AgentId agent = liveAgent(placements_, placementIndex, *world_);
  if (!agent.valid()) {
    return std::nullopt;
  }
  const PhysicalCondition *condition = findPhysicalCondition(*world_, agent);
  if (condition == nullptr) {
    return std::nullopt; // Unreachable for a spawned agent; see above.
  }
  AgentConditionReadout readout;
  readout.health = condition->get(PhysicalDimension::kHealth);
  readout.fatigue = condition->get(PhysicalDimension::kFatigue);
  return readout;
}

std::vector<AgentRelationshipReadout> SimSession::agentRelationships(
    std::size_t placementIndex) const {
  std::vector<AgentRelationshipReadout> result;
  if (world_ == nullptr || placementIndex >= placements_.size()) {
    return result;
  }
  // The holder must be a character (SIM-106: only characters own a
  // RelationshipMap) — a threat placement answers the empty vector, the
  // honest "not applicable", never a dressed-up neutral fill.
  if (placements_[placementIndex].isThreat) {
    return result;
  }
  const CharacterId holder =
      liveCharacter(placements_, placementIndex, *world_);
  if (!holder.valid()) {
    return result;
  }
  // The holder's live map: null only where the component is missing
  // (unreachable for a spawned character) — an honest empty then, rather
  // than a full neutral vector dressed up as data.
  if (findRelationshipMap(*world_, holder) == nullptr) {
    return result;
  }
  // One entry per **other spawned placement**, in placement-index order
  // (the editor's canonical agent order — deterministic; the map itself is
  // token-ordered, so a materialised pair's values are the world's own
  // answer either way). Targets are kind-aware (SIM-106): a threat target
  // reads through the same query (SIM-103 widened the core's target guard).
  for (std::size_t other = 0; other < placements_.size(); ++other) {
    if (other == placementIndex) {
      continue;
    }
    const AgentId target = liveAgent(placements_, other, *world_);
    if (!target.valid()) {
      continue; // Unspawned or dead: not an agent of the current world.
    }
    AgentRelationshipReadout entry;
    entry.targetPlacement = other;
    entry.target = target;
    // findRelationship answers null for an absent pair — absence *is*
    // neutral (the lazy-entry rule), so the neutral fill is the honest
    // answer for the pair, not a placeholder. The target-liveness re-check
    // keeps it honest even where the cleanup subscriber never ran.
    if (const Relationship *relationship =
            findRelationship(*world_, holder, target)) {
      for (std::size_t dimension = 0; dimension < kRelationshipDimensionCount;
           ++dimension) {
        entry.values[dimension] =
            relationship->get(kAllRelationshipDimensions[dimension]);
      }
    } else {
      entry.values.fill(kMinRelationshipValue);
    }
    result.push_back(entry);
  }
  return result;
}

std::optional<AgentAuthoredReadout> SimSession::agentAuthoredProperties(
    std::size_t placementIndex) const {
  if (world_ == nullptr || placementIndex >= placements_.size()) {
    return std::nullopt;
  }
  // Threats (SIM-106): the readout's personality half does not exist for
  // the kind, and dressing it up as data would misrepresent it — a threat's
  // authored properties read through the definition spec
  // (threatDefinitions()[placement.definition]), session state, no world
  // required. The honest answer here is nullopt.
  if (placements_[placementIndex].isThreat) {
    return std::nullopt;
  }
  const CharacterId character =
      liveCharacter(placements_, placementIndex, *world_);
  if (!character.valid()) {
    return std::nullopt;
  }
  // The public definition chain (SIM-077's ticket wording): the agent's
  // CharacterState::definition reference through the current world's
  // catalog — one resolution for both property sets (the definition is
  // immutable per world). An Observer agent resolves to the Observer
  // definition's neutral properties; an authored definition answers its
  // own content.
  const CharacterState *state = findCharacter(*world_, character);
  if (state == nullptr) {
    return std::nullopt;
  }
  const CharacterDefinition *definition =
      world_->catalog().get<CharacterDefinition>(state->definition);
  if (definition == nullptr) {
    return std::nullopt; // Unreachable for a spawned character (spawn
                         // validates the definition exists); see above.
  }
  AgentAuthoredReadout readout;
  for (std::size_t index = 0; index < kAttributeCount; ++index) {
    readout.attributes[index] =
        definition->properties.attributes.get(kAllAttributes[index]);
  }
  for (std::size_t index = 0; index < kPersonalityTraitCount; ++index) {
    readout.personality[index] = definition->properties.personality.get(
        kAllPersonalityTraits[index]);
  }
  return readout;
}

std::optional<float> SimSession::agentEffectivePerceptionRange(
    std::size_t placementIndex) const {
  if (world_ == nullptr || placementIndex >= placements_.size()) {
    return std::nullopt;
  }
  // Threats (SIM-106): the formula is the character detection gate's own
  // calculation; a threat's perception is its authored sensory
  // configuration (ThreatSenses: vision/hearing flags and ranges), not an
  // awareness-scaled circle. The rendering surface reads a threat's sight
  // from its definition's senses — the honest answer here is nullopt.
  if (placements_[placementIndex].isThreat) {
    return std::nullopt;
  }
  const CharacterId character =
      liveCharacter(placements_, placementIndex, *world_);
  if (!character.valid()) {
    return std::nullopt;
  }
  // SIM-080: one range answer, one site — the detection gate's own
  // calculation. The observer's awareness resolves through the central
  // resolver exactly as detectSameRoom resolves it (the definition chain
  // the agent spawned from; fail-closed to neutral where it cannot
  // resolve — the Observer definition's own content). Stealth is held at
  // the neutral fraction, where the target term is × 1.0 exactly: the
  // per-pair stealth dependence cannot collapse into one circle honestly,
  // and the neutral-target baseline is the honest single-circle answer.
  // No component lookup — awareness lives in the definition, so there is
  // no spawn-time component that can be missing (the resolver's
  // fail-closed neutral is the fail-safe).
  const float awareness =
      attributeFractionsOf(*world_, character)
          [static_cast<std::size_t>(AttributeKind::kAwareness)];
  return effectivePerceptionRange(awareness, 0.5f);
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
  const Status status = turnCursor_.runNext(*world_);
  // The completed turn's verdict evidence (SIM-090): the substep that
  // closed the walk (phase 5's resolve) delivered this turn's events —
  // harvest them before the next turn's start clears the log. Gated on the
  // step's own success: a failed step is never sampled (the runner's loop
  // body — observe follows a successful step only), and the guard skips
  // every substep that leaves the walk active.
  if (status == Status::kOk) {
    harvestCompletedTurn();
  }
  return status;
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
      // A phase-2 failure spends the walk. No harvest: the failed turn is
      // never sampled (the runner's loop body), and phase 2 precedes any
      // event delivery — its log holds nothing the verdicts read.
      return status;
    }
  }
  // The completed turn's verdict evidence (SIM-090) — the walk's close
  // delivered this turn's events; the guard skips the early-break exits
  // (target reached before the walk completed).
  harvestCompletedTurn();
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
//
// The shared placementCharacter resolution (top of the file) is the one
// character hand-off every method below relies on.

const NavigationGraph &SimSession::nav() const noexcept {
  static const NavigationGraph kEmpty;
  return nav_ != nullptr ? *nav_ : kEmpty;
}

PlanningBounds SimSession::planningBoundsFor(std::size_t placementIndex) const {
  if (world_ == nullptr) {
    return PlanningBounds{}; // Fail-closed: unresolvable means neutral, and
                             // neutral *is* the default caps.
  }
  // liveAgent (SIM-106): the SIM-077 read contract, agent-domain — a read
  // never answers from a dead entity's ghosts. attributeFractionsOf answers
  // the neutral set over every unresolvable token anyway (and resolves a
  // threat's attributes through the same signature — SIM-039 extended the
  // state arm), so the guard is explicit, not query-by-query luck
  // (scoreCandidates' posture).
  const AgentId agent = liveAgent(placements_, placementIndex, *world_);
  if (!agent.valid()) {
    return PlanningBounds{};
  }
  // The plan manager's own composition (plan_manager.cpp), over the public
  // API only — no barricade_core change: attributeFractionsOf (fail-closed
  // neutral on a miss) then planningBoundsFor (shrink-only, constexpr).
  // An agent at or above neutral answers the default caps bit-for-bit (the
  // shrink-only rule's neutral branch); below neutral the reach shrinks
  // linearly toward the floor of 1. The qualified call: the member shares
  // the rule's name, so the class scope would otherwise find this very
  // function first.
  return barricade::planningBoundsFor(
      attributeFractionsOf(*world_, agent)
          [static_cast<std::size_t>(AttributeKind::kIntelligence)]);
}

PlanResult SimSession::planFor(std::size_t placementIndex, ObjectiveType type,
                               const ObjectiveTarget &target,
                               ObjectiveId objectiveId) {
  if (world_ == nullptr) {
    return PlanResult{}; // kInvalidContext / kUnknownAgent: the fail-safe.
  }
  // The agent-domain token (SIM-106): the planner's context reads both
  // kinds — threats plan through the same planner (SIM-043).
  const AgentId agent = placementAgent(placements_, placementIndex);
  if (!agent.valid()) {
    return PlanResult{}; // The same answer the planner gives an invalid token.
  }
  // SIM-085: the search reach the plan manager itself would give this
  // agent — intelligence-scaled through the shipped public rule (the
  // member above; the same two public calls plan_manager.cpp composes).
  // The probe shows the plan the runtime planner would produce, bounds and
  // all; an unbounded probe would show plans this agent could never run.
  // Qualified — the house never writes this->, and this is the one place
  // that earns it: the member shares the free rule's name, and an
  // unqualified call would silently bind to it if the member were ever
  // renamed (size_t converts to float, so it would compile and plan every
  // agent at some other agent's reach). The qualification keeps that a
  // compile error.
  const PlanningBounds bounds = this->planningBoundsFor(placementIndex);
  const PlanningContext context{*world_, *nav_, agent, type, target,
                                objectiveId, bounds};
  return GOAPPlanner::plan(context);
}

void SimSession::runGeneration(std::size_t placementIndex) {
  if (world_ == nullptr) {
    return;
  }
  // Kind-branched (SIM-106): a character placement runs the per-owner
  // personal generation (the core entry point's fail-safe answers an
  // invalid token honestly — placementCharacter hands it one for an
  // out-of-range or unspawned placement). A threat placement runs the
  // world-scoped threat generation pass — the core exposes threat
  // generation at world scope only (generateThreatObjectives: every
  // threat's pool entry is rebuilt at its turn, ascending token order),
  // and that pass is what the turn loop runs anyway, so the probe is the
  // runtime's own generation step.
  if (placementIndex < placements_.size() && placements_[placementIndex].isThreat) {
    generateThreatObjectives(*world_);
    return;
  }
  generatePersonalObjectives(
      *world_, placementCharacter(placements_, placementIndex));
}

std::vector<ObjectiveCandidate> SimSession::generatedCandidates(
    std::size_t placementIndex) const {
  std::vector<ObjectiveCandidate> copied;
  if (world_ == nullptr) {
    return copied;
  }
  // The agent-domain token (SIM-106): the candidate store reads both
  // kinds — a threat's generated wants live there like any agent's.
  const AgentId agent = placementAgent(placements_, placementIndex);
  if (!agent.valid()) {
    return copied;
  }
  // The pool's pointers die with the next generation run; copy within the
  // window so the shell can hold the result across frames.
  if (const std::vector<ObjectiveCandidate> *found =
          findGeneratedCandidates(*world_, agent)) {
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
  // The agent-domain token (SIM-106): the collection reads both kinds.
  const AgentId agent = placementAgent(placements_, placementIndex);
  if (!agent.valid()) {
    return empty;
  }
  return collectObjectiveCandidates(*world_, agent);
}

ObjectiveScoreSet SimSession::scoreCandidates(
    std::size_t placementIndex, const ObjectiveCandidateSet &set) const {
  if (world_ == nullptr) {
    // Fail-safe: no world, no context to resolve. The fail-closed neutral
    // context is the answer itself (the chain's own miss doctrine — every
    // component miss answers neutral/healthy), and the output stays
    // index-aligned with the input set (the scorer's mirror contract):
    // bit-identical to the pure score, never a crash and never a
    // dressed-up guess.
    return scoreObjectiveSet(set);
  }
  // liveAgent (SIM-106): the SIM-077 read contract, agent-domain — a read
  // never answers from a dead entity's ghosts. The fail-safe answer is
  // the same either way (every context query is fail-closed over a dead
  // token), but the guard is explicit, not query-by-query luck.
  const AgentId agent = liveAgent(placements_, placementIndex, *world_);
  if (!agent.valid()) {
    return scoreObjectiveSet(set); // Same fail-safe step: see above.
  }
  // The chain tier's context resolution (objective_selection.cpp), mirrored
  // over the public API only — no barricade_core change. Agent-level inputs
  // resolve fail-closed (fear 0.0f, neutral attributes/personality, healthy
  // condition where a component or definition cannot be resolved — the
  // chain's doctrine). A neutral context is x 1.0f exactly at every
  // modulation site, so a neutral agent's scores are bit-identical to the
  // pre-SIM-084 pure values (the M3 house rule: the fix only bites where
  // authored or injected state exists). Kind-aware by construction
  // (SIM-106): a threat resolves its attributes (SIM-039's ThreatState
  // arm), its condition (the threat's whole state), and its relationship —
  // the personality lookup answers null for the kind (threats have no
  // PersonalityDefinition), so the context's personality stays neutral,
  // exactly as the chain's miss doctrine demands.
  EvaluationContext context{fearFraction(*world_, agent)};
  if (const AttributeSet *attributes = findAttributeSet(*world_, agent)) {
    context.attributes = *attributes;
  }
  if (const PersonalityDefinition *personality =
          findPersonalityDefinition(*world_, agent)) {
    context.personality = *personality;
  }
  if (const PhysicalCondition *condition =
          findPhysicalCondition(*world_, agent)) {
    context.condition = *condition;
  }
  // Per-candidate: the relationship toward each candidate's target (the
  // mirror above), scored through the public overloads in the mirror's own
  // order — held slots first, then generated production order, index-aligned
  // (the SIM-022 mirror contract, and the shape the chain tier's loop
  // produces; determinism facts intact).
  ObjectiveScoreSet scored;
  scored.held.reserve(set.held.size());
  scored.generated.reserve(set.generated.size());
  for (const ObjectiveEntry &entry : set.held) {
    EvaluationContext candidate = context;
    candidate.towardTarget =
        relationshipTowardTarget(*world_, agent, entry.instance.target);
    scored.held.push_back(
        scoreObjective(entry, kDefaultEvaluationTerms, candidate));
  }
  for (const ObjectiveCandidate &candidate : set.generated) {
    EvaluationContext perCandidate = context;
    perCandidate.towardTarget =
        relationshipTowardTarget(*world_, agent, candidate.target);
    scored.generated.push_back(
        scoreObjective(candidate, kDefaultEvaluationTerms, perCandidate));
  }
  return scored;
}

std::optional<float> SimSession::affinityPull(
    std::size_t placementIndex, const ObjectiveTarget &target) const {
  const EntityTarget *entity = std::get_if<EntityTarget>(&target);
  if (entity == nullptr || world_ == nullptr) {
    return std::nullopt; // No relationship to consult.
  }
  // liveAgent (SIM-106): the same read contract scoreCandidates keeps —
  // the registry-dead agent included (nullopt, never a ghost's answer).
  const AgentId agent = liveAgent(placements_, placementIndex, *world_);
  if (!agent.valid()) {
    return std::nullopt;
  }
  // The mirror the scoring uses, then the scorer's own public arithmetic —
  // an absent pair is neutral (pull 0.0f), never nullopt.
  return relationshipAffinityPull(
      relationshipTowardTarget(*world_, agent, target));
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
  // The agent-domain token (SIM-106): the commit path reads both kinds —
  // commitSelection's owner check is the agent domain (SIM-043's planner
  // commits plans for threats too).
  const AgentId agent = placementAgent(placements_, placementIndex);
  if (!agent.valid()) {
    return SelectionCommitResult::kFailed;
  }
  return commitSelection(*world_, agent, decision);
}

SelectionDecision SimSession::runDecisionChain(
    std::size_t placementIndex) {
  if (world_ == nullptr) {
    return SelectionDecision{};
  }
  // The core composition is fail-safe over an invalid agent: it collects to
  // the empty set and answers kNoCandidates — let it answer. placementAgent
  // (SIM-106, not liveCharacter): a write path, like issueObjective and
  // runGeneration — the manager validates the owner and the chain is
  // fail-safe over the token. Threats run the same chain (SIM-043).
  const AgentId agent = placementAgent(placements_, placementIndex);
  // SIM-086: the traced form, whose record rides the store. runDecisionChain's
  // behaviour is bit-identical — runDecisionSelection is exactly this call's
  // .decision (objective_selection.cpp's delegation) — but the editor's
  // full-chain run is a decision that happened, so its pipeline record joins
  // the agent's why-log (the decision loop's per-turn records record the
  // turn's chain; this records the button's).
  //
  // The record lands only for a character that is in the world — the same
  // liveness gate the read surface keeps (diagnosticsFor). An unspawned
  // placement or an out-of-range index answers the invalid token (a
  // character that never was); a registry-dead character's token stays valid
  // under a stale spec (only an external producer reaches it), but it is no
  // longer in the world — a record written for it would be orphaned history
  // the read surface refuses. liveCharacter, not agent.valid(): the token
  // check would pass the dead token and write exactly that orphan.
  // Kind branch (SIM-106): the store is character-keyed until SIM-066 — a
  // threat's chain runs unrecorded, exactly as the runtime's own decision
  // loop runs it (decision_loop.cpp); the honest answer is the decision
  // without a record, never a dressed-up threat record.
  const SelectionDiagnostics pipeline =
      runDecisionSelectionTraced(*world_, agent);
  const CharacterId live = liveCharacter(placements_, placementIndex, *world_);
  if (live.valid()) {
    world_->diagnostics().appendSelection(live, world_->now(), pipeline);
  }
  return pipeline.decision;
}

ObjectiveInsertResult SimSession::issueObjective(
    std::size_t placementIndex, const ObjectiveDefinition &definition,
    const ObjectiveTarget &target, float priority, ObjectiveId &out) {
  if (world_ == nullptr) {
    return ObjectiveInsertResult::kInvalidOwner;
  }
  // The agent-domain token (SIM-106): the manager's owner check reads both
  // kinds — a threat holds authored objectives like any other agent.
  const AgentId agent = placementAgent(placements_, placementIndex);
  // The manager validates the owner (kInvalidOwner for the invalid token),
  // the kind/target pairing and the target's kind validity; out stays
  // untouched unless the insert succeeds.
  return world_->objectives().insertObjective(*world_, agent, definition,
                                              target, ObjectiveSource::kPlayer,
                                              priority, out);
}

const ObjectiveSet *SimSession::holdings(std::size_t placementIndex) const {
  if (world_ == nullptr) {
    return nullptr;
  }
  const AgentId agent = placementAgent(placements_, placementIndex);
  if (!agent.valid()) {
    return nullptr;
  }
  return world_->objectives().findSet(*world_, agent);
}

std::vector<DiagnosticRecord> SimSession::diagnosticsFor(
    std::size_t placementIndex) const {
  std::vector<DiagnosticRecord> snapshot;
  if (world_ == nullptr || placementIndex >= placements_.size()) {
    return snapshot;
  }
  // Threats (SIM-106): the diagnostics store is character-keyed until
  // SIM-066 — a threat's decision work runs unrecorded (decision_loop.cpp),
  // so the honest answer is the empty vector, never a dressed-up "no
  // records". The threat decision view reads candidates, scores and the
  // committed plan through the surfaces below instead.
  if (placements_[placementIndex].isThreat) {
    return snapshot;
  }
  // liveCharacter, not placementCharacter: the SIM-077 read contract — a
  // read never answers from a dead entity's ghosts. (The store keeps a dead
  // agent's ring until its records age out; the session's read surface is
  // liveness-gated like every other read here.)
  const CharacterId character =
      liveCharacter(placements_, placementIndex, *world_);
  if (!character.valid()) {
    return snapshot;
  }
  // The store's history() hands out references into its own storage — valid
  // only until the agent's next append evicts them, or until the ring is
  // cleared (the documented read window). Copy by value within the window
  // (the generatedCandidates pattern), reversed into newest-first display
  // order: the store appends oldest-first, the turn log's convention is
  // newest-first. An agent with no history answers the empty vector — an
  // honest answer, not an error (history() answers empty for an unknown
  // token too).
  const std::vector<std::reference_wrapper<const DiagnosticRecord>> history =
      world_->diagnostics().history(character);
  snapshot.reserve(history.size());
  for (auto it = history.rbegin(); it != history.rend(); ++it) {
    snapshot.push_back(it->get());
  }
  return snapshot;
}

void SimSession::clearDiagnostics(std::size_t placementIndex) {
  if (world_ == nullptr) {
    return;
  }
  // The same liveCharacter guard as diagnosticsFor: the seam refuses without
  // world contact for an unspawned, dead or out-of-range placement (the
  // store's own clear(CharacterId) remains for direct core tests). The
  // clear is idempotent and behaviourally safe — the store is write-only
  // with respect to the simulation (SIM-029 D7), so this changes the
  // readable history and nothing else. Kind note (SIM-106): a threat
  // placement answers the invalid token through liveCharacter (the store is
  // character-keyed until SIM-066) — the honest no-op.
  const CharacterId character =
      liveCharacter(placements_, placementIndex, *world_);
  if (!character.valid()) {
    return;
  }
  world_->diagnostics().clear(character);
}

// ---------------------------------------------------------------------------
// planRoutePreview
// ---------------------------------------------------------------------------

std::vector<Vec2> planRoutePreview(const WorldState &world,
                                   const NavigationGraph &nav,
                                   const Plan &plan, AgentId agent) {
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