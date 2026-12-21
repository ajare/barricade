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

/// \brief The scenario's objective-type vocabulary — the executable subset the
/// loader accepts. Anything outside it fails closed (D2). The set mirrors the
/// engine's executable vocabulary: the engine's \c kAvoidArea is deliberately
/// absent because the planner has no semantics for it (\c kGoalUnsupported —
/// a scenario using it could never reach an assertable outcome), so the loader
/// refuses the type by name until the planner supports it.
enum class ObjectiveKind {
  kMoveToLocation,
  kFollow,
  kStay,
  kInvestigate,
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
  kNone,     ///< stay — no target.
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

/// \brief A spawned character: which type, where it stands, in what state,
/// holding which objectives.
struct Instance {
  std::string name;
  std::string character;  ///< A CharacterType::name.
  std::string room;       ///< A blueprint room name.
  double x = 0.0;
  double y = 0.0;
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
  std::vector<Instance> instances;
  std::vector<Assertion> assertions;
};

} // namespace barricade::scenario