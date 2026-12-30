#pragma once

/// \file
/// \brief The simulation session: the editor's window onto a running world
/// (observation view — transient agents, canonical turns).
///
/// \par What this is
/// The blueprint editor used to own a standalone \c Environment: author a
/// buffer, compile it, inspect the walls and doors. To *see perception
/// happen* the editor needs something richer — a \c WorldState the editor can
/// spawn agents into and step the perception system against. \c SimSession is
/// that owner. It is the editor's single runtime counterpart to the
/// \c EditBuffer (the document counterpart).
///
/// Since SIM-015/SIM-016 the session is more than an observation view: it
/// owns a \c Scheduler and runs **canonical turns** (\c stepTurn — the
/// movement → perception → knowledge order \c installSimulationSystems
/// registers, SIM-016). The observation view became a simulation window.
/// The time-less \c stepPerception probe remains for library consumers.
///
/// \par The session lifecycle
/// One \c Apply & compile builds a **fresh** \c WorldState from the buffer
/// (rebuild → replay the blueprint → compile), adds the shared observer
/// definition, subscribes the observation collector to the fresh bus, and
/// **re-applies the transient agent placements** against the new world. The
/// previous world — and every entity in it — is destroyed. A fresh world per
/// compile is the honest model: \c Blueprint only grows by design (no reset),
/// \c RoomIds are re-issued per compile, and \c WorldState is non-movable, so
/// mutating one world across edits is not possible; the session rebuilds.
///
/// \par Transient placements
/// Placed agents are **session state, never document state**: they are never
/// serialised (the \c blueprint file format is untouched) and live only in
/// the session. Each placement is a spec — \c { label, bufferRoom, position }
/// — re-applied (re-spawned) after every compile, mapped through
/// \c RebuildReport::roomIds exactly like doors and the path tool map buffer
/// rooms. A spec whose position no longer lands strictly inside its (possibly
/// edited or now-skipped) room is **kept and flagged** — \c spawned = false
/// with an \c error — never silently dropped, matching the editor's rebuild
/// philosophy. \c EditBuffer::removeRoom re-indexes buffer room indices, so
/// \c onRoomRemoved mirrors it for placements (drop the removed room's,
/// decrement later rooms').
///
/// \par Authored relationships (SIM-076)
/// Directed relationships between placed agents are the same kind of session
/// state: \c RelationshipSpec pair specs — \c { fromPlacement, toPlacement,
/// dimension, value } — re-applied after every compile like seeds (the
/// fresh-run model), applied through the relationship module's single write
/// path only. Placement indices re-index exactly like the placements
/// themselves; pairs touching a removed placement drop.
///
/// \par Scenario loading (SIM-089)
/// The session can hold a scenario — its cast, starting state, objectives
/// and assertions — so the differentiation setups that only exist as
/// headless CTest runs become inspectable and steppable in the editor.
/// \c loadScenario reflects a parsed scenario into the session's own state
/// surfaces: each \c characters[] entry becomes an authored definition
/// (SIM-074), each \c instances[] entry a placement with seeded state
/// (SIM-075) and scenario objectives re-issued at every re-apply (the
/// fresh-run model — the scenario becomes the document's authoring state,
/// not a one-shot world). The format's D7 split (characters are types,
/// instances are placements) maps 1:1 onto the definition/placement split.
/// Room names re-resolve against the current buffer at every apply — a
/// room that fails to rebuild keeps-and-flags its placements rather than
/// dropping them silently (the editor's philosophy over the runner's
/// fail-loud: in the editor a partial world is inspectable). The document
/// (assertions, seed, turn limit) is held for the run and verdicts
/// (SIM-090), and the world builds with the scenario's seed — recorded
/// fidelity (SIM-038 §8.2: today's runs are seed-independent). No \c
/// barricade_core change: the editor consumes the lifted format (SIM-088)
/// as a pure client.
///
/// \par Scenario run and verdicts (SIM-090)
/// A loaded scenario is runnable: \c runScenarioToLimit steps the session's
/// turns to the scenario's limit (the \c stepTurn path — \c runUntilPhase(5)
/// — whose \c Status the step-failure report needs), and \c evaluateScenario
/// answers every assertion's verdict through the **lifted evaluator**
/// (SIM-088): the panel renders those verdicts, it never re-derives them.
/// The evidence the evaluator reads is collected while the turns run, not
/// reconstructed at the end: \c ObjectiveCompleted / \c PlanFailed ride the
/// turn log (the collector subscribes both) and are harvested per completed
/// turn into run-lived accumulators, and the shared \c PrimaryTracker
/// samples the committed set after every turn — the runner's loop body
/// mirrored. The instance bindings the evaluator resolves assertions
/// against are built from the current placements at observe/evaluate time
/// (first-match on the instance name — the house resolution rule; a flagged
/// or removed placement reads "objective not found", the evaluator's own
/// honest answer). Every piece is compile-bound: a recompile is a fresh run,
/// so the accumulators and the tracker reset with the world.
///
/// \par Scenario export (SIM-091)
/// The loop closes: \c exportScenario turns the session's authored content
/// back into the format — the non-deleted definitions become
/// \c characters[], the placements \c instances[] (full explicitness, D8:
/// every attribute, trait, state field and objective written out), the
/// held document's expectation side (assertions, seed, turn limit) rides
/// along, and the blueprint reference is computed at the save site's
/// request (the D6 inverse — relative to the scenario file's directory).
/// The mutators (\c addScenarioAssertion &c.) edit the held document in
/// place, so the authoring UI lands in the next run or verdict with no
/// reload. The writer is fail-closed like the loader: every refusal is a
/// format requirement the session's content cannot fill (no scenario, no
/// blueprint file, authored relationships the format carries none of,
/// duplicate or dangling references) — the exported file always loads, and
/// the round-trip (export → load → identical session and verdicts) is
/// pinned in \c tests/test_sim_session.cpp. Still no \c barricade_core
/// change: the editor consumes the lifted format as a pure client, and the
/// JSON writer lives tool-side (the loader stays the format's one door).
///
/// \par M3 state reads (SIM-077)
/// The M3 dynamics — fear recovery and spread, condition changes,
/// relationship movement — run in the turn but were invisible: nothing read
/// the results. The session now answers them as copy-value read helpers
/// keyed by placement index (\c agentPsychology, \c agentCondition, \c
/// agentRelationships, \c agentAuthoredProperties — the generatedCandidates
/// copy pattern, all fail-safe), and the turn collector subscribes the
/// three M3 events (\c PsychologyChanged, \c PhysicalConditionChanged, \c
/// RelationshipChanged) so the turn log tells what moved. The editor stays
/// a pure consumer of the public core API: no new core surface.
///
/// \par Perception stepping
/// \c stepPerception runs the **real** system, not a re-implementation:
/// \c updatePerception publishes \c ObservationMade onto the world's bus and
/// \c resolve() delivers them to the \c ObservationCollector (the library
/// analogue of the test \c EventRecorder) **and** to the knowledge
/// subscriber installed by \c installKnowledge at apply time — so each step
/// also turns the observations into the observing agents' durable
/// \c KnowledgeBase (SIM-014), which the observation view inspects per
/// selected agent. Perception consumes no simulation time, so a manual step
/// is the natural unit for the time-less probe; each step replaces the
/// displayed observation set and bumps the generation counter.
///
/// \par Turns
/// \c stepTurn runs one **canonical turn** (SIM-016): \c Scheduler::step()
/// over the session's scheduler — movement, perception and the knowledge
/// prune in the canonical order, then event resolution. The scheduler is
/// rebuilt on every apply (fresh per world, like everything else here), with
/// \c installSimulationSystems registering the canonical systems. A turn
/// advances simulation time by one step and replaces the displayed
/// observation set and turn log; \c turnCount counts turns since the last
/// apply.
///
/// No imgui, no GL: pure logic over \c editor_lib and the core API, so the
/// \c `[editor]` suite covers it without a display (the thin-shell rule).

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/rebuild.hpp"

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/scenario/scenario_document.hpp"
#include "barricade/scenario/scenario_evaluator.hpp"
#include "barricade/scenario/scenario_loader.hpp"

#include "barricade/world/action_executor.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/event_bus.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/goap_planner.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/navigation.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/objective_generation.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/objective_scoring.hpp"
#include "barricade/world/objective_selection.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/scheduler.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/threat.hpp"
#include "barricade/world/threat_objectives.hpp"
#include "barricade/world/world_state.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace barricade {
namespace editor {

/// \brief Placement sentinel: no authored definition — the spec spawns from
/// the shared Observer definition (the pre-SIM-074 behaviour).
inline constexpr std::size_t kNoCharacterDefinition =
    static_cast<std::size_t>(-1);

/// \brief A placement's authored starting runtime state (SIM-075).
///
/// Per-instance — condition is deliberately not definition-side content
/// (docs/systems/physical-condition.md) — the same fear/health/fatigue
/// triple the scenario format carries (\c state: {fear, health, fatigue}).
/// The defaults are the fresh-spawn values (untroubled fear; uninjured,
/// fresh condition), so a seed equal to them applies no delta — an honest
/// no-op that publishes nothing. Session state: survives recompiles, and
/// every recompile re-seeds — agents return to their seed values like they
/// return to their spec positions (the fresh-run model, kept honest).
struct AgentStateSeed {
  PsychologyValue fear = 0;    ///< Starting fear (0–100).
  ConditionValue health = 100; ///< Starting health (0–100, 100 = unhurt).
  ConditionValue fatigue = 0;  ///< Starting fatigue (0–100, 0 = fresh).
};

/// \brief One authored directed relationship dimension (SIM-076).
///
/// A pair spec: the feeling \c fromPlacement's agent holds toward
/// \c toPlacement's agent on one \c dimension, at the authored \c value
/// (0–100; neutral — no particular feeling — is 0). **Directed by
/// construction**: the reverse pair is a separate spec (or absent), so
/// "A trusts B" and "B trusts A" are independent entries that never need
/// synchronising (the \c RelationshipMap outgoing rationale — asymmetry is
/// structural, not a sync problem).
///
/// One spec per (from, to, dimension) triple: \c SimSession::setRelationship
/// upserts, so the session's list never holds two specs for the same triple.
///
/// Placement indices are **session indices**, re-indexed exactly like the
/// placements themselves: pairs touching a removed placement drop, later
/// indices decrement (\c removeAgent / \c onRoomRemoved mirror the placement
/// rule). Session state: survives recompiles, and every recompile re-applies
/// the pair through the module's single write path — like seeds, the
/// fresh-run model, kept honest.
struct RelationshipSpec {
  std::size_t fromPlacement = 0; ///< Holder's placement index (the feeling).
  std::size_t toPlacement = 0;   ///< Target's placement index (target).
  RelationshipDimension dimension = RelationshipDimension::kFriendship;
  RelationshipValue value = 0; ///< Authored value (0–100; 0 = neutral).
};

/// \brief One transient agent placement (session state, not document state).
///
/// The durable half is the spec — \c label, \c bufferRoom, \c roomName,
/// \c position, \c definition, \c objectives — which survives recompiles by
/// being re-spawned (see \c SimSession). The live half — \c character or
/// \c threat (\c isThreat picks the arm) — is the entity token in the
/// **current** world; it is reset on every re-apply (a fresh world mints
/// fresh tokens). Since SIM-106 a placement is a threat as much as a
/// character: the kind is chosen at placement (the placement tool's kind
/// choice), and every resolving surface reads the agent-domain token
/// (\c placementAgent &c.) so the kind-agnostic seams — objectives, the
/// decision surfaces, relationships-as-target — serve both kinds.
struct AgentPlacement {
  std::string label;          ///< Diagnostic label shown in the UI.
  std::size_t bufferRoom = 0; ///< Buffer room index (mapped via report.roomIds).

