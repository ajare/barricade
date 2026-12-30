// The scenario loader: the one door into the format (SIM-038, D1/D2/D6;
// lifted into the core in SIM-088).

#include "barricade/scenario/scenario_loader.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace barricade::scenario {
namespace {

using json = nlohmann::json;

// ---------------------------------------------------------------------------
// The v1 vocabulary. Every executable position in the format is one of these
// fixed sets; anything else fails closed (D2).
// ---------------------------------------------------------------------------

const std::vector<std::string> kTopLevelKeys = {
    "format", "version", "name", "notes", "seed", "run",
    "blueprint", "characters", "threats", "instances", "assertions"};
const std::vector<std::string> kRunKeys = {"turnLimit"};
const std::vector<std::string> kBlueprintKeys = {"file"};
const std::vector<std::string> kCharacterKeys = {"name", "attributes", "personality"};
const std::vector<std::string> kAttributeKeys = {
    "bravery", "intelligence", "awareness", "strength", "agility", "stealth",
    "leadership"};
const std::vector<std::string> kPersonalityKeys = {
    "riskPreference", "sociability", "caution", "emotionalStability"};
// SIM-105: the threats slot. Every section and every key of a threat type is
// required (the D8 full-explicitness posture the character sets established —
// no defaulted threat fields in the format).
const std::vector<std::string> kThreatKeys = {
    "name", "attributes", "capabilities", "senses", "priorityScales", "attack"};
const std::vector<std::string> kCapabilityKeys = {
    "canAttack", "canHide", "canRetreat", "canSearch", "canGuard"};
const std::vector<std::string> kThreatSenseKeys = {
    "vision", "visionRange", "hearing", "hearingRange"};
const std::vector<std::string> kThreatAttackKeys = {"damage", "accuracy"};
// The priority-scale vocabulary: one key per executable objective type.
// avoidArea is deliberately absent, exactly as it is absent from the
// objective-type vocabulary below — the planner has no semantics for it, so a
// scale for it could never take effect, and the loader refuses the key by
// name (parseThreat) rather than carrying inert data.
const std::vector<std::string> kPriorityScaleKeys = {
    "moveToLocation", "follow", "stay", "investigate",
    "attack", "retreat", "hide", "searchArea"};
// A threat instance's state carries health and fatigue only: threats have no
// PsychologyState (threat.hpp's spawn component set), so a "fear" key on a
// threat instance is refused by the unknown-field rule below.
const std::vector<std::string> kThreatStateKeys = {"health", "fatigue"};
const std::vector<std::string> kInstanceKeys = {
    "name", "character", "threat", "room", "position", "state", "objectives"};
const std::vector<std::string> kStateKeys = {"fear", "health", "fatigue"};
const std::vector<std::string> kObjectiveKeys = {"label", "type", "target"};
// The executable objective-type vocabulary. The engine's fifth type,
// avoidArea, is deliberately absent: the planner has no semantics for it
// (kGoalUnsupported — the objective could never complete or fail
// observably), so the loader refuses it by name (parseObjective) rather
// than offering a construct that can never reach an assertable outcome.
// hide joined in SIM-108: unlike avoidArea it has full planner semantics
// (the HiddenPredicate and the +kHidden effect, SIM-045), so it satisfies
// the inclusion logic the exclusion is written around.
const std::vector<std::string> kObjectiveTypes = {
    "moveToLocation", "follow", "stay", "investigate", "hide"};
const std::vector<std::string> kAssertionKeys = {"check", "instance", "objective", "expect"};
const std::vector<std::string> kOutcomes = {"completed", "rejected", "planFailed",
                                            "noPlan"};

std::string join(const std::vector<std::string> &values) {
  std::string out;
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i != 0) {
      out += ", ";
    }
    out += values[i];
  }
  return out;
}

bool contains(const std::vector<std::string> &haystack, const std::string &needle) {
  for (const std::string &s : haystack) {
    if (s == needle) {
      return true;
    }
  }
  return false;
}

void rejectUnknown(const json &object, const std::vector<std::string> &known,
                   const std::string &where, std::vector<std::string> &errors) {
  for (auto it = object.begin(); it != object.end(); ++it) {
    if (!contains(known, it.key())) {
      errors.push_back(where + ": unknown field \"" + it.key() +
                       "\"; supported: " + join(known));
    }
  }
}

// ---------------------------------------------------------------------------
// Small typed accessors. Each records a precise error and returns false rather
// than throwing, so one load reports every problem it can still see.
// ---------------------------------------------------------------------------

const json *asObject(const json &value, const std::string &where,
                     std::vector<std::string> &errors) {
  if (!value.is_object()) {
    errors.push_back(where + ": expected an object");
    return nullptr;
  }
  return &value;
}

