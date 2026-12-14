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
  // The four turn-relevant catalogue types (SIM-015/016 integration): the
  // events that make a turn readable. Same lifetime rule as
  // ObservationCollector::subscribe (handlers capture `this`; the collector
  // outlives the bus by SimSession's declaration order). The payloads are
  // stored by value — the shell formats them with its label maps.
  subscribeTo<MovementCompleted>(bus);
  subscribeTo<MovementInterrupted>(bus);
  subscribeTo<CharacterEnteredRoom>(bus);
  subscribeTo<OrderRejected>(bus);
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
  // fine — perception, spawn, movement, knowledge and orders consume no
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

  // Subscribe the collectors to the fresh bus and reset the per-step state.
  collector_.subscribe(world_->events());
  collector_.clear();
  generation_ = 0;
  turnLog_.subscribe(world_->events());
  turnLog_.clear();
  turnCount_ = 0;

  // Install the knowledge subscriber (SIM-014) on the fresh bus, before the
  // first resolve: every step's observations then become the observing
  // agents' durable KnowledgeBase, which the observation view displays for
  // the selected agent. Same one-world-level-subscriber design as the
  // systems (agents never subscribe individually).
  installKnowledge(*world_);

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
  placements_.clear();
  report_ = RebuildReport{};
  observerDef_ = invalidId<AgentDefinitionId>();
  generation_ = 0;
  turnCount_ = 0;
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
    if (!observerDef_.valid()) {
      placement.error = "no observer definition";
      continue;
    }

    CharacterId character;
    const Status s = spawnCharacter(*world_, observerDef_, roomId,
                                    placement.position, character);
    if (ok(s)) {
      placement.character = character;
      placement.spawned = true;
    } else {
      // spawnCharacter's only runtime failure here is validation: the
      // position is no longer strictly inside the (possibly edited) room.
      placement.error = "position is not strictly inside the room";
    }
  }
}

Status SimSession::placeAgent(std::size_t bufferRoom, const Vec2 &position,
                              std::string label) {
  if (world_ == nullptr) {
    return Status::kFailure;
  }
  if (bufferRoom >= report_.roomIds.size() ||
      !report_.roomIds[bufferRoom].valid() || !observerDef_.valid()) {
    return Status::kFailure;
  }
  CharacterId character;
  const Status s = spawnCharacter(*world_, observerDef_,
                                  report_.roomIds[bufferRoom], position,
                                  character);
  if (!ok(s)) {
    return s; // Validation failure: nothing appended.
  }
  placements_.push_back(AgentPlacement{std::move(label), bufferRoom, position,
                                       character, true, std::string()});
  return Status::kOk;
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
  // Clear first so the collectors hold exactly this turn's deliveries: the
  // turn's events are resolved inside step() (phase 5) and land here during
  // the call.
  collector_.clear();
  turnLog_.clear();
  // One canonical turn (SIM-016): movement → perception → knowledge systems,
  // then event resolution. Simulation time advances by one scheduler step,
  // so movement budgets, belief ages and staleness all behave as in the core
  // simulation. step() can only fail on time-advance overflow — practically
  // unreachable with the default 1 s step — so the counter tracks calls and
  // the collectors stay cleared regardless; no guarded-increment semantics
  // are worth the branch for an unreachable failure.
  scheduler_->step(*world_);
  ++turnCount_;
}

OrderResult SimSession::issueOrder(std::size_t placementIndex,
                                   const PlayerOrder &order) {
  if (world_ == nullptr || placementIndex >= placements_.size()) {
    return OrderResult::kInvalidCharacter;
  }
  const AgentPlacement &placement = placements_[placementIndex];
  if (!placement.spawned || !placement.character.valid()) {
    // The spec has no live character in this world (flagged re-spawn): the
    // honest closest outcome is the invalid-character rejection, without
    // world contact.
    return OrderResult::kInvalidCharacter;
  }
  return interpretOrder(*world_, placement.character, order);
}

// ---------------------------------------------------------------------------
// plannedRoutePoints
// ---------------------------------------------------------------------------

std::vector<Vec2> plannedRoutePoints(const MovementState &movement) {
  std::vector<Vec2> points;
  if (movement.status != MovementStatus::kMoving || movement.legs.empty()) {
    return points; // Idle (or nothing committed): nothing to draw.
  }
  for (std::size_t i = 0; i < movement.legs.size(); ++i) {
    const std::vector<Vec2> &waypoints = movement.legs[i].waypoints;
    if (waypoints.empty()) {
      continue; // Defensive: legs guarantee ≥ 2 waypoints.
    }
    // Bridge the doorway hop: the crossing carries no waypoints, so the
    // polyline runs straight from this point to the next leg's start (the
    // hop is through the door; the bridge is the honest drawing of it).
    // Consecutive legs never share a point (different rooms), so the first
    // leg's start is simply the polyline's start.
    points.insert(points.end(), waypoints.begin(), waypoints.end());
  }
  // The final hop: the last crossing lands the character at the arrival
  // point, strictly inside the destination room.
  if (points.empty() || points.back() != movement.arrivalPoint) {
    points.push_back(movement.arrivalPoint);
  }
  return points;
}

} // namespace editor
} // namespace barricade