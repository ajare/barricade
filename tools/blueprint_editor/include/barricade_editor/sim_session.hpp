#pragma once

/// \file
/// \brief The simulation session: the editor's window onto a running world
/// (observation view — transient agents + perception).
///
/// \par What this is
/// The blueprint editor used to own a standalone \c Environment: author a
/// buffer, compile it, inspect the walls and doors. To *see perception
/// happen* the editor needs something richer — a \c WorldState the editor can
/// spawn agents into and step the perception system against. \c SimSession is
/// that owner. It is the editor's single runtime counterpart to the
/// \c EditBuffer (the document counterpart).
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
/// is the natural unit; each step replaces the displayed observation set and
/// bumps a generation counter.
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
#include "barricade/world/perception.hpp"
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

/// \brief The editor's simulation session: a \c WorldState the editor owns.
///
/// Non-copyable and non-movable: it owns a \c WorldState (itself non-movable)
/// and an \c ObservationCollector whose bus handler captures \c this.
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
  /// environment, add the shared observer definition, subscribe the collector
  /// to the fresh bus, and re-apply the transient placements.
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

  // --- Perception ---------------------------------------------------------

  /// \brief Run one perception step: \c updatePerception + resolve + collect.
  ///
  /// Requires a compiled world (no-op otherwise). Clears the collector, runs
  /// the real system, resolves the bus so \c ObservationMade reaches the
  /// collector, and bumps the generation. Perception consumes no time, so
  /// repeated steps re-emit the same observations (SIM-013 D4); each step
  /// replaces the displayed set.
  void stepPerception();

  /// \brief The observations from the latest \c stepPerception.
  const std::vector<Observation> &observations() const noexcept {
    return collector_.observations();
  }

  /// \brief How many \c stepPerception calls have run since the last \c apply.
  int generation() const noexcept { return generation_; }

 private:
  /// \brief Re-spawn every placement spec into the current world (after apply).
  void reapplyPlacements();

  /// \brief Per-step observation sink. Declared \em before \c world_ so it is
  /// destroyed \em after it: the collector always outlives the bus it is
  /// subscribed to (see ObservationCollector::subscribe).
  ObservationCollector collector_;

  std::unique_ptr<WorldState> world_; ///< Fresh per apply; null when not compiled.
  RebuildReport report_;              ///< Last rebuild (room id mapping).
  std::vector<AgentPlacement> placements_; ///< Transient specs.
  AgentDefinitionId observerDef_ = invalidId<AgentDefinitionId>();
  int generation_ = 0;
};

} // namespace editor
} // namespace barricade