bool requireString(const json &object, const std::string &key,
                   const std::string &where, std::vector<std::string> &errors,
                   std::string &out) {
  if (!object.contains(key)) {
    errors.push_back(where + ": missing required field \"" + key + "\"");
    return false;
  }
  const json &value = object[key];
  if (!value.is_string()) {
    errors.push_back(where + ": \"" + key + "\" must be a string");
    return false;
  }
  out = value.get<std::string>();
  return true;
}

bool requireInt(const json &object, const std::string &key, int low, int high,
                const std::string &where, std::vector<std::string> &errors,
                int &out) {
  if (!object.contains(key)) {
    errors.push_back(where + ": missing required field \"" + key + "\"");
    return false;
  }
  const json &value = object[key];
  if (!value.is_number_integer()) {
    errors.push_back(where + ": \"" + key + "\" must be an integer");
    return false;
  }
  const long long raw = value.get<long long>();
  if (raw < low || raw > high) {
    errors.push_back(where + ": \"" + key + "\" must be within [" +
                     std::to_string(low) + ", " + std::to_string(high) + "]");
    return false;
  }
  out = static_cast<int>(raw);
  return true;
}

// A [x, y] position pair.
bool requireVec2(const json &object, const std::string &key,
                 const std::string &where, std::vector<std::string> &errors,
                 double &x, double &y) {
  if (!object.contains(key)) {
    errors.push_back(where + ": missing required field \"" + key + "\"");
    return false;
  }
  const json &value = object[key];
  if (!value.is_array() || value.size() != 2) {
    errors.push_back(where + ": \"" + key + "\" must be a [x, y] array");
    return false;
  }
  if (!value[0].is_number() || !value[1].is_number()) {
    errors.push_back(where + ": \"" + key + "\" must contain two numbers");
    return false;
  }
  x = value[0].get<double>();
  y = value[1].get<double>();
  return true;
}

// A required boolean (SIM-105: the capability and sense flags).
bool requireBool(const json &object, const std::string &key,
                 const std::string &where, std::vector<std::string> &errors,
                 bool &out) {
  if (!object.contains(key)) {
    errors.push_back(where + ": missing required field \"" + key + "\"");
    return false;
  }
  const json &value = object[key];
  if (!value.is_boolean()) {
    errors.push_back(where + ": \"" + key + "\" must be a boolean");
    return false;
  }
  out = value.get<bool>();
  return true;
}

// A required finite number with a lower bound (SIM-105: sense ranges,
// priority scales, accuracy). The finiteness check is the format's half of
// the engine's fail-closed mapping — a non-finite value never reaches an
// arithmetic site; an in-range bound of 0 admits "no such sense" authorship.
bool requireFiniteNumber(const json &object, const std::string &key, double low,
                         const std::string &where,
                         std::vector<std::string> &errors, double &out) {
  if (!object.contains(key)) {
    errors.push_back(where + ": missing required field \"" + key + "\"");
    return false;
  }
  const json &value = object[key];
  if (!value.is_number()) {
    errors.push_back(where + ": \"" + key + "\" must be a number");
    return false;
  }
  const double raw = value.get<double>();
  if (!std::isfinite(raw)) {
    errors.push_back(where + ": \"" + key + "\" must be finite");
    return false;
  }
  if (raw < low) {
    errors.push_back(where + ": \"" + key + "\" must be >= " +
                     std::to_string(static_cast<long long>(low)));
    return false;
  }
  out = raw;
  return true;
}

// ---------------------------------------------------------------------------
// Per-structure parsers. Each fills its struct and appends to `errors`; the
// caller decides whether the accumulated errors make the load fail.
// ---------------------------------------------------------------------------

Attributes parseAttributes(const json &value, const std::string &where,
                           std::vector<std::string> &errors) {
  Attributes attributes;
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return attributes;
  }
  rejectUnknown(*object, kAttributeKeys, where, errors);
  requireInt(*object, "bravery", 0, 100, where, errors, attributes.bravery);
  requireInt(*object, "intelligence", 0, 100, where, errors, attributes.intelligence);
  requireInt(*object, "awareness", 0, 100, where, errors, attributes.awareness);
  requireInt(*object, "strength", 0, 100, where, errors, attributes.strength);
  requireInt(*object, "agility", 0, 100, where, errors, attributes.agility);
  requireInt(*object, "stealth", 0, 100, where, errors, attributes.stealth);
  requireInt(*object, "leadership", 0, 100, where, errors, attributes.leadership);
  return attributes;
}

Personality parsePersonality(const json &value, const std::string &where,
                             std::vector<std::string> &errors) {
  Personality personality;
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return personality;
  }
  rejectUnknown(*object, kPersonalityKeys, where, errors);
  requireInt(*object, "riskPreference", -100, 100, where, errors, personality.riskPreference);
  requireInt(*object, "sociability", -100, 100, where, errors, personality.sociability);
  requireInt(*object, "caution", -100, 100, where, errors, personality.caution);
  requireInt(*object, "emotionalStability", -100, 100, where, errors, personality.emotionalStability);
  return personality;
}

