#pragma once

/// \file
/// \brief The editor's JSON file seams: the versioned blueprint file format
/// (load / save with per-rule validation reports, proposal §6) and the
/// scenario writer (SIM-091 — \c saveScenarioFile, the mirror of the core
/// loader's fail-closed parse: the editor consumes the scenario format as a
/// pure client, the loader stays the format's one door, and the writer
/// emits exactly the schema's fields so the round-trip always loads).
///
/// Format \c barricade.blueprint, version 1:
///
/// \code
/// {
///   "format": "barricade.blueprint",
///   "version": 1,
///   "rooms": [
///     { "name": "room-a", "vertices": [[0, 0], [10, 0], [10, 10], [0, 10]] }
///   ],
///   "doors": [
///     { "room": 0, "edge": 1, "t": 0.5, "width": 1.0 }
///   ]
/// }
/// \endcode
///
/// Rules enforced on load (each violation is reported with the offending
/// entry; the whole load fails):
/// - \c format must be exactly \c "barricade.blueprint";
/// - \c version must be the integer 1 (unknown major version → refuse;
///   forward-compat policy is additive fields only within v1, and unknown
///   fields are ignored);
/// - \c doors[].room is a 0-based index into \c rooms, never a \c RoomId;
/// - \c doors[].edge must be in range for the referenced room's ring;
/// - \c t must lie in [0, 1] and be finite (NaN rejected);
/// - \c width must be positive and finite;
/// - room vertex pairs must be two finite numbers; rings need at least
///   3 vertices to be *valid*, but a smaller ring still **loads** (the
///   entry is kept and marked invalid by the buffer's live validation —
///   same rule as dragging a room into an invalid shape);
/// - doors that pass the format rules load **verbatim**: geometry-level
///   validity (shared edge, duplicate \c t) is the rebuild step's job, so
///   a hand-authored file with a door on an exterior edge loads and the
///   author sees the rejection when they compile — the same
///   keep-it-and-flag-it rule as invalid rings.

#include "barricade/scenario/scenario_document.hpp"
#include "barricade_editor/editor_buffer.hpp"

#include <string>
#include <vector>

namespace barricade {
namespace editor {

/// \brief The canonical format identifier written into (and checked on
/// load of) every blueprint file.
inline constexpr const char *kBlueprintFormat = "barricade.blueprint";

/// \brief The only supported major version.
inline constexpr int kBlueprintVersion = 1;

/// \brief Outcome of a file load: success, or every violation found.
struct FileLoadResult {
  bool ok = false;

  /// One message per violation, in file order. Empty on success. A load
  /// stops at the first structural failure (unreadable file, malformed
  /// JSON, bad header) but collects all entry-level violations before
  /// giving up.
  std::vector<std::string> errors;
};

/// \brief Load a blueprint file into \c out (replacing its contents).
///
/// On any error \c out is left untouched: the load is all-or-nothing, so a
/// failed load never leaves a half-applied buffer.
FileLoadResult loadBlueprintFile(const std::string &path, EditBuffer &out);

/// \brief Parse blueprint JSON text into \c out (replacing its contents).
///
/// Same rules and all-or-nothing semantics as \c loadBlueprintFile, for
/// callers that already have the bytes (tests, future importers).
FileLoadResult parseBlueprintText(const std::string &text, EditBuffer &out);

/// \brief Write the buffer to \c path in the v1 format.
///
/// Lossless round-trip: \c save(load(x)) reproduces \c x semantically —
/// rooms and doors in buffer order, every field present. Numbers are
/// written at full float precision; re-loading the saved file yields the
/// identical buffer.
///
/// \return success, or failure with \c message set (e.g. unwritable path).
bool saveBlueprintFile(const std::string &path, const EditBuffer &buffer,
                       std::string &message);

/// \brief Write a scenario document to \c path in the scenario format
/// (SIM-091) — the writer's mirror of the core loader.
///
/// Full explicitness (D8): every field the schema requires is written out
/// — all seven attributes, all four traits, the instance state, each
/// objective and its target — and nothing else (the loader rejects unknown
/// fields, so the writer emits exactly the schema's fields; a successful
/// \c scenario::loadScenarioFile on the result is the round-trip proof).
/// \c blueprint.file rides as given — the relative reference is the export
/// site's computation (D6: relative to the scenario file's directory).
/// Position coordinates are written as doubles at full precision, the
/// blueprint save's rule, so a reload reproduces the session's float
/// positions exactly.
///
/// \return success, or failure with \c message set (e.g. unwritable path).
bool saveScenarioFile(const std::string &path,
                      const scenario::ScenarioDocument &document,
                      std::string &message);

} // namespace editor
} // namespace barricade