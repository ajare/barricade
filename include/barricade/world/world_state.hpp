#pragma once

/// \file
/// \brief WorldState: the root container for authoritative simulation state
/// (SIM-003).
///
/// \par What this is
/// \c WorldState is the single authoritative owner of simulation state. It
/// is the root container every system reaches state through: entity
/// identity, environment data and simulation time all live inside it, and
/// nothing else in the library holds a second copy or a global reference.
///
/// \par Ownership
/// One owner per state category, each held **by value** inside the world:
/// - entity identity (characters, threats, world objects) ->
///   \c EntityRegistry (SIM-002);
/// - entity component state -> entt storages on registry entities, reached
///   through the \c EntityRegistry::enttRegistry() seam;
/// - authored environment (room and door definitions, room id issuance) ->
///   \c Blueprint (SIM-009; explicit data structures, never entities — the
///   SIM-002 scope rule);
/// - authored agent definitions (character definitions, definition id
///   issuance) -> \c AgentCatalog (SIM-010; same scope rule as the
///   blueprint — definitions are data, never entities);
/// - action definitions (the engine-builtin vocabulary) -> \c
///   ActionRegistry (SIM-024; storage and issuance, not planning or
///   execution);
/// - per-agent objective holdings and \c ObjectiveId issuance ->
///   \c ObjectiveManager (SIM-019; storage and rules, not scoring);
/// - per-agent plan management -> \c PlanManager (SIM-026; the planner's
///   product managed over time — engagement, interruption, resumption,
///   completion, failure and replanning; not execution, SIM-027's);
/// - per-character action execution -> \c ActionExecutor (SIM-027; the
///   in-flight records and the lifecycle of running planned actions — one
///   slot per character, no ids issued);
/// - the per-agent diagnostic record timeline -> \c DiagnosticsStore
///   (SIM-029; the decision pipeline's bounded why-log — write-only with
///   respect to the simulation, no decision function reads it);
/// - generated-but-uncommitted objective candidates -> \c
///   ObjectiveCandidatePool (SIM-020; the generator's hand-off to SIM-021,
///   never the manager's — it holds accepted objectives only);
/// - environment runtime (walls, room and door runtime forms, the
///   navigation graph)
///   -> \c Environment, rebuilt from the blueprint by \c
///   Environment::compile();
/// - typed events (the queue and the subscription table) -> \c EventBus
///   (SIM-005);
/// - random streams (the master seed and every stream's generator state)
///   -> \c RandomService (SIM-006);
/// - simulation time -> the world's own \c SimTimePoint.
///
/// \par Access contract
/// Systems receive state, they never own it: an entry point takes
/// \c WorldState& (or \c const WorldState& for read-only phases) as a
/// parameter. There are no global or singleton state holders. Reads go
/// through const accessors; writes go through the owning category's
/// accessor. Who invokes systems, and in what order, belongs to the
/// scheduler (SIM-004) — not to this class.
///
/// \par Time
/// The world starts at the epoch and only moves forward, via \c advance().
/// In production the sole advancer is the SIM-004 scheduler (by
/// convention); tests advance directly.
///
/// \par Layering and independence
/// The \c world layer depends only on \c core (ids, time, status, registry);
/// nothing in \c core depends on \c world, so the dependency graph is
/// acyclic. The world layer contains no UI, rendering, input or asset types.

#include "barricade/core/entity_registry.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/time.hpp"

#include "barricade/world/action.hpp"
#include "barricade/world/action_executor.hpp"
#include "barricade/world/blueprint.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/communication.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/event_bus.hpp"
#include "barricade/world/objective_generation.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/plan_manager.hpp"
#include "barricade/world/random_service.hpp"

#include <cstdint>

namespace barricade {

/// \brief Root container for authoritative simulation state.
///
/// Non-copyable and non-movable: entity tokens, observer registrations and
/// component references are only meaningful within one world instance.
/// Default construction yields an empty world at simulation epoch — the
/// programmatic entry point for test worlds (SIM-007 builds harness
/// fixtures on top of this).
class WorldState {
public:
  /// \brief Construct an empty world: no entities, time at epoch.
  ///
  /// \param seed the master seed for the world's \c RandomService
  ///   (SIM-006). Defaults to the fixed \c kDefaultSimulationSeed so
  ///   default construction stays valid and reproducible; production and
  ///   test harnesses pass explicit seeds to make runs reproducible from
  ///   their setup.
  explicit WorldState(std::uint64_t seed = kDefaultSimulationSeed);