CharacterType parseCharacter(const json &value, std::size_t index,
                             std::vector<std::string> &errors) {
  CharacterType character;
  const std::string where = "characters[" + std::to_string(index) + "]";
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return character;
  }
  rejectUnknown(*object, kCharacterKeys, where, errors);
  requireString(*object, "name", where, errors, character.name);
  if (object->contains("attributes")) {
    character.attributes =
        parseAttributes((*object)["attributes"], where + ".attributes", errors);
  } else {
    errors.push_back(where + ": missing required field \"attributes\"");
  }
  if (object->contains("personality")) {
    character.personality =
        parsePersonality((*object)["personality"], where + ".personality", errors);
  } else {
    errors.push_back(where + ": missing required field \"personality\"");
  }
  return character;
}

// ---------------------------------------------------------------------------
// SIM-105: the threats slot. The same posture as the character parsers —
// every section required, every key required, unknown fields refused with the
// supported vocabulary listed.
// ---------------------------------------------------------------------------

ThreatCapabilities parseCapabilities(const json &value, const std::string &where,
                                     std::vector<std::string> &errors) {
  ThreatCapabilities capabilities;
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return capabilities;
  }
  rejectUnknown(*object, kCapabilityKeys, where, errors);
  requireBool(*object, "canAttack", where, errors, capabilities.canAttack);
  requireBool(*object, "canHide", where, errors, capabilities.canHide);
  requireBool(*object, "canRetreat", where, errors, capabilities.canRetreat);
  requireBool(*object, "canSearch", where, errors, capabilities.canSearch);
  requireBool(*object, "canGuard", where, errors, capabilities.canGuard);
  return capabilities;
}

ThreatSenses parseThreatSenses(const json &value, const std::string &where,
                               std::vector<std::string> &errors) {
  ThreatSenses senses;
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return senses;
  }
  rejectUnknown(*object, kThreatSenseKeys, where, errors);
  requireBool(*object, "vision", where, errors, senses.vision);
  requireFiniteNumber(*object, "visionRange", 0.0, where, errors, senses.visionRange);
  requireBool(*object, "hearing", where, errors, senses.hearing);
  requireFiniteNumber(*object, "hearingRange", 0.0, where, errors, senses.hearingRange);
  return senses;
}

ThreatAttack parseThreatAttack(const json &value, const std::string &where,
                               std::vector<std::string> &errors) {
  ThreatAttack attack;
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return attack;
  }
  rejectUnknown(*object, kThreatAttackKeys, where, errors);
  // Damage is whole condition points; the format enforces the channel's own
  // bounds (0..100) rather than letting a hand-authored value depend on the
  // resolution's clamp. Accuracy is a raw fraction with no format-side
  // range: the engine's hit roll degrades by contract (negatives and NaN
  // miss; >= 1 always hits), so authors own [0, 1] — the format checks
  // finiteness only.
  requireInt(*object, "damage", 0, 100, where, errors, attack.damage);
  requireFiniteNumber(*object, "accuracy", 0.0, where, errors, attack.accuracy);
  return attack;
}

std::map<std::string, double> parsePriorityScales(const json &value,
                                                  const std::string &where,
                                                  std::vector<std::string> &errors) {
  std::map<std::string, double> scales;
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return scales;
  }
  rejectUnknown(*object, kPriorityScaleKeys, where, errors);
  // The deferred-by-name rule, one more site: avoidArea is refused exactly as
  // parseObjective refuses it as an objective type — the planner has no
  // semantics for it, so its scale could never take effect.
  if (object->contains("avoidArea")) {
    errors.push_back(where + ": priority scale \"avoidArea\" is deferred — "
                     "the planner has no semantics for the objective type; "
                     "supported: " + join(kPriorityScaleKeys));
  }
  for (const std::string &key : kPriorityScaleKeys) {
    if (!object->contains(key)) {
      errors.push_back(where + ": missing required priority scale \"" + key + "\"");
      continue;
    }
    // No lower bound: a negative scale passes through to the engine
    // unvalidated (threat.hpp — SIM-063 owns any future clamp), so the
    // format's only check is finiteness. -INFINITY is the "no bound" floor.
    double scale = 0.0;
    if (requireFiniteNumber(*object, key, -INFINITY, where, errors, scale)) {
      scales[key] = scale;
    }
  }
  return scales;
}

