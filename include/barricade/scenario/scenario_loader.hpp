#pragma once

/// \file
/// \brief The one door into the scenario format (SIM-038, D1; lifted into the
/// core in SIM-088): JSON text → validated \c ScenarioDocument, or a list of
/// reasons it was rejected.
///
/// The loader is deliberately the only place that knows the JSON shape. It is
/// **fail-closed** (D2): an unrecognised executable construct — an unknown
/// \c check, objective \c type, \c expect, attribute / personality / state
/// field, or a target that does not pair with its objective type — is a hard
/// error that names the construct and lists the supported vocabulary. Required
/// fields are required (D8): nothing is defaulted in code.

#include "barricade/scenario/scenario_document.hpp"

#include <string>
#include <vector>

namespace barricade::scenario {

/// \brief The outcome of loading: either a validated document or the reasons
/// the scenario was refused. \c errors is empty exactly when \c document is
/// usable.
struct LoadResult {
  ScenarioDocument document;
  std::vector<std::string> errors;

  bool ok() const noexcept { return errors.empty(); }
};

/// \brief Parse and validate scenario JSON held in \c text.
///
/// \c sourcePath is the scenario file's own path; \c blueprint.file is resolved
/// relative to its directory (D6). Pass an empty \c sourcePath when the text
/// did not come from a file (the blueprint path is then used as given).
LoadResult parseScenarioText(const std::string &text,
                             const std::string &sourcePath);

/// \brief Read the file at \c path and parse it as a scenario.
///
/// A read failure or malformed JSON is reported through \c LoadResult::errors,
/// not thrown.
LoadResult loadScenarioFile(const std::string &path);

} // namespace barricade::scenario