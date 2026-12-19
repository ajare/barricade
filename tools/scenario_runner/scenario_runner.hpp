#pragma once
/// \file
/// \brief Runs a validated scenario against the engine and evaluates its
///        assertions (SIM-038).

#include "scenario_document.hpp"

#include <string>
#include <vector>

namespace barricade::scenario {

/// The verdict for a single assertion, plus what was actually observed.
struct AssertionResult {
  std::string instance;   ///< Instance name the assertion targets.
  std::string objective;  ///< Objective label the assertion targets.
  Outcome expect = Outcome::kCompleted;
  bool passed = false;
  std::string detail;  ///< Human-readable note on what was seen.
};

/// The outcome of running a whole scenario.
struct RunResult {
  std::vector<AssertionResult> assertions;
  std::vector<std::string> errors;  ///< Fatal setup errors (world never built or run).

  bool ok() const noexcept { return errors.empty(); }

  bool allPassed() const noexcept {
    if (!ok()) {
      return false;
    }
    for (const AssertionResult &result : assertions) {
      if (!result.passed) {
        return false;
      }
    }
    return true;
  }
};

/// Build the world described by \p document, run it for its turn limit, and
/// evaluate every assertion. Pure with respect to the caller: all state is
/// local. Returns a \p RunResult whose \c errors list is empty when the
/// scenario could be built and run; \c allPassed() is true only when every
/// assertion held.
RunResult runScenario(const ScenarioDocument &document);

}  // namespace barricade::scenario