ThreatType parseThreat(const json &value, std::size_t index,
                       std::vector<std::string> &errors) {
  ThreatType threat;
  const std::string where = "threats[" + std::to_string(index) + "]";
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return threat;
  }
  rejectUnknown(*object, kThreatKeys, where, errors);
  requireString(*object, "name", where, errors, threat.name);
  if (object->contains("attributes")) {
    threat.attributes =
        parseAttributes((*object)["attributes"], where + ".attributes", errors);
  } else {
    errors.push_back(where + ": missing required field \"attributes\"");
  }
  if (object->contains("capabilities")) {
    threat.capabilities =
        parseCapabilities((*object)["capabilities"], where + ".capabilities", errors);
  } else {
    errors.push_back(where + ": missing required field \"capabilities\"");
  }
  if (object->contains("senses")) {
    threat.senses =
        parseThreatSenses((*object)["senses"], where + ".senses", errors);
  } else {
    errors.push_back(where + ": missing required field \"senses\"");
  }
  if (object->contains("priorityScales")) {
    threat.priorityScales =
        parsePriorityScales((*object)["priorityScales"], where + ".priorityScales", errors);
  } else {
    errors.push_back(where + ": missing required field \"priorityScales\"");
  }
  if (object->contains("attack")) {
    threat.attack =
        parseThreatAttack((*object)["attack"], where + ".attack", errors);
  } else {
    errors.push_back(where + ": missing required field \"attack\"");
  }
  return threat;
}

State parseState(const json &value, const std::string &where,
                 std::vector<std::string> &errors) {
  State state;
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return state;
  }
  rejectUnknown(*object, kStateKeys, where, errors);
  requireInt(*object, "fear", 0, 100, where, errors, state.fear);
  requireInt(*object, "health", 0, 100, where, errors, state.health);
  requireInt(*object, "fatigue", 0, 100, where, errors, state.fatigue);
  return state;
}

// A threat instance's state: health and fatigue only. A "fear" key is refused
// by the unknown-field rule (threats carry no PsychologyState — the key could
// never be applied), and the supported list names what a threat's state can
// carry.
State parseThreatState(const json &value, const std::string &where,
                       std::vector<std::string> &errors) {
  State state;
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return state;
  }
  rejectUnknown(*object, kThreatStateKeys, where, errors);
  requireInt(*object, "health", 0, 100, where, errors, state.health);
  requireInt(*object, "fatigue", 0, 100, where, errors, state.fatigue);
  return state;
}

// Maps the objective-type string to the enum; records an error if unknown.
bool objectiveKindFromString(const std::string &type, ObjectiveKind &out) {
  if (type == "moveToLocation") { out = ObjectiveKind::kMoveToLocation; return true; }
  if (type == "follow") { out = ObjectiveKind::kFollow; return true; }
  if (type == "stay") { out = ObjectiveKind::kStay; return true; }
  if (type == "investigate") { out = ObjectiveKind::kInvestigate; return true; }
  if (type == "hide") { out = ObjectiveKind::kHide; return true; }
  return false;
}

// The target kind each objective type takes — the engine's ObjectiveTargetOf
// table (objective.hpp), mirrored exactly so a scenario can never load an
// objective the engine would refuse at insertion (kTargetKindMismatch).
// moveToLocation takes a room; investigate takes a point; follow takes an
// instance; stay and hide take none (each carries the empty payload the
// engine's variant keeps one-alternative-per-type for).
bool targetPairsWithType(TargetKind kind, ObjectiveKind type) {
  switch (type) {
    case ObjectiveKind::kMoveToLocation: return kind == TargetKind::kRoom;
    case ObjectiveKind::kFollow:         return kind == TargetKind::kInstance;
    case ObjectiveKind::kStay:           return kind == TargetKind::kNone;
    case ObjectiveKind::kInvestigate:    return kind == TargetKind::kPoint;
    case ObjectiveKind::kHide:           return kind == TargetKind::kNone;
  }
  return false;
}

// The target-kind name each objective type takes, for error messages.
const char *requiredTargetName(ObjectiveKind type) {
  switch (type) {
    case ObjectiveKind::kMoveToLocation: return "room";
    case ObjectiveKind::kFollow:         return "instance";
    case ObjectiveKind::kStay:           return "(no target)";
    case ObjectiveKind::kInvestigate:    return "point";
    case ObjectiveKind::kHide:           return "(no target)";
  }
  return "?";
}