  /// The room this placement occupies (SIM-089, SIM-096): re-resolved
  /// against the current buffer's room names at every apply — a name that
  /// no longer resolves keeps the placement flagged, never dropped.
  /// Scenario placements carry it from the document; manual placements
  /// derive it from the compiled blueprint so a from-scratch scenario can
  /// export. \c fromScenario (not this field) is what \c onRoomRemoved
  /// tests to tell the two placements apart.
  std::string roomName;

  Vec2 position;              ///< World-space spawn position (strict interior).

  /// The authored definition the spec spawns from: an index into \c
  /// SimSession::characterDefinitions() for a character placement, or into
  /// \c SimSession::threatDefinitions() for a threat placement (\c isThreat
  /// picks the pool — the field's meaning is kind-dependent). A **session**
  /// index, never the world's \c AgentDefinitionId (a fresh world mints
  /// fresh ids). \c kNoCharacterDefinition spawns from the shared Observer
  /// definition — character placements only; a threat placement must name a
  /// threat definition (threats have no shared fallback).
  std::size_t definition = kNoCharacterDefinition;

  /// The authored starting runtime state (SIM-075): re-seeded at every
  /// spawn/recompile through the controlled write paths only (see \c
  /// SimSession::seedState).
  AgentStateSeed seed;

  /// The scenario objectives (SIM-089): re-issued after every spawn, in
  /// authored order, through the player source — the runner's issuance
  /// pattern. Held in the format's authored form (room/instance names,
  /// point coordinates); the target mapping (room name → room id, instance
  /// name → character) resolves at re-apply. Manual placements start with a
  /// default "stay" objective (placeAgent); scenario placements carry the
  /// document's.
  std::vector<scenario::Objective> objectives;

  /// The issued ids of \c objectives, index-parallel (SIM-090): every slot
  /// holds the id the manager handed out for that objective, or the invalid
  /// token where the issuance was refused (SIM-089's flag paths) — the
  /// bindings the evaluator resolves assertions against read this, so a
  /// refused objective reads "objective not found" rather than binding a
  /// dead id. An apply-time record, not an authored spec: pass 1 resets it
  /// and pass 2 fills it at every re-apply (the live half's discipline).
  std::vector<ObjectiveId> objectiveIds;

  CharacterId character = invalidId<CharacterId>(); ///< Live character entity (character placements).

  /// The placement's kind (SIM-106): false — a character placement (the
  /// default; every placement that predates the threats slot) — true — a
  /// threat placement. The kind is chosen at placement (\c placeAgent's
  /// \c asThreat) and never changes afterwards: a placement's \c definition
  /// indexes the kind's definition pool, and the live token below arms
  /// accordingly.
  bool isThreat = false;

  /// The live threat entity (threat placements; SIM-106). Invalid on a
  /// character placement — the arms are exclusive, and the agent-domain
  /// resolver (\c placementAgent in the implementation) picks the arm by
  /// \c isThreat. ThreatId upcasts to AgentId/EntityId like CharacterId
  /// does, so the kind-agnostic seams read both kinds through one token.
  ThreatId threat = invalidId<ThreatId>();

  bool spawned = false;     ///< True iff the spec spawned into the current world.
  std::string error;        ///< Why a re-spawn failed; empty when \c spawned.

  /// The first scenario objective that failed to insert after the spawn
  /// (SIM-089): empty when every objective inserted or the placement holds
  /// none. The placement stays spawned — a failed objective is flagged
  /// here, never dropped silently (the keep-and-flag rule's objective
  /// mirror). First failure wins; the remaining objectives still attempt.
  std::string objectiveError;

  /// Provenance (SIM-096): true when this placement was loaded from a
  /// scenario document, false when placed by hand (\c placeAgent).
  /// \c onRoomRemoved drops and re-indexes manual placements by
  /// \c bufferRoom; a scenario placement re-resolves its room by
  /// \c roomName at the next apply and survives a room removal.
  bool fromScenario = false;
};

/// \brief One authored character definition (session state, not document
/// state).
///
/// The durable half of a placed agent's kind: \c name, the validated
/// attribute set and personality. Placements reference definitions by
/// **session index** (never by the world's \c AgentDefinitionId), and the
/// definition is registered into the world's catalog at apply time, in
/// session order (deterministic ids). Edits land in the next apply:
/// placements re-spawn from the edited definition — the spec holds the
/// index, not a copy.
///
/// Validation happens once, at \c SimSession::addCharacterDefinition / \c
/// updateCharacterDefinition (the validate-once posture of \c AttributeSet
/// and \c PersonalityDefinition): the stored instances are always valid,
/// and out-of-range input is rejected there, never clamped.
struct CharacterDefinitionSpec {
  std::string name; ///< Diagnostic label ("Guard"); duplicates allowed.
  AttributeSet attributes = AttributeSet::neutral();
  PersonalityDefinition personality = PersonalityDefinition::neutral();
  bool deleted = false; ///< Tombstoned by \c
                        ///< SimSession::removeCharacterDefinition: the slot
                        ///< is kept (indices never shift) but no world
                        ///< definition is issued and placements never
                        ///< reference it (deletion refuses while in use).
};

/// \brief One authored threat definition (session state, not document
/// state; SIM-106).
///
/// The threat analogue of \c CharacterDefinitionSpec, and the same
/// doctrine: the durable half of a placed threat's kind — \c name and the
/// validated properties — registered into the world's catalog at apply time
/// as the \c ThreatDefinition variant (\c spawnThreat validates against
/// it), in session order (deterministic ids). Placements reference
/// definitions by **session index** (\c isThreat placements read
/// \c SimSession::threatDefinitions()), and edits land in the next apply:
/// threats re-spawn from the edited definition — the spec holds the index,
/// not a copy.
///
/// Validation happens once, at \c SimSession::addThreatDefinition / \c
/// updateThreatDefinition (the validate-once posture): the attribute set
/// through \c AttributeSet::tryCreate (0..100), the sense ranges finite and
/// non-negative, every priority scale finite, the attack damage inside the
/// condition channel's bounds and the accuracy finite and non-negative. The
/// stored instances are always valid; out-of-range input is rejected there,
/// never clamped.
///
/// \c priorityScale holds the engine's per-type array (the runner's
/// registration shape): the \c kAvoidArea slot stays at the neutral value —
/// the format refuses that scale by name (the deferred objective type), so
/// the authoring surface never edits it and the export never emits it. The
/// scenario document's map form (\c ThreatType::priorityScales) converts at
/// the session's edges: load maps the eight executable names onto their
/// slots, export reads the slots back out by name.
struct ThreatDefinitionSpec {
  std::string name; ///< Diagnostic label ("Stalker"); duplicates allowed.
  AttributeSet attributes = AttributeSet::neutral();
  ThreatCapabilities capabilities; ///< The five permission flags (default: none).
  ThreatSenses senses;             ///< The authored sensory configuration (default: none).
  std::array<float, kObjectiveTypeCount>
      priorityScale = makeNeutralPriorityScale(); ///< Per-type priority scales (neutral).
  ThreatAttackProperties attack;   ///< Damage/accuracy (default: 0 / never hits).
  bool deleted = false; ///< Tombstoned by \c
                        ///< SimSession::removeThreatDefinition: the slot is
                        ///< kept (indices never shift) but no world definition
                        ///< is issued and placements never reference it
                        ///< (deletion refuses while in use).
};

/// \brief One placed agent's live psychology readout (SIM-077).
///
/// Copy-value state (the \c generatedCandidates copy pattern): the shell
/// may hold results across frames safely. \c fear is the live component's
/// value; \c fearFraction is the same fear over the scale's cap, in [0, 1]
/// (\c fearFraction's own arithmetic — the decision seam's resolver).
struct AgentPsychologyReadout {
  PsychologyValue fear = 0;  ///< The live fear value (0–100).
  float fearFraction = 0.0f; ///< \c fear / 100, in [0, 1].
};

/// \brief One placed agent's live physical-condition readout (SIM-077).
///
/// Copy-value state (the \c generatedCandidates copy pattern), read
/// through \c findPhysicalCondition.
struct AgentConditionReadout {
  ConditionValue health = 0;  ///< The live health (0–100; 100 = unhurt).
  ConditionValue fatigue = 0; ///< The live fatigue (0–100; 0 = fresh).
};

/// \brief One placed agent's relationships toward one other placed agent
/// (SIM-077).
///
/// \c agentRelationships answers one entry per **other spawned
/// placement** — the complete picture a state panel reads: an absent pair
/// answers neutral (the all-zero fill; the lazy-entry rule — absence *is*
/// neutral), so the vector never misses a placed target. Entries are in
/// placement-index order (the editor's canonical agent order —
/// deterministic).
struct AgentRelationshipReadout {
  std::size_t targetPlacement = 0; ///< The target's placement index.
  AgentId target{}; ///< The target's live agent token (SIM-106: widened
                    ///< from CharacterId — threats are relationship targets
                    ///< too; CharacterId answers upcast to AgentId, so a
                    ///< character target reads identically).
  /// One value per dimension, \c kAllRelationshipDimensions order.
  std::array<RelationshipValue, kRelationshipDimensionCount> values{};
};

/// \brief One placed agent's authored-properties readout (SIM-077).
///
/// Attributes + personality resolved through the public definition chain
/// (\c CharacterState::definition → \c AgentCatalog::get<CharacterDefinition>):
/// the definition the agent spawned from, as the **current** world's
/// catalog holds it. An Observer agent (no authored definition — SIM-074's
/// fallback) answers the neutral properties the Observer definition
/// carries, until a definition is authored and the agent re-spawns from it.
struct AgentAuthoredReadout {
  /// One value per attribute, \c kAllAttributes order.
  std::array<AttributeValue, kAttributeCount> attributes{};
  /// One value per trait, \c kAllPersonalityTraits order.
  std::array<PersonalityTendency, kPersonalityTraitCount> personality{};
};

/// \brief Collects \c ObservationMade events from a world's bus.
///
/// Subscribes a handler that appends each delivered observation; the session
/// clears it per step and reads it for display. The handler captures \c this,
/// so the collector is **non-copyable and non-movable** (it lives by value
/// inside \c SimSession, which is likewise pinned).
class ObservationCollector {
 public:
  ObservationCollector() = default;
  ObservationCollector(const ObservationCollector &) = delete;
  ObservationCollector &operator=(const ObservationCollector &) = delete;
  ObservationCollector(ObservationCollector &&) = delete;
  ObservationCollector &operator=(ObservationCollector &&) = delete;

  /// \brief Subscribe to \c ObservationMade on \c bus.
  ///
  /// From now on, every observation the bus delivers is appended to
  /// \c observations(). Subscribing twice appends twice (the bus does not
  /// deduplicate), so the session subscribes exactly once per world.
  void subscribe(EventBus &bus);

  /// \brief Drop the collected observations (per step).
  void clear() noexcept { observations_.clear(); }

  /// \brief The observations collected since the last \c clear.
  const std::vector<Observation> &observations() const noexcept {
    return observations_;
  }

