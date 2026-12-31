#pragma once
/// \file
/// \brief The \c --trace event formatter (SIM-046): one compact line per
///        delivered event, so a scenario's whole run can be journaled and
///        read back — the headless counterpart of the editor's turn log.
///
/// The formatter is a pure function of the payload plus a \c TraceNames
/// resolver: every id the catalog can carry is rendered through its raw
/// token (\c Id::raw()), and the runner hands it the three maps the world
/// build already produced — instance names for agent tokens (the agent /
/// character / threat / entity id spaces share one raw token space, the
/// upcast doctrine's identity), room names for \c RoomId, and
/// \c instance:label for \c ObjectiveId. An id no map knows renders as
/// \c #<raw> — the trace never fails on an unresolvable token.
///
/// Closed enums (the reason dimensions) ride as their underlying integer:
/// the append-only vocabularies keep their legend in their own headers
/// (movement.hpp, plan.hpp, orders.hpp, objective_instance.hpp,
/// objective_selection.hpp, perception.hpp, physical_condition.hpp,
/// psychology.hpp, relationship.hpp), and a formatter-side name table
/// would drift every time one grows. The two bools that carry a verdict —
/// \c AttackResolved::hit and \c SearchResolved::found — render as
/// true/false, because they are the line's whole point.

#include "barricade/core/vec2.hpp"
#include "barricade/world/events.hpp"

#include <cstdint>
#include <map>
#include <sstream>
#include <string>
#include <variant>

namespace barricade::scenario::trace {

/// The resolver tables: raw token -> display name, per id space.
struct TraceNames {
  std::map<std::uint64_t, std::string> agents;      ///< Agent-token raw -> instance name.
  std::map<std::uint64_t, std::string> rooms;       ///< RoomId raw -> room name.
  std::map<std::uint64_t, std::string> objectives;  ///< ObjectiveId raw -> instance:label.
};

namespace {

/// One table lookup with the \c #<raw> fallback.
inline std::string lookup(const std::map<std::uint64_t, std::string> &table,
                          std::uint64_t raw) {
  const auto it = table.find(raw);
  if (it != table.end()) {
    return it->second;
  }
  return "#" + std::to_string(raw);
}

/// A Vec2 as \c (x,y), one decimal place (room-scale geometry; a metre's
/// precision is already sub-doorway).
inline std::string point(Vec2 v) {
  std::ostringstream out;
  out.precision(1);
  out << std::fixed << "(" << v.x << "," << v.y << ")";
  return out.str();
}

/// The per-type formatters. One \c operator() per catalog alternative —
/// the variant's closed union is the completeness contract: a new event
/// type fails the build at \c formatEvent's \c std::visit until it lands
/// here, the same posture the recorder's subscribe-all fold takes.
struct Formatter {
  const TraceNames &names;