// Parses the target and validates it pairs with `type`. The target's shape is
// read from its keys; a shape that does not belong to the objective type is a
// load error (the engine's kTargetKindMismatch, caught at load time).
Target parseTarget(const json &value, ObjectiveKind type,
                   const std::string &where, std::vector<std::string> &errors) {
  Target target;
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return target;
  }

  const bool hasRoom = object->contains("room");
  const bool hasPoint = object->contains("point");
  const bool hasInstance = object->contains("instance");

  // Reject unknown target keys up front. The area keys ("center", "radius")
  // are no longer part of the vocabulary: their only consumer, avoidArea, is
  // deferred (the planner answers kGoalUnsupported), so a target carrying
  // them is refused whatever the objective type.
  const std::vector<std::string> allowed = {"room", "point", "instance"};
  rejectUnknown(*object, allowed, where, errors);

  // A target carries exactly one kind: room, point, or instance. Any mix
  // fails closed (D2). The pair-wise checks this replaces missed combinations
  // such as room+instance, which would otherwise load with the extra key
  // silently ignored.
  const int kindCount =
      (hasRoom ? 1 : 0) + (hasPoint ? 1 : 0) + (hasInstance ? 1 : 0);
  if (kindCount > 1) {
    errors.push_back(where + ": target combines more than one target kind; use "
                     "exactly one of \"room\", \"point\", or \"instance\"");
    return target;
  }

  if (hasRoom) {
    target.kind = TargetKind::kRoom;
    requireString(*object, "room", where, errors, target.room);
  } else if (hasPoint) {
    target.kind = TargetKind::kPoint;
    requireVec2(*object, "point", where, errors, target.x, target.y);
  } else if (hasInstance) {
    target.kind = TargetKind::kInstance;
    requireString(*object, "instance", where, errors, target.instance);
  } else if (type == ObjectiveKind::kStay || type == ObjectiveKind::kHide) {
    target.kind = TargetKind::kNone; // stay and hide take no target.
  } else {
    errors.push_back(where + ": target is empty but required for this objective type");
    return target;
  }

  // Pair the resolved target kind against the objective type — the engine's
  // ObjectiveTargetOf table, mirrored exactly (targetPairsWithType): each
  // type takes one kind and only one. A looser pairing here would let a
  // scenario load an objective the engine refuses at insertion.
  if (!targetPairsWithType(target.kind, type)) {
    if (type == ObjectiveKind::kStay || type == ObjectiveKind::kHide) {
      errors.push_back(where + ": " +
                       (type == ObjectiveKind::kStay ? "stay" : "hide") +
                       " takes no target; remove the \"target\" field");
    } else {
      const char *typeName =
          type == ObjectiveKind::kMoveToLocation ? "moveToLocation"
          : type == ObjectiveKind::kFollow       ? "follow"
                                                 : "investigate";
      errors.push_back(where + ": objective type \"" + typeName +
                       "\" takes a \"" + requiredTargetName(type) +
                       "\" target; the target carries a \"" +
                       (target.kind == TargetKind::kRoom
                            ? "room"
                            : target.kind == TargetKind::kPoint
                                ? "point"
                                : "instance") +
                       "\"");
    }
  }
  return target;
}

Objective parseObjective(const json &value, std::size_t index,
                         std::vector<std::string> &errors) {
  Objective objective;
  const std::string where = "objectives[" + std::to_string(index) + "]";
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return objective;
  }
  rejectUnknown(*object, kObjectiveKeys, where, errors);
  requireString(*object, "label", where, errors, objective.label);

  if (!object->contains("type")) {
    errors.push_back(where + ": missing required field \"type\"");
    return objective;
  }
  const json &typeValue = (*object)["type"];
  if (!typeValue.is_string()) {
    errors.push_back(where + ": \"type\" must be a string");
    return objective;
  }
  const std::string typeString = typeValue.get<std::string>();
  if (typeString == "avoidArea") {
    // Known to the engine's vocabulary but deferred, not unknown: the
    // planner has no semantics for it (kGoalUnsupported — the objective
    // could never complete or fail observably), so a scenario using it
    // could never reach an assertable outcome. Refused by name (D2).
    errors.push_back(where + ": objective type \"avoidArea\" is deferred — "
                     "the planner has no semantics for it (kGoalUnsupported); "
                     "supported: " + join(kObjectiveTypes));
    return objective;
  }
  if (!objectiveKindFromString(typeString, objective.type)) {
    errors.push_back(where + ": unknown objective type \"" + typeString +
                     "\"; supported: " + join(kObjectiveTypes));
    return objective;
  }

  if (object->contains("target")) {
    objective.target =
        parseTarget((*object)["target"], objective.type, where + ".target", errors);
  } else if (objective.type != ObjectiveKind::kStay &&
             objective.type != ObjectiveKind::kHide) {
    errors.push_back(where + ": missing required field \"target\"");
  }
  return objective;
}