 private:
  std::vector<Observation> observations_;
};

/// \brief Per-turn event sink: collects the events that make a turn
/// readable (SIM-015/016 integration), the decision log readable
/// (SIM-018–025 integration) and the M3 dynamics visible (SIM-077).
///
/// Subscribes handlers for the turn-relevant catalogue types —
/// \c MovementCompleted, \c MovementInterrupted, \c CharacterEnteredRoom,
/// the action-execution family (\c ActionStarted, \c ActionCompleted,
/// \c ActionInterrupted, \c ActionFailed — the executor's own lifecycle,
/// the play window's action log reads them), the objective lifecycle
/// family (\c ObjectiveStarted, \c ObjectiveSuspended,
/// \c ObjectiveResumed, \c ObjectiveCompleted, \c ObjectiveAbandoned,
/// \c ObjectiveSelected), the plan-failure signal \c PlanFailed (SIM-090:
/// the verdict evidence — a \c planFailed expectation reads this event,
/// the runner's own evidence) and the M3 state family (\c
/// PsychologyChanged, \c PhysicalConditionChanged, \c RelationshipChanged)
/// — appending each delivered
/// payload by value (the \c EventRecorder pattern). The session clears it per
/// turn and reads it for display; the shell formats the entries with its
/// label maps, so the library never formats UI text. Like
/// \c ObservationCollector the handler captures \c this:
/// **non-copyable and non-movable**, and it must outlive the bus it is
/// subscribed to.
class TurnEventCollector {
 public:
  TurnEventCollector() = default;
  TurnEventCollector(const TurnEventCollector &) = delete;
  TurnEventCollector &operator=(const TurnEventCollector &) = delete;
  TurnEventCollector(TurnEventCollector &&) = delete;
  TurnEventCollector &operator=(TurnEventCollector &&) = delete;

  /// One delivered event: when it was delivered and what it was.
  struct Entry {
    SimTimePoint when; ///< \c world.now() at delivery (the turn's time).
    AnyEvent event;    ///< Payload snapshot (by value, as the bus stores it).
  };

  /// \brief Subscribe to the turn-relevant types on \c bus.
  ///
  /// Call once per world, before the first resolve: from now on, every
  /// delivered \c MovementCompleted, \c MovementInterrupted,
  /// \c CharacterEnteredRoom, action-execution event (\c ActionStarted /
  /// \c ActionCompleted / \c ActionInterrupted / \c ActionFailed),
  /// objective lifecycle event (\c ObjectiveStarted / \c Suspended /
  /// \c Resumed / \c Completed / \c Abandoned / \c Selected), \c PlanFailed
  /// (SIM-090) or M3 state event (\c PsychologyChanged /
  /// \c PhysicalConditionChanged / \c RelationshipChanged) is appended to
  /// \c entries(). Subscribing twice appends twice (the bus does not
  /// deduplicate), so the session subscribes exactly once per world.
  void subscribe(EventBus &bus);

  /// \brief Drop the collected entries (per turn; subscriptions stay).
  void clear() noexcept { entries_.clear(); }

  /// \brief The entries collected since the last \c clear.
  const std::vector<Entry> &entries() const noexcept { return entries_; }

 private:
  /// One typed subscriber: appends the delivery with its timestamp.
  template <typename T> void subscribeTo(EventBus &bus) {
    bus.subscribe<T>([this](const T &event, WorldState &world) {
      entries_.push_back(Entry{world.now(), AnyEvent{event}});
    });
  }

  std::vector<Entry> entries_;
};

/// \brief The GOAP plan's move route as a drawable polyline (preview).
///
/// The Decision panel's plan overlay route — the path the agent will take
/// if the plan runs: from the agent's live position, through every hop's
/// door position (each navigation edge's door resolved by its compile-time
/// index), ending at the final destination room's centre. The move steps
/// chain — each step routes from the previous step's destination — the
/// order execution runs them in.
///
/// In-room segments are straight (no sub-room routing): the preview's
/// honest approximation. Empty when the agent has no location, the plan holds no
/// move step, or any hop cannot be routed (no partial polylines — the
/// planner only proposes rooms it routed at plan time and the result is
/// compile-bound, so the unroutable case is purely defensive).
std::vector<Vec2> planRoutePreview(const WorldState &world,
                                   const NavigationGraph &nav,
                                   const Plan &plan, AgentId agent);

/// \brief The outcome of building the session's scenario export (SIM-091):
/// either the document or the reasons it was refused — \c scenario::LoadResult's
/// shape from the writer's side (\c errors empty exactly when \c document is
/// usable). The refusals are the format's own requirements, checked against
/// the session's authored content: the writer never emits a file the
/// fail-closed loader would refuse.
struct ScenarioExportResult {
  scenario::ScenarioDocument document;
  std::vector<std::string> errors;

  bool ok() const noexcept { return errors.empty(); }
};

/// \brief The editor's simulation session: a \c WorldState the editor owns.
///
/// Non-copyable and non-movable: it owns a \c WorldState (itself non-movable),
/// a per-apply \c Scheduler, and two collectors (\c ObservationCollector,
/// \c TurnEventCollector) whose bus handlers capture \c this.
class SimSession {
 public:
  SimSession() = default;
  SimSession(const SimSession &) = delete;
  SimSession &operator=(const SimSession &) = delete;
  SimSession(SimSession &&) = delete;
  SimSession &operator=(SimSession &&) = delete;

  /// \brief Apply & compile: rebuild \c buffer into a fresh world.
  ///
  /// Destroys any existing world, then: rebuild the buffer (\c
  /// rebuildBlueprint), replay the fresh blueprint into the new world's
  /// blueprint (rooms in ascending id order, so the world re-issues the same
  /// \c RoomIds and \c report().roomIds stays valid), compile the world's
  /// environment, add the shared observer definition, subscribe the
  /// collectors to the fresh bus, install the canonical systems on a fresh
  /// per-apply \c Scheduler (SIM-016's setup recipe, beside \c
  /// installKnowledge), and re-apply the transient placements — and the
  /// authored relationships (SIM-076) beside them. Turns, turn count and
  /// per-turn state reset with the world: a re-compile is a fresh run, and
  /// every agent is back at its spec position, idle.
  void apply(const EditBuffer &buffer);

  /// \brief Discard the world, the placements, the authored definitions
  /// and the loaded scenario (New / Load).
  void reset() noexcept;

  /// \brief The session's world, or \c nullptr when not compiled.
  WorldState *world() noexcept { return world_.get(); }
  const WorldState *world() const noexcept { return world_.get(); }

  /// \brief The rebuild report of the last \c apply (room id mapping, skips).
  const RebuildReport &report() const noexcept { return report_; }

  /// \brief True iff a world exists (an Apply & compile has run).
  bool compiled() const noexcept { return world_ != nullptr; }

  /// \brief The shared observer definition added to each fresh world.
  AgentDefinitionId observerDefinition() const noexcept { return observerDef_; }

  // --- Scenario loading (SIM-089) ---------------------------------------------

  /// \brief Load a scenario file into the session: parse, validate, reflect.
  ///
  /// Over the core's lifted loader (SIM-088) — the one door into the
  /// format. **Fail-closed and atomic**: on any failure the session is
  /// untouched, and the errors are the loader's list plus the cast
  /// validation's (the runner's error-list posture — the shell surfaces
  /// them to the status bar). On success:
  ///
  /// - the session state resets — the previous world and cast drop (a
  ///   scenario replaces the session's cast the way New would),
  /// - each \c characters[] entry becomes an authored definition
  ///   (validate-once, SIM-074's posture — the loader's range checks make
  ///   a rejection unreachable, the check is made explicit anyway),
  /// - each \c instances[] entry becomes a placement: label = instance
  ///   name, room by name (re-resolved against the buffer at every apply),
  ///   seeded state (SIM-075's surface), scenario objectives,
  /// - the document (assertions, seed, turn limit) is held for the
  ///   evaluator (SIM-090), and the world's master seed becomes the
  ///   scenario's — recorded fidelity (SIM-038 §8.2), no core change.
  ///
  /// The world builds at the next \c apply — with the whole cast re-applied
  /// from these specs (the fresh-run model: recompiles re-apply the
  /// scenario, it is the document's authoring state, not a one-shot world).
  ///
  /// \return the loader's result: \c errors empty iff the cast was
  ///   reflected. On success the document rides along, so a caller may
  ///   gate on the parse (e.g. load the referenced blueprint first) and
  ///   still hand the very same document to \c apply without re-reading.
  scenario::LoadResult loadScenario(const std::string &path);

  /// \brief Begin authoring a fresh scenario (SIM-092).
  ///
  /// The creation-side door the loader does not open. The session resets
  /// like \c reset — the world, the cast, the definitions, the
  /// relationships, the run evidence, the seed, the walk, the collector
  /// and the turn log all drop — then holds a fresh empty
  /// \c ScenarioDocument: name/notes empty, the seed the session's own
  /// default (\c kDefaultSimulationSeed), the turn limit the bundled
  /// scenarios use (300 — inside the loader's range, so a from-scratch
  /// export round-trips without the author touching it), and empty
  /// characters/instances/assertions.
  ///
  /// A held document is what the export gates read from here on: the
  /// scenario is authored, not loaded, and the format's requirements
  /// still bind — the empty document exports only once the author has
  /// filled the cast (at least one character, instance, assertion). The
  /// world builds at the next \c apply from nothing but this document —
  /// placements arrive through the place tool and the authoring mutators.
  void beginScenarioAuthoring();

  /// \brief The loaded scenario, or \c nullptr when none is loaded.
  ///
  /// Session state: held from \c loadScenario until the next \c reset /
  /// \c loadScenario — assertions, seed and turn limit included (SIM-090
  /// runs and evaluates them). The document is held as loaded: \c
  /// removeAgent drops a placement but does not edit the held document —
  /// the run/evaluate surfaces reconcile the two at resolve time (first
  /// match on the instance name; a dropped placement's instance binds to
  /// no character, and the evaluator answers "objective not found" for
  /// its assertions — the honest read, never a crash). Copy-value reads of
  /// the world the scenario built go through the usual read surface (\c
  /// agentPsychology &c.).
  const scenario::ScenarioDocument *scenario() const noexcept {
    return scenario_.has_value() ? &*scenario_ : nullptr;
  }

  /// \brief Run the loaded scenario to its turn limit (SIM-090).
  ///
  /// Steps the session's turns — the \c stepTurn path (\c runUntilPhase(5)
  /// — until the scenario's \c turnLimit turns have run, sampling the
  /// shared \c PrimaryTracker after every completed turn (the runner's
  /// loop body, SIM-088's sampler) and harvesting the turn log's
  /// \c ObjectiveCompleted / \c PlanFailed into the run-lived accumulators
  /// the evaluator reads. Manual by design: one press runs the whole run,
  /// the established no-auto-play rule — stepping stays available turn by
  /// turn (\c stepTurn / the Turn panel), and \c evaluateScenario answers
  /// honestly at any point.
  ///
  /// Turns already run count against the limit (the limit is the scenario's
  /// run length, not an increment). An open walk — a turn started through
  /// the Turn panel and not yet completed — is finished first even at or
  /// past the limit: the evidence harvests on turn completion (phase 5's
  /// resolve), and dropping a final turn's unharvested deliveries while
  /// answering \c kOk would silently falsify the verdicts. With no open
  /// walk at or past the limit, this is a no-op answering \c kOk. A step
  /// that fails stops the run with the step's \c Status — the shell reports
  /// it the runner's way ("simulation step failed at turn N"); the evidence
  /// collected up to the failure stands (the runner evaluates what it has).
  /// Fails safe without a world or a loaded scenario: \c kFailure, nothing
  /// run, nothing touched.
  Status runScenarioToLimit();

  /// \brief Evaluate every assertion of the loaded scenario (SIM-090).
  ///
  /// The lifted evaluator (SIM-088) fed from the session's own surfaces:
  /// the instance bindings resolved from the current placements (first
  /// match on the instance name — the house rule; a refused objective's
  /// invalid id never binds), the harvested \c ObjectiveCompleted /
  /// \c PlanFailed accumulators, the tracker's per-turn samples and the
  /// world's decision diagnostics for the \c noPlan scan. One verdict per
  /// assertion, in document order — the shell renders these, it never
  /// re-derives them. Honest at any point: a not-yet-decided objective
  /// reads as its expectation not held, with the evaluator's own detail
  /// saying so ("absence reads honestly" applied to pass/fail).
  ///
  /// Fails safe without a world or a loaded scenario: an empty verdict
  /// list, nothing touched.
  std::vector<scenario::AssertionResult> evaluateScenario();