  WorldState(const WorldState &) = delete;
  WorldState &operator=(const WorldState &) = delete;
  WorldState(WorldState &&) = delete;
  WorldState &operator=(WorldState &&) = delete;

  /// \brief The world's entity registry (identity authority).
  ///
  /// All entity creation, destruction and lookup goes through this; it is
  /// the same registry SIM-002 defines, not a wrapper around it. Component
  /// state is attached via its \c enttRegistry() seam.
  EntityRegistry &entities() noexcept;
  const EntityRegistry &entities() const noexcept;

  /// \brief The world's authored environment (the blueprint).
  ///
  /// Rooms and doors are authored here (edit forms), then built into the
  /// environment's runtime forms by \c Environment::compile(blueprint).
  /// See blueprint.hpp and docs/systems/blueprint-compilation.md.
  Blueprint &blueprint() noexcept;
  const Blueprint &blueprint() const noexcept;

  /// \brief The world's authored agent definitions (SIM-010).
  ///
  /// Character (and from SIM-039, threat) definitions are authored here as
  /// immutable values; runtime state references them by \c
  /// AgentDefinitionId. See character.hpp.
  AgentCatalog &catalog() noexcept;
  const AgentCatalog &catalog() const noexcept;

  /// \brief The world's action definitions (SIM-024).
  ///
  /// The engine-builtin vocabulary, registered at construction by \c
  /// installBuiltinActions (every \c ActionKind exactly once, in declaration
  /// order — ids 1..6 today); extensible by registration. Storage and
  /// issuance only: the planner (SIM-025) and executor (SIM-027) consume
  /// it; no turn system reads it yet. See action.hpp.
  ActionRegistry &actions() noexcept;
  const ActionRegistry &actions() const noexcept;

  /// \brief The world's per-agent objective holdings (SIM-019).
  ///
  /// Objective storage, \c ObjectiveId issuance and the insertion/
  /// replacement/suspension/removal rules live here; scoring and
  /// candidate generation are deliberately not (see objective_manager.hpp
  /// and docs/systems/objectives.md).
  ObjectiveManager &objectives() noexcept;
  const ObjectiveManager &objectives() const noexcept;

  /// \brief The world's plan management (SIM-026).
  ///
  /// The planner's product (SIM-025) managed over time: engagement, the
  /// current action index, interruption/resumption/completion/failure and
  /// replanning, with the persistence differential that keeps a failed
  /// plan distinct from an abandoned objective. Storage and rules only —
  /// execution (SIM-027) and the decision-loop composition (SIM-028) are
  /// deliberately not (see plan_manager.hpp and
  /// docs/systems/planning.md).
  PlanManager &plans() noexcept;
  const PlanManager &plans() const noexcept;

  /// \brief The world's action execution: the in-flight records and the
  /// one caller-facing control (SIM-027).
  ///
  /// The executor runs each character's committed pursuit over simulation
  /// time — start validation against authoritative state, the kind's mapped
  /// operation, progress and duration, effects at their resolution points,
  /// and the lifecycle events. One in-flight action per character (D2); the
  /// character token is the key (no ids issued). See action_executor.hpp and
  /// docs/systems/action-execution.md.
  ActionExecutor &executions() noexcept;
  const ActionExecutor &executions() const noexcept;

  /// \brief The world's diagnostic record timeline (SIM-029).
  ///
  /// The decision pipeline's bounded, append-only, per-agent record store —
  /// what a decision *was*, with its candidates, scores and reasons,
  /// queryable after the turn. The event stream stays the decision log;
  /// diagnostics are the why-log. Write-only with respect to the
  /// simulation: nothing in the decision pipeline reads it. See
  /// decision_diagnostics.hpp and docs/systems/decision-diagnostics.md.
  DiagnosticsStore &diagnostics() noexcept;
  const DiagnosticsStore &diagnostics() const noexcept;

  /// \brief The world's generated-but-uncommitted candidate pool (SIM-020).
  ///
  /// The generator's per-turn hand-off: candidates a full set rejected,
  /// awaiting SIM-021's candidate set. Rebuilt every generation run — a
  /// hand-off, not a cache (see objective_generation.hpp).
  ObjectiveCandidatePool &candidatePool() noexcept;
  const ObjectiveCandidatePool &candidatePool() const noexcept;