Instance parseInstance(const json &value, std::size_t index,
                       std::vector<std::string> &errors) {
  Instance instance;
  const std::string where = "instances[" + std::to_string(index) + "]";
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return instance;
  }
  rejectUnknown(*object, kInstanceKeys, where, errors);
  requireString(*object, "name", where, errors, instance.name);

  // SIM-105: an instance is a threat as much as a character — exactly one of
  // the two type-pool keys names what it spawns.
  const bool hasCharacter = object->contains("character");
  const bool hasThreat = object->contains("threat");
  const bool threatKind = hasThreat;
  if (hasCharacter == hasThreat) {
    errors.push_back(where + ": an instance must name exactly one type — "
                     "\"character\" XOR \"threat\" (found " +
                     std::string(hasCharacter && hasThreat ? "both" : "neither") +
                     ")");
  } else if (hasCharacter) {
    requireString(*object, "character", where, errors, instance.character);
  } else {
    requireString(*object, "threat", where, errors, instance.threat);
  }

  requireString(*object, "room", where, errors, instance.room);
  requireVec2(*object, "position", where, errors, instance.x, instance.y);

  // State: required for character instances (all three dimensions); optional
  // for threat instances, which carry health and fatigue only — an omitted
  // state leaves the spawn defaults in place, a present one is parsed against
  // the threat key set (a "fear" key is refused there as unknown).
  if (object->contains("state")) {
    instance.hasState = true;
    instance.state = threatKind
                         ? parseThreatState((*object)["state"], where + ".state", errors)
                         : parseState((*object)["state"], where + ".state", errors);
  } else if (!threatKind) {
    errors.push_back(where + ": missing required field \"state\"");
  }

  // Objectives: required (and non-empty) for character instances; optional for
  // threat instances — threats also self-generate, so an instance may hold no
  // authored objectives at all. A present array is non-empty either way.
  if (object->contains("objectives") && (*object)["objectives"].is_array()) {
    const json &list = (*object)["objectives"];
    if (list.empty()) {
      errors.push_back(where + ": \"objectives\" must hold at least one objective");
    }
    for (std::size_t i = 0; i < list.size(); ++i) {
      instance.objectives.push_back(
          parseObjective(list[i], i, errors));
    }
  } else if (object->contains("objectives")) {
    errors.push_back(where + ": \"objectives\" must be an array");
  } else if (!threatKind) {
    errors.push_back(where + ": missing required field \"objectives\" (an array)");
  }
  return instance;
}

Assertion parseAssertion(const json &value, std::size_t index,
                         std::vector<std::string> &errors) {
  Assertion assertion;
  const std::string where = "assertions[" + std::to_string(index) + "]";
  const json *object = asObject(value, where, errors);
  if (object == nullptr) {
    return assertion;
  }
  rejectUnknown(*object, kAssertionKeys, where, errors);

  if (!object->contains("check")) {
    errors.push_back(where + ": missing required field \"check\"");
    return assertion;
  }
  const json &checkValue = (*object)["check"];
  if (!checkValue.is_string() || checkValue.get<std::string>() != "objectiveOutcome") {
    errors.push_back(where + ": unknown check \"" +
                     (checkValue.is_string() ? checkValue.get<std::string>() : std::string("<non-string>")) +
                     "\"; supported: objectiveOutcome");
    return assertion;
  }

  requireString(*object, "instance", where, errors, assertion.instance);
  requireString(*object, "objective", where, errors, assertion.objective);

  if (!object->contains("expect")) {
    errors.push_back(where + ": missing required field \"expect\"");
    return assertion;
  }
  const json &expectValue = (*object)["expect"];
  if (!expectValue.is_string()) {
    errors.push_back(where + ": \"expect\" must be a string");
    return assertion;
  }
  const std::string expectString = expectValue.get<std::string>();
  if (expectString == "completed") {
    assertion.expect = Outcome::kCompleted;
  } else if (expectString == "rejected") {
    assertion.expect = Outcome::kRejected;
  } else if (expectString == "planFailed") {
    assertion.expect = Outcome::kPlanFailed;
  } else if (expectString == "noPlan") {
    assertion.expect = Outcome::kNoPlan;
  } else {
    errors.push_back(where + ": unknown expect \"" + expectString +
                     "\"; supported: " + join(kOutcomes));
  }
  return assertion;
}

// ---------------------------------------------------------------------------
// Cross-reference validation (after every structure parsed).
// ---------------------------------------------------------------------------