  // --- Scenario export (SIM-091) ---------------------------------------------
  //
  // The authoring side of the loop SIM-089/090 opened: a loaded scenario's
  // cast is inspectable and steppable, and its expectation side — the
  // assertions, the seed, the turn limit — is editable right here, so the
  // missing comparisons (brave-vs-timid \c rejected, leadership) become a
  // designer workflow: open a scenario, build the cast by eye, attach
  // assertions, export. The mutators write the held document in place —
  // the run and evaluate surfaces read it live, so an edit lands in the
  // next run or verdict with no reload. All four fail safe without a
  // loaded scenario: kFailure, nothing touched (the format's expectation
  // side is scenario-side content).

  /// \brief Author one assertion onto the held scenario (SIM-091).
  ///
  /// Validates against the session's current placements — the instance
  /// names a placement (first match, the house resolution rule), the
  /// objective a label that placement holds — so the assertion list never
  /// grows an entry the writer would have to refuse. The format permits
  /// repeated (instance, objective) pairs (the loader checks existence,
  /// not uniqueness), so no duplicate rule: the author may assert several
  /// outcomes of one objective and reads the verdicts.
  ///
  /// \return \c Status::kOk when the assertion joins the held document;
  ///   \c Status::kFailure when no scenario is loaded or the references do
  ///   not resolve (nothing appended).
  Status addScenarioAssertion(const scenario::Assertion &assertion);

  /// \brief Remove one authored assertion by index (SIM-091).
  ///
  /// \return \c Status::kOk when it left the held document;
  ///   \c Status::kFailure when no scenario is loaded or the index is out
  ///   of range (nothing removed).
  Status removeScenarioAssertion(std::size_t index);

  /// \brief Author the scenario's seed (SIM-091).
  ///
  /// Writes the held document and the session's world seed together (the
  /// recorded-fidelity pairing \c loadScenario makes — the next apply
  /// builds the world at the new seed; today's runs are seed-independent,
  /// the SIM-038 §8.2 note). Any \c uint64 rides: the format's seed is the
  /// full unsigned range (the loader's reading of seeds at or above 2^63 is
  /// the known carryover — the writer emits what the format means).
  ///
  /// \return \c Status::kOk when stored; \c Status::kFailure when no
  ///   scenario is loaded (nothing touched).
  Status setScenarioSeed(std::uint64_t seed);

  /// \brief Author the scenario's turn limit (SIM-091).
  ///
  /// Validate-once, the loader's range (1..1000000): out-of-range input
  /// rejects the whole write, never clamped. The next run reads it live
  /// (\c runScenarioToLimit steps to the new limit).
  ///
  /// \return \c Status::kOk when stored; \c Status::kFailure when no
  ///   scenario is loaded or the limit is out of range (nothing touched).
  Status setScenarioTurnLimit(int turnLimit);

  /// \brief Author the scenario's name (SIM-092).
  ///
  /// The format's optional descriptive field: free metadata — any string
  /// rides, and the export carries it through. Edits the held document
  /// in place, like the seed and turn-limit mutators: the export (and
  /// the panel's header) reads it live. A fresh authoring document
  /// (SIM-092) starts unnamed; this is how it earns one.
  ///
  /// \return \c Status::kOk when stored; \c Status::kFailure when no
  ///   scenario is held (nothing touched).
  Status setScenarioName(std::string name);

  /// \brief Author the scenario's notes (SIM-092).
  ///
  /// The format's other optional descriptive field — the same posture
  /// as \c setScenarioName: free text, the held document in place,
  /// fail-safe without one.
  ///
  /// \return \c Status::kOk when stored; \c Status::kFailure when no
  ///   scenario is held (nothing touched).
  Status setScenarioNotes(std::string notes);

  /// \brief Build the scenario document the session exports (SIM-091).
  ///
  /// The session's authored content, at full explicitness (D8): the
  /// non-deleted definitions become \c characters[] in session order, the
  /// placements become \c instances[] (authored form — room names,
  /// positions, seeded state, objectives), and the held scenario's
  /// expectation side rides along (assertions, seed, turn limit, name and
  /// notes). The blueprint reference is computed here, at the save site's
  /// request: \c blueprintPath expressed relative to \c savePath's
  /// directory (the D6 inverse of the loader's resolution — the exported
  /// file resolves back to the same blueprint from any cwd).
  ///
  /// **Fail-closed**: the refusals are the format's requirements checked
  /// against the session's content, and the loader's reference checks
  /// mirrored — the writer never emits a file the fail-closed loader would
  /// refuse:
  ///
  /// - no loaded scenario (the format's objectives, assertions and turn
  ///   limit are scenario-side content),
  /// - an empty \c blueprintPath (save the blueprint first — the scenario
  ///   references the open document's file),
  /// - authored relationships (the format carries none — a file that
  ///   silently dropped them would misrepresent the run, D8's
  ///   self-contained-evidence rule),
  /// - duplicate character / instance / objective-label names, an instance
  ///   without an authored definition, a dangling assertion or follow
  ///   target (the loader's checks, plus the follow-target one the
  ///   runner's world-build enforces), an empty room name and an instance
  ///   without objectives (writer-side: the first is stricter than the
  ///   loader, the second mirrors it belt-and-braces), empty character /
  ///   instance / assertion lists, an out-of-range turn limit
  ///   (belt-and-braces: the loader and the mutators above keep the held
  ///   document in range).
  ///
  /// The document builds regardless (errors alongside a best-effort
  /// document — the loader's posture); \c ok() gates its use. World-state
  /// facts are deliberately **not** checked: a placement the current world
  /// flags (an unknown room, a position no longer interior) still exports
  /// its authored spec — the keep-and-flag philosophy; the exported file
  /// records what the author placed, and the regression suite is the
  /// runner-side validator.
  ///
  /// \param savePath the scenario file's destination — its directory is
  ///   the reference's base (D6).
  /// \param blueprintPath the open document's file path.
  ScenarioExportResult exportScenario(const std::string &savePath,
                                      const std::string &blueprintPath) const;

  // --- Placements ---------------------------------------------------------

  /// \brief The placement specs, in placement order.
  std::vector<AgentPlacement> &placements() noexcept { return placements_; }
  const std::vector<AgentPlacement> &placements() const noexcept {
    return placements_;
  }

  /// \brief Place an agent: spawn it into the current world.
  ///
  /// Requires a compiled world. Maps \c bufferRoom through
  /// \c report().roomIds and spawns via \c spawnCharacter (or \c
  /// spawnThreat when \c asThreat — which validates the strictly-interior
  /// position identically). \c definition is a definition-pool index —
  /// \c characterDefinitions() for a character placement, \c
  /// threatDefinitions() for a threat placement — and \c
  /// kNoCharacterDefinition spawns from the shared Observer definition
  /// (character placements only; a threat placement must name a threat
  /// definition — threats have no shared fallback, so the sentinel is
  /// refused there); an out-of-range or deleted-index placement is a
  /// failure. The kind is chosen here and never changes afterwards (the
  /// placement tool's kind choice). On success the spec is appended and
  /// \c Status::kOk returned; on failure nothing is appended and the
  /// failure status is returned (the caller surfaces the reason).
  Status placeAgent(std::size_t bufferRoom, const Vec2 &position,
                    std::string label,
                    std::size_t definition = kNoCharacterDefinition,
                    bool asThreat = false);

  /// \brief Rename a placement (its diagnostic label).
  ///
  /// Pure spec edit: the label is a display name (the agent list, the
  /// logs), stored on the placement and read back for rendering — it never
  /// touches the world, so it works on unspawned placements too and shows
  /// on the next frame with no recompile. An out-of-range index changes
  /// nothing. The label may be empty (the list reads it as "<agent>").
  ///
  /// \return \c Status::kOk when the label is stored; \c Status::kFailure
  ///   when the index is out of range.
  Status setPlacementLabel(std::size_t placementIndex, std::string label);

  /// \brief Repoint a placement at a different definition of its kind.
  ///
  /// Pure spec edit: the placement carries the definition's **session
  /// index**, and the live agent keeps the definition it spawned from
  /// until the next apply re-spawns it from the new one (the catalog is
  /// immutable per world — the same compile-bound discipline as editing a
  /// definition's values). \c definition indexes the placement's kind's
  /// pool — \c characterDefinitions() for a character placement, \c
  /// threatDefinitions() for a threat placement — or \c
  /// kNoCharacterDefinition (the shared Observer; character placements
  /// only); an out-of-range or tombstoned index is refused, spec untouched
  /// (the same guard \c placeAgent applies). Works on unspawned placements
  /// too (no world contact). The use-count that guards definition deletion
  /// follows the spec automatically. The kind itself never changes through
  /// this surface (a placement's kind is chosen at placement).
  ///
  /// \return \c Status::kOk when the definition is stored; \c
  ///   Status::kFailure when the index is out of range or the definition
  ///   is missing or deleted.
  Status setPlacementDefinition(std::size_t placementIndex,
                                std::size_t definition);

  /// \brief Author a placement's starting runtime state (SIM-075).
  ///
  /// Requires a spawned placement: the seed is stored on the placement
  /// (surviving recompiles — every recompile re-seeds) and applied to the
  /// live agent immediately — through the controlled write paths only
  /// ((target − current) deltas via \c applyPsychologyDelta / \c
  /// applyConditionDelta; \c PsychologyChanged / \c PhysicalConditionChanged
  /// ride the bus as designed). An unspawned placement (a broken room or
  /// position — kept and flagged) refuses without world contact, spec
  /// untouched: fix the room, recompile, then seed (the fail-safe
  /// convention — rejection leaves the instance exactly as it was). Values
  /// outside 0–100 reject the whole seed, never clamped (validate-once, the
  /// definition-side posture); an out-of-range index changes nothing.
  ///
  /// **Per-kind (SIM-106)**: a threat placement carries health and fatigue
  /// only — threats have no \c PsychologyState, so a non-zero \c fear on a
  /// threat placement's seed is refused (the honest failure: the seed would
  /// apply nothing to a component that does not exist). Character placements
  /// are unchanged: the full fear/health/fatigue triple.
  ///
  /// \return \c Status::kOk when the seed is stored and applied; \c
  ///   Status::kFailure when the placement is missing, unspawned, a value
  ///   is invalid, or a threat placement carries fear.
  Status seedState(std::size_t placementIndex, const AgentStateSeed &seed);

  // --- Objective authoring (SIM-093) ----------------------------------------

  /// \brief Author an objective onto a placement's spec (SIM-093).
  ///
  /// The spec is the source of truth: the objective joins \c objectives in
  /// authored order — export writes \c instances[] from it, and every
  /// compile re-issues it into the world (pass 2). Validation mirrors the
  /// loader: the label non-empty and unique within the instance, the type
  /// from the closed five-kind vocabulary, the target paired with the
  /// type exactly (\c targetPairsWithType — moveToLocation takes a room,
  /// follow an instance, investigate a point, stay and hide none). The UI cannot
  /// emit a mismatch; the check is defence in depth, and a rejection
  /// leaves the spec exactly as it was.
  ///
  /// The **world mirror** applies when the placement is spawned (\c
  /// spawned && a valid character && a world): the objective inserts into
  /// the manager now, through the session's own issuance path and the
  /// same target resolution as pass 2 (room by name through the buffer's
  /// rooms and \c report().roomIds, instance by label through the
  /// spawned placements, point coordinates as-is), and \c objectiveIds
  /// stays index-parallel. A resolution or insertion failure flags \c
  /// objectiveError (keep-and-flag — the first failure wins, the spec
  /// keeps the objective, the next compile retries). An unspawned
  /// placement is spec-only: the objective lands at the next compile,
  /// like the definition edits. \c buffer resolves the room names — the
  /// same dependency \c apply carries.
  ///
  /// \return \c Status::kOk when the objective joins the spec (the mirror
  ///   may flag — that is not a failure of the authoring act); \c
  ///   Status::kFailure when the index is out of range or the objective
  ///   fails validation (nothing touched).
  Status addPlacementObjective(const EditBuffer &buffer,
                               std::size_t placementIndex,
                               scenario::Objective objective);

