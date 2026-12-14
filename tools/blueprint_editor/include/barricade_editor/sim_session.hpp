#pragma once

/// \file
/// \brief The simulation session: the editor's window onto a running world
/// (observation view — transient agents, canonical turns, movement orders).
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
/// registers, SIM-016), and it issues **movement orders** to placed agents
/// (\c issueOrder → \c interpretOrder, SIM-015). Placed agents can walk
/// routes through doors while perception tracks them and knowledge updates —
/// the observation view became a simulation window. The time-less
/// \c stepPerception probe remains for library consumers.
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
/// \par Orders
/// \c issueOrder maps a placement index to the live character and calls
/// \c interpretOrder (SIM-015): the \c OrderResult goes to the caller (the
/// status bar), and an \c OrderRejected report reaches the \c
/// TurnEventCollector through the bus at the next resolution — the
/// session adds no special channel. Unspawned placements and out-of-range
/// indices answer \c OrderResult::kInvalidCharacter without world contact.
///
/// No imgui, no GL: pure logic over \c editor_lib and the core API, so the
/// \c `[editor]` suite covers it without a display (the thin-shell rule).

#include "barricade_editor/editor_buffer.hpp"
#include "barricade_editor/rebuild.hpp"

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/vec2.hpp"

#include "barricade/world/character.hpp"
#include "barricade/world/event_bus.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/orders.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/scheduler.hpp"
#include "barricade/world/simulation.hpp"
#include "barricade/world/world_state.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace barricade {
namespace editor {

/// \brief One transient agent placement (session state, not document state).
///
/// The durable half is the spec — \c label, \c bufferRoom, \c position — which
/// survives recompiles by being re-spawned (see \c SimSession). The live half
/// — \c character — is the entity token in the **current** world; it is reset
/// on every re-apply (a fresh world mints fresh tokens).
struct AgentPlacement {
  std::string label;          ///< Diagnostic label shown in the UI.
  std::size_t bufferRoom = 0; ///< Buffer room index (mapped via report.roomIds).
  Vec2 position;              ///< World-space spawn position (strict interior).

  CharacterId character = invalidId<CharacterId>(); ///< Live entity, current world.
  bool spawned = false;     ///< True iff the spec spawned into the current world.
  std::string error;        ///< Why a re-spawn failed; empty when \c spawned.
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
/// readable (SIM-015/016 integration).
///
/// Subscribes handlers for the four turn-relevant catalogue types —
/// \c MovementCompleted, \c MovementInterrupted, \c CharacterEnteredRoom
/// and \c OrderRejected — appending each delivered payload by value (the
/// \c EventRecorder pattern). The session clears it per turn and reads it
/// for display; the shell formats the entries with its label maps, so the
/// library never formats UI text. Like \c ObservationCollector the handler
/// captures \c this: **non-copyable and non-movable**, and it must outlive
/// the bus it is subscribed to.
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

  /// \brief Subscribe to the four turn-relevant types on \c bus.
  ///
  /// Call once per world, before the first resolve: from now on, every
  /// delivered \c MovementCompleted, \c MovementInterrupted,
  /// \c CharacterEnteredRoom or \c OrderRejected is appended to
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

/// \brief The planned movement route as a drawable polyline.
///
/// The viewport's route overlay for a moving agent's committed plan: every
/// leg's waypoints in order, consecutive legs bridged by a straight segment
/// (a \c DoorCrossing carries no waypoints of its own — the hop is through
/// the door, and the bridge is the honest drawing of it), ending at the
/// arrival point. Pure assembly over public movement state — no geometry is
/// invented beyond the straight bridges.
///
/// Empty when the movement is idle or has no legs (nothing to draw).
std::vector<Vec2> plannedRoutePoints(const MovementState &movement);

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
  /// installKnowledge), and re-apply the transient placements. Turns, turn
  /// count and per-turn state reset with the world: a re-compile is a fresh
  /// run, and every agent is back at its spec position, idle.
  void apply(const EditBuffer &buffer);