void validateReferences(const ScenarioDocument &document,
                        std::vector<std::string> &errors) {
  // Character names unique; instances reference an existing character.
  for (std::size_t i = 0; i < document.characters.size(); ++i) {
    for (std::size_t j = i + 1; j < document.characters.size(); ++j) {
      if (document.characters[i].name == document.characters[j].name) {
        errors.push_back("characters: duplicate character name \"" +
                         document.characters[i].name + "\"");
      }
    }
  }
  // SIM-105: threat names unique, in the same pairwise posture.
  for (std::size_t i = 0; i < document.threats.size(); ++i) {
    for (std::size_t j = i + 1; j < document.threats.size(); ++j) {
      if (document.threats[i].name == document.threats[j].name) {
        errors.push_back("threats: duplicate threat name \"" +
                         document.threats[i].name + "\"");
      }
    }
  }
  for (std::size_t i = 0; i < document.instances.size(); ++i) {
    const Instance &instance = document.instances[i];
    // The type-pool reference: a threat instance (SIM-105) references the
    // threats pool, every other instance the characters pool. A hand-built
    // document with both pools empty lands in the character branch and is
    // refused there ("does not match any characters[].name") — fail closed.
    if (!instance.threat.empty()) {
      bool found = false;
      for (const ThreatType &threat : document.threats) {
        if (threat.name == instance.threat) {
          found = true;
          break;
        }
      }
      if (!found) {
        errors.push_back("instances[" + std::to_string(i) + "]: threat \"" +
                         instance.threat + "\" does not match any threats[].name");
      }
    } else {
      bool found = false;
      for (const CharacterType &character : document.characters) {
        if (character.name == instance.character) {
          found = true;
          break;
        }
      }
      if (!found) {
        errors.push_back("instances[" + std::to_string(i) + "]: character \"" +
                         instance.character + "\" does not match any characters[].name");
      }
    }
    // Instance names unique; objective labels unique within the instance.
    for (std::size_t j = i + 1; j < document.instances.size(); ++j) {
      if (document.instances[j].name == instance.name) {
        errors.push_back("instances: duplicate instance name \"" + instance.name + "\"");
      }
    }
    for (std::size_t a = 0; a < instance.objectives.size(); ++a) {
      for (std::size_t b = a + 1; b < instance.objectives.size(); ++b) {
        if (instance.objectives[a].label == instance.objectives[b].label) {
          errors.push_back("instances[" + std::to_string(i) +
                           "]: duplicate objective label \"" + instance.objectives[a].label + "\"");
        }
      }
    }
    // A follow objective must not target its own instance.
    for (const Objective &objective : instance.objectives) {
      if (objective.type == ObjectiveKind::kFollow &&
          objective.target.kind == TargetKind::kInstance &&
          objective.target.instance == instance.name) {
        errors.push_back("instances[" + std::to_string(i) + "]: objective \"" +
                         objective.label + "\" follows its own instance");
      }
    }
  }
  // Assertions reference an existing instance and a label it holds.
  for (std::size_t i = 0; i < document.assertions.size(); ++i) {
    const Assertion &assertion = document.assertions[i];
    const Instance *target = nullptr;
    for (const Instance &instance : document.instances) {
      if (instance.name == assertion.instance) {
        target = &instance;
        break;
      }
    }
    if (target == nullptr) {
      errors.push_back("assertions[" + std::to_string(i) + "]: instance \"" +
                       assertion.instance + "\" does not match any instances[].name");
      continue;
    }
    // SIM-105: noPlan is refused by name for threat instances, exactly as
    // avoidArea is refused as an objective type — the verdict is observable
    // through the decision diagnostics, and the diagnostics store is
    // character-keyed until SIM-066 (a threat's decision work runs unrecorded,
    // decision_loop.cpp), so the expectation could never be satisfied.
    if (assertion.expect == Outcome::kNoPlan && !target->threat.empty()) {
      errors.push_back("assertions[" + std::to_string(i) +
                       "]: noPlan expectations cannot be observed for threat "
                       "instance \"" + target->name + "\" — the decision "
                       "diagnostics are character-keyed until SIM-066");
      continue;
    }
    bool labelFound = false;
    for (const Objective &objective : target->objectives) {
      if (objective.label == assertion.objective) {
        labelFound = true;
        break;
      }
    }
    if (!labelFound) {
      errors.push_back("assertions[" + std::to_string(i) + "]: instance \"" +
                       assertion.instance + "\" holds no objective labelled \"" +
                       assertion.objective + "\"");
    }
  }
}

} // namespace

// ---------------------------------------------------------------------------
// Public entry points.
// ---------------------------------------------------------------------------