  /// \brief Remove one authored objective by index (SIM-093).
  ///
  /// Drops the spec entry and its index-parallel \c objectiveIds slot.
  /// When the placement is spawned and the slot holds an issued id, the
  /// manager's holding goes too — abandoned \c kExplicit (the holder, the
  /// session, ended it deliberately; the manager erases the holding).
  /// Best-effort: an id the manager no longer holds (a refused issuance,
  /// a dead owner) has nothing to remove — the spec drop is authoritative
  /// and the next compile re-issues from the spec either way.
  ///
  /// Assertions referencing a removed objective are **not** auto-removed:
  /// the held document does not edit on removal, and the export refuses
  /// danglings (the same posture as \c removeAgent). The compile record
  /// (\c objectiveError) clears when it named the removed objective or
  /// when nothing is held anymore.
  ///
  /// \return \c Status::kOk when the objective left the spec; \c
  ///   Status::kFailure when either index is out of range (nothing
  ///   removed).
  Status removePlacementObjective(std::size_t placementIndex,
                                  std::size_t objectiveIndex);

  // --- Authored relationships (SIM-076) --------------------------------------
  //
  // Directed relationships between placed agents: session state, never
  // serialised. Pair specs ({ fromPlacement, toPlacement, dimension,
  // value }) are applied through the relationship module's single write
  // path (\c applyRelationshipDelta) only — (target − current) deltas,
  // clamped, announced by \c RelationshipChanged, never a direct map
  // write — and re-applied at every recompile like seeds (the fresh-run
  // model). Placement indices re-index exactly like the placements
  // themselves: pairs touching a removed placement drop (the keep-and-flag
  // rule's "drop" arm, mirrored library-side); the survivor's live map is
  // cleaned by the relationship cleanup subscriber (\c installRelationships,
  // installed per apply) at the next resolve, and \c findRelationship's
  // target-liveness re-check keeps queries honest until then.

  /// \brief The relationship pair specs, in authoring order.
  ///
  /// One spec per (from, to, dimension) triple (\c setRelationship
  /// upserts). Read-only here — edits go through \c setRelationship, which
  /// keeps the specs and the live maps in step.
  const std::vector<RelationshipSpec> &relationships() const noexcept {
    return relationships_;
  }

  /// \brief Author one directed relationship dimension (SIM-076).
  ///
  /// Upserts the (from, to, dimension) spec and applies the authored value
  /// to the live pair immediately — through the module's single write path
  /// only ((target − current) deltas via \c applyRelationshipDelta;
  /// \c RelationshipChanged rides the bus as designed). The spec survives
  /// recompiles: every recompile re-applies the pair, like seeds.
  ///
  /// Requires **both** placements spawned — the strict contract SIM-075
  /// established, extended to pairs: an unspawned endpoint refuses without
  /// world contact, spec untouched (fix the room, recompile, then author).
  /// A self-pair (from == to) and the sentinel dimension (\c kCount) are
  /// rejected — \c applyRelationshipDelta rejects them too; refusing here
  /// keeps the spec list free of entries that could never apply. Values
  /// outside 0–100 reject the whole write, never clamped (validate-once,
  /// the definition-side posture); an out-of-range index changes nothing.
  ///
  /// **Kinds (SIM-106)**: the holder must be a character (only characters
  /// own a \c RelationshipMap — the core's holder guard); the target may be
  /// a character **or a threat** (SIM-103 widened the core's target guard to
  /// the agent domain — a threat feels nothing, but it can be felt toward).
  /// A threat holder is refused here exactly as \c applyRelationshipDelta
  /// would refuse it.
  ///
  /// \return \c Status::kOk when the spec is stored and applied; \c
  ///   Status::kFailure when an index is missing, an endpoint is unspawned,
  ///   the holder is a threat, the pair is a self-pair, the dimension is the
  ///   sentinel, or the value is invalid.
  Status setRelationship(std::size_t fromPlacement, std::size_t toPlacement,
                         RelationshipDimension dimension,
                         RelationshipValue value);

  /// \brief The value the holder feels toward the target on one dimension
  /// (SIM-076's read-back helper, over \c findRelationship).
  ///
  /// Resolves both placement indices to their live characters and answers
  /// the world's own answer: \c nullopt for an **absent pair** (absence *is*
  /// neutral — the lazy-entry rule; callers that want the neutral value
  /// construct \c Relationship::neutral(), the \c findRelationship posture)
  /// and for every fail-safe step (no world, out-of-range index, the
  /// sentinel dimension, unspawned endpoint — the target's liveness re-check
  /// keeps it honest if an agent is removed). \c nullopt never means an
  /// error: it is the honest answer for "nothing authored here yet".
  std::optional<RelationshipValue> relationshipValue(
      std::size_t fromPlacement, std::size_t toPlacement,
      RelationshipDimension dimension) const;

  /// \brief Remove a placement: destroy its entity (if live) and drop the spec.
  ///
  /// Out-of-range index is a no-op failure. Destroying the entity removes its
  /// components (including \c Senses, so it stops observing / being observed)
  /// and fires \c EntityDestroyed. Relationship specs touching the removed
  /// placement drop and later indices decrement (SIM-076's re-index rule,
  /// mirrored like the placements').
  Status removeAgent(std::size_t placementIndex);

  /// \brief Re-index placements after \c EditBuffer::removeRoom.
  ///
  /// Mirrors the buffer's door rule: placements in the removed room are
  /// dropped, placements in later rooms have their \c bufferRoom decremented.
  /// Relationship specs re-index the same way (SIM-076): pairs touching a
  /// dropped placement drop, later indices remap. Touches only the specs —
  /// the current world's entities are rebuilt on the next \c apply.
  void onRoomRemoved(std::size_t removedRoomIndex);

  // --- Authored character definitions (SIM-074) ------------------------------
  //
  // Session state — never serialised (the blueprint v1 format is rooms +
  // doors only). Definitions are authored here and registered into the
  // world's catalog at the next apply, in session order; placements
  // reference them by **session index**, so edits land in the next Apply &
  // compile and every recompile re-spawns each agent from the (possibly
  // edited) definition. The shared Observer definition stays the fallback:
  // a placement without an authored definition spawns from it, exactly as
  // before SIM-074.

  /// \brief The authored definitions, in session order.
  ///
  /// The index into this list is what placements carry (\c
  /// AgentPlacement::definition). Tombstoned (deleted) entries stay in
  /// place — indices never shift — flagged \c deleted; consumers skip them.
  const std::vector<CharacterDefinitionSpec> &
  characterDefinitions() const noexcept {
    return definitions_;
  }

  /// \brief Author a character definition.
  ///
  /// Session state: works before compiling; the definition joins the
  /// world's catalog at the next apply, in session order (deterministic
  /// ids). Validation is validate-once (\c AttributeSet / \c
  /// PersonalityDefinition's posture): an empty name, an attribute outside
  /// [0, 100] or a trait outside [-100, +100] rejects the whole
  /// definition — nothing is appended, and out-of-range input is never
  /// clamped.
  ///
  /// \return the session index of the new definition, or \c nullopt when
  ///   the definition was rejected.
  std::optional<std::size_t>
  addCharacterDefinition(std::string name,
                         const std::array<AttributeValue, kAttributeCount>
                             &attributes,
                         const std::array<PersonalityTendency,
                                          kPersonalityTraitCount> &traits);

  /// \brief Replace an existing definition's name and values.
  ///
  /// Re-validates with the same rules as \c addCharacterDefinition; a
  /// rejection leaves the old definition untouched. In-use definitions
  /// edit freely — placements reference the index, so the edit lands in
  /// the next apply (from then on every agent spawns from the edited
  /// definition; the current world keeps the old one until then — the
  /// catalog is immutable per world).
  ///
  /// \return false when the index is out of range, the definition is
  ///   deleted, or the input is rejected.
  bool updateCharacterDefinition(
      std::size_t index, std::string name,
      const std::array<AttributeValue, kAttributeCount> &attributes,
      const std::array<PersonalityTendency, kPersonalityTraitCount> &traits);

  /// \brief Remove a definition.
  ///
  /// Refuses (\c Status::kFailure) when any placement references the
  /// definition — remove or re-place its agents first — and when the
  /// index is out of range or the definition is already deleted. Removal
  /// tombstones the slot: the index stays valid for the list's lifetime
  /// (placements' references never shift), no world definition is issued,
  /// and \c placeAgent rejects the index.
  Status removeCharacterDefinition(std::size_t index);

  /// \brief How many placements reference a definition (deletion's guard).
  ///
  /// Counts specs whose \c definition is \c index, spawned or not. An
  /// out-of-range index answers 0.
  std::size_t characterDefinitionUseCount(std::size_t index) const noexcept;

  // --- Authored threat definitions (SIM-106) --------------------------------
  //
  // The threat analogue of the character-definition section above, and the
  // same doctrine: session state — never serialised into the blueprint (the
  // blueprint v1 format is rooms + doors; threats ride in scenarios).
  // Definitions are authored here and registered into the world's catalog
  // at the next apply as the \c ThreatDefinition variant (\c spawnThreat
  // validates against it), in session order; threat placements reference
  // them by **session index** (\c AgentPlacement::isThreat picks the pool),
  // so edits land in the next Apply & compile and every recompile re-spawns
  // each threat from the (possibly edited) definition. Threats have no
  // shared fallback definition — a threat placement must name one (unlike
  // characters, whose no-definition placement spawns from the Observer).

  /// \brief The authored threat definitions, in session order.
  ///
  /// The index into this list is what threat placements carry (\c
  /// AgentPlacement::definition, \c isThreat placements). Tombstoned
  /// (deleted) entries stay in place — indices never shift — flagged
  /// \c deleted; consumers skip them.
  const std::vector<ThreatDefinitionSpec> &
  threatDefinitions() const noexcept {
    return threatDefinitions_;
  }

  /// \brief Author a threat definition.
  ///
  /// Session state: works before compiling; the definition joins the
  /// world's catalog at the next apply as the \c ThreatDefinition variant,
  /// in session order (deterministic ids). Validation is validate-once
  /// (the character trio's posture, extended to the threat's fields): an
  /// empty name, an attribute outside [0, 100], a sense range that is not
  /// finite and non-negative, a priority scale that is not finite, or an
  /// attack damage outside [0, 100] / accuracy that is not finite and
  /// non-negative rejects the whole definition — nothing is appended, and
  /// out-of-range input is never clamped. The \c kAvoidArea slot of
  /// \c priorityScale stays at the neutral value (the format refuses that
  /// scale by name — the deferred objective type).
  ///
  /// \return the session index of the new definition, or \c nullopt when
  ///   the definition was rejected.
  std::optional<std::size_t>
  addThreatDefinition(std::string name,
                      const std::array<AttributeValue, kAttributeCount>
                          &attributes,
                      const ThreatCapabilities &capabilities,
                      const ThreatSenses &senses,
                      const std::array<float, kObjectiveTypeCount>
                          &priorityScale,
                      const ThreatAttackProperties &attack);