  /// \brief Discard the world and the placements (New / Load).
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

  // --- Placements ---------------------------------------------------------

  /// \brief The placement specs, in placement order.
  std::vector<AgentPlacement> &placements() noexcept { return placements_; }
  const std::vector<AgentPlacement> &placements() const noexcept {
    return placements_;
  }

  /// \brief Place an agent: spawn it into the current world.
  ///
  /// Requires a compiled world. Maps \c bufferRoom through
  /// \c report().roomIds and spawns via \c spawnCharacter (which validates the
  /// strictly-interior position). On success the spec is appended and
  /// \c Status::kOk returned; on failure nothing is appended and the failure
  /// status is returned (the caller surfaces the reason).
  Status placeAgent(std::size_t bufferRoom, const Vec2 &position,
                    std::string label);

  /// \brief Remove a placement: destroy its entity (if live) and drop the spec.
  ///
  /// Out-of-range index is a no-op failure. Destroying the entity removes its
  /// components (including \c Senses, so it stops observing / being observed)
  /// and fires \c EntityDestroyed.
  Status removeAgent(std::size_t placementIndex);

  /// \brief Re-index placements after \c EditBuffer::removeRoom.
  ///
  /// Mirrors the buffer's door rule: placements in the removed room are
  /// dropped, placements in later rooms have their \c bufferRoom decremented.
  /// Touches only the specs — the current world's entities are rebuilt on the
  /// next \c apply.
  void onRoomRemoved(std::size_t removedRoomIndex);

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

  /// \brief Run one canonical turn: \c Scheduler::step over the session's
  /// scheduler — movement, perception and the knowledge prune in the
  /// canonical order, then event resolution (the \c installSimulationSystems
  /// recipe).
  ///
  /// Requires a compiled world (no-op otherwise). Clears the observation
  /// collector and the turn log, runs the turn, and bumps the turn count.
  /// Simulation time advances by one scheduler step per turn, so knowledge
  /// ages, movement budgets and belief staleness all behave as in the core
  /// simulation.
  void stepTurn();

  /// \brief How many \c stepTurn calls have run since the last \c apply.
  int turnCount() const noexcept { return turnCount_; }

  /// \brief The turn log entries from the latest \c stepTurn, in delivery
  /// order (movement completions/interruptions, room entries, order
  /// rejections).
  ///
  /// The log is cleared at the start of every \c stepTurn, so it holds
  /// exactly the latest turn's deliveries. Events queued between turns (an
  /// \c OrderRejected at issue time, an \c EntityCreated from placing) are
  /// delivered at the next resolution — which a \c stepPerception probe's
  /// resolve also performs, delivering into this log without clearing it;
  /// the next \c stepTurn then clears it like any other turn's entries.
  const std::vector<TurnEventCollector::Entry> &turnLog() const noexcept {
    return turnLog_.entries();
  }

  // --- Orders (SIM-015) ------------------------------------------------------

  /// \brief Issue a player order to a placed agent: \c interpretOrder
  /// against the live character.
  ///
  /// Maps the placement index (the UI's selection currency) to the live
  /// \c CharacterId; out-of-range indices and unspawned / unspawnable
  /// placements answer \c OrderResult::kInvalidCharacter without world
  /// contact. The \c OrderResult of a real order is passed through from
  /// \c interpretOrder; an \c OrderRejected report reaches the turn log
  /// through the bus at the next resolution — the session adds no special
  /// channel.
  OrderResult issueOrder(std::size_t placementIndex,
                         const PlayerOrder &order);

 private:
  /// \brief Re-spawn every placement spec into the current world (after apply).
  void reapplyPlacements();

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

  RebuildReport report_;              ///< Last rebuild (room id mapping).
  std::vector<AgentPlacement> placements_; ///< Transient specs.
  AgentDefinitionId observerDef_ = invalidId<AgentDefinitionId>();
  int generation_ = 0;                ///< \c stepPerception calls since apply.
  int turnCount_ = 0;                 ///< \c stepTurn calls since apply.
};

} // namespace editor
} // namespace barricade