LoadResult parseScenarioText(const std::string &text, const std::string &sourcePath) {
  LoadResult result;

  json root;
  try {
    root = json::parse(text);
  } catch (const json::exception &exception) {
    result.errors.push_back(std::string("malformed JSON: ") + exception.what());
    return result;
  }

  const json *object = asObject(root, "scenario", result.errors);
  if (object == nullptr) {
    return result;
  }

  rejectUnknown(*object, kTopLevelKeys, "scenario", result.errors);

  if (!object->contains("format") || !(*object)["format"].is_string() ||
      (*object)["format"].get<std::string>() != "barricade.scenario") {
    result.errors.push_back(
        "scenario: \"format\" must be the string \"barricade.scenario\"");
  }
  if (!object->contains("version") || !(*object)["version"].is_number_integer() ||
      (*object)["version"].get<long long>() != 1) {
    result.errors.push_back("scenario: \"version\" must be 1");
  }

  // Optional descriptive metadata (the only tolerated free-text fields).
  if (object->contains("name") && (*object)["name"].is_string()) {
    result.document.name = (*object)["name"].get<std::string>();
  }
  if (object->contains("notes") && (*object)["notes"].is_string()) {
    result.document.notes = (*object)["notes"].get<std::string>();
  }

  // seed (required, unsigned).
  if (!object->contains("seed")) {
    result.errors.push_back("scenario: missing required field \"seed\"");
  } else if (!(*object)["seed"].is_number_unsigned() &&
             !(*object)["seed"].is_number_integer()) {
    result.errors.push_back("scenario: \"seed\" must be an integer");
  } else {
    const long long raw = (*object)["seed"].get<long long>();
    if (raw < 0) {
      result.errors.push_back("scenario: \"seed\" must not be negative");
    } else {
      result.document.seed = static_cast<std::uint64_t>(raw);
    }
  }

  // run.turnLimit (required, positive).
  if (object->contains("run")) {
    const json *run = asObject((*object)["run"], "run", result.errors);
    if (run != nullptr) {
      rejectUnknown(*run, kRunKeys, "run", result.errors);
      int turnLimit = 0;
      if (requireInt(*run, "turnLimit", 1, 1000000, "run", result.errors, turnLimit)) {
        result.document.turnLimit = turnLimit;
      }
    }
  } else {
    result.errors.push_back("scenario: missing required field \"run\"");
  }

  // blueprint.file (required).
  std::string blueprintFile;
  if (object->contains("blueprint")) {
    const json *blueprint = asObject((*object)["blueprint"], "blueprint", result.errors);
    if (blueprint != nullptr) {
      rejectUnknown(*blueprint, kBlueprintKeys, "blueprint", result.errors);
      requireString(*blueprint, "file", "blueprint", result.errors, blueprintFile);
    }
  } else {
    result.errors.push_back("scenario: missing required field \"blueprint\"");
  }

  // characters (required, non-empty).
  if (object->contains("characters") && (*object)["characters"].is_array()) {
    const json &list = (*object)["characters"];
    if (list.empty()) {
      result.errors.push_back("scenario: \"characters\" must hold at least one character");
    }
    for (std::size_t i = 0; i < list.size(); ++i) {
      result.document.characters.push_back(parseCharacter(list[i], i, result.errors));
    }
  } else {
    result.errors.push_back("scenario: missing required field \"characters\" (an array)");
  }

  // threats (SIM-105, optional): authored threat types. Absent — or an empty
  // array, which carries the same content — is a character-only scenario;
  // every file shipped before SIM-105 parses to an empty vector unchanged.
  // Unlike characters/instances/assertions there is no "at least one" floor:
  // a scenario is free to author no threats at all.
  if (object->contains("threats")) {
    if (!(*object)["threats"].is_array()) {
      result.errors.push_back("scenario: \"threats\" must be an array");
    } else {
      const json &list = (*object)["threats"];
      for (std::size_t i = 0; i < list.size(); ++i) {
        result.document.threats.push_back(parseThreat(list[i], i, result.errors));
      }
    }
  }

  // instances (required, non-empty).
  if (object->contains("instances") && (*object)["instances"].is_array()) {
    const json &list = (*object)["instances"];
    if (list.empty()) {
      result.errors.push_back("scenario: \"instances\" must hold at least one instance");
    }
    for (std::size_t i = 0; i < list.size(); ++i) {
      result.document.instances.push_back(parseInstance(list[i], i, result.errors));
    }
  } else {
    result.errors.push_back("scenario: missing required field \"instances\" (an array)");
  }

  // assertions (required, non-empty).
  if (object->contains("assertions") && (*object)["assertions"].is_array()) {
    const json &list = (*object)["assertions"];
    if (list.empty()) {
      result.errors.push_back("scenario: \"assertions\" must hold at least one assertion");
    }
    for (std::size_t i = 0; i < list.size(); ++i) {
      result.document.assertions.push_back(parseAssertion(list[i], i, result.errors));
    }
  } else {
    result.errors.push_back("scenario: missing required field \"assertions\" (an array)");
  }

  // Resolve the blueprint path relative to the scenario file (D6).
  if (!blueprintFile.empty()) {
    if (sourcePath.empty()) {
      result.document.blueprintPath = blueprintFile;
    } else {
      const std::filesystem::path base = std::filesystem::path(sourcePath).parent_path();
      result.document.blueprintPath = (base / blueprintFile).lexically_normal().string();
    }
  }

  validateReferences(result.document, result.errors);
  return result;
}

LoadResult loadScenarioFile(const std::string &path) {
  LoadResult result;
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    result.errors.push_back("cannot open scenario file: " + path);
    return result;
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  return parseScenarioText(buffer.str(), path);
}

} // namespace barricade::scenario