  /// \brief Replace an existing threat definition's name and values.
  ///
  /// Re-validates with the same rules as \c addThreatDefinition; a
  /// rejection leaves the old definition untouched. In-use definitions edit
  /// freely — placements reference the index, so the edit lands in the next
  /// apply (from then on every threat spawns from the edited definition;
  /// the current world keeps the old one until then — the catalog is
  /// immutable per world).
  ///
  /// \return false when the index is out of range, the definition is
  ///   deleted, or the input is rejected.
  bool
  updateThreatDefinition(std::size_t index, std::string name,
                         const std::array<AttributeValue, kAttributeCount>
                             &attributes,
                         const ThreatCapabilities &capabilities,
                         const ThreatSenses &senses,
                         const std::array<float, kObjectiveTypeCount>
                             &priorityScale,
                         const ThreatAttackProperties &attack);

  /// \brief Remove a threat definition.
  ///
  /// Refuses (\c Status::kFailure) when any placement references the
  /// definition — remove or re-place its threats first — and when the index
  /// is out of range or the definition is already deleted. Removal
  /// tombstones the slot: the index stays valid for the list's lifetime
  /// (placements' references never shift), no world definition is issued,
  /// and \c placeAgent rejects the index.
  Status removeThreatDefinition(std::size_t index);

  /// \brief How many placements reference a threat definition (deletion's
  /// guard).
  ///
  /// Counts threat specs whose \c definition is \c index, spawned or not.
  /// An out-of-range index answers 0.
  std::size_t threatDefinitionUseCount(std::size_t index) const noexcept;

  // --- M3 state reads (SIM-077) ----------------------------------------------
  //
  // Copy-value read helpers over the M3 runtime state (psychology,
  // condition, relationships) and the authored properties, keyed by
  // placement index — the generatedCandidates copy pattern (the shell may
  // hold results across frames safely). All fail safe: an uncompiled
  // session, an out-of-range index, an unspawned placement or a
  // registry-dead agent answers nullopt (or the empty vector) — never
  // a crash, never a dressed-up guess. The editor stays a pure consumer of
  // the public core API (\c findPsychologyState / \c fearFraction, \c
  // findPhysicalCondition, \c findRelationshipMap, the \c
  // CharacterState::definition → \c AgentCatalog chain); these are the read
  // surface the State panel (SIM-078), the viewport rendering (SIM-079)
  // and the range fix (SIM-080) read through.
  //
  // **Kind-aware honesty (SIM-106)**: a threat placement reads through the
  // same helpers, and the answers are the kind's own — condition reads
  // (threats carry a \c PhysicalCondition) and the relationship targets a
  // threat answers as any other target; psychology, the relationship
  // holder surface, the personality half of the authored readout and the
  // detection-gate perception range answer the honest "not applicable"
  // (nullopt / empty) for threats, because the component or formula
  // genuinely does not exist for the kind — never a dressed-up zero.

  /// \brief \c placementIndex's live psychology: the fear value and its
  /// [0, 1] fraction (SIM-077).
  ///
  /// Resolved through \c findPsychologyState / \c fearFraction. \c
  /// nullopt at every fail-safe step (no world, out-of-range index,
  /// unspawned placement, registry-dead agent, missing component —
  /// unreachable for a spawned character, answered honestly) — and for a
  /// **threat placement** (SIM-106): threats carry no \c PsychologyState,
  /// so fear is not applicable, and the honest answer is nullopt.
  std::optional<AgentPsychologyReadout>
  agentPsychology(std::size_t placementIndex) const;

  /// \brief \c placementIndex's live physical condition: health and
  /// fatigue (SIM-077).
  ///
  /// Resolved through \c findPhysicalCondition; the same fail-safe
  /// contract as \c agentPsychology. Kind-agnostic (SIM-106): both agent
  /// kinds carry a \c PhysicalCondition, so threats read health and
  /// fatigue through this surface exactly as characters do.
  std::optional<AgentConditionReadout>
  agentCondition(std::size_t placementIndex) const;

  /// \brief \c placementIndex's agent's relationships toward every other
  /// spawned placement (SIM-077).
  ///
  /// One entry per other spawned placement, in placement-index order: a
  /// materialised pair answers its stored values, an absent pair answers
  /// neutral (the all-zero fill — the lazy-entry rule; absence *is*
  /// neutral). Unspawned targets are not agents of the current world and
  /// answer no entry. The empty vector at every fail-safe step (no world,
  /// out-of-range index, unspawned holder, registry-dead holder, missing
  /// component) — and whenever the holder has no other spawned placement.
  ///
  /// **Kinds (SIM-106)**: the holder must be a character (only characters
  /// own a \c RelationshipMap) — a threat placement answers the empty
  /// vector, the honest "not applicable". Targets may be characters **or
  /// threats** (SIM-103 widened the core's target guard): a threat target
  /// reads through the same surface, its \c target field carrying the
  /// agent-domain token.
  ///
  /// Like \c generatedCandidates, treat the result as a per-frame query:
  /// a \c removeAgent re-indexing between frames can make a held copy's
  /// \c targetPlacement stale (memory-safe — the copy pattern's promise;
  /// only the index's meaning degrades), so the shell re-queries per frame.
  std::vector<AgentRelationshipReadout>
  agentRelationships(std::size_t placementIndex) const;

  /// \brief \c placementIndex's agent's authored properties (SIM-077).
  ///
  /// Attributes + personality resolved through the public definition
  /// chain: the agent's \c CharacterState::definition reference through
  /// the current world's \c AgentCatalog. An Observer agent answers the
  /// neutral properties (the Observer definition's own content) until
  /// SIM-074 authors a definition and the agent re-spawns from it.
  /// \c nullopt at every fail-safe step (no world, out-of-range index,
  /// unspawned placement, registry-dead agent, unresolved definition) —
  /// and for a **threat placement** (SIM-106): the readout's personality
  /// half does not exist for the kind, and dressing it up as data would
  /// misrepresent it; a threat's authored properties read through the
  /// definition spec (\c threatDefinitions()[\c placement.definition]) —
  /// session state, no world required.
  std::optional<AgentAuthoredReadout>
  agentAuthoredProperties(std::size_t placementIndex) const;

  /// \brief \c placementIndex's agent's effective perception range against
  /// a **neutral-stealth target** (SIM-080).
  ///
  /// The detection gate's own calculation: \c effectivePerceptionRange —
  /// the function \c detectSameRoom reads — with the agent's awareness
  /// through the central resolver (\c attributeFractionsOf: the definition
  /// chain the agent spawned from, fail-closed to neutral where it cannot
  /// resolve) and stealth held at neutral, where the target term is
  /// \c × 1.0f exactly. The per-pair stealth dependence cannot collapse
  /// into one circle honestly; the neutral-target baseline is the honest
  /// single-circle answer (the plan-route preview's "honest approximation"
  /// posture). At awareness 50 the result is \c kPerceptionRange
  /// bit-exactly (the shipped neutral anchor), so a neutral or Observer
  /// agent's circle renders exactly as the bare constant's. \c nullopt at
  /// every fail-safe step (no world, out-of-range index, unspawned
  /// placement, registry-dead character) — the battery's contract. Unlike
  /// the component reads above there is no missing-component step:
  /// awareness lives in the definition chain, so the resolver's
  /// fail-closed neutral is the fail-safe.
  ///
  /// **Threats (SIM-106)**: nullopt — the formula is the character
  /// detection gate's own calculation, and a threat's perception is its
  /// authored sensory configuration (\c ThreatSenses: vision/hearing
  /// flags and ranges), not an awareness-scaled circle. The rendering
  /// surface reads a threat's sight from its definition's senses.
  std::optional<float>
  agentEffectivePerceptionRange(std::size_t placementIndex) const;

  // --- Perception (time-less probe) ------------------------------------------

  /// \brief Run one perception step: \c updatePerception + resolve + collect.
  ///
  /// Requires a compiled world (no-op otherwise). Clears the collector, runs
  /// the real system, resolves the bus so \c ObservationMade reaches the
  /// collector, and bumps the generation. Perception consumes no time, so
  /// repeated steps re-emit the same observations (SIM-013 D4); each step
  /// replaces the displayed set. This is the **time-less probe** — the UI's
  /// stepping unit is \c stepTurn (one canonical turn, SIM-016); this method
  /// remains for consumers that want to sample perception without advancing
  /// the clock. Note it does not run the movement or knowledge systems.
  void stepPerception();

  /// \brief The observations from the latest \c stepPerception or
  /// \c stepTurn (whichever ran last).
  const std::vector<Observation> &observations() const noexcept {
    return collector_.observations();
  }

  /// \brief How many \c stepPerception calls have run since the last \c apply.
  int generation() const noexcept { return generation_; }

  // --- Turns (SIM-016) -------------------------------------------------------

  /// \brief Run one canonical turn: the Scheduler's step lifecycle over the
  /// session's scheduler — movement, perception and the knowledge prune in
  /// the canonical order, then event resolution (the \c
  /// installSimulationSystems recipe).
  ///
  /// Requires a compiled world (no-op otherwise). This is the turn phase
  /// walk (\c runUntilPhase(5)) run to completion: if a walk is already in
  /// progress it **completes that turn** (the remaining phases), otherwise
  /// it starts a fresh one — so one call is one turn's worth of work and
  /// never two drivers on one world. A fresh turn clears the observation
  /// collector and the turn log and bumps the turn count. Simulation time
  /// advances by one scheduler step per turn, so knowledge ages, movement
  /// budgets and belief staleness all behave as in the core simulation.
  void stepTurn();

  /// \brief How many turns have been started since the last \c apply. Each
  /// \c stepTurn — and each phase-walk run method that begins a new turn —
  /// counts once; completing an in-progress walk does not.
  int turnCount() const noexcept { return turnCount_; }

  /// \brief The turn log entries from the latest \c stepTurn, in delivery
  /// order (movement completions/interruptions, room entries, order
  /// rejections).
  ///
  /// The log is cleared at the start of every \c stepTurn, so it holds
  /// exactly the latest turn's deliveries. Events queued between turns (an
  /// \c EntityCreated from placing) are
  /// delivered at the next resolution — which a \c stepPerception probe's
  /// resolve also performs, delivering into this log without clearing it;
  /// the next \c stepTurn then clears it like any other turn's entries.
  const std::vector<TurnEventCollector::Entry> &turnLog() const noexcept {
    return turnLog_.entries();
  }

  // --- Turn phase walk (the editor's turn-mechanics view) ------------------
  //
  // A canonical turn is the Scheduler's step lifecycle run to completion
  // (\c stepTurn). These methods drive that same lifecycle **phase by
  // phase** — the blueprint editor's turn panel — over one
  // \c Scheduler::StepCursor: run the turn's next substep, or fast-forward
  // to a phase (or, inside phase 4, to a single system). The walk is the
  // same code path \c stepTurn uses (the cursor is what \c step() runs),
  // so a fully walked turn is bit-identical to a stepped one.
  //
  // The walk never rewinds: a substep that has run cannot be re-run. The
  // run methods auto-start a new turn when none is active or the last one
  // is complete, so the UI needs no separate "start" action — clicking a
  // phase button from the ready or complete state begins the next turn.

  /// \brief The phase of the turn walk's next substep, 1-based:
  /// 1 = snapshot preparation, 2 = time advancement, 3 = scheduled work,
  /// 4 = system update, 5 = event resolution. \c 0 when no walk has been
  /// started since the last \c apply (the panel's "ready" state); \c 6
  /// when the current walk is complete (every substep ran, or a phase-2
  /// time failure spent it).
  ///
  /// The UI's stepping state: with the walk active, a phase button is
  /// *past* below \c walkPhase() (disabled — no rewind), *next* at it,
  /// *ahead* above it (fast-forward). Inactive (0 or 6) leaves every phase
  /// button enabled — a click starts the next turn.
  int walkPhase() const noexcept;

  /// \brief True when a turn walk is active — started and with substeps
  /// left (not complete).
  bool walkActive() const noexcept;