  /// \brief The world's pending communication requests (SIM-047).
  ///
  /// The request channel's bounded store: published \c RequestProposal
  /// values awaiting consideration. SIM-021's collection reads it (the
  /// live-proposal source, D8); the share pass is the only publisher.
  /// Write-only with respect to the decision pipeline's internals (the
  /// \c diagnostics() posture): nothing but collection and the pass
  /// touches it. See communication.hpp.
  PendingRequestStore &pendingRequests() noexcept;
  const PendingRequestStore &pendingRequests() const noexcept;

  /// \brief The world's environment runtime (walls, room/door runtime
  /// forms, the navigation graph).
  ///
  /// Filled by compiling the world's blueprint; see environment.hpp.
  Environment &environment() noexcept;
  const Environment &environment() const noexcept;

  /// \brief The world's typed event bus (SIM-005).
  ///
  /// Systems publish and subscribe here; the scheduler's phase 5 calls
  /// \c resolve() once per step. One bus per world.
  EventBus &events() noexcept;
  const EventBus &events() const noexcept;

  /// \brief The world's deterministic random-number service (SIM-006).
  ///
  /// Systems draw variation here, per named stream:
  /// \c world.random().stream(key). … One service per world; its master
  /// seed was fixed at construction (or via \c reseed(), a test/diagnostic
  /// operation).
  RandomService &random() noexcept;
  const RandomService &random() const noexcept;

  /// \brief The current simulation time.
  ///
  /// Starts at the epoch; moves only via \c advance().
  SimTimePoint now() const noexcept;

  /// \brief Advance simulation time by \c delta.
  ///
  /// \return \c Status::kOk and \c now() increased for positive deltas;
  /// \c kOk with no change for a zero delta; \c Status::kFailure with no
  /// state change for a negative delta — simulation time never runs
  /// backwards — or for a delta that would push \c now() past the
  /// duration range (overflow guard; practically unreachable, but keeps
  /// the forward-only guarantee defined for every input).
  Status advance(SimDuration delta);

private:
  /// \brief Internal bridge: registry lifecycle notifications -> events.
  ///
  /// Registered on the world's \c EntityRegistry in the constructor, so
  /// \c entities().create()/destroy() automatically enqueue
  /// \c EntityCreated/\c EntityDestroyed into the same world's bus — the
  /// option SIM-002's observer seam anticipated. Publishing only enqueues
  /// (never dispatches), so firing the bridge from inside create/destroy
  /// — even nested inside a handler — is safe. The bridge holds no state
  /// of its own and is destroyed with the world; the registry's observer
  /// list is never consulted again during destruction.
  class LifecycleBridge final : public EntityLifecycleObserver {
  public:
    explicit LifecycleBridge(EventBus &bus) noexcept : bus_(bus) {}

    void onEntityCreated(EntityId id) override {
      bus_.publish(EntityCreated{id});
    }
    void onEntityDestroyed(EntityId id) override {
      bus_.publish(EntityDestroyed{id});
    }

  private:
    EventBus &bus_; ///< The world's bus; outlives the bridge (declaration
                    ///< order), valid for the world's whole lifetime.
  };

  EntityRegistry entities_;
  Blueprint blueprint_;   ///< Authored room/door definitions (SIM-009).
  AgentCatalog catalog_;  ///< Authored agent definitions (SIM-010).
  ActionRegistry
      actions_; ///< Action definitions (SIM-024): the engine-builtin
                ///< vocabulary + \c ActionId issuance.
  ObjectiveManager
      objectives_; ///< Per-agent objective holdings + id issuance (SIM-019).
  PlanManager
      plans_; ///< Per-agent plan management + lifecycle (SIM-026).
  ActionExecutor
      executions_; ///< Per-character action execution + in-flight records
                   ///< (SIM-027). One slot per character; no ids issued.
  DiagnosticsStore
      diagnostics_; ///< The per-agent diagnostic record timeline (SIM-029;
                    ///< write-only with respect to the simulation).
  ObjectiveCandidatePool
      candidatePool_; ///< Generated-but-uncommitted candidates (SIM-020).
  PendingRequestStore
      pendingRequests_; ///< Pending communication requests (SIM-047):
                        ///< bounded, append-order, write-only with respect
                        ///< to the decision pipeline.
  Environment environment_; ///< Runtime environment; compiled from blueprint_.
  EventBus events_;      ///< Typed event queue + subscriptions (SIM-005).
  RandomService random_; ///< Master seed + random streams (SIM-006).
  LifecycleBridge bridge_; ///< Registered on entities_ in the constructor.
  SimTimePoint now_{}; ///< Current simulation time; epoch on construction.
};

} // namespace barricade