#pragma once

/// \file
/// \brief The parsed, validated in-memory representation of a scenario
/// (SIM-038; lifted into the core in SIM-088). Design: docs/proposals/
/// sim-038-character-differentiation-scenarios.md.
///
/// A \c ScenarioDocument is pure data. The loader (scenario_loader.hpp) fills
/// it from a \c .json file and validates it fail-closed; clients (the scenario
/// runner, the editor's session) consume it to build a world, run it, and
/// evaluate the assertions. It deliberately holds **no engine types** —
/// attribute/trait/objective values are plain integers, strings and enums here
/// and are converted at each client's edges — so this header depends on nothing
/// but the standard library: a client that only consumes the document types
/// never pays for the JSON parser, and the format stays testable in isolation.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace barricade::scenario {

/// \brief The seven attributes, in \c AttributeKind declaration order.
///
/// Each value is 0..100 (neutral 50). Field order mirrors the schema's
/// \c characters[].attributes keys; the runner packs them into the engine's
/// complete-array \c AttributeSet::tryCreate in exactly this order.
struct Attributes {
  int bravery = 0;
  int intelligence = 0;
  int awareness = 0;
  int strength = 0;
  int agility = 0;
  int stealth = 0;
  int leadership = 0;
};

/// \brief The four personality traits, in \c PersonalityTraitKind order.
///
/// Each value is -100..100 (neutral 0).
struct Personality {
  int riskPreference = 0;
  int sociability = 0;
  int caution = 0;
  int emotionalStability = 0;
};

/// \brief An authored character \e type: a name, a complete attribute set and a
/// complete personality. Not placed in the world by itself (D7) — instances
/// spawn it.
struct CharacterType {
  std::string name;
  Attributes attributes;
  Personality personality;
};

// ---------------------------------------------------------------------------
// Threat types (SIM-105): the threats slot of the format, mirroring the
// characters split — authored types here, placements in \c Instance. Every
// member mirrors its engine counterpart (threat.hpp) as plain data; the
// clients convert at their edges, exactly as with \c CharacterType. The
// loader requires every section and every key of a threat type (the D8
// full-explicitness posture the attributes and personality sets established):
// there are no defaulted threat fields in the format — what an author did not
// spell out is not content the scenario carries.
// ---------------------------------------------------------------------------

/// \brief A threat's capability flags, mirroring \c ThreatCapabilities.
///
/// All five, all explicit (the completeness posture above): what the type may
/// do, and nothing more — the engine treats them as permissions, never
/// obligations, and degrades when a rule reads an unset flag.
struct ThreatCapabilities {
  bool canAttack = false;
  bool canHide = false;
  bool canRetreat = false;
  bool canSearch = false;
  bool canGuard = false;
};

/// \brief A threat's authored senses, mirroring \c ThreatSenses.
///
/// Ranges are metres, finite and non-negative in the format; the engine's
/// fail-closed spawn mapping (a sense is wired iff its flag is set and its
/// range finite and positive) is the consumer's, unchanged. Zero/false means
/// "no such sense".
struct ThreatSenses {
  bool vision = false;
  double visionRange = 0.0;
  bool hearing = false;
  double hearingRange = 0.0;
};

/// \brief A threat's attack configuration, mirroring \c ThreatAttackProperties.
///
/// \c damage is whole points (0..100 in the format — the condition channel's
/// bounds); \c accuracy is a raw fraction the engine's hit roll degrades by
/// contract (the format validates finiteness only — authors own the range,
/// the engine owns the clamping).
struct ThreatAttack {
  int damage = 0;
  double accuracy = 0.0;
};

/// \brief An authored threat \e type: a name and the complete
/// \c ThreatProperties surface. Not placed by itself — instances spawn it.
///
/// \c priorityScales holds one finite scale per \e executable objective type
/// (the engine's \c ObjectiveType minus the deferred \c avoidArea, which the
/// format refuses by name everywhere — a scale for a type that can never
/// exist as an objective could never take effect). The keys are the format's
/// objective-type names (\c moveToLocation, \c follow, \c stay,
/// \c investigate, \c attack, \c retreat, \c hide, \c searchArea); the runner
/// maps them onto the engine's index space. An empty map means the document
/// was not loader-parsed (hand-built); a loader-parsed type always holds all
/// eight.
struct ThreatType {
  std::string name;
  Attributes attributes;
  ThreatCapabilities capabilities;
  ThreatSenses senses;
  std::map<std::string, double> priorityScales;
  ThreatAttack attack;
};