  /// \brief True when the current turn walk has run every substep (or was
  /// spent by a phase-2 time failure). False when no walk has started.
  bool walkComplete() const noexcept;

  /// \brief The phase-4 width — how many systems the system update runs
  /// (\c installSimulationSystems registers six). The scheduler's current
  /// registration count, so it is meaningful before the first turn too.
  std::size_t walkSystemCount() const noexcept;

  /// \brief How many phase-4 systems the current walk has run (0 ..
  /// \c walkSystemCount()). \c 0 when no walk has started; the full count
  /// once the walk is through (or past) phase 4.
  std::size_t walkSystemsDone() const noexcept;

  /// \brief The scheduled tasks due now — what the next phase 3 (Scheduled
  /// work) would run, in run order. Empty without a world or scheduler, or
  /// when nothing is due. The shipped simulation never schedules tasks (the
  /// queue is an extension point), so this is empty in practice; it exists
  /// so the Turn view can show phase 3's contents.
  std::vector<Scheduler::ScheduledTaskInfo> dueScheduledTasks() const;

  /// \brief Run the turn walk's next substep — one phase, or one system
  /// when the walk is inside phase 4.
  ///
  /// Auto-starts a new turn when none is active or the last is complete —
  /// the walk only ever moves forward, never back into a finished turn.
  /// Returns \c Status::kOk when a substep ran; the phase-2 time-failure
  /// status — which spends the walk — otherwise; \c Status::kFailure when
  /// there is no world.
  Status runNextSubstep();

  /// \brief Run substeps until `phase` (1..5) is complete — the
  /// fast-forward. Earlier phases run in order (phase 4 runs all of its
  /// systems); the walk stops once `phase` is done.
  ///
  /// Auto-starts a new turn when none is active or complete. A no-op
  /// (\c kOk, nothing runs) when `phase` is already past — no rewind —;
  /// \c kFailure when `phase` is out of range or there is no world. A
  /// phase-2 failure spends the walk and is returned.
  Status runUntilPhase(int phase);

  /// \brief Run the phase-4 systems up to and including `index`
  /// (registration order) — the expandable system update's fast-forward.
  /// Runs the earlier phases first when the walk has not reached phase 4.
  ///
  /// Auto-starts a new turn when none is active or complete. A no-op
  /// (\c kOk) when `index` is already run (no rewind) or the walk is past
  /// phase 4; \c kFailure when `index` is out of range or there is no
  /// world.
  Status runSystemThrough(int index);

  // --- Navigation (SIM-011): the planner's route/cost source ---------------

  /// \brief The navigation graph of the current world, built at apply time.
  ///
  /// An empty graph when not compiled — the fail-safe answer, the same
  /// posture as \c AppState::env(). The graph is rebuilt with every world,
  /// exactly like the environment it is built from.
  const NavigationGraph &nav() const noexcept;

  // --- The M2 decision surface (SIM-018–025) --------------------------------
  //
  // Wants, the decision chain and the planner, driven explicitly by the
  // editor. Every method resolves a placement index to its character and
  // fails safe — an uncompiled session or an unspawned placement answers
  // the invalid/empty outcome of the underlying API, never UB and never a
  // crash. The simulation runs none of this automatically (that is SIM-028's
  // integration), so the editor drives the stages explicitly and reads every
  // intermediate value: that is the point — "what does the agent want, and
  // how did it come to that decision" is answerable stage by stage.

  /// \brief Plan actions for a placement's objective (SIM-025).
  ///
  /// Assembles a \c PlanningContext from the session's own world, nav graph
  /// and the placement's character, and runs \c GOAPPlanner::plan — a pure
  /// function, so this writes nothing and fires nothing. An uncompiled
  /// session or an unspawned/invalid placement answers \c kInvalidContext
  /// with \c kUnknownAgent (the planner's fail-safe invalid-token outcome).
  ///
  /// The search bounds are the agent's own (SIM-085): \c
  /// planningBoundsFor(placementIndex) resolves the intelligence-scaled
  /// reach through the shipped public rule — the same bounds the plan
  /// manager's context construction applies — so the probe shows the plan
  /// the runtime planner would produce, and nothing more.
  PlanResult planFor(std::size_t placementIndex, ObjectiveType type,
                     const ObjectiveTarget &target,
                     ObjectiveId objectiveId = {});

  /// \brief The search bounds \c placementIndex's agent plans under
  /// (SIM-085).
  ///
  /// The plan manager's own composition over the public API: the agent's
  /// intelligence fraction through \c attributeFractionsOf (fail-closed
  /// neutral on every miss), then \c planningBoundsFor (shrink-only,
  /// constexpr — the default caps at or above neutral). Not a
  /// re-derivation: the same two public calls, in the same order, as
  /// \c plan_manager.cpp's context construction. The fail-safe answers —
  /// no world, an unspawned/invalid placement, a registry-dead character —
  /// are the default caps, which is exactly what the fail-closed neutral
  /// resolution gives (neutral *is* the default branch), so the two
  /// answers never diverge.
  PlanningBounds planningBoundsFor(std::size_t placementIndex) const;

  /// \brief Run the personal-objective generator for
  /// \c placementIndex's agent (the selected agent's rules over its own
  /// fresh beliefs — per-agent, like the rest of the pipeline).
  ///
  /// A no-op without a world or a spawned agent (the core entry point's
  /// fail-safe). The pool is a per-run hand-off, scoped to this agent: a
  /// run rebuilds this agent's pool entry and leaves every other agent's
  /// holdings and pool entry untouched. (The per-turn system — Step turn —
  /// still generates world-wide; that is SIM-020's design, not this
  /// button's.)
  void runGeneration(std::size_t placementIndex);

  /// \brief \c placementIndex's generated-but-uncommitted candidates,
  /// copied (SIM-020's fail-safe query).
  ///
  /// The pool hands out pointers valid only until the next generation run;
  /// the session copies within the window so the shell can hold the result
  /// across frames safely. Empty for an unspawned placement or no world.
  std::vector<ObjectiveCandidate> generatedCandidates(
      std::size_t placementIndex) const;

  /// \brief \c placementIndex's evaluation set — held + generated, after
  /// the three filters (SIM-021's const half).
  ///
  /// The empty set for an unspawned placement or no world (the collect
  /// itself is fail-safe); holdings and pool are untouched.
  ObjectiveCandidateSet collectCandidates(std::size_t placementIndex) const;

  /// \brief Utility scores for a collected set, through the placement's
  /// real decision context (SIM-084; default terms).
  ///
  /// The staged probe scores through \c placementIndex's agent state exactly
  /// as the chain tier does (\c runDecisionSelection): the context resolves
  /// fear (\c fearFraction), the authored attribute set, personality and
  /// physical condition — each fail-closed to neutral/healthy on a miss, the
  /// chain's own doctrine — and the relationship toward each candidate's
  /// target **per candidate** (\c findRelationship over an \c EntityTarget's
  /// agent; neutral for every other target and every absent pair). The
  /// chain's resolver is \c .cpp-local, so \c editor_lib mirrors it over the
  /// same public query — the invariant being mirrored, "absence *is*
  /// neutral" (the lazy-entry rule), is documented core contract
  /// (\c EvaluationContext::towardTarget), not an implementation detail.
  /// Scoring loops the public \c scoreObjective overloads in the mirror's
  /// own order — held slots first, then generated production order,
  /// index-aligned (the SIM-022 mirror contract preserved).
  ///
  /// The placement-keyed signature replaces the pure-value one on purpose:
  /// a pure signature invited the lying probe — the panel's Score stage
  /// contradicting the decision the same world actually makes, because the
  /// turn's real chain resolves the context and the probe did not. The
  /// staleness case the pure signature existed for is the panel's
  /// clean-compile gate's; and a set collected against an older compile
  /// scores safely anyway — every context resolution is fail-closed, so
  /// stale entity references answer neutral rather than crash.
  ///
  /// \return the scored set, index-aligned with \c set. Without a world, or
  /// for an out-of-range or unspawned placement, the context cannot resolve
  /// and the answer is the fail-closed neutral context itself —
  /// bit-identical to \c scoreObjectiveSet(set), the chain's own miss
  /// behaviour; never a crash and never a dressed-up guess.
  ObjectiveScoreSet scoreCandidates(std::size_t placementIndex,
                                    const ObjectiveCandidateSet &set) const;

  /// \brief The per-candidate affinity pull the staged Score resolves
  /// (SIM-084's display side).
  ///
  /// The relationship toward \c target's agent through the same mirror the
  /// scoring uses (\c relationshipTowardTarget over \c findRelationship),
  /// then the scorer's public \c relationshipAffinityPull — the shell
  /// displays it, never re-derives it (the thin-shell rule; a shell-side
  /// copy of the resolution would drift silently if the mirror's policy
  /// ever changed).
  ///
  /// \return \c nullopt when there is no relationship to consult — a
  ///   non-entity target, or a placement/world that cannot resolve (the
  ///   registry-dead character included: the read never answers from a dead
  ///   entity's ghosts). An **absent pair is neutral** — pull \c 0.0f, the
  ///   documented rule (the lazy-entry invariant) — never \c nullopt.
  std::optional<float> affinityPull(std::size_t placementIndex,
                                    const ObjectiveTarget &target) const;

  /// \brief A selection decision over a scored set (SIM-023; default
  /// terms). Pure over the values — no world involved.
  SelectionDecision selectCandidates(const ObjectiveCandidateSet &set,
                                     const ObjectiveScoreSet &scored) const;

  /// \brief Commit a decision for a placement through the manager
  /// (SIM-023's mutating half).
  ///
  /// A committed or retained outcome publishes \c ObjectiveSelected (the bus
  /// delivers it at the next resolve — \c stepTurn or \c stepPerception).
  /// \c kFailed for an unspawned placement or no world — the same coarse
  /// outcome the manager's own rejections answer.
  SelectionCommitResult commitDecision(std::size_t placementIndex,
                                       const SelectionDecision &decision);

  /// \brief Run the full chain for a placement — sweep → collect → score →
  /// select → commit (SIM-023's per-agent composition).
  ///
  /// Returns the decision the chain landed on (committed, retained or
  /// \c kNoCandidates). The world-wide sweep walk is not here (SIM-028's
  /// billing); like the core composition, nothing is wired into a turn.
  ///
  /// SIM-086: the chain runs in its **traced form** and the pipeline record
  /// rides the world's diagnostics store — the editor's full-chain run is a
  /// decision that happened, and the store is where what-happened lives (the
  /// decision loop's per-turn records are untouched: they record the turn's
  /// chain, this records the button's). The record lands only for a
  /// character that is **in the world** — the same liveness gate the read
  /// surface keeps: an unspawned placement or an out-of-range index answers
  /// the fail-safe outcome (\c kNoCandidates / an empty decision) and
  /// records nothing, and neither does a registry-dead character (its token
  /// stays valid under a stale spec, but a record written for it would be
  /// orphaned history \c diagnosticsFor refuses).
  SelectionDecision runDecisionChain(std::size_t placementIndex);

  /// \brief Insert an objective into a placement's holdings (SIM-018/019).
  ///
  /// The editor's manual issuance — the source is \c kPlayer (an external
  /// intent, the category a player order lands in; SIM-028's interpreter is
  /// the shipped producer of that category). The manager validates owner,
  /// kind/target pairing and target validity, and publishes
  /// \c ObjectiveStarted on insertion. An invalid placement answers
  /// \c kInvalidOwner (its character is the invalid token).
  ObjectiveInsertResult issueObjective(std::size_t placementIndex,
                                       const ObjectiveDefinition &definition,
                                       const ObjectiveTarget &target,
                                       float priority, ObjectiveId &out);

