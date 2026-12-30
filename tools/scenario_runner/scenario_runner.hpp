#pragma once
/// \file
/// \brief Runs a validated scenario against the engine (SIM-038). The format's
///        document, loader and verdict evaluator are shared core seams
///        (SIM-088: barricade/scenario/), so what remains here is the
///        world-build recipe and the run loop — the one part that is
///        deliberately per-consumer.

#include "barricade/scenario/scenario_evaluator.hpp"

#include <string>
#include <vector>

namespace barricade::scenario {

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
///
/// \p trace journals the run: with it set, every event the run delivers is
/// printed to \c std::cout as it lands — one \c "turn N @t ..." line per
/// delivered event, ids resolved to instance names, room names and objective
/// labels (event_format.hpp). The diagnostic trace SIM-046's "capture a full
/// diagnostic trace" asks for; off by default, so the verdict-only clients
/// (the tests, the editor's parity checks) see exactly the run they saw
/// before.
RunResult runScenario(const ScenarioDocument &document, bool trace = false);

}  // namespace barricade::scenario