  std::string operator()(const EntityCreated &e) const {
    return "EntityCreated{entity=" + lookup(names.agents, e.entity.raw()) + "}";
  }
  std::string operator()(const EntityDestroyed &e) const {
    return "EntityDestroyed{entity=" + lookup(names.agents, e.entity.raw()) + "}";
  }
  std::string operator()(const CharacterMoved &e) const {
    return "CharacterMoved{" + lookup(names.agents, e.character.raw()) + " " +
           point(e.from) + "->" + point(e.to) + "}";
  }
  std::string operator()(const CharacterEnteredRoom &e) const {
    return "CharacterEnteredRoom{" + lookup(names.agents, e.character.raw()) +
           " -> " + lookup(names.rooms, e.room.raw()) + "}";
  }
  std::string operator()(const ActionStarted &e) const {
    return "ActionStarted{action=" + std::to_string(e.action.raw()) + " actor=" +
           lookup(names.agents, e.actor.raw()) + "}";
  }
  std::string operator()(const ActionCompleted &e) const {
    return "ActionCompleted{action=" + std::to_string(e.action.raw()) + " actor=" +
           lookup(names.agents, e.actor.raw()) + "}";
  }
  std::string operator()(const ActionInterrupted &e) const {
    return "ActionInterrupted{action=" + std::to_string(e.action.raw()) +
           " actor=" + lookup(names.agents, e.actor.raw()) + " reason=" +
           std::to_string(static_cast<int>(e.reason)) + "}";
  }
  std::string operator()(const ActionFailed &e) const {
    return "ActionFailed{action=" + std::to_string(e.action.raw()) + " actor=" +
           lookup(names.agents, e.actor.raw()) + " reason=" +
           std::to_string(static_cast<int>(e.reason)) + "}";
  }
  std::string operator()(const ThreatDetected &e) const {
    return "ThreatDetected{" + lookup(names.agents, e.threat.raw()) + " spotted " +
           lookup(names.agents, e.observer.raw()) + "}";
  }
  std::string operator()(const MovementCompleted &e) const {
    return "MovementCompleted{" + lookup(names.agents, e.character.raw()) + " -> " +
           lookup(names.rooms, e.destination.raw()) + "}";
  }
  std::string operator()(const MovementInterrupted &e) const {
    return "MovementInterrupted{" + lookup(names.agents, e.character.raw()) +
           " reason=" + std::to_string(static_cast<int>(e.reason)) + "}";
  }
  std::string operator()(const MovementReplanned &e) const {
    return "MovementReplanned{" + lookup(names.agents, e.character.raw()) + " -> " +
           lookup(names.rooms, e.destination.raw()) + "}";
  }
  std::string operator()(const ObservationMade &e) const {
    // SIM-109: the verb follows the observation kind. The kind= suffix
    // already carries the enum, but "saw" misleads on a hearing record —
    // a kHearing observation reads "heard", a kMessage one "received".
    const char *verb = "saw";
    switch (e.observation.reason) {
      case ObservationKind::kHearing: verb = "heard"; break;
      case ObservationKind::kMessage: verb = "received"; break;
      case ObservationKind::kSameRoom: break;
      case ObservationKind::kCount: break;
    }
    return "ObservationMade{" + lookup(names.agents, e.observation.observer.raw()) +
           " " + verb + " " + lookup(names.agents, e.observation.observed.raw()) + " in " +
           lookup(names.rooms, e.observation.room.raw()) + " @" +
           point(e.observation.position) + " kind=" +
           std::to_string(static_cast<int>(e.observation.reason)) + "}";
  }
  std::string operator()(const OrderRejected &e) const {
    return "OrderRejected{" + lookup(names.agents, e.character.raw()) + " reason=" +
           std::to_string(static_cast<int>(e.reason)) + "}";
  }
  std::string operator()(const ObjectiveStarted &e) const {
    return "ObjectiveStarted{" + lookup(names.objectives, e.objective.raw()) +
           " owner=" + lookup(names.agents, e.owner.raw()) + "}";
  }
  std::string operator()(const ObjectiveSuspended &e) const {
    return "ObjectiveSuspended{" + lookup(names.objectives, e.objective.raw()) +
           " owner=" + lookup(names.agents, e.owner.raw()) + "}";
  }
  std::string operator()(const ObjectiveResumed &e) const {
    return "ObjectiveResumed{" + lookup(names.objectives, e.objective.raw()) +
           " owner=" + lookup(names.agents, e.owner.raw()) + "}";
  }
  std::string operator()(const ObjectiveCompleted &e) const {
    return "ObjectiveCompleted{" + lookup(names.objectives, e.objective.raw()) +
           " owner=" + lookup(names.agents, e.owner.raw()) + "}";
  }
  std::string operator()(const ObjectiveAbandoned &e) const {
    return "ObjectiveAbandoned{" + lookup(names.objectives, e.objective.raw()) +
           " owner=" + lookup(names.agents, e.owner.raw()) + " reason=" +
           std::to_string(static_cast<int>(e.reason)) + "}";
  }
  std::string operator()(const ObjectiveSelected &e) const {
    return "ObjectiveSelected{" + lookup(names.objectives, e.objective.raw()) +
           " reason=" + std::to_string(static_cast<int>(e.reason)) + "}";
  }
  std::string operator()(const PlanEngaged &e) const {
    return "PlanEngaged{" + lookup(names.objectives, e.objective.raw()) + " agent=" +
           lookup(names.agents, e.agent.raw()) + "}";
  }
  std::string operator()(const PlanInterrupted &e) const {
    return "PlanInterrupted{" + lookup(names.objectives, e.objective.raw()) +
           " agent=" + lookup(names.agents, e.agent.raw()) + " reason=" +
           std::to_string(static_cast<int>(e.reason)) + "}";
  }
  std::string operator()(const PlanResumed &e) const {
    return "PlanResumed{" + lookup(names.objectives, e.objective.raw()) + " agent=" +
           lookup(names.agents, e.agent.raw()) + "}";
  }
  std::string operator()(const PlanCompleted &e) const {
    return "PlanCompleted{" + lookup(names.objectives, e.objective.raw()) + " agent=" +
           lookup(names.agents, e.agent.raw()) + "}";
  }
  std::string operator()(const PlanFailed &e) const {
    return "PlanFailed{" + lookup(names.objectives, e.objective.raw()) + " agent=" +
           lookup(names.agents, e.agent.raw()) + " reason=" +
           std::to_string(static_cast<int>(e.reason)) + " noPlan=" +
           std::to_string(static_cast<int>(e.noPlan)) + " invalid=" +
           std::to_string(static_cast<int>(e.invalidContext)) + "}";
  }
  std::string operator()(const PlanReplanned &e) const {
    return "PlanReplanned{" + lookup(names.objectives, e.objective.raw()) + " agent=" +
           lookup(names.agents, e.agent.raw()) + "}";
  }
  std::string operator()(const PhysicalConditionChanged &e) const {
    return "PhysicalConditionChanged{" + lookup(names.agents, e.agent.raw()) +
           " dim=" + std::to_string(static_cast<int>(e.dimension)) + " " +
           std::to_string(e.before) + "->" + std::to_string(e.after) + "}";
  }
  std::string operator()(const PsychologyChanged &e) const {
    return "PsychologyChanged{" + lookup(names.agents, e.agent.raw()) +
           " dim=" + std::to_string(static_cast<int>(e.dimension)) + " " +
           std::to_string(e.before) + "->" + std::to_string(e.after) + "}";
  }
  std::string operator()(const RelationshipChanged &e) const {
    return "RelationshipChanged{" + lookup(names.agents, e.holder.raw()) + " -> " +
           lookup(names.agents, e.target.raw()) + " dim=" +
           std::to_string(static_cast<int>(e.dimension)) + " " +
           std::to_string(e.before) + "->" + std::to_string(e.after) + "}";
  }
  std::string operator()(const AttackResolved &e) const {
    return "AttackResolved{" + lookup(names.agents, e.attacker.raw()) + " -> " +
           lookup(names.agents, e.target.raw()) + " hit=" + (e.hit ? "true" : "false") +
           " damage=" + std::to_string(e.damage) + "}";
  }
  std::string operator()(const SearchResolved &e) const {
    return "SearchResolved{" + lookup(names.agents, e.searcher.raw()) + " -> " +
           lookup(names.agents, e.target.raw()) + " found=" + (e.found ? "true" : "false") +
           " outcome=" + std::to_string(static_cast<int>(e.outcome)) + "}";
  }
  std::string operator()(const RequestProposed &e) const {
    return "RequestProposed{" + lookup(names.agents, e.requester.raw()) +
           " kind=" + std::to_string(static_cast<int>(e.kind)) + "}";
  }
};

}  // namespace

/// Format one delivered event as a single line (no trailing newline).
inline std::string formatEvent(const AnyEvent &event, const TraceNames &names) {
  return std::visit(Formatter{names}, event);
}

}  // namespace barricade::scenario::trace