/// \brief The scenario's objective-type vocabulary — the executable subset the
/// loader accepts. Anything outside it fails closed (D2). The set mirrors the
/// engine's executable vocabulary: the engine's \c kAvoidArea is deliberately
/// absent because the planner has no semantics for it (\c kGoalUnsupported —
/// a scenario using it could never reach an assertable outcome), so the loader
/// refuses the type by name until the planner supports it. \c kHide (SIM-108)
/// is in: the planner has full semantics for it (the \c HiddenPredicate and
/// the \c +kHidden effect, SIM-045), so a scenario ordering a character to
/// hide reaches an assertable outcome like any other type.
enum class ObjectiveKind {
  kMoveToLocation,
  kFollow,
  kStay,
  kInvestigate,
  kHide,
};

/// \brief Which target payload a given objective carries. The loader derives
/// this from the target's keys and validates the pairing against the objective
/// type, mirroring the engine's \c ObjectiveTargetOf table exactly (a
/// \c moveToLocation with a \c point target is a load error, as is an
/// \c investigate with a \c room target — the engine refuses those at
/// insertion, so the format refuses them at load time).
enum class TargetKind {
  kRoom,     ///< moveToLocation — a named blueprint room.
  kPoint,    ///< investigate — a world-space point.
  kInstance, ///< follow — another instance's name.
  kNone,     ///< stay/hide — no target.
};

/// \brief An objective's target, as authored. Only the fields belonging to
/// \c kind are meaningful; the rest are left at their defaults.
struct Target {
  TargetKind kind = TargetKind::kNone;
  std::string room;      ///< kRoom: the blueprint room name.
  double x = 0.0;        ///< kPoint: the point's x.
  double y = 0.0;        ///< kPoint: the point's y.
  std::string instance;  ///< kInstance: the followed instance's name.
};

/// \brief A given objective: a label (the handle assertions use, D-§5.4), a
/// type, and a target.
struct Objective {
  std::string label;
  ObjectiveKind type = ObjectiveKind::kMoveToLocation;
  Target target;
};

/// \brief An instance's initial physical/psychological state. 0..100 each.
struct State {
  int fear = 0;
  int health = 0;
  int fatigue = 0;
};

/// \brief A spawned agent: which type, where it stands, in what state,
/// holding which objectives. Since SIM-105 an instance is a \e threat as much
/// as a character: \c character and \c threat name the two type pools, and a
/// valid document holds exactly one of the two per instance (the loader
/// enforces it; clients fail closed on a hand-built document that breaks the
/// invariant).
struct Instance {
  std::string name;
  std::string character;  ///< A CharacterType::name (character instances).
  std::string threat;     ///< A ThreatType::name (threat instances; SIM-105).
  std::string room;       ///< A blueprint room name.
  double x = 0.0;
  double y = 0.0;
  /// True when the instance carries an authored \c state. Character instances
  /// always do (the format requires it); threat instances may omit it — an
  /// omitted state leaves the spawn defaults in place, so clients must seed
  /// from the struct only when this is set (SIM-105).
  bool hasState = false;
  State state;
  std::vector<Objective> objectives;
};

/// \brief The three outcomes an \c objectiveOutcome assertion can expect.
enum class Outcome {
  kCompleted,   ///< Accepted and its plan ran to completion.
  kRejected,    ///< Not pursued — a personal (kInternal) objective was.
  kPlanFailed,  ///< Pursued, but its plan failed (and it did not complete).
  kNoPlan,      ///< Committed, but the planner never produced a plan for it.
                ///  Observed through the decision diagnostics, not events:
                ///  a never-plannable objective engages no plan, and
                ///  failPlan records only against an engaged one, so the
                ///  no-plan verdict rides the reconciliation record.
};

/// \brief One assertion: the fate expected of one given objective.
struct Assertion {
  std::string instance;   ///< An Instance::name.
  std::string objective;  ///< An Objective::label within that instance.
  Outcome expect = Outcome::kCompleted;
};

/// \brief A whole scenario file, parsed and validated.
struct ScenarioDocument {
  std::string name;           ///< Optional descriptive metadata.
  std::string notes;          ///< Optional descriptive metadata.
  std::uint64_t seed = 0;     ///< Reproducibility record (the run is deterministic).
  int turnLimit = 0;          ///< Max simulation steps.
  std::string blueprintPath;  ///< Blueprint file, resolved relative to the scenario (D6).
  std::vector<CharacterType> characters;
  /// Authored threat types (SIM-105). Optional section: absent (or empty) is
  /// a character-only scenario — every file shipped before SIM-105 parses to
  /// an empty vector here, bit-identically.
  std::vector<ThreatType> threats;
  std::vector<Instance> instances;
  std::vector<Assertion> assertions;
};

} // namespace barricade::scenario