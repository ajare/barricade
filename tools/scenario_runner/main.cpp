// barricade_scenario — run a character-differentiation scenario (SIM-038).
//
// Usage:
//   barricade_scenario <scenario.json> [--verbose] [--trace]
//
// --verbose prints the parsed cast, instances and objectives before running.
// --trace journals the run: every event the simulation delivers, printed as
// it lands — "turn N @t <Event>" lines with ids resolved to instance names,
// room names and objective labels (the full diagnostic trace, SIM-046).
//
// Exit codes:
//   0  every assertion held
//   1  at least one assertion failed
//   2  the scenario could not be loaded or the world could not be built/run

#include "barricade/scenario/scenario_document.hpp"
#include "barricade/scenario/scenario_loader.hpp"
#include "scenario_runner.hpp"

#include <iostream>
#include <string>

namespace {

using namespace barricade::scenario;

const char *outcomeName(Outcome outcome) {
  switch (outcome) {
    case Outcome::kCompleted:
      return "completed";
    case Outcome::kRejected:
      return "rejected";
    case Outcome::kPlanFailed:
      return "planFailed";
    case Outcome::kNoPlan:
      return "noPlan";
  }
  return "?";
}

int usage() {
  std::cerr << "usage: barricade_scenario <scenario.json> [--verbose] [--trace]\n";
  return 2;
}

void printDocument(const ScenarioDocument &document) {
  std::cout << "characters:\n";
  for (const CharacterType &character : document.characters) {
    std::cout << "  " << character.name << ": bravery=" << character.attributes.bravery
              << " intelligence=" << character.attributes.intelligence
              << " awareness=" << character.attributes.awareness
              << " strength=" << character.attributes.strength
              << " agility=" << character.attributes.agility
              << " stealth=" << character.attributes.stealth
              << " leadership=" << character.attributes.leadership << "\n";
  }
  std::cout << "instances:\n";
  for (const Instance &instance : document.instances) {
    std::cout << "  " << instance.name << " [" << instance.character << "] in " << instance.room
              << " at (" << instance.x << ", " << instance.y << ") fear=" << instance.state.fear
              << " health=" << instance.state.health << " fatigue=" << instance.state.fatigue
              << "\n";
    for (const Objective &objective : instance.objectives) {
      std::cout << "      objective \"" << objective.label << "\" (" << static_cast<int>(objective.type)
                << ", target kind " << static_cast<int>(objective.target.kind) << ")\n";
    }
  }
}

}  // namespace

int main(int argc, char **argv) {
  std::string path;
  bool verbose = false;
  bool trace = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--verbose" || arg == "-v") {
      verbose = true;
    } else if (arg == "--trace") {
      trace = true;
    } else if (arg == "--help" || arg == "-h") {
      return usage();
    } else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "unknown option: " << arg << "\n";
      return usage();
    } else if (path.empty()) {
      path = arg;
    } else {
      std::cerr << "unexpected argument: " << arg << "\n";
      return usage();
    }
  }
  if (path.empty()) {
    return usage();
  }

  const LoadResult load = loadScenarioFile(path);
  if (!load.ok()) {
    std::cerr << "scenario load failed (" << path << "):\n";
    for (const std::string &error : load.errors) {
      std::cerr << "  " << error << "\n";
    }
    return 2;
  }

  if (verbose) {
    printDocument(load.document);
  }

  const RunResult run = runScenario(load.document, trace);
  if (!run.ok()) {
    std::cerr << "scenario run failed (" << path << "):\n";
    for (const std::string &error : run.errors) {
      std::cerr << "  " << error << "\n";
    }
    return 2;
  }

  std::cout << "scenario: " << load.document.name << "\n"
            << "  blueprint: " << load.document.blueprintPath << "\n"
            << "  seed: " << load.document.seed << ", turn limit: " << load.document.turnLimit << "\n";
  for (const AssertionResult &result : run.assertions) {
    std::cout << (result.passed ? "  PASS  " : "  FAIL  ") << result.instance << " / "
              << result.objective << " expect " << outcomeName(result.expect) << " (" << result.detail
              << ")\n";
  }

  return run.allPassed() ? 0 : 1;
}