  /// \brief \c placementIndex's holdings — the manager's set query.
  ///
  /// Null for an unspawned placement, no world, a dead owner, or an agent
  /// holding nothing (erase-on-empty makes the last two the same fact).
  /// Pointer stability: valid until that agent's holdings change — query
  /// per frame, never cache across mutations.
  const ObjectiveSet *holdings(std::size_t placementIndex) const;

  // --- The why-log (SIM-086) ------------------------------------------------
  //
  // The SIM-029 diagnostics store — the per-agent record timeline — read
  // through the session. The store owns the records; the session copies
  // them by value within the store's documented read window (the
  // generatedCandidates pattern) so the shell may hold a snapshot across
  // frames safely. The editor stays a pure consumer of the public core
  // API: \c world.diagnostics()'s query surface, untouched.

  /// \brief \c placementIndex's agent's diagnostic records, **newest
  /// first** — a copy-value snapshot of the agent's ring (SIM-086).
  ///
  /// The store's \c history() hands out references valid only until the
  /// agent's next append evicts them, or until the ring is cleared (the
  /// documented read window), so the session copies the records by value
  /// — the generatedCandidates pattern — and reverses them into newest-
  /// first display order (the store appends oldest-first; the turn log's
  /// convention). Like \c agentRelationships, treat the result as a
  /// per-frame query: the copy is memory-safe across a later append (the
  /// copy pattern's promise), but a held snapshot is a snapshot — the
  /// store's ring is the live timeline.
  ///
  /// The guard is \c liveCharacter, the SIM-077 read contract: the session
  /// never answers for a registry-dead character's ghosts. (The store keeps
  /// a dead agent's ring until its records age out — SIM-068's lifecycle
  /// territory — but the session's read surface is liveness-gated like
  /// every other read here; through the UI the case is unreachable anyway:
  /// \c removeAgent drops the spec, so the index no longer resolves.) An
  /// agent with no history answers the empty vector — no records is an
  /// honest answer, not an error — and so does every fail-safe step (no
  /// world, out-of-range index, unspawned placement, registry-dead
  /// character).
  std::vector<DiagnosticRecord>
  diagnosticsFor(std::size_t placementIndex) const;

  /// \brief Drop \c placementIndex's agent's diagnostic records (SIM-086's
  /// test seam).
  ///
  /// Mirrors the store's own \c clear(CharacterId) — idempotent, and
  /// **behaviourally safe**: the store is write-only with respect to the
  /// simulation (SIM-029 D7 — no decision function reads it), so clearing
  /// changes no future behaviour, only the readable history. The same
  /// \c liveCharacter guard as \c diagnosticsFor: an unspawned, dead or
  /// out-of-range placement refuses without world contact (the store's
  /// own surface remains for direct tests). No UI button — the 64-record
  /// ring self-evicts (\c kDefaultDiagnosticRecordCap).
  void clearDiagnostics(std::size_t placementIndex);

 private:
  /// \brief Re-spawn every placement spec into the current world (after
  /// apply), and re-issue every scenario objective behind it (SIM-089).
  ///
  /// Two passes over the specs: spawn + seed first (a follow objective can
  /// name an instance that is already in the world, whatever the
  /// declaration order), then the objectives — the runner's §6→§7 ordering.
  /// Scenario placements (a non-empty \c roomName) re-resolve their room
  /// against \c buffer's room names first (the first match — the house
  /// resolution rule; the buffer permits duplicate names, the runner errors
  /// on them); manual placements keep the index discipline untouched. An
  /// objective whose target cannot resolve is flagged on the placement
  /// (\c objectiveError — first failure wins), the rest still attempt.
  void reapplyPlacements(const EditBuffer &buffer);

  /// \brief Re-apply every relationship spec into the current world — after
  /// \c reapplyPlacements, so both endpoints resolve to the fresh tokens
  /// (SIM-076). Specs whose endpoint is unspawned skip: the spec stays (the
  /// keep-and-flag rule's pair mirror) and applies once the endpoint spawns
  /// again.
  void reapplyRelationships();

  /// \brief Write a placement's seed into its live agent through the
  /// controlled paths only (the scenario runner's seeding pattern):
  /// (target − current) deltas via \c applyPsychologyDelta / \c
  /// applyConditionDelta — clamped, announced, never a direct component
  /// write. A zero delta writes nothing (and publishes nothing): a seed
  /// equal to the live value is an honest no-op. The placement carries the
  /// kind (SIM-106): the psychology path is character-domain (a threat's
  /// seed never carries fear), the condition path is agent-domain (both
  /// kinds carry a PhysicalCondition). The caller guarantees the placement
  /// is spawned and the token live.
  void applySeed(WorldState &world, const AgentPlacement &placement);

  /// \brief Write one relationship dimension into a live pair through the
  /// module's single write path (SIM-076): (target − current) delta via \c
  /// applyRelationshipDelta — clamped, announced, never a direct map write.
  /// A fresh world's pair is absent, so the delta is the authored value
  /// itself ("a delta from neutral"); a live pair's delta lands exactly on
  /// it. A zero delta writes nothing (and publishes nothing): absence stays
  /// neutral rather than materialising a stored zero (the lazy-entry rule).
  void applyRelationship(WorldState &world, EntityId from, EntityId to,
                         RelationshipDimension dimension,
                         RelationshipValue value);

  /// \brief Start a new turn's walk when none is active (idle or complete):
  /// clear the collectors, begin a \c Scheduler::StepCursor, bump the turn
  /// count. A no-op when a walk is already active, or without a world /
  /// scheduler. The single place a turn is counted and its collectors
  /// cleared, so \c stepTurn and the phase-walk run methods agree.
  void ensureTurnStarted();

  /// \brief Harvest a completed turn's verdict evidence (SIM-090).
  ///
  /// Called from the walk run methods after every substep: when the
  /// current turn's walk is complete, the turn log's \c ObjectiveCompleted
  /// / \c PlanFailed payloads join the run-lived accumulators (the log
  /// clears per turn; the accumulators live as long as the run — the
  /// runner's recorder spans the run, this mirrors it turn by turn), and
  /// the shared \c PrimaryTracker samples every instance's committed set
  /// against the freshly-built bindings — after the step resolved, the
  /// runner's loop body. Gated: no world, no scenario, no completed walk —
  /// a no-op. Idempotent per turn by construction: the next \c
  /// ensureTurnStarted begins a new walk before any later harvest.
  void harvestCompletedTurn();

  /// \brief The evaluator's instance bindings, built from the current
  /// placements (SIM-090).
  ///
  /// One \c InstanceBindings per \c ScenarioDocument::instances entry, in
  /// document order: the instance's character is the first placement whose
  /// label matches the instance name (the house resolution rule — a
  /// placement the scenario never mentioned can share an instance's label
  /// only after the scenario's own was removed, and then the manual
  /// placement binds honestly), and its objectives map every successfully
  /// issued objective's label to its issued id (\c objectiveIds; a
  /// refused issuance never binds — the evaluator answers "objective not
  /// found"). Built on demand (observe/evaluate): characters and issued ids
  /// are world facts, and a re-apply re-issues them.
  std::vector<scenario::InstanceBindings> scenarioBindings() const;

  /// \brief Per-step observation sink. Declared \em before \c world_ so it is
  /// destroyed \em after it: the collector always outlives the bus it is
  /// subscribed to (see ObservationCollector::subscribe).
  ObservationCollector collector_;

  /// \brief Per-turn event sink. Same ordering rule as \c collector_.
  TurnEventCollector turnLog_;

  std::unique_ptr<WorldState> world_; ///< Fresh per apply; null when not compiled.

  /// \brief The turn scheduler. Fresh per apply (the systems are registered
  /// on it, and re-registering would double-run them), holding exactly the
  /// canonical systems \c installSimulationSystems installs. Null when not
  /// compiled.
  std::unique_ptr<Scheduler> scheduler_;

  /// \brief The navigation graph of the current world (SIM-011), built at
  /// apply from the compiled environment — the planner's route/cost source.
  /// Null when not compiled; \c nav() answers an empty graph then.
  std::unique_ptr<NavigationGraph> nav_;

  RebuildReport report_;              ///< Last rebuild (room id mapping).
  std::vector<AgentPlacement> placements_; ///< Transient specs.

  /// \brief The world's master seed (SIM-089): the loaded scenario's seed
  /// while one is held, \c kDefaultSimulationSeed otherwise. Recorded
  /// fidelity (SIM-038 §8.2 — today's runs are seed-independent; it matters
  /// the moment randomness lands); every apply builds the world with it.
  std::uint64_t worldSeed_ = kDefaultSimulationSeed;

  /// \brief The loaded scenario (SIM-089): session state — assertions,
  /// seed and turn limit ride along for the evaluator (SIM-090). Dropped
  /// by \c reset like the rest of the session state.
  std::optional<scenario::ScenarioDocument> scenario_;

  /// \brief The scenario run evidence (SIM-090), collected while the turns
  /// run and read by \c evaluateScenario — compile-bound (a recompile is a
  /// fresh run: the accumulators and the tracker reset with the world, the
  /// runner's recorder discipline). \c completedEvents_ / \c planFailedEvents_
  /// are the harvested \c ObjectiveCompleted / \c PlanFailed payloads of
  /// every completed turn (the runner records both families for the whole
  /// run; the session harvests turn by turn — the turn log clears, these
  /// do not). \c tracking_ is the shared \c PrimaryTracker (SIM-088's
  /// sampler — no client may drift it), sized to the document's instances,
  /// sampled after every completed turn; \c nullopt without a scenario.
  std::vector<ObjectiveCompleted> completedEvents_;
  std::vector<PlanFailed> planFailedEvents_;
  std::optional<scenario::PrimaryTracker> tracking_;

  /// Authored relationship pair specs (SIM-076): session state, in authoring
  /// order — one spec per (from, to, dimension) triple. Placement indices
  /// re-index exactly like \c placements_' (pairs touching a removed
  /// placement drop, later indices decrement).
  std::vector<RelationshipSpec> relationships_;
  AgentDefinitionId observerDef_ = invalidId<AgentDefinitionId>();

  /// Authored character definitions (SIM-074): session state, in session
  /// order — the indices placements carry. Tombstoned entries stay in
  /// place (indices never shift), flagged \c deleted.
  std::vector<CharacterDefinitionSpec> definitions_;
  /// Parallel to \c definitions_: the catalog id each live definition
  /// carries in the **current** world (invalid for tombstoned entries and
  /// for definitions added since the last apply). Rebuilt with every
  /// apply; the placement-side answer to "which definition is this".
  std::vector<AgentDefinitionId> definitionIds_;

  /// Authored threat definitions (SIM-106): the threat analogue of \c
  /// definitions_ — session state, in session order, the indices threat
  /// placements carry. Tombstoned entries stay in place (indices never
  /// shift), flagged \c deleted.
  std::vector<ThreatDefinitionSpec> threatDefinitions_;
  /// Parallel to \c threatDefinitions_: the catalog id each live threat
  /// definition carries in the **current** world (invalid for tombstoned
  /// entries and for definitions added since the last apply). Rebuilt with
  /// every apply.
  std::vector<AgentDefinitionId> threatDefinitionIds_;
  int generation_ = 0;                ///< \c stepPerception calls since apply.
  int turnCount_ = 0;                 ///< Turns started since apply.

  /// \brief The turn phase walk's cursor. Borrows \c scheduler_ (it must
  /// not outlive it), so it is reset to a detached, spent cursor with every
  /// apply/reset. Default-constructed = spent.
  Scheduler::StepCursor turnCursor_;

  /// \brief True once a turn walk has been started (any run method or
  /// \c stepTurn). Distinguishes "no walk yet" (false — the panel's ready
  /// state) from "the current walk is complete" (true + \c turnCursor_
  /// done). Reset with every apply/reset.
  bool turnWalkStarted_ = false;
};

} // namespace editor
} // namespace barricade