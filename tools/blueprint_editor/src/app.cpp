// Issue #69: the editor app shell — imgui docking panels, toolbar,
// blueprint tree, inspector, status bar, and the document operations
// (New / Load / Save / Apply & compile). Thin shell: all logic lives in
// editor_lib (proposal §4.1, §8). File > Open Blueprint / Save Blueprint /
// Open Scenario / Save Scenario use native file dialogs (NFDe, vendored in
// third_party/nfd).

#define GLFW_INCLUDE_NONE // No system GL headers: imgui's own loader is used.
#include "barricade_editor/app.hpp"

#include "barricade_editor/editor_file.hpp"
#include "barricade_editor/editor_geometry.hpp"
#include "barricade_editor/map_render.hpp" // The shared map-draw helper (SIM-097);
                                           // the play pane draws through it (SIM-099).

#include "barricade/core/geometry.hpp"
#include "barricade/scenario/scenario_loader.hpp"
#include "barricade/world/concealment.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"

#include "imgui.h"
#include "imgui_internal.h" // DockBuilder* live here on the docking branch.
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
// imgui's embedded GL loader: gives the shell glClear/glClearColor without
// linking (or header-colliding with) any system GL loader. The backend
// initialises it in ImGui_ImplOpenGL3_Init.
#include "imgui_impl_opengl3_loader.h"

#include <GLFW/glfw3.h>

// Native file dialogs (NFDe). The GLFW glue header turns our window into
// a native handle for dialog parenting; each native platform is gated on
// a configure-time check of the linked GLFW (a source-built GLFW may
// lack, e.g., the X11 symbols), and an absent platform degrades to an
// unparented dialog rather than a build failure. The GLFW_EXPOSE_NATIVE_*
// macros must be defined before nfd_glfw3.h pulls in glfw3native.h.
#if defined(BARRICADE_GlfwExportsX11)
#define GLFW_EXPOSE_NATIVE_X11
#endif
#if defined(BARRICADE_GlfwExportsWayland)
#define GLFW_EXPOSE_NATIVE_WAYLAND
#endif
#include "nfd_glfw3.h"
#include "nfd.hpp"

// glfw3native.h (pulled in by nfd_glfw3.h) drags in the X11 headers,
// which leak X11/X.h's `#define Status int` into the global namespace —
// it would silently turn every `Status` below into `int`. imgui.h does
// the same undef internally; ours must come after these includes.
#undef Status

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator> // std::size (the label arrays' completeness anchors).
#include <map>
#include <string>
#include <vector>

namespace barricade {
namespace editor {

namespace {

// Panel names: must match the DockBuilder layout strings below.
constexpr const char *kWindowBlueprint = "Blueprint";
constexpr const char *kWindowViewport = "Viewport";
constexpr const char *kWindowInspector = "Inspector";
constexpr const char *kWindowPaths = "Paths";
constexpr const char *kWindowPerception = "Perception";
constexpr const char *kWindowDecision = "Decision";
constexpr const char *kWindowTurn = "Turn";
constexpr const char *kWindowScenario = "Scenario";
constexpr const char *kWindowState = "State";
constexpr const char *kWindowCharacters =
    "Characters + Threats"; // The panel authors both kinds' definitions
                            // (SIM-106); the title says so.
constexpr const char *kWindowObjectives = "Objectives";
constexpr const char *kWindowStatus = "Status";

// Phase-4 index of the Objectives system (generatePersonalObjectives) in
// installSimulationSystems' registration order - keep in sync with
// kSystemLabel in drawTurnPanel. The Decision panel stays hidden until the
// turn walk has run every system before it (walkSystemsDone() >= this):
// fresh beliefs exist by then, so the decision pipeline has something to
// work from.
constexpr std::size_t kSystemIndexObjectives = 7;

/// \brief Join load errors into one status-bar message.
std::string joinErrors(const std::vector<std::string> &errors) {
  std::string out;
  for (std::size_t i = 0; i < errors.size(); ++i) {
    if (i > 0) {
      out += "; ";
    }
    out += errors[i];
  }
  return out;
}

/// \brief Human-readable door status name — the single status→label mapping
/// for the editor; the path panel and both inspector panels share it.
const char *doorStatusName(DoorStatus status) {
  switch (status) {
  case DoorStatus::kOpen:
    return "open";
  case DoorStatus::kClosed:
    return "closed";
  case DoorStatus::kLocked:
    return "locked";
  case DoorStatus::kBroken:
    return "broken";
  case DoorStatus::kDestroyed:
    return "destroyed";
  }
  return "unknown";
}

/// \brief Human-readable relationship dimension name — the single
/// dimension→label mapping for the editor (the \c doorStatusName pattern).
const char *relationshipDimensionName(RelationshipDimension dimension) {
  switch (dimension) {
  case RelationshipDimension::kFriendship:
    return "friendship";
  case RelationshipDimension::kTrust:
    return "trust";
  case RelationshipDimension::kLoyalty:
    return "loyalty";
  case RelationshipDimension::kHostility:
    return "hostility";
  case RelationshipDimension::kDependency:
    return "dependency";
  case RelationshipDimension::kCount:
    break; // Sentinel: never a real dimension.
  }
  return "unknown";
}

// Display labels for the attribute kinds and personality traits, in enum
// order (the enums carry the kinds; the shell owns the display strings —
// the kSystemLabel pattern). Shared by the Characters panel (the authoring
// side) and the State panel's Authored section (the read side), so a label
// exists exactly once (the relationshipDimensionName discipline).
// Completeness is anchored here: the arrays carry no explicit size (the
// size IS the initializer count), so an eighth attribute — or a fifth
// trait — fails to compile rather than zero-filling a null label. The
// core's kAllAttributes / kAllPersonalityTraits static_asserts do the
// same for the enums themselves.
constexpr const char *kAttributeLabel[] = {
    "Bravery", "Intelligence", "Awareness", "Strength", "Agility",
    "Stealth", "Leadership"};
static_assert(std::size(kAttributeLabel) == kAttributeCount,
              "one display label per attribute kind, in kAllAttributes order");
constexpr const char *kTraitLabel[] = {
    "Risk preference", "Sociability", "Caution", "Emotional stability"};
static_assert(std::size(kTraitLabel) == kPersonalityTraitCount,
              "one display label per personality trait, in "
              "kAllPersonalityTraits order");

// The objective-type vocabulary, in declaration order — shared by the
// Decision pipeline's config (the combo's items and the target controls'
// switch) and the play card's issue form (SIM-101), so the runtime type
// list exists exactly once (the kAttributeLabel discipline above). hide
// joined in SIM-108: the format's executable vocabulary gained it, and
// both surfaces issue the scenario kinds, so the runtime list mirrors
// the format's minus avoidArea (deferred) — the engine's declaration
// order keeps avoidArea before hide.
constexpr ObjectiveType kDecisionObjectiveTypes[] = {
    ObjectiveType::kMoveToLocation, ObjectiveType::kFollow,
    ObjectiveType::kStay,           ObjectiveType::kInvestigate,
    ObjectiveType::kAvoidArea,      ObjectiveType::kHide};

/// \brief The definition a placement was placed from, as a display name —
/// the single placement->definition-name mapping for the editor (the
/// perception panel's agent list and the State panel's Authored section
/// share it). The shared Observer is the fallback; a stale or tombstoned
/// index reads as "?" (deletion refuses while in use, so it should not
/// occur).
const char *characterDefinitionName(
    const std::vector<CharacterDefinitionSpec> &defs,
    const AgentPlacement &p) {
  if (p.definition == kNoCharacterDefinition) {
    return "Observer";
  }
  return p.definition < defs.size() && !defs[p.definition].deleted
             ? defs[p.definition].name.c_str()
             : "?";
}

/// \brief The definition a placement was placed from, as a display name —
/// kind-aware (SIM-106): a threat placement reads the threat pool (threats
/// have no shared fallback, so the sentinel never rides a threat row), a
/// character placement the character pool with the Observer fallback — the
/// single placement->definition-name mapping for the kinds, shared by the
/// Agents list and the State panel's Authored section.
const char *agentDefinitionName(const SimSession &session,
                                const AgentPlacement &p) {
  if (p.isThreat) {
    const auto &defs = session.threatDefinitions();
    return p.definition < defs.size() && !defs[p.definition].deleted
               ? defs[p.definition].name.c_str()
               : "?";
  }
  return characterDefinitionName(session.characterDefinitions(), p);
}

/// \brief Reset the relationship draft's picks and owner stamps (SIM-076).
///
/// Called wherever placement indices shift or get reused (removal, load,
/// new — the same sites that drop the seed draft's owner): a surviving
/// target pick would silently point at a different agent (the
/// \c resetPathTool discipline, applied to the pair draft). The owner
/// stamps go too: the next frame resyncs the drafts from the fresh
/// selection's specs.
void resetRelationshipDraft(AppState &state) {
  state.relDraftTarget = -1;
  state.relDraftAgentOwner = -1;
  state.relDraftTargetOwner = -1;
}

/// \brief Reset the scenario authoring drafts (SIM-091): the Add-assertion
/// form's picks.
///
/// Called wherever the placement list's indexing or identity changes (load,
/// new, room removal, agent removal): the instance pick is a placement
/// index, so a stale pick would silently point at a different placement's
/// objective (the relationship draft's lesson). The panel's use-time
/// validation is the belt-and-braces.
void resetScenarioDraft(AppState &state) {
  state.scenarioDraftInstance = -1;
  state.scenarioDraftObjective = -1;
  state.scenarioDraftExpect = 0;
}

/// \brief Reset the path tool state: endpoint picks and any result.
///
/// Called whenever the buffer's room indexing or identity changes (load,
/// new, room removal — removal re-indexes the later rooms, so a surviving
/// endpoint index would silently point at a different room). The panel's
/// Clear button keeps the endpoint picks (a re-query with the same rooms is
/// the common follow-up), so it clears only the result, not via here.
void resetPathTool(AppState &state) {
  state.pathFrom = -1;
  state.pathTo = -1;
  state.hasPathResult = false;
  state.pathResult = EditorPathResult();
}

/// \brief Reset the order panel's destination pick.
///
/// \brief Reset the decision view's compile-bound and index-bound state.
///
/// The same discipline as \c resetPathTool: room removal re-indexes rooms
/// (and drops placements in the removed room), load/new replace the
/// document, so a surviving room/agent pick would silently point at
/// something else. The plan result — and the search bounds it ran under
/// (SIM-085) — and the probe snapshots are compile-bound: they describe
/// the world the last compile built, so they go too; the
/// type/point/priority preferences are document-independent and survive.
void resetDecisionView(AppState &state) {
  state.decisionTargetRoom = -1;
  state.decisionFollowAgent = -1;
  state.hasPlanResult = false;
  state.planResult = PlanResult{};
  state.planBounds = PlanningBounds{};
  state.hasProbeGenerated = false;
  state.probeGenerated.clear();
  state.hasProbeSet = false;
  state.probeSet = ObjectiveCandidateSet{};
  state.hasProbeScores = false;
  state.probeScores = ObjectiveScoreSet{};
  state.probeContext.reset();
  state.hasProbeDecision = false;
  state.probeDecision = SelectionDecision{};
  state.hasProbeCommit = false;
  state.probeCommit = SelectionCommitResult::kFailed;
}

/// \brief Reset the scenario verdict cache (SIM-090).
///
/// The same compile-bound discipline as \c resetDecisionView's snapshots:
/// the verdicts describe the evidence the run collected against the world
/// the last compile built (the session's accumulators and tracker reset
/// with it), so they drop rather than silently describe a world that no
/// longer exists.
void resetScenarioVerdicts(AppState &state) {
  state.hasScenarioVerdicts = false;
  state.scenarioVerdicts.clear();
  state.scenarioVerdictsAtTurn = -1;
}

/// \brief True when the session holds content worth confirming before
/// New Scenario drops it (SIM-094): placed agents, authored definitions,
/// relationships, a held scenario (loaded or freshly authored), or a run
/// in progress. A fresh editor holds nothing and starts immediately.
bool sessionHasContent(const AppState &state) {
  return !state.session.placements().empty() ||
         !state.session.characterDefinitions().empty() ||
         !state.session.relationships().empty() ||
         state.session.scenario() != nullptr || state.session.turnCount() > 0;
}

/// \brief Start authoring a fresh scenario (SIM-094): Discard & new minus
/// the buffer lines — the open document (the map) survives with its path
/// and dirty flags, everything session-side dies, and a fresh empty
/// scenario document is held (SIM-092's authoring door).
///
/// The world dies with the session: the geometry needs Apply & compile
/// again before the run/verdict surfaces come back.
void newScenarioSession(AppState &state) {
  // Kept: buffer, pathInput, fileDirty, bufferDirty — the map survives
  // New Scenario (the agreed rule: everything but geometry).
  state.compiled = false;
  state.selectedRoom = -1;
  state.selectedDoor = -1;
  state.selectedWall = -1;
  state.selectedAgent = -1;
  state.selectedDefinition = -1;
  // Nor the threat definition's selection and draft (SIM-106): the fresh
  // session's threat pool is empty — a stale index would point at nothing,
  // and the draft must not outlive the definition it was synced to.
  state.selectedThreatDefinition = -1;
  state.threatDefinitionDraftOwner = -1;
  state.seedDraftOwner = -1;
  state.objDraftOwner = -1; // Nor the objectives draft.
  resetRelationshipDraft(state); // Nor the pair draft's picks.
  resetScenarioDraft(state);     // Nor the scenario draft's picks.
  state.placeAgentMode = false;
  state.placeAsThreat = false;
  // The session-side death — plus the fresh document:
  // beginScenarioAuthoring resets everything else and holds an empty
  // scenario to author onto.
  state.session.beginScenarioAuthoring();
  // The play gate keys on the file-backed hold (SIM-098): a from-scratch
  // authoring hold has no file to play — the loader is the format's one
  // door, and it takes a path — so the path drops with the prior scenario.
  // A stale path would let Play load a scenario the session no longer holds.
  state.scenarioPathInput.clear();
  resetPathTool(state);
  resetDecisionView(state);     // Nor decision picks or snapshots.
  resetScenarioVerdicts(state); // Nor the verdict cache.
  state.statusMessage = "new scenario (the map is kept)";
}

/// \brief The compile message shown after Apply & compile (proposal §5:
/// the status bar says recompiling resets door statuses).
std::string compileSummary(const RebuildReport &report,
                           const Environment &env) {
  char buf[160];
  std::snprintf(buf, sizeof(buf),
                "compiled: %zu wall(s), %zu door(s); recompile resets door "
                "statuses",
                env.walls().size(), env.doorsRuntime().size());
  std::string out = buf;
  if (!report.clean()) {
    out += " - skipped: " + report.messages.front();
    if (report.messages.size() > 1) {
      out += " (+" + std::to_string(report.messages.size() - 1) + " more)";
    }
  }
  return out;
}

/// \brief Apply & compile: rebuild the blueprint from the buffer and
/// compile the environment (proposal §4.2). The one place the buffer
/// becomes simulation state.
void applyAndCompile(AppState &state) {
  // Wall indices are not stable across compiles (walls are re-derived from
  // the buffer), so the Runtime-view wall selection only survives when the
  // wall it pointed at is geometrically unchanged — a no-op recompile keeps
  // it, an edit that moves walls drops it rather than silently pointing at
  // a different wall.
  // Read the previous walls before the session rebuilds the world: apply
  // destroys the old world (and every entity in it), so the comparison
  // source has to be captured first.
  std::vector<WallRuntime> prevWalls;
  if (auto *prev = state.session.world()) {
    prevWalls = prev->environment().walls();
  }
  const int prevWall = state.selectedWall;

  // The session rebuilds a fresh world from the buffer: rebuild → replay the
  // blueprint → compile → re-apply the transient agent placements.
  state.session.apply(state.buffer);
  state.compiled = true;
  state.bufferDirty = false;

  const std::vector<WallRuntime> &walls = state.env().walls();
  const bool wallUnchanged =
      prevWall >= 0 &&
      static_cast<std::size_t>(prevWall) < walls.size() &&
      static_cast<std::size_t>(prevWall) < prevWalls.size() &&
      walls[static_cast<std::size_t>(prevWall)].start ==
          prevWalls[static_cast<std::size_t>(prevWall)].start &&
      walls[static_cast<std::size_t>(prevWall)].end ==
          prevWalls[static_cast<std::size_t>(prevWall)].end;
  state.selectedWall = wallUnchanged ? prevWall : -1;

  // A stored path result is a snapshot of one compile: its door indices,
  // statuses, and weights are compile-bound, and a recompile can renumber
  // the runtime doors (a removed door shifts every later index) and reset
  // their statuses. Drop the result rather than let it silently remap onto
  // different doors; the endpoint picks survive — buffer room indices are
  // stable across a recompile — so a re-run is one click.
  state.hasPathResult = false;
  state.pathResult = EditorPathResult();

  // The same compile-bound discipline for the decision view: the plan
  // result and the probe snapshots describe the world this compile built
  // (their room ids, objective ids and scores are compile-bound), so they
  // drop rather than silently remap. The plan's search bounds ride the
  // same discipline — they are the bounds this compile's agent planned
  // under. The type/point/priority preferences survive — they are the
  // user's configuration, not the compile's output.
  state.hasPlanResult = false;
  state.planResult = PlanResult{};
  state.planBounds = PlanningBounds{};
  state.hasProbeGenerated = false;
  state.probeGenerated.clear();
  state.hasProbeSet = false;
  state.probeSet = ObjectiveCandidateSet{};
  state.hasProbeScores = false;
  state.probeScores = ObjectiveScoreSet{};
  state.probeContext.reset();
  state.hasProbeDecision = false;
  state.probeDecision = SelectionDecision{};
  state.hasProbeCommit = false;
  state.probeCommit = SelectionCommitResult::kFailed;

  // The scenario verdicts ride the same discipline (SIM-090): the evidence
  // behind them died with the old world (the session's accumulators and
  // tracker reset with it), so the cached verdicts go — a recompile is a
  // fresh run, and its verdicts are earned by running it.
  resetScenarioVerdicts(state);

  state.statusMessage = compileSummary(state.report(), state.env());

  // The rebuild's runtime-index prediction assumes compile emits exactly
  // one runtime door per accepted definition, in order. That invariant is
  // core-side and currently asserted-unreachable there; verify it here so
  // a future core change surfaces as a status message instead of silently
  // mis-mapped inspector controls.
  const std::size_t acceptedDoors =
      state.buffer.doorCount() - state.report().skippedDoors;
  if (state.env().doorsRuntime().size() != acceptedDoors) {
    state.statusMessage +=
        " - WARNING: compiled door count does not match accepted doors";
  }
}

/// \brief Load a file into the buffer (replacing the session).
void loadFile(AppState &state, const std::string &path) {
  EditBuffer fresh;
  const FileLoadResult result = loadBlueprintFile(path, fresh);
  if (!result.ok) {
    state.statusMessage = "load failed: " + joinErrors(result.errors);
    return;
  }
  state.buffer = std::move(fresh);
  state.compiled = false;
  state.bufferDirty = state.buffer.roomCount() > 0;
  state.fileDirty = false;
  state.selectedRoom = -1;
  state.selectedDoor = -1;
  state.selectedWall = -1;
  state.selectedAgent = -1;
  state.seedDraftOwner = -1; // The seed draft follows the selection.
  state.objDraftOwner = -1; // Nor the objectives draft.
  resetRelationshipDraft(state); // Nor the pair draft's picks.
  resetScenarioDraft(state); // Nor the scenario draft's picks.
  state.placeAgentMode = false;
  // A load initialises a fresh scenario, not just a dropped world:
  // beginScenarioAuthoring resets the session (like reset()) and holds an
  // empty scenario document, so the loaded map is immediately an authoring
  // surface and Save Scenario's "no scenario loaded" gate stays quiet.
  state.session.beginScenarioAuthoring();
  // Nor the scenario path (SIM-098's play gate): the fresh hold is not
  // file-backed, and a stale path would let Play load the prior scenario.
  state.scenarioPathInput.clear();
  resetPathTool(state);
  resetDecisionView(state); // The new document's picks and snapshots.
  resetScenarioVerdicts(state); // Nor the verdict cache (the fresh authoring
                                // hold carries no prior run evidence).
  state.pathInput = path;
  state.statusMessage = "loaded " + path + " (" +
                        std::to_string(state.buffer.roomCount()) + " room(s), " +
                        std::to_string(state.buffer.doorCount()) +
                        " door(s)) - Apply & compile to see it";
  // Fit once the viewport panel reports its real size: a startup load
  // runs before the first frame, when the size is still a placeholder.
  state.cameraFitPending = true;
}

/// \brief Save the buffer to a file.
void saveFile(AppState &state, const std::string &path) {
  std::string message;
  if (!saveBlueprintFile(path, state.buffer, message)) {
    state.statusMessage = "save failed: " + message;
    return;
  }
  state.fileDirty = false;
  state.pathInput = path;
  state.statusMessage = "saved " + path;
}

// ---------------------------------------------------------------------------
// Native file dialogs (NFDe)
// ---------------------------------------------------------------------------

/// \brief The folder part of \c path ("" when it has none).
std::string directoryOf(const std::string &path) {
  const std::size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

/// \brief The file-name part of \c path.
std::string baseNameOf(const std::string &path) {
  const std::size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

/// \brief \c path with the blueprint extension appended when its file name
/// carries none.
///
/// The open dialog can hand back a bare name — typed by the user, or a
/// platform quirk — and blueprints live at \c *.blueprint.json, so an
/// extension-less name is completed to \c <name>.blueprint.json. A name
/// that already carries an extension is returned unchanged: it names a file
/// the user chose explicitly, and rewriting it (turning \c plan.txt into
/// \c plan.txt.blueprint.json) would only confuse.
std::string ensureBlueprintExtension(const std::string &path) {
  const std::string name = baseNameOf(path);
  // A leading dot marks a hidden file (".gitignore"), not an extension;
  // only a dot after position 0 counts as one.
  const bool hasExtension = name.find('.', 1) != std::string::npos;
  return hasExtension ? path : path + ".blueprint.json";
}

/// \brief \c path with the scenario extension appended when its file name
/// does not already end in it (SIM-091; the .scenario.json convention).
///
/// The save dialog can hand back a bare name — typed by the user, or a
/// platform quirk — and scenario files live at \c *.scenario.json (the
/// convention the open and save dialogs filter on), so a name not ending
/// in the suffix is completed to \c <name>.scenario.json: every export
/// lands inside the convention the next open lists. A name that already
/// ends with the suffix is returned unchanged. This differs from
/// ensureBlueprintExtension, which never rewrites a name carrying any
/// extension: the scenario rule is the suffix itself, so a typed
/// \c zombies.json becomes \c zombies.json.scenario.json rather than
/// escaping the convention.
std::string ensureScenarioExtension(const std::string &path) {
  const std::string scenarioSuffix = ".scenario.json";
  const std::string name = baseNameOf(path);
  const bool hasSuffix = name.size() >= scenarioSuffix.size() &&
                         name.compare(name.size() - scenarioSuffix.size(),
                                      scenarioSuffix.size(), scenarioSuffix) ==
                             0;
  return hasSuffix ? path : path + scenarioSuffix;
}

/// \brief Parent-window handle for the native dialogs: the GLFW window's
/// native handle, or an unset handle when the linked GLFW exposes no
/// native platform (the dialog then opens unparented).
nfdwindowhandle_t dialogParent(GLFWwindow *window) {
  nfdwindowhandle_t handle{};
  if (!NFD_GetNativeWindowFromGLFWWindow(window, &handle)) {
    handle = nfdwindowhandle_t{};
  }
  return handle;
}

/// \brief Load a scenario file into the session (SIM-089). Defined below
/// the dialog section (it uses the dialog section's path helpers); the
/// dialog branch raises it.
void loadScenarioFile(AppState &state, const std::string &path);

/// \brief Raise the message dialog explaining why an operation was refused.
///
/// The refusal's visible counterpart to the status bar's quiet line: a
/// modal the user must acknowledge, listing every issue. The gates refuse
/// fail-closed, but a status-bar line is easy to miss — this dialog is
/// not. The flag is consumed by drawModals on the next imgui frame (the
/// caller runs outside the frame, like the confirm popup).
void raiseMessageDialog(AppState &state, const std::string &title,
                        const std::vector<std::string> &lines) {
  state.messageTitle = title;
  state.messageLines = lines;
  state.openMessageRequest = true;
}

/// \brief Run the file dialog requested by File > Open Blueprint /
/// File > Save Blueprint / File > Open Scenario / File > Save Scenario.
///
/// Called from the main loop *outside* the imgui frame: the platform
/// dialog blocks in its own modal loop, which would strand the imgui
/// window stack mid-frame. Cancelling is silent; a programmatic error
/// goes to the status bar.
void runPendingFileDialog(AppState &state, GLFWwindow *window) {
  const AppState::FileDialog action = state.pendingFileDialog;
  state.pendingFileDialog = AppState::FileDialog::kNone;
  if (action == AppState::FileDialog::kNone) {
    return;
  }

  // Wayland window parenting needs the process's wl_display registered
  // with NFD; a no-op unless NFD was built with Wayland support.
  NFD_SetDisplayPropertiesFromGLFW();
  const nfdwindowhandle_t parent = dialogParent(window);

  // Blueprint files carry the .blueprint.json extension; the filter
  // narrows the dialog to *.blueprint.json (nfd specs are bare,
  // comma-separated extensions — each backend prefixes "*."; the GTK
  // backend always adds an "All files" escape hatch regardless).
  const nfdfilteritem_t blueprintFilter[] = {
      {"Blueprint files", "blueprint.json"}};

  if (action == AppState::FileDialog::kOpen) {
    const std::string defaultPath = directoryOf(state.pathInput);
    nfdnchar_t *raw = nullptr;
    const nfdresult_t result = NFD::OpenDialog(
        raw, blueprintFilter, 1,
        defaultPath.empty() ? nullptr : defaultPath.c_str(), parent,
        "Open Blueprint");
    if (result != NFD_OKAY) {
      if (result == NFD_ERROR) {
        const char *error = NFD::GetError();
        state.statusMessage =
            std::string("open dialog failed: ") + (error ? error : "unknown");
      }
      return;
    }
    const NFD::UniquePathN path(raw);
    // A bare name from the dialog is completed with the blueprint
    // extension so the load can find the file (see ensureBlueprintExtension).
    const std::string chosen = ensureBlueprintExtension(path.get());
    if (state.fileDirty) {
      // Loading over unsaved work is destructive: confirm first (the
      // confirm modal runs in the imgui frame below).
      state.pendingLoadPath = chosen;
      state.confirmAction = AppState::ConfirmAction::kLoad;
      state.openConfirmRequest = true;
    } else {
      loadFile(state, chosen);
    }
    return;
  }

  if (action == AppState::FileDialog::kScenario) {
    const std::string defaultPath = directoryOf(state.scenarioPathInput);
    // Scenario files carry the .scenario.json extension; the filter
    // narrows the dialog to *.scenario.json (nfd specs are bare,
    // comma-separated extensions — each backend prefixes "*."), so
    // blueprints (*.blueprint.json) and plain .json files stay out of
    // the listing. No extension completion on the open side: a bare
    // name that names no file fails closed in the loader, honestly.
    const nfdfilteritem_t scenarioFilter[] = {
        {"Scenario files", "scenario.json"}};
    nfdnchar_t *raw = nullptr;
    const nfdresult_t result = NFD::OpenDialog(
        raw, scenarioFilter, 1,
        defaultPath.empty() ? nullptr : defaultPath.c_str(), parent,
        "Open Scenario");
    if (result != NFD_OKAY) {
      if (result == NFD_ERROR) {
        const char *error = NFD::GetError();
        state.statusMessage =
            std::string("open dialog failed: ") + (error ? error : "unknown");
      }
      return;
    }
    const NFD::UniquePathN path(raw);
    const std::string chosen = path.get();
    if (state.fileDirty) {
      // Loading a scenario over unsaved work is destructive: confirm
      // first (the confirm modal runs in the imgui frame below).
      state.pendingScenarioPath = chosen;
      state.confirmAction = AppState::ConfirmAction::kLoadScenario;
      state.openConfirmRequest = true;
    } else {
      loadScenarioFile(state, chosen);
    }
    return;
  }

  if (action == AppState::FileDialog::kSaveScenario) {
    // SIM-091: the authoring workflow's exit — the session's authored
    // content becomes a scenario file, and it joins the CTest suite on
    // the next cmake run (the glob is configure-time — scenarios.md says
    // so). The gates refuse fail-closed, *before* the native dialog — in
    // both the status bar and a message dialog that lists every issue: no
    // point asking where to save an export that cannot happen.
    if (state.session.scenario() == nullptr) {
      state.statusMessage =
          "scenario export refused: no scenario loaded - File > Open "
          "Scenario first (the format's objectives, assertions and turn "
          "limit are scenario-side content)";
      raiseMessageDialog(
          state, "Cannot save scenario",
          {"No scenario is loaded. A scenario file carries scenario-side "
           "content - objectives, assertions and a turn limit - that a "
           "from-scratch session does not have.",
           "Open a scenario first (File > Open Scenario), or save your "
           "map with File > Save Blueprint."});
      return;
    }
    if (state.pathInput.empty()) {
      // The issue's rule: a document with no file on disk refuses export
      // — the scenario references the open document's file (D6).
      state.statusMessage =
          "scenario export refused: no open blueprint file - save the "
          "blueprint first";
      raiseMessageDialog(
          state, "Cannot save scenario",
          {"The blueprint has not been saved to disk. The scenario "
           "references the open blueprint's file, so there is nothing for "
           "it to point at yet.",
           "Save the blueprint first (File > Save Blueprint)."});
      return;
    }
    if (state.fileDirty) {
      // The on-disk blueprint would not match the session's document:
      // the scenario and its blueprint are one self-contained test, and
      // the exported reference points at the file, not the buffer.
      state.statusMessage =
          "scenario export refused: the blueprint has unsaved changes - "
          "save the blueprint first";
      raiseMessageDialog(
          state, "Cannot save scenario",
          {"The blueprint has unsaved changes. The scenario references the "
           "saved file, which would not match your session.",
           "Save the blueprint first (File > Save Blueprint)."});
      return;
    }
    // The dialog defaults to the blueprint's folder — the natural home of
    // its scenario (D6: the folder travels with the blueprint) — and to
    // the document's stem with the scenario's own extension.
    const std::string defaultPath = directoryOf(state.pathInput);
    std::string defaultName = baseNameOf(state.pathInput);
    const std::string blueprintSuffix = ".blueprint.json";
    if (defaultName.size() > blueprintSuffix.size() &&
        defaultName.compare(defaultName.size() - blueprintSuffix.size(),
                            blueprintSuffix.size(), blueprintSuffix) == 0) {
      defaultName.erase(defaultName.size() - blueprintSuffix.size());
    }
    defaultName = ensureScenarioExtension(defaultName);
    // ensureScenarioExtension leaves a name ending in .scenario.json
    // alone, so a blueprint already named that way would otherwise derive
    // a scenario default equal to the blueprint's own name — the dialog
    // would default to overwriting the blueprint. Insert the scenario's
    // own infix instead (the standard convention is unaffected: its stem
    // already differs).
    if (defaultName == baseNameOf(state.pathInput)) {
      const std::string::size_type dot = defaultName.find_last_of('.');
      defaultName =
          defaultName.substr(0, dot) + "-scenario" + defaultName.substr(dot);
    }
    // The same *.scenario.json filter as the open dialog: the listing
    // shows only scenarios. The name rides as typed, with the suffix
    // completed on the chosen path below.
    const nfdfilteritem_t scenarioFilter[] = {
        {"Scenario files", "scenario.json"}};
    nfdnchar_t *raw = nullptr;
    const nfdresult_t result = NFD::SaveDialog(
        raw, scenarioFilter, 1,
        defaultPath.empty() ? nullptr : defaultPath.c_str(),
        defaultName.empty() ? nullptr : defaultName.c_str(), parent,
        "Save Scenario");
    if (result != NFD_OKAY) {
      if (result == NFD_ERROR) {
        const char *error = NFD::GetError();
        state.statusMessage =
            std::string("save dialog failed: ") + (error ? error : "unknown");
      }
      return;
    }
    const NFD::UniquePathN path(raw);
    // A name saved without the scenario's own suffix is completed with
    // it (ensureScenarioExtension): every export lands at
    // *.scenario.json, the convention the open dialog lists.
    const std::string chosen = ensureScenarioExtension(path.get());
    // The export itself: the session's authored content becomes the
    // format's document — fail-closed, the refusals being the format's
    // requirements the session's content cannot fill — and the blueprint
    // reference is computed at the save site's request (the D6 inverse:
    // relative to the chosen file's directory).
    const ScenarioExportResult exported =
        state.session.exportScenario(chosen, state.pathInput);
    if (!exported.ok()) {
      state.statusMessage =
          "scenario export refused: " + joinErrors(exported.errors);
      // The session's content cannot fill the format's requirements (e.g. a
      // placement with no objectives, or relationships the format carries
      // no room for). Each refusal reason becomes a dialog line so the
      // user sees every issue, not just the status bar's joined summary.
      raiseMessageDialog(state, "Cannot save scenario", exported.errors);
      return;
    }
    std::string message;
    if (!saveScenarioFile(chosen, exported.document, message)) {
      state.statusMessage = "scenario save failed: " + message;
      raiseMessageDialog(state, "Cannot save scenario",
                         {"The scenario could not be written to the chosen "
                          "file.",
                          message});
      return;
    }
    // The export just wrote the held document to the chosen path — so the
    // path follows the export (SIM-098's play gate rests on it: a non-empty
    // path names the file the held scenario lives at, and a save-as that
    // left the old path would let Play load a stale file). The scenario
    // dialog's default folder follows too.
    state.scenarioPathInput = chosen;
    state.statusMessage = "scenario saved: " + chosen +
                          " (re-run cmake to join the CTest suite)";
    return;
  }

  const std::string defaultPath = directoryOf(state.pathInput);
  const std::string defaultName = baseNameOf(state.pathInput);
  nfdnchar_t *raw = nullptr;
  const nfdresult_t result = NFD::SaveDialog(
      raw, blueprintFilter, 1,
      defaultPath.empty() ? nullptr : defaultPath.c_str(),
      defaultName.empty() ? nullptr : defaultName.c_str(), parent,
      "Save Blueprint");
  if (result != NFD_OKAY) {
    if (result == NFD_ERROR) {
      const char *error = NFD::GetError();
      state.statusMessage =
          std::string("save dialog failed: ") + (error ? error : "unknown");
    }
    return;
  }
  const NFD::UniquePathN path(raw);
  saveFile(state, path.get());
}

/// \brief Load a scenario file into the session (SIM-089).
///
/// The scenario's blueprint becomes the open document (File > Open
/// Blueprint semantics — the scenario and its blueprint are one
/// self-contained test), the cast reflects into the session, and the world
/// builds with the scenario's seed. Fail-closed and atomic: every gate
/// failure leaves buffer and session untouched, the errors joining into
/// the status bar (the runner's posture).
void loadScenarioFile(AppState &state, const std::string &path) {
  // Gate 1: the scenario itself. The session re-parses inside
  // loadScenario (the path is its API); this gate exists so the mutation
  // phase below is failure-free — and to yield the blueprint path the
  // second gate needs.
  const scenario::LoadResult parsed = scenario::loadScenarioFile(path);
  if (!parsed.ok()) {
    state.statusMessage =
        "scenario load failed: " + joinErrors(parsed.errors);
    return;
  }
  // Gate 2: its blueprint — the path resolved relative to the scenario
  // file (the format's D6 rule; the loader's work).
  EditBuffer fresh;
  const FileLoadResult blueprint =
      loadBlueprintFile(parsed.document.blueprintPath, fresh);
  if (!blueprint.ok) {
    state.statusMessage = "scenario load failed: blueprint: " +
                          joinErrors(blueprint.errors);
    return;
  }
  // Mutate — the gates validated every failure point: the cast reflection
  // re-runs the same validation and cannot reject, and the moves below
  // cannot fail.
  const scenario::LoadResult reflected = state.session.loadScenario(path);
  if (!reflected.ok()) {
    // Unreachable past the gates (the session re-runs the same checks);
    // the honest answer if it ever fires: nothing swapped yet.
    state.statusMessage =
        "scenario load failed: " + joinErrors(reflected.errors);
    return;
  }
  state.buffer = std::move(fresh);
  state.fileDirty = false; // The scenario brought its own document.
  state.selectedRoom = -1;
  state.selectedDoor = -1;
  state.selectedWall = -1;
  state.selectedAgent = -1;
  // The scenario replaced the definition list with a non-empty one: a
  // stale selection would silently point at an unrelated scenario
  // character the user could then edit (New resets it too; a plain load
  // leaves the list empty, where the bounds-checked accessor fails safe).
  state.selectedDefinition = -1;
  // Nor the threat definition's selection and draft (SIM-106): the loaded
  // scenario brought its own threat pool — a stale index would silently
  // point at an unrelated scenario threat the user could then edit.
  state.selectedThreatDefinition = -1;
  state.threatDefinitionDraftOwner = -1;
  state.seedDraftOwner = -1; // The seed draft follows the selection.
  state.objDraftOwner = -1; // Nor the objectives draft.
  resetRelationshipDraft(state); // Nor the pair draft's picks.
  resetScenarioDraft(state); // Nor the scenario draft's picks.
  state.placeAgentMode = false;
  state.placeAsThreat = false;
  resetPathTool(state);
  resetDecisionView(state); // The new document's picks and snapshots.
  resetScenarioVerdicts(state); // Nor the verdict cache: the fresh scenario
                                // earns its verdicts by running (SIM-090).
  state.pathInput = parsed.document.blueprintPath; // The open document.
  state.scenarioPathInput = path;
  state.session.apply(state.buffer);
  state.compiled = true;
  state.bufferDirty = false;

  // The status carries the cast summary and the flagged count — a partial
  // world says so (the keep-and-flag honesty). Both flag kinds count: an
  // unspawned placement (room flag) and a spawned one whose objective
  // failed (the keep-and-flag rule's objective mirror). An unnamed
  // scenario falls back to its file name (the name is optional metadata).
  std::size_t flagged = 0;
  for (const AgentPlacement &placement : state.session.placements()) {
    if (!placement.spawned || !placement.objectiveError.empty()) {
      ++flagged;
    }
  }
  state.statusMessage =
      "scenario \"" +
          (parsed.document.name.empty() ? baseNameOf(path)
                                        : parsed.document.name) +
      "\" loaded: " + std::to_string(parsed.document.characters.size()) +
      " character(s), " +
      std::to_string(parsed.document.instances.size()) + " instance(s), " +
      std::to_string(parsed.document.assertions.size()) +
      " assertion(s) held" +
      (flagged != 0
           ? " - " + std::to_string(flagged) + " placement(s) flagged"
           : std::string());
  // Fit once the viewport panel reports its real size (as a load does).
  state.cameraFitPending = true;
}

// ---------------------------------------------------------------------------
// Play Scenario (SIM-098): the play window's lifecycle.
//
// The window plays a **separate** session: a fresh SimSession, built from
// the held scenario through the format's one door (loadScenario — the same
// call File > Open Scenario makes) and compiled against the current buffer
// (the scenario's room names re-resolve against it; unmatched placements are
// kept and flagged — the keep-and-flag honesty, SIM-096). The authoring
// session and its document are never touched: the play session is a separate
// object, and apply takes the buffer by const reference. The play state is
// fully ephemeral — closing the window drops it entirely, and reopening
// builds a fresh, deterministic run (the scenario's seed).
// ---------------------------------------------------------------------------

/// \brief Forward declaration — the outcome naming the Scenario panel uses
/// (defined with the name tables below); the play window renders the
/// evaluator's verdicts with it.
const char *scenarioOutcomeName(scenario::Outcome outcome);

/// \brief Forward declarations — the objective name tables the play cards
/// (SIM-100) render with and the issue form's refusal names (SIM-101)
/// (defined with the Decision-view name tables below; the play section
/// precedes them, as the verdicts' naming above does).
const char *objectiveTypeName(ObjectiveType type);
const char *objectiveStatusName(ObjectiveStatus status);
const char *insertResultName(ObjectiveInsertResult result);
std::string objectiveTargetText(
    const std::map<RoomId, std::string> &nameByRoom,
    const std::map<EntityId, std::string> &labelById,
    const ObjectiveTarget &target);

/// \brief Forward declaration — the shared turn-log formatter (defined
/// with the name tables below): one collected entry as one readable line.
/// The Turn panel's log and the play window's action log render through
/// it, so an event reads one way in every surface.
std::string formatTurnEvent(const TurnEventCollector::Entry &entry,
                            const std::map<EntityId, std::string> &labelById,
                            const std::map<RoomId, std::string> &nameByRoom,
                            const ActionRegistry *actions,
                            bool agentActionsOnly);

/// \brief The play window's title (and popup id): "Play Scenario - <name>".
///
/// ASCII hyphen: rendered strings stay ASCII here (the default font carries
/// no em dash — the Scenario panel's note says the same). The id is the
/// title, stable for as long as the window is open: the play session holds
/// its own document, so authoring-side name edits cannot change it mid-play.
///
/// Precondition: \c state.play.session is non-null (both callers gate on
/// it) — the title names the play session's own document.
std::string playPopupTitle(const AppState &state) {
  const scenario::ScenarioDocument *doc = state.play.session->scenario();
  const std::string name = (doc != nullptr && !doc->name.empty())
                               ? doc->name
                               : std::string("<unnamed>");
  return "Play Scenario - " + name;
}

/// \brief Drop the run-scoped play state (selection, the scroll request,
/// verdicts) — the part that belongs to the run, not to the window's view.
/// The camera stays: it is view state (SIM-099's pane), and a restart
/// replays into the same view.
void resetPlayRunState(AppState &state) {
  state.play.selectedAgent = -1;
  state.play.cardScrollPending = false;
  // Issue-form drafts close and reset with the run (SIM-101): a restarted
  // run earns its objectives fresh — no stale pick carries over.
  for (AppState::PlayState::IssueForm &form : state.play.issueForms) {
    form = AppState::PlayState::IssueForm{};
  }
  state.play.hasVerdicts = false;
  state.play.verdicts.clear();
  state.play.verdictsAtTurn = -1;
  // The action log drops with the run (a restarted run earns its lines by
  // running — the verdict cache's discipline): stale turn numbers must
  // never mix with the fresh run's.
  state.play.log.clear();
  state.play.logScrollPending = false;
}

/// \brief Append the just-stepped turn's events to the play window's
/// action log (the log strip renders them): the session's per-turn log,
/// formatted through the shared turn-event formatter and tagged with the
/// turn number. The M3 state family stays out (\c agentActionsOnly) — the
/// log is an action log. Capped for readability (the editor is not a
/// replay recorder): the oldest lines fall off the front.
///
/// Precondition: \c state.play.session is non-null (the only caller — the
/// Next turn button — gates on it).
void appendPlayLog(AppState &state) {
  SimSession &session = *state.play.session;
  // The label and room-name maps, per append (the card column's shape):
  // placed-agent labels and the play session's own report's room names.
  std::map<EntityId, std::string> labelById;
  for (const AgentPlacement &p : session.placements()) {
    // Kind-aware (SIM-106): both agent kinds ride the map — the threat's
    // token upcasts to EntityId like the character's, and the M4 events
    // (ThreatDetected / AttackResolved / SearchResolved) name either kind.
    const EntityId token =
        p.isThreat ? static_cast<EntityId>(p.threat)
                   : static_cast<EntityId>(p.character);
    if (p.spawned && token.valid()) {
      labelById[token] = p.label.empty() ? std::string("<agent>") : p.label;
    }
  }
  std::map<RoomId, std::string> nameByRoom;
  for (const auto &entry : session.report().blueprint.rooms()) {
    nameByRoom.emplace(entry.first, entry.second.name());
  }
  const ActionRegistry *actions =
      session.world() != nullptr ? &session.world()->actions() : nullptr;
  const int turn = session.turnCount();
  for (const TurnEventCollector::Entry &entry : session.turnLog()) {
    const std::string text =
        formatTurnEvent(entry, labelById, nameByRoom, actions,
                        /*agentActionsOnly=*/true);
    if (text.empty()) {
      continue; // Filtered out (the M3 state family).
    }
    state.play.log.push_back(AppState::PlayState::LogLine{turn, text});
  }
  constexpr std::size_t kPlayLogCap = 1000;
  if (state.play.log.size() > kPlayLogCap) {
    state.play.log.erase(state.play.log.begin(),
                         state.play.log.begin() +
                             (state.play.log.size() - kPlayLogCap));
  }
  state.play.logScrollPending = true;
}

/// \brief (Re)build the play session in \c state.play: a fresh SimSession,
/// the held scenario through the format's one door, then the current buffer
/// compiled against it. Committed only on success — a failure leaves any
/// running session untouched (nothing half-built is ever committed).
///
/// \return false, with the status bar carrying the loader's errors, when the
/// scenario no longer loads (e.g. the file changed on disk since the
/// authoring load). Fail-closed: the play window only ever exists with a
/// session built this way.
bool rebuildPlaySession(AppState &state) {
  std::unique_ptr<SimSession> fresh = std::make_unique<SimSession>();
  const scenario::LoadResult loaded =
      fresh->loadScenario(state.scenarioPathInput);
  if (!loaded.ok()) {
    state.statusMessage =
        "play session load failed: " + joinErrors(loaded.errors);
    return false;
  }
  // The world builds at the apply: the current buffer compiles, the
  // scenario's room names re-resolve against it, and unmatched placements
  // are kept and flagged. The authoring buffer is read, never mutated.
  fresh->apply(state.buffer);
  state.play.session = std::move(fresh);
  return true;
}

/// \brief The toolbar's Play Scenario button: build the play session and
/// raise the window (the one-shot request flag — drawModals opens the
/// popup, the codebase's established pattern).
void openPlayScenario(AppState &state) {
  // Fail-closed re-check: the button is disabled without a file-backed
  // scenario, but the gate never trusts the UI alone.
  if (state.session.scenario() == nullptr ||
      state.scenarioPathInput.empty()) {
    state.statusMessage =
        "play refused: no scenario loaded - File > Open Scenario first";
    return;
  }
  if (!rebuildPlaySession(state)) {
    return; // The status bar carries the loader's errors.
  }
  // A fresh window: a fresh view and run state (a restart keeps the camera
  // — the replay is watched from the same view). The camera fits on the
  // pane's first draw (SIM-099 — its size is only known once it draws, the
  // Viewport's cameraFitPending pattern); the gesture state is fresh with
  // it (a stale pan anchor across sessions would be a strange bug class).
  state.play.camera = ViewportCamera{};
  state.play.cameraFitPending = true;
  state.play.mapInput = AppState::PlayState::MapInput{};
  // One issue-form draft per placement (SIM-101), sized to the fresh
  // session's cast (placements are fixed mid-play — the modal blocks the
  // editor — so the indices cannot shift under a draft).
  state.play.issueForms.assign(state.play.session->placements().size(),
                               AppState::PlayState::IssueForm{});
  resetPlayRunState(state);
  state.openPlayRequest = true;
}

/// \brief The window's Restart: re-initialise the run — the play session
/// rebuilds its world from the same specs and the same buffer (the modal
/// blocks the editor, so the buffer cannot have changed), at the same seed
/// (the session's — the scenario's, set when it loaded): a deterministic
/// replay from turn 0. The session object itself stays: the held scenario
/// and the reflected cast are session state the apply re-uses (the
/// fresh-run model, SIM-089 — recompiles re-apply the scenario), so the
/// replay does not depend on the file still being on disk. The camera
/// stays (a restart replays into the same view); the run-scoped state
/// resets with the run.
void restartPlayScenario(AppState &state) {
  state.play.session->apply(state.buffer);
  resetPlayRunState(state);
}

/// \brief Close the play window: the play session is ephemeral — it drops
/// entirely (close means gone; a reopen builds a fresh, deterministic run).
void closePlayScenario(AppState &state) {
  state.play = AppState::PlayState{};
}

// --- Play map pane (SIM-099) ------------------------------------------------
// The play window's map: the world through the shared map-draw helper
// (SIM-097) — no second renderer. The interaction constants below are the
// Viewport's values, mirrored (the ticket: "grab radius as the viewport's");
// drift guard: viewport.cpp owns the originals (kAgentSnapPx,
// kDragThresholdPx, kZoomMin/kZoomMax) — the two surfaces' interactions
// must not drift apart.

/// The agent dot's grab radius, screen pixels (viewport.cpp: kAgentSnapPx).
constexpr float kPlayAgentSnapPx = 10.0f;
/// Right-press → pan cutoff, screen pixels (viewport.cpp: kDragThresholdPx).
constexpr float kPlayDragThresholdPx = 4.0f;
/// Zoom clamps (viewport.cpp: kZoomMin / kZoomMax).
constexpr float kPlayZoomMin = 2.0f;
constexpr float kPlayZoomMax = 2000.0f;
/// The map pane's height, screen pixels — fixed; the modal's resize gives
/// the extra room to the verdicts.
constexpr float kPlayMapHeight = 300.0f;

/// \brief The play window's map pane (SIM-099): the world through the
/// shared map-draw helper — no second renderer.
///
/// A child region of the modal with its own draw list and input frame:
/// right-drag pans, the wheel zooms around the cursor, a left click
/// selects (or deselects) the agent under the grab radius — the Viewport's
/// interactions, on the play state's own camera and selection (the two
/// panes never share them; the authoring selection is never touched). The
/// agent dots draw exactly as the Viewport draws them through the helper:
/// fear-tinted, the selection white, flagged (unspawned) placements red —
/// keep-and-flag, visible and explained, never silently dropped.
///
/// Fail-closed on a null session (the guard inside): the modal gates the
/// call, but the pane never trusts the call order alone.
void drawPlayMapPane(AppState &state) {
  // Fail-closed: the modal gates the call, but the pane never trusts the
  // call order alone — a mid-frame Close must not strand it on a dead
  // session (the house discipline, as openPlayScenario's re-check). The
  // pane renders before the controls (the modal's comment says why); this
  // guard makes the safety independent of that ordering.
  if (state.play.session == nullptr) {
    return;
  }
  SimSession &session = *state.play.session;
  ViewportCamera &cam = state.play.camera;
  AppState::PlayState::MapInput &in = state.play.mapInput;

  ImGui::BeginChild("##playMap", ImVec2(0.0f, kPlayMapHeight),
                    ImGuiChildFlags_Borders);
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 size = ImGui::GetContentRegionAvail();
  if (size.x <= 0.0f || size.y <= 0.0f) {
    ImGui::EndChild();
    return; // Pane collapsed; nothing to do.
  }
  ImGui::InvisibleButton("##playMapCanvas", size);
  const bool hovered = ImGui::IsItemHovered();
  const ImVec2 mouse = ImGui::GetMousePos();

  // First draw at a real size: fit the camera to the buffer — the
  // Viewport's cameraFitPending pattern (the pane's size is only known
  // once it draws). Open sets the flag; Restart keeps the view.
  if (state.play.cameraFitPending) {
    state.play.camera = fitCameraForBuffer(state.buffer, size.x, size.y);
    state.play.cameraFitPending = false;
  }

  // World ↔ screen (screen y grows down; world y grows north/up) — the
  // Viewport's transforms, on the play camera.
  const auto worldToScreen = [&](const Vec2 &w) {
    return ImVec2(origin.x + (w.x - cam.center.x) * cam.zoom + size.x * 0.5f,
                  origin.y - (w.y - cam.center.y) * cam.zoom + size.y * 0.5f);
  };
  const auto screenToWorld = [&](const ImVec2 &p) {
    return Vec2((p.x - origin.x - size.x * 0.5f) / cam.zoom + cam.center.x,
                -(p.y - origin.y - size.y * 0.5f) / cam.zoom + cam.center.y);
  };

  // --- Input ----------------------------------------------------------------
  // Presses and new gestures start only while the cursor is over the pane;
  // drag continuation and releases run even when the cursor left it
  // mid-gesture — the Viewport's discipline, verbatim.
  const bool rightHeld = ImGui::IsMouseDown(ImGuiMouseButton_Right);

  // Agent lookup (screen-space radius): the nearest placement within the
  // grab radius, at its live position — the very place the helper draws
  // it. Every placement is a candidate, flagged ones included (they stay
  // selectable — keep-and-flag).
  auto agentAt = [&](const ImVec2 &p, int &agentOut) {
    bool found = false;
    float best = kPlayAgentSnapPx;
    const auto &placements = session.placements();
    for (std::size_t i = 0; i < placements.size(); ++i) {
      const ImVec2 s = worldToScreen(agentLivePosition(session, placements[i]));
      const float d = std::hypot(s.x - p.x, s.y - p.y);
      if (d < best) {
        best = d;
        agentOut = static_cast<int>(i);
        found = true;
      }
    }
    return found;
  };

  if (hovered) {
    // Left press: anchor the click — unless a right pan is in flight (the
    // Viewport's symmetric guard: a left press never disturbs a pan).
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !in.rightPending &&
        !in.panning) {
      in.leftPressed = true;
      in.leftPressX = mouse.x;
      in.leftPressY = mouse.y;
    }
    // Right press: the pan anchor. The play pane has no left-drag gesture
    // to guard against, so every right press takes the anchor.
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
      in.rightPending = true;
      in.panning = false;
      in.rightPressX = mouse.x;
      in.rightPressY = mouse.y;
    }
  }

  // Right-drag panning continues outside the pane (the cursor may cross
  // the modal's controls mid-gesture); the threshold is measured from the
  // right press anchor.
  if (rightHeld && (in.rightPending || in.panning)) {
    if (!in.panning &&
        std::hypot(mouse.x - in.rightPressX, mouse.y - in.rightPressY) >
            kPlayDragThresholdPx) {
      in.panning = true;
    }
    if (in.panning) {
      cam.center.x -= (mouse.x - in.lastX) / cam.zoom;
      cam.center.y += (mouse.y - in.lastY) / cam.zoom;
    }
  }

  // Left release: a clean click over the pane selects (or deselects) the
  // agent under the cursor — play-local selection (SIM-100 consumes it);
  // the authoring selection is never touched.
  if (in.leftPressed && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    in.leftPressed = false;
    if (hovered && !in.rightPending && !in.panning &&
        std::hypot(mouse.x - in.leftPressX,
                   mouse.y - in.leftPressY) <= kPlayDragThresholdPx) {
      int agent = -1;
      if (agentAt(mouse, agent)) {
        state.play.selectedAgent =
            state.play.selectedAgent == agent ? -1 : agent;
        if (state.play.selectedAgent >= 0) {
          // SIM-100: the card column scrolls the matching card into view
          // (the one-shot request; the column consumes it this frame).
          state.play.cardScrollPending = true;
        }
      }
    }
  }

  // Right release: ends the pan wherever it happened. No surgery — the
  // play pane mutates nothing.
  if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
    in.rightPending = false;
    in.panning = false;
  }

  if (hovered) {
    // Wheel zoom around the cursor — the Viewport's formula, verbatim.
    const float wheel = ImGui::GetIO().MouseWheel;
    if (wheel != 0.0f) {
      const Vec2 before = screenToWorld(mouse);
      cam.zoom = std::clamp(
          cam.zoom * (wheel > 0.0f ? 1.12f : 1.0f / 1.12f), kPlayZoomMin,
          kPlayZoomMax);
      const Vec2 after = screenToWorld(mouse);
      cam.center.x += before.x - after.x;
      cam.center.y += before.y - after.y;
    }
  }

  // Track the previous mouse position for pan deltas.
  in.lastX = mouse.x;
  in.lastY = mouse.y;

  // --- Draw ------------------------------------------------------------------
  // The compiled world, through the shared helper: the runtime view (the
  // helper's doc names the play pane's), the buffer frozen (the modal
  // blocks the editor — nothing can go stale), the play-local selection.
  MapDrawParams params;
  params.buffer = &state.buffer;
  const WorldState *world = session.world();
  params.environment = world != nullptr ? &world->environment() : nullptr;
  params.report = &session.report();
  params.session = &session;
  params.runtimeView = true;
  params.wallsStale = false;
  params.selectedAgent = state.play.selectedAgent;
  drawMapGeometry(dl, cam, origin, size, params);
  drawMapAgents(dl, cam, origin, size, params);

  ImGui::EndChild();
}

// --- Play agent cards (SIM-100) ------------------------------------------------
// The play window's card column: one card per placement. Every readout
// comes from the session's read helpers (the shell renders, never
// re-derives): the live position through the very read the map's dots draw
// from, the M3 state through SIM-077's readouts, the objectives through the
// manager's own holdings query. The readouts are read-only; the card's one
// verb is the inline issue form (SIM-101), writing through the session's
// own issuance path — nothing else here writes to the session or the world.

/// \brief The play window's agent-card column (SIM-100).
///
/// A scrolling child region (its own child window; \c size is the modal's
/// column split) that places itself beside the watch column (SameLine —
/// after the function's fail-closed guard, so the guard never leaves a
/// dangling SameLine), one card per placement: the header (the label, the "needs
/// objective" badge — the manager's own query: the set is null or nothing
/// in it is eligible, a one-line predicate), then the six read-only groups
/// — identity, condition, attributes, personality, psychology, objectives —
/// and the card's one verb: the inline issue form (SIM-101).
/// The holdings are queried per frame and never cached (the manager's
/// pointer-stability contract: the pointer is valid only until that agent's
/// holdings change). Flagged (unspawned) placements keep their card,
/// visibly explained (keep-and-flag — the same fact the map's red dot
/// carries). The map pane's selection (SIM-099) highlights the matching
/// card (a band, the style's own header colour) and scrolls it into view
/// (\c cardScrollPending, consumed here — the one-shot pattern).
///
/// Fail-closed on a null session, as the map pane's guard (SIM-099).
void drawPlayCards(AppState &state, const ImVec2 &size) {
  // Fail-closed: the modal gates the call, but the column never trusts the
  // call order alone — a mid-frame Close must not strand it on a dead
  // session (the house discipline, as the map pane's guard).
  if (state.play.session == nullptr) {
    return;
  }
  SimSession &session = *state.play.session;
  const auto &placements = session.placements();

  // The target-name maps, per frame (the Decision panel's shape): compiled
  // room names — the play session's own report — and placed-agent labels
  // (the follow targets). The shared target-text mapping reads them, so a
  // target renders one way in every surface.
  std::map<RoomId, std::string> nameByRoom;
  for (const auto &entry : session.report().blueprint.rooms()) {
    nameByRoom.emplace(entry.first, entry.second.name());
  }
  std::map<EntityId, std::string> labelById;
  for (const AgentPlacement &p : placements) {
    // Kind-aware (SIM-106): both agent kinds ride the map — the threat's
    // token upcasts to EntityId like the character's, and the surfaces
    // below (follow targets, M4 event lines) name either kind.
    const EntityId token =
        p.isThreat ? static_cast<EntityId>(p.threat)
                   : static_cast<EntityId>(p.character);
    if (p.spawned && token.valid()) {
      labelById[token] = p.label.empty() ? std::string("<agent>") : p.label;
    }
  }

  // Self-placement: the column sits on the watch column's line (the
  // caller's SameLine lives here, after the guard above — a guard firing
  // must never leave the caller's SameLine dangling, which would lay the
  // button row out beside the watch column instead of below it).
  ImGui::SameLine();
  ImGui::BeginChild("##playCards", size, ImGuiChildFlags_Borders);

  if (placements.empty()) {
    ImGui::TextDisabled("(no agents)");
    ImGui::EndChild();
    return;
  }

  // One holding's row: type · target · slot · status · priority (the
  // ticket's field order). The target through the shared mapping.
  auto drawHolding = [&](const ObjectiveEntry &entry) {
    ImGui::TextWrapped(
        "    %s · %s · %s · %s · priority %.2f",
        objectiveTypeName(entry.instance.definition.type),
        objectiveTargetText(nameByRoom, labelById, entry.instance.target)
            .c_str(),
        entry.slot == ObjectiveSlot::kPrimary ? "[primary]" : "[secondary]",
        objectiveStatusName(entry.instance.status),
        static_cast<double>(entry.priority));
  };

  for (std::size_t i = 0; i < placements.size(); ++i) {
    const AgentPlacement &pl = placements[i];
    const bool selected = state.play.selectedAgent == static_cast<int>(i);
    if (i > 0) {
      ImGui::Separator();
    }

    // --- Header: the label, the selection band, the badge ---------------------
    if (selected) {
      // The selection band: a row behind the label in the style's own
      // header colour (read from the source, never re-typed) — the card's
      // selected-row cue. Non-interactive: the card is read-only, and the
      // selection comes from the map pane (SIM-099).
      const ImVec2 top = ImGui::GetCursorScreenPos();
      const ImVec2 avail = ImGui::GetContentRegionAvail();
      ImGui::GetWindowDrawList()->AddRectFilled(
          ImVec2(top.x - 4.0f, top.y - 2.0f),
          ImVec2(top.x + avail.x + 4.0f, top.y + ImGui::GetFrameHeight()),
          ImGui::GetColorU32(ImGuiCol_Header), 3.0f);
    }
    // The kind tag rides the label (SIM-106): a threat card reads as one.
    ImGui::Text("%s%s", pl.label.empty() ? "<agent>" : pl.label.c_str(),
                pl.isThreat ? "  [threat]" : "");
    // The badge — the manager's own query, a one-line predicate (the
    // ticket's wording): the set is null (holds nothing — or not placed:
    // the wrapper answers null for an invalid token) or nothing in it is
    // eligible. Queried per frame, never cached. Threats skip the badge
    // (SIM-106, Q3-A): threats are autonomous — their objectives come
    // from their definition and generation, not the player's turn, so
    // "needs objective" (the player's cue) does not apply to them.
    const ObjectiveSet *set = session.holdings(i);
    const bool needsObjective =
        !pl.isThreat && (set == nullptr || set->eligibleCount() == 0);
    if (needsObjective) {
      ImGui::SameLine();
      // Amber: attention (the player's turn to supply the objective) — not
      // error; the error red stays the error red, and the map's fear tint
      // owns the amber-to-alarm story.
      ImGui::TextColored(ImVec4(0.98f, 0.75f, 0.30f, 1.0f),
                         "needs objective");
    }
    // The map pane's selection scrolls this card into view: the request is
    // consumed here (the one-shot pattern); the band already highlights the
    // card, and the scroll fires only when it is out of sight.
    if (state.play.cardScrollPending && selected) {
      state.play.cardScrollPending = false;
      if (!ImGui::IsItemVisible()) {
        ImGui::SetScrollHereY(0.5f);
      }
    }

    // The spawn guard is kind-aware (SIM-106): a threat placement spawns
    // on its own token — the character token stays invalid by
    // construction, so checking it would read a spawned threat as "not
    // placed".
    const EntityId cardToken = pl.isThreat ? static_cast<EntityId>(pl.threat)
                                           : static_cast<EntityId>(pl.character);
    if (!pl.spawned || !cardToken.valid()) {
      // Keep-and-flag: the card explains the placement's absence — the
      // same fact the map's red dot carries, never a silently missing card
      // (the State panel's wording: there is no live state to read).
      ImGui::TextDisabled("(not placed - no live state to read)");
      if (!pl.error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.38f, 1.0f));
        ImGui::TextWrapped("    %s", pl.error.c_str());
        ImGui::PopStyleColor();
      }
      continue;
    }

    // --- Identity: the live room and position ----------------------------------
    // The room through the world's own state (the read the map resolves
    // through) — kind-aware (SIM-106): a threat's room rides its
    // AgentState, the character's its CharacterState; the position through
    // the very helper the map's dots draw from (agentLivePosition) — the
    // two can never drift apart.
    const char *roomName = "<room>"; // Fail-closed: the id answers nothing.
    if (const WorldState *world = session.world()) {
      const AgentState *agentState =
          findAgent(*world, cardToken);
      if (agentState != nullptr) {
        const auto it = nameByRoom.find(agentState->room);
        if (it != nameByRoom.end()) {
          roomName = it->second.c_str();
        }
      }
    }
    const Vec2 live = agentLivePosition(session, pl);
    char posBuf[64];
    std::snprintf(posBuf, sizeof(posBuf), "(%.1f, %.1f)",
                  static_cast<double>(live.x), static_cast<double>(live.y));
    ImGui::TextDisabled("%-11s", "Identity");
    ImGui::SameLine();
    ImGui::Text("%s   %s", roomName, posBuf);

    // --- Condition: health and fatigue (SIM-077's readout) ---------------------
    // The action gates stay out: they are the decision layer's business
    // (the Decision panel owns them), as are the attributes' modifiers.
    ImGui::TextDisabled("%-11s", "Condition");
    ImGui::SameLine();
    if (const auto cond = session.agentCondition(i)) {
      ImGui::Text("health %d / %d · fatigue %d / %d",
                  static_cast<int>(cond->health),
                  static_cast<int>(kMaxConditionValue),
                  static_cast<int>(cond->fatigue),
                  static_cast<int>(kMaxConditionValue));
    } else {
      ImGui::TextDisabled("(no live condition - fail-safe read)");
    }

    // --- Attributes + personality: the authored base values ---------------------
    // One readout, two groups (the read is the same call): the 7 authored
    // attributes and the 4 personality traits, no modifiers — modifiers are
    // the decision layer's business (the ticket's rule). An Observer agent
    // answers the Observer definition's neutral properties (the readout's
    // documented fallback).
    //
    // Kind-aware (SIM-106): a threat carries attributes but no personality
    // — the readout shows the attributes from the threat definition pool
    // and says "none" for the personality half, honestly.
    const auto authored = session.agentAuthoredProperties(i);
    ImGui::TextDisabled("%-11s", "Attributes");
    ImGui::SameLine();
    if (pl.isThreat) {
      const auto &threatDefs = session.threatDefinitions();
      if (pl.definition < threatDefs.size() &&
          !threatDefs[pl.definition].deleted) {
        const ThreatDefinitionSpec &spec = threatDefs[pl.definition];
        std::string attrs;
        for (std::size_t a = 0; a < kAttributeCount; ++a) {
          if (a > 0) {
            attrs += " · ";
          }
          attrs += kAttributeLabel[a];
          attrs += " ";
          attrs += std::to_string(
              static_cast<int>(spec.attributes.get(kAllAttributes[a])));
        }
        ImGui::TextWrapped("%s", attrs.c_str());
      } else {
        ImGui::TextDisabled("(no threat definition - fail-safe read)");
      }
    } else if (authored.has_value()) {
      std::string attrs;
      for (std::size_t a = 0; a < kAttributeCount; ++a) {
        if (a > 0) {
          attrs += " · ";
        }
        attrs += kAttributeLabel[a];
        attrs += " ";
        attrs += std::to_string(static_cast<int>(authored->attributes[a]));
      }
      ImGui::TextWrapped("%s", attrs.c_str());
    } else {
      ImGui::TextDisabled("(no authored properties - fail-safe read)");
    }
    ImGui::TextDisabled("%-11s", "Personality");
    ImGui::SameLine();
    if (pl.isThreat) {
      ImGui::TextDisabled("(threats have no personality)");
    } else if (authored.has_value()) {
      std::string traits;
      for (std::size_t t = 0; t < kPersonalityTraitCount; ++t) {
        if (t > 0) {
          traits += " · ";
        }
        traits += kTraitLabel[t];
        traits += " ";
        traits += std::to_string(static_cast<int>(authored->personality[t]));
      }
      ImGui::TextWrapped("%s", traits.c_str());
    } else {
      ImGui::TextDisabled("(no authored properties - fail-safe read)");
    }

    // --- Psychology: the live fear state (SIM-077's readout) -------------------
    ImGui::TextDisabled("%-11s", "Psychology");
    ImGui::SameLine();
    if (pl.isThreat) {
      // The kind's honest answer (SIM-106): threats have no psychology.
      ImGui::TextDisabled("(threats have no psychology)");
    } else if (const auto psych = session.agentPsychology(i)) {
      // The value and its fraction: the readout carries both (the State
      // panel's honesty — the shell shows what the helper answers, it does
      // not recompute it).
      ImGui::Text("fear %d / %d · %.2f", static_cast<int>(psych->fear),
                  static_cast<int>(kMaxPsychologyValue),
                  static_cast<double>(psych->fearFraction));
    } else {
      ImGui::TextDisabled("(no live psychology - fail-safe read)");
    }

    // --- Objectives: one row per holding ---------------------------------------
    // The manager's live query, per frame (the holdings-panel precedent):
    // holdings change with every decision, and the pointer is only valid
    // until then (sim_session.hpp's billing — never cache across
    // mutations). The rows are the readout: what the manager holds, rendered
    // — the card's issuing verb is the form below (SIM-101).
    ImGui::TextDisabled("%-11s", "Objectives");
    if (set == nullptr) {
      ImGui::SameLine();
      ImGui::TextDisabled("(holds nothing)");
    }
    if (set != nullptr) {
      if (set->primary.has_value()) {
        drawHolding(*set->primary);
      }
      for (const std::optional<ObjectiveEntry> &secondary :
           set->secondaries) {
        if (secondary.has_value()) {
          drawHolding(*secondary);
        }
      }
    }
    if (!pl.objectiveError.empty()) {
      // Keep-and-flag, the objective mirror (SIM-089): an authored
      // objective that failed to insert stays flagged here, never dropped
      // silently — the card explains the holding's absence.
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.38f, 1.0f));
      ImGui::TextWrapped("    objective flagged: %s",
                         pl.objectiveError.c_str());
      ImGui::PopStyleColor();
    }

    // --- Add objective (SIM-101): the card's one verb --------------------------
    // The inline issuance form: a kPlayer objective into this agent's
    // holdings through the session's own write path (issueObjective — the
    // manager validates and places the slot, empty primary first, then
    // first-free secondary). Insert-only in v1: no remove/replace during
    // play. The definition is aggregate data, the loader's and the runner's
    // shape — {type, 0.0, 0.0, kPersistent}: priorityDefault is a scoring
    // seed, the issued priority is the form's explicit field (pre-filled
    // with kPlayerOrderPriority, the house player-issuance value — the
    // definition's 0.0 is NOT the pre-fill). No label: the runtime
    // vocabulary keeps none (PlayState::IssueForm's billing).
    //
    // Reachability: only spawned, live-token cards come this far (the
    // not-placed branch above continues past it). A dead owner — spawned,
    // token intact, character gone — still shows the button; the submit
    // surfaces the manager's kInvalidOwner through the status bar (the
    // ticket's "dead owner" case).
    //
    // The bounds check is the column's fail-closed habit: the window sizes
    // the vector to the cast on open, but the column never trusts that
    // alone — a short vector degrades to cards without the verb.
    //
    // The per-card PushID (the house per-row pattern — the Turn panel's
    // rows): every card's form widgets carry the card index in their ID
    // stack, so the repeated labels ("Add objective", "Issue", "Cancel")
    // cannot collide as one conflicting ID in the shared card-column
    // window — two cards with open forms would otherwise tangle.
    ImGui::PushID(static_cast<int>(i));
    if (pl.isThreat) {
      // Threat cards are read-only (SIM-106, Q3-A): threats are
      // autonomous — their objectives come from their definition and
      // generation, not the player's turn. The player's lever stays with
      // the characters; the card carries no issuing verb.
      ImGui::TextDisabled(
          "(threat - autonomous; objectives come from its definition and "
          "generation)");
    } else if (i < state.play.issueForms.size()) {
      AppState::PlayState::IssueForm &form = state.play.issueForms[i];

      // Full slots: the manager refuses a fourth (kSlotsFull — no implicit
      // eviction), so the button disables with the reason rather than
      // inviting a refusal it cannot honour. An already-open form still
      // submits (the manager answers its own refusals through the bar).
      const bool slotsFull =
          set != nullptr &&
          set->heldCount() >= 1 + kObjectiveSecondarySlotCount;
      if (slotsFull) {
        ImGui::BeginDisabled();
      }
      if (ImGui::Button("Add objective")) {
        form.open = !form.open;
      }
      if (slotsFull) {
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("(slots full - the set holds three)");
      }

      if (form.open) {
        // The type's index, guarded fail-closed: the combo only ever sets
        // 0..4, but the form never trusts its own state.
        const bool typeOk =
            form.type >= 0 &&
            form.type < static_cast<int>(std::size(kDecisionObjectiveTypes));

        // The target, built from the form's picks — the Decision panel's
        // buildTarget shape: the picks gate completeness, the manager's own
        // validation (kTargetInvalid, kPointOutsideRooms) answers the rest,
        // and its result names the reason in the status bar.
        auto buildTarget = [&](bool &ok) -> ObjectiveTarget {
          ok = typeOk;
          if (!typeOk) {
            return {};
          }
          switch (
              kDecisionObjectiveTypes[static_cast<std::size_t>(form.type)]) {
          case ObjectiveType::kMoveToLocation: {
            if (form.room < 0 ||
                form.room >=
                    static_cast<int>(session.report().roomIds.size())) {
              ok = false;
              return {};
            }
            return RoomTarget{session.report().roomIds[
                static_cast<std::size_t>(form.room)]};
          }
          case ObjectiveType::kFollow: {
            // The ticket's "other spawned placements": never self, never
            // an unspawned index — the combo offers only those, but the
            // build never trusts the pick alone. The target spans both
            // agent kinds (SIM-103/106): a threat rides as a follow
            // target like any other agent.
            if (form.follow < 0 ||
                form.follow >= static_cast<int>(placements.size()) ||
                form.follow == static_cast<int>(i)) {
              ok = false;
              return {};
            }
            const AgentPlacement &tp =
                placements[static_cast<std::size_t>(form.follow)];
            if (!tp.spawned) {
              ok = false;
              return {};
            }
            const EntityId targetToken = tp.isThreat
                                             ? static_cast<EntityId>(tp.threat)
                                             : static_cast<EntityId>(tp.character);
            if (!targetToken.valid()) {
              ok = false;
              return {};
            }
            return EntityTarget{targetToken};
          }
          case ObjectiveType::kStay:
            return StayTarget{};
          case ObjectiveType::kInvestigate:
            return PointTarget{Vec2(form.x, form.y)};
          case ObjectiveType::kAvoidArea:
            return AreaTarget{Vec2(form.x, form.y), form.radius};
          case ObjectiveType::kHide:
            return HideTarget{}; // SIM-108: no target, like stay.
          // kAttack/kRetreat/kSearchArea are deliberately absent: this
          // surface authors the runtime six only (kDecisionObjectiveTypes).
          case ObjectiveType::kAttack:
          case ObjectiveType::kRetreat:
          case ObjectiveType::kSearchArea:
            break;
          case ObjectiveType::kCount:
            break; // Sentinel: never a real type.
          }
          ok = false;
          return {};
        };

        // --- The type combo (the runtime six, one vocabulary) -----------------
        const char *typePreview = typeOk
                                      ? objectiveTypeName(kDecisionObjectiveTypes[
                                            static_cast<std::size_t>(form.type)])
                                      : "(pick a type)";
        if (ImGui::BeginCombo("Type", typePreview)) {
          for (std::size_t t = 0; t < std::size(kDecisionObjectiveTypes);
               ++t) {
            const bool itemSelected = static_cast<int>(t) == form.type;
            if (ImGui::Selectable(objectiveTypeName(kDecisionObjectiveTypes[t]),
                                  itemSelected)) {
              form.type = static_cast<int>(t);
            }
            if (itemSelected) {
              ImGui::SetItemDefaultFocus();
            }
          }
          ImGui::EndCombo();
        }

        // --- The target controls, by type (the Decision pipeline's shapes) ---
        switch (typeOk
                    ? kDecisionObjectiveTypes[static_cast<std::size_t>(form.type)]
                    : ObjectiveType::kCount) {
        case ObjectiveType::kMoveToLocation: {
          // Buffer rooms, resolved through the play session's report (the
          // ticket's wording); the Decision panel's [INVALID] marker rides
          // the same buffer entry — issuing to a skipped room is refused
          // by the manager (kTargetInvalid) and named in the bar.
          auto roomLabel = [&state](std::size_t r, char *out,
                                    std::size_t cap) {
            const RoomEntry &room = state.buffer.rooms()[r];
            std::snprintf(out, cap, "%s%s",
                          room.name.empty() ? "<unnamed>" : room.name.c_str(),
                          room.valid ? "" : "  [INVALID]");
          };
          const bool hasRoom =
              form.room >= 0 &&
              form.room < static_cast<int>(state.buffer.roomCount());
          char preview[160] = "(pick a room)";
          if (hasRoom) {
            roomLabel(static_cast<std::size_t>(form.room), preview,
                      sizeof(preview));
          }
          if (ImGui::BeginCombo("Destination", preview)) {
            for (std::size_t r = 0; r < state.buffer.roomCount(); ++r) {
              char label[160];
              roomLabel(r, label, sizeof(label));
              const bool itemSelected = static_cast<int>(r) == form.room;
              if (ImGui::Selectable(label, itemSelected)) {
                form.room = static_cast<int>(r);
              }
              if (itemSelected) {
                ImGui::SetItemDefaultFocus();
              }
            }
            ImGui::EndCombo();
          }
          break;
        }
        case ObjectiveType::kFollow: {
          // "Other spawned placements" (the ticket): self and unspawned
          // indices never appear; both agent kinds are offered (SIM-103/106
          // — a threat rides as a follow target like any other agent).
          // With none to offer, the hint says so — the pick stays
          // incomplete and Issue stays disabled.
          std::size_t eligible = 0;
          for (std::size_t p = 0; p < placements.size(); ++p) {
            if (p != i && placements[p].spawned) {
              ++eligible;
            }
          }
          if (eligible == 0) {
            ImGui::TextDisabled("(no other placed agents to follow)");
            break;
          }
          const bool hasTarget =
              form.follow >= 0 &&
              form.follow < static_cast<int>(placements.size());
          char preview[192] = "(pick an agent)";
          if (hasTarget) {
            const AgentPlacement &p =
                placements[static_cast<std::size_t>(form.follow)];
            std::snprintf(preview, sizeof(preview), "%s%s",
                          p.label.empty() ? "<agent>" : p.label.c_str(),
                          p.isThreat ? " (threat)" : "");
          }
          if (ImGui::BeginCombo("Follow", preview)) {
            for (std::size_t p = 0; p < placements.size(); ++p) {
              // Self-follow and the unspawned: never offered. Both agent
              // kinds are offered (SIM-103/106 — a threat rides as a
              // follow target like any other agent), tagged for the pick.
              if (p == i || !placements[p].spawned) {
                continue;
              }
              char label[192];
              std::snprintf(label, sizeof(label), "%s%s",
                            placements[p].label.empty()
                                ? "<agent>"
                                : placements[p].label.c_str(),
                            placements[p].isThreat ? " (threat)" : "");
              const bool itemSelected = static_cast<int>(p) == form.follow;
              if (ImGui::Selectable(label, itemSelected)) {
                form.follow = static_cast<int>(p);
              }
              if (itemSelected) {
                ImGui::SetItemDefaultFocus();
              }
            }
            ImGui::EndCombo();
          }
          break;
        }
        case ObjectiveType::kStay:
          ImGui::TextDisabled("(no target - staying put)");
          break;
        case ObjectiveType::kHide:
          ImGui::TextDisabled("(no target - concealing)"); // SIM-108.
          break;
        case ObjectiveType::kInvestigate:
          // Unbounded drag fields (imgui: equal min/max reads as no
          // clamp) — the Decision pipeline's shapes; the manager's own
          // validity rules (kPointOutsideRooms) answer the outliers.
          ImGui::DragFloat("Point x", &form.x, 0.5f, 0.0f, 0.0f, "%.1f");
          ImGui::DragFloat("Point y", &form.y, 0.5f, 0.0f, 0.0f, "%.1f");
          break;
        case ObjectiveType::kAvoidArea:
          ImGui::DragFloat("Center x", &form.x, 0.5f, 0.0f, 0.0f, "%.1f");
          ImGui::DragFloat("Center y", &form.y, 0.5f, 0.0f, 0.0f, "%.1f");
          ImGui::DragFloat("Radius", &form.radius, 0.1f, 0.1f, 100.0f,
                           "%.1f m");
          break;
        // kAttack/kRetreat/kSearchArea are deliberately absent: this
        // surface authors the runtime six only (kDecisionObjectiveTypes).
        case ObjectiveType::kAttack:
        case ObjectiveType::kRetreat:
        case ObjectiveType::kSearchArea:
          break; // No controls — not in the authored subset.
        case ObjectiveType::kCount:
          break; // Sentinel: no controls (the type index is out of range).
        }

        // --- The priority: explicit, pre-filled, editable ----------------------
        // kPlayerOrderPriority's value is the pre-fill (IssueForm's
        // default); the range is the Decision panel's issuance convention.
        ImGui::DragFloat("Priority", &form.priority, 0.05f, 0.0f, 1.0f,
                         "%.2f");

        // The per-frame gate + summary (the Decision panel's shape —
        // computed AFTER the controls, so a pick changing this frame reads
        // fresh): Issue waits for a complete pick; the summary shows the
        // target through the shared mapping — the same text the holdings
        // rows will carry once it lands.
        bool targetOk = false;
        const ObjectiveTarget built = buildTarget(targetOk);

        // --- The built target, as a read-only summary --------------------------
        if (targetOk) {
          ImGui::TextDisabled("target: %s",
                              objectiveTargetText(nameByRoom, labelById, built)
                                  .c_str());
        } else {
          ImGui::TextDisabled("(pick the target above)");
        }

        // --- Submit: the session's own write path ------------------------------
        // Gated on a complete pick, the Decision panel's gate; a full set
        // or a dead owner still submits, and the manager's refusal names
        // the reason in the status bar (the existing pattern).
        if (!targetOk) {
          ImGui::BeginDisabled();
        }
        if (ImGui::Button("Issue")) {
          bool ok = false;
          const ObjectiveTarget target = buildTarget(ok);
          if (ok) {
            ObjectiveId id{};
            const ObjectiveDefinition def{
                kDecisionObjectiveTypes[static_cast<std::size_t>(form.type)],
                0.0f, 0.0f, ObjectivePersistence::kPersistent};
            const ObjectiveInsertResult result =
                session.issueObjective(i, def, target, form.priority, id);
            state.statusMessage =
                std::string("objective: ") + insertResultName(result);
            if (result == ObjectiveInsertResult::kInserted) {
              // The receipt is the holdings rows above (the per-frame query
              // shows where it landed): the form closes and its draft
              // resets. A refusal keeps the form open — the player fixes
              // the pick in place, the bar carries the reason. (No cache
              // invalidation: the verdicts bind scenario-issued objectives
              // through placement.objectiveIds, which play issuance never
              // touches.)
              form = AppState::PlayState::IssueForm{};
            }
          }
        }
        if (!targetOk) {
          ImGui::EndDisabled();
        }
        // The escape hatch: the form always carries a way out, even when
        // the slots fill mid-form (generation commits when there is room,
        // and Next turn stays clickable with the form open — a full set
        // would otherwise disable the Add button and strand the player
        // with no way to close). Cancelling resets the draft, as a
        // successful issue does.
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
          form = AppState::PlayState::IssueForm{};
        }
      }
    }
    ImGui::PopID();
  }

  ImGui::EndChild();
}

// ---------------------------------------------------------------------------
// Panels
// ---------------------------------------------------------------------------

/// \brief View > Grid size: pins the grid to a fixed spacing (in metres).
///
/// Replaces the old zoom-adaptive spacing — the grid keeps the chosen size
/// at every zoom level. "Current size" (1 m) is the default.
void drawGridSizeCombo(AppState &state) {
  static constexpr const char *kLabels[] = {"Half size (0.5 m)",
                                            "Current size (1 m)",
                                            "Double size (2 m)"};
  static constexpr float kValues[] = {0.5f, 1.0f, 2.0f};
  const int count = static_cast<int>(IM_ARRAYSIZE(kValues));
  int index = 1; // "Current size" is the default.
  for (int i = 0; i < count; ++i) {
    if (std::fabs(kValues[i] - state.gridSizeMeters) < 1e-6f) {
      index = i;
      break;
    }
  }
  if (ImGui::BeginCombo("Grid size", kLabels[index])) {
    for (int i = 0; i < count; ++i) {
      const bool selected = (i == index);
      if (ImGui::Selectable(kLabels[i], selected)) {
        state.gridSizeMeters = kValues[i];
      }
      if (selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }
}

/// \brief The main menu bar: File (document operations) and View (toggles).
///
/// File > Open Blueprint / Save Blueprint / Open Scenario / Save Scenario
/// raise the one-shot native-dialog flag handled by runPendingFileDialog
/// outside the imgui frame; File > New raises the confirm popup. View
/// carries the grid toggles.
void drawMenuBar(AppState &state) {
  if (!ImGui::BeginMainMenuBar()) {
    return;
  }
  if (ImGui::BeginMenu("File")) {
    if (ImGui::MenuItem("New")) {
      state.confirmAction = AppState::ConfirmAction::kNew;
      state.openConfirmRequest = true;
    }
    // SIM-094: the creation-side door — a fresh scenario document with
    // the map kept. A fresh editor starts immediately; a session with
    // content worth losing asks first.
    if (ImGui::MenuItem("New Scenario")) {
      if (sessionHasContent(state)) {
        state.confirmAction = AppState::ConfirmAction::kNewScenario;
        state.openConfirmRequest = true;
      } else {
        newScenarioSession(state);
      }
    }
    if (ImGui::MenuItem("Open Blueprint")) {
      state.pendingFileDialog = AppState::FileDialog::kOpen;
    }
    if (ImGui::MenuItem("Save Blueprint")) {
      state.pendingFileDialog = AppState::FileDialog::kSave;
    }
    // SIM-089: the scenario format's door into the editor — the scenario's
    // blueprint becomes the open document, the cast reflects into the
    // session, the world builds with the scenario's seed.
    if (ImGui::MenuItem("Open Scenario")) {
      state.pendingFileDialog = AppState::FileDialog::kScenario;
    }
    // SIM-091: the way back out — the session's authored content becomes
    // a scenario file (the gates refuse fail-closed, in the status bar).
    if (ImGui::MenuItem("Save Scenario")) {
      state.pendingFileDialog = AppState::FileDialog::kSaveScenario;
    }
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("View")) {
    ImGui::MenuItem("Grid", nullptr, &state.showGrid);
    ImGui::MenuItem("Snap to grid", nullptr, &state.snapToGrid);
    drawGridSizeCombo(state);
    const bool isRuntime = state.viewMode == AppState::ViewMode::kRuntime;
    if (ImGui::MenuItem("Runtime view", nullptr, isRuntime)) {
      state.viewMode = isRuntime ? AppState::ViewMode::kDefinition
                                 : AppState::ViewMode::kRuntime;
    }
    ImGui::EndMenu();
  }
  ImGui::EndMainMenuBar();
}

void drawToolbar(AppState &state) {
  if (ImGui::Button("Add room")) {
    // New 5×5 square centred in view (proposal §5). camera.center is the
    // world point at the panel centre, so the room is always fully on
    // screen — anchoring to the last cursor position instead could drop it
    // half off the canvas edge (the button lives in the Blueprint panel,
    // so the cursor is never over the viewport when it is clicked).
    const Vec2 centre = state.camera.center;
    const std::vector<Vec2> square = {
        {centre.x - 2.5f, centre.y - 2.5f},
        {centre.x + 2.5f, centre.y - 2.5f},
        {centre.x + 2.5f, centre.y + 2.5f},
        {centre.x - 2.5f, centre.y + 2.5f}};
    const std::size_t index =
        state.buffer.addRoom("room-" + std::to_string(state.buffer.roomCount()),
                             square);
    state.selectedRoom = static_cast<int>(index);
    state.selectedDoor = -1;
    state.selectedWall = -1;
    state.selectedAgent = -1;
    state.bufferDirty = true;
    state.fileDirty = true;
    state.statusMessage = "room added (5×5, centred in view)";
  }
  ImGui::SameLine();
  if (ImGui::Button("Apply & compile")) {
    applyAndCompile(state);
  }
  ImGui::SameLine();
  if (ImGui::Button("Fit")) {
    fitCameraToBuffer(state);
  }

  // --- Observation-view controls -------------------------------------------
  // Placing agents and stepping turns both operate against the compiled
  // world, so both *actions* are gated on a clean compile (the buffer must
  // not be ahead of the world): placing into — or stepping — a stale world
  // would show something that does not match the buffer being edited. The
  // Place-agent *toggle* stays clickable regardless, so the mode can always
  // be turned off even while the buffer is dirty; the viewport owns the
  // click and explains (and refuses) when it cannot act. Stepping stays
  // disabled until a clean compile, but not on having agents, so the last
  // turn's log can be cleared without recompiling.
  const bool canPlace = state.compiled && !state.bufferDirty;
  // The place toggle's label carries the kind (SIM-106): the tool places
  // characters by default and threats when the kind pick says so.
  const char *placeLabel = state.placeAsThreat
                               ? (state.placeAgentMode ? "Place threat: ON"
                                                       : "Place threat")
                               : (state.placeAgentMode ? "Place agent: ON"
                                                       : "Place agent");
  if (ImGui::Button(placeLabel)) {
    state.placeAgentMode = !state.placeAgentMode;
    state.statusMessage =
        state.placeAgentMode
            ? (canPlace
                   ? (state.placeAsThreat
                          ? "place threat: click inside a room"
                          : "place agent: click inside a room")
                   : (state.placeAsThreat
                          ? "place threat: on - Apply & compile to place"
                          : "place agent: on - Apply & compile to place"))
            : (state.placeAsThreat ? "place threat: off" : "place agent: off");
  }
  ImGui::SameLine();
  // The kind pick (SIM-106): what the place tool places. Threats have no
  // shared fallback definition, so a threat placement needs a threat
  // definition selected (the Characters panel's threat section); the
  // viewport explains the refusal when none is.
  {
    const char *kindPreview = state.placeAsThreat ? "Threat" : "Agent";
    if (ImGui::BeginCombo("Place kind##placeKind", kindPreview)) {
      const bool agentSelected = !state.placeAsThreat;
      if (ImGui::Selectable("Agent", agentSelected)) {
        state.placeAsThreat = false;
      }
      if (ImGui::Selectable("Threat", state.placeAsThreat)) {
        state.placeAsThreat = true;
      }
      ImGui::EndCombo();
    }
  }
  ImGui::SameLine();
  if (!canPlace) {
    ImGui::BeginDisabled();
  }
  if (ImGui::Button("Step turn")) {
    // One canonical turn (SIM-016): movement → perception → knowledge,
    // resolved. Time advances by one scheduler step per turn.
    state.session.stepTurn();
    state.statusMessage =
        "turn " + std::to_string(state.session.turnCount()) + ", t=" +
        std::to_string(state.session.world()->now().time_since_epoch().count()) +
        "s: " + std::to_string(state.session.observations().size()) +
        " observation(s), " +
        std::to_string(state.session.turnLog().size()) + " event(s)";
  }
  if (!canPlace) {
    ImGui::EndDisabled();
  }

  // --- Play Scenario (SIM-098) ------------------------------------------------
  // The play window's door: enabled only with a file-backed scenario held —
  // a from-scratch authoring hold has no file to play (the loader is the
  // format's one door, and it takes a path; New Scenario / Open Blueprint
  // drop the path with the hold). The hint rides next to the disabled
  // button, the panel's established pattern for a refused action.
  const bool canPlay = state.session.scenario() != nullptr &&
                       !state.scenarioPathInput.empty();
  ImGui::SameLine();
  if (!canPlay) {
    ImGui::BeginDisabled();
  }
  if (ImGui::Button("Play Scenario")) {
    openPlayScenario(state);
  }
  if (!canPlay) {
    ImGui::EndDisabled();
    // The path panel's hint pattern: the refusal reads beside the button
    // it belongs to, not on a line of its own.
    ImGui::SameLine();
    ImGui::TextDisabled("(no scenario - File > Open Scenario)");
  }
}

void drawBlueprintTree(AppState &state) {
  ImGui::Spacing();
  if (ImGui::TreeNodeEx("Rooms", ImGuiTreeNodeFlags_DefaultOpen)) {
    for (std::size_t r = 0; r < state.buffer.roomCount(); ++r) {
      const RoomEntry &room = state.buffer.rooms()[r];
      char label[128];
      std::snprintf(label, sizeof(label), "%s (%zu verts)%s",
                    room.name.empty() ? "<unnamed>" : room.name.c_str(),
                    room.vertices.size(), room.valid ? "" : "  [INVALID]");
      const bool selected = static_cast<int>(r) == state.selectedRoom;
      if (ImGui::Selectable(label, selected)) {
        state.selectedRoom = static_cast<int>(r);
        state.selectedDoor = -1;
        state.selectedWall = -1;
        state.selectedAgent = -1;
      }
      if (!room.valid) {
        // Keep the row readable even without hovering: tint via text.
        ImGui::SameLine();
      }
      if (ImGui::BeginPopupContextItem()) {
        bool removed = false;
        if (ImGui::MenuItem("Remove room")) {
          state.buffer.removeRoom(r);
          state.session.onRoomRemoved(r); // Mirror the re-index for agents.
          state.selectedRoom = -1;
          state.selectedDoor = -1;
          state.selectedAgent = -1; // Placement indices shifted or dropped.
          state.seedDraftOwner = -1; // Nor the seed draft's owner.
          state.objDraftOwner = -1; // Nor the objectives draft.
          resetRelationshipDraft(state); // Nor the pair draft's picks.
          resetScenarioDraft(state); // Nor the scenario draft's picks.
          resetPathTool(state); // Removal re-indexes rooms: endpoints would
                                // silently point at different rooms.
          resetDecisionView(state); // And for the decision view's picks.
          state.bufferDirty = true;
          state.fileDirty = true;
          state.statusMessage = "room removed (doors with it went too)";
          removed = true;
        }
        ImGui::EndPopup();
        if (removed) {
          break; // Indices shifted under the loop; stop iterating.
        }
      }
    }
    if (state.buffer.roomCount() == 0) {
      ImGui::TextDisabled("(no rooms - Add room, or Load a file)");
    }
    ImGui::TreePop();
  }

  if (ImGui::TreeNodeEx("Doors", ImGuiTreeNodeFlags_DefaultOpen)) {
    for (std::size_t d = 0; d < state.buffer.doorCount(); ++d) {
      const DoorEntry &door = state.buffer.doors()[d];
      char label[160];
      std::snprintf(label, sizeof(label), "room %zu · edge %zu · t=%.2f · w=%.2f",
                    door.roomIndex, door.edgeIndex,
                    static_cast<double>(door.t),
                    static_cast<double>(door.width));
      const bool selected = static_cast<int>(d) == state.selectedDoor;
      if (ImGui::Selectable(label, selected)) {
        state.selectedDoor = static_cast<int>(d);
        state.selectedRoom = -1;
        state.selectedWall = -1;
        state.selectedAgent = -1;
      }
      if (ImGui::BeginPopupContextItem()) {
        bool removed = false;
        if (ImGui::MenuItem("Remove door")) {
          state.buffer.removeDoor(d);
          state.selectedDoor = -1;
          state.bufferDirty = true;
          state.fileDirty = true;
          state.statusMessage = "door removed";
          removed = true;
        }
        ImGui::EndPopup();
        if (removed) {
          break; // Indices shifted under the loop; stop iterating.
        }
      }
    }
    if (state.buffer.doorCount() == 0) {
      ImGui::TextDisabled("(no doors - click a shared edge in the viewport)");
    }
    ImGui::TreePop();
  }
}

// ---------------------------------------------------------------------------
// Path tool panel (test-only): pick two rooms, query the compiled navigation
// graph, and read the route's waypoints. The route itself is drawn in the
// viewport's Runtime view only — doors on the path are highlighted; rooms
// never are. Nothing here is executed or serialised (path_tool.hpp).
// ---------------------------------------------------------------------------

void drawPathsPanel(AppState &state) {
  ImGui::TextDisabled("Pick two rooms and Find path; the route is drawn in "
                      "the Runtime view.");
  ImGui::Spacing();

  const std::size_t roomCount = state.buffer.roomCount();

  // One endpoint selector: a combo of buffer rooms plus a "use the current
  // selection" button. No viewport click modes — selection stays where the
  // authoring interaction put it.
  auto drawEndpoint = [&](const char *label, const char *id, int &selection) {
    ImGui::SetNextItemWidth(-70.0f);
    const bool hasSelection =
        selection >= 0 && static_cast<std::size_t>(selection) < roomCount;
    char preview[96];
    if (hasSelection) {
      const RoomEntry &room =
          state.buffer.rooms()[static_cast<std::size_t>(selection)];
      std::snprintf(preview, sizeof(preview), "%zu: %s",
                    static_cast<std::size_t>(selection),
                    room.name.empty() ? "<unnamed>" : room.name.c_str());
    } else {
      std::snprintf(preview, sizeof(preview), "(none)");
    }
    if (ImGui::BeginCombo(label, preview)) {
      for (std::size_t r = 0; r < roomCount; ++r) {
        const RoomEntry &room = state.buffer.rooms()[r];
        char item[112];
        std::snprintf(item, sizeof(item), "%zu: %s%s", r,
                      room.name.empty() ? "<unnamed>" : room.name.c_str(),
                      room.valid ? "" : "  [INVALID]");
        const bool selected = static_cast<std::size_t>(selection) == r;
        if (ImGui::Selectable(item, selected)) {
          selection = static_cast<int>(r);
        }
        if (selected) {
          ImGui::SetItemDefaultFocus();
        }
      }
      if (roomCount == 0) {
        ImGui::TextDisabled("(no rooms)");
      }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    char buttonLabel[32];
    std::snprintf(buttonLabel, sizeof(buttonLabel), "Sel##%s", id);
    if (ImGui::Button(buttonLabel)) {
      if (state.selectedRoom >= 0 &&
          static_cast<std::size_t>(state.selectedRoom) < roomCount) {
        selection = state.selectedRoom;
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Use the currently selected room");
    }
  };

  drawEndpoint("From", "from", state.pathFrom);
  drawEndpoint("To", "to", state.pathTo);

  ImGui::Spacing();
  const bool endpointsValid =
      state.pathFrom >= 0 && state.pathTo >= 0 &&
      static_cast<std::size_t>(state.pathFrom) < roomCount &&
      static_cast<std::size_t>(state.pathTo) < roomCount;
  const bool canQuery = state.compiled && endpointsValid;
  ImGui::BeginDisabled(!canQuery);
  if (ImGui::Button("Find path")) {
    state.pathResult = queryEditorPath(
        state.report(), state.env(), static_cast<std::size_t>(state.pathFrom),
        static_cast<std::size_t>(state.pathTo));
    state.hasPathResult = true;
    state.statusMessage = state.pathResult.message;
  }
  ImGui::EndDisabled();
  if (!state.compiled) {
    ImGui::SameLine();
    ImGui::TextDisabled("(Apply & compile first)");
  }
  ImGui::SameLine();
  if (ImGui::Button("Clear")) {
    state.hasPathResult = false;
    state.pathResult = EditorPathResult();
  }

  if (!state.hasPathResult) {
    return;
  }

  // Outcome line, staleness hint, then the waypoint readout.
  ImGui::Separator();
  const EditorPathResult &result = state.pathResult;
  // Door state is live runtime state: opening or closing a door does not
  // recompile, so re-resolve each hop's weight against the current
  // environment rather than showing the query-time snapshot. The route
  // itself (rooms + doors) stays exactly as the query picked it.
  double liveTotal = 0.0;
  if (result.status == PathResult::kOk) {
    for (const PathHop &hop : result.hops) {
      liveTotal += edgeWeight(state.env(), hop.from, hop.edge);
    }
  }
  switch (result.status) {
  case PathResult::kOk:
    ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f),
                       "Route found - total cost %.2f", liveTotal);
    break;
  case PathResult::kNoRoute:
    ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.4f, 1.0f), "No route");
    break;
  case PathResult::kInvalidEndpoints:
    ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "Invalid endpoints");
    break;
  }
  ImGui::TextDisabled("%s", result.message.c_str());
  if (state.bufferDirty) {
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f),
                       "Stale - buffer is newer than the last compile");
  }
  if (result.status != PathResult::kOk) {
    return;
  }

  // Waypoints: each room on the route, and the door used to reach the next.
  // The door line carries the route's per-hop detail: which door (authoring
  // edge + position + width), its live status, and the hop's cost.
  ImGui::Spacing();
  if (ImGui::TreeNodeEx("Waypoints", ImGuiTreeNodeFlags_DefaultOpen)) {
    for (std::size_t i = 0; i < result.rooms.size(); ++i) {
      const std::size_t bufferRoom = result.bufferRooms[i];
      const RoomEntry *room =
          bufferRoom != kNoBufferRoom && bufferRoom < roomCount
              ? &state.buffer.rooms()[bufferRoom]
              : nullptr;
      char header[128];
      std::snprintf(header, sizeof(header), "%zu. %s", i,
                    (room != nullptr && !room->name.empty())
                        ? room->name.c_str()
                        : "<unnamed>");
      ImGui::Text("%s", header);
      if (i < result.hops.size()) {
        const PathHop &hop = result.hops[i];
        // Status, width, and weight re-resolved live against the current
        // environment: the door may have been opened or closed since the
        // query (a runtime mutation that does not recompile).
        const DoorRuntime *door = state.env().doorByIndex(hop.edge.doorIndex);
        const char *statusName =
            door != nullptr ? doorStatusName(door->status) : "unresolved";
        const float doorWidth = door != nullptr ? door->width : 0.0f;
        const double liveWeight = edgeWeight(state.env(), hop.from, hop.edge);
        char detail[192];
        std::snprintf(detail, sizeof(detail),
                      "    via door (edge %zu, t=%.2f, width %.2f): %s · "
                      "cost %.2f",
                      hop.edge.doorEdgeIndex,
                      static_cast<double>(hop.edge.doorT),
                      static_cast<double>(doorWidth), statusName, liveWeight);
        ImGui::TextDisabled("%s", detail);
      }
    }
    ImGui::TreePop();
  }
}

void drawInspector(AppState &state) {
  const bool hasRoom = state.selectedRoom >= 0 &&
                       state.buffer.hasRoom(static_cast<std::size_t>(
                           state.selectedRoom));
  const bool hasDoor = state.selectedDoor >= 0 &&
                       state.buffer.hasDoor(static_cast<std::size_t>(
                           state.selectedDoor));
  const bool hasWall =
      state.compiled && state.selectedWall >= 0 &&
      static_cast<std::size_t>(state.selectedWall) < state.env().walls().size();
  // The selected agent (a placement index): the Inspector doubles as the
  // agent's editor — its name and character. Selections are mutually
  // exclusive, so the agent shows instead of (not beside) any geometry pick.
  const bool hasAgent =
      state.selectedAgent >= 0 &&
      static_cast<std::size_t>(state.selectedAgent) <
          state.session.placements().size();

  if (!hasAgent && !hasRoom && !hasDoor && !hasWall) {
    ImGui::TextDisabled("Select a room, door, wall, or agent.");
    ImGui::Spacing();
    ImGui::TextWrapped(
        "Left-drag vertices to move them; right-click an edge to insert a "
        "vertex; right-click a vertex to remove it; click a shared edge to "
        "place a door. Wheel zooms, right-drag pans, F fits.");
    ImGui::Spacing();
    ImGui::TextWrapped("In the Runtime view, click a wall or a room to "
                       "inspect it; in the Agents list, click an agent to "
                       "edit its name and character.");
    return;
  }

  if (hasAgent) {
    const std::size_t agentIndex =
        static_cast<std::size_t>(state.selectedAgent);
    const AgentPlacement &agent = state.session.placements()[agentIndex];

    char header[200];
    // The kind rides the header (SIM-106): a threat placement reads
    // "Threat", a character placement "Agent" — the same word the tool
    // that placed it used.
    const char *kindWord = agent.isThreat ? "Threat" : "Agent";
    if (agent.label.empty()) {
      std::snprintf(header, sizeof(header), "%s %zu", kindWord, agentIndex);
    } else {
      std::snprintf(header, sizeof(header), "%s (%s %zu)",
                    agent.label.c_str(), kindWord, agentIndex);
    }
    // Stable node ID (hashed from the first argument) with a dynamic
    // header: TreeNodeEx(header, ...) would re-hash the node on every
    // keystroke — changing the Name field's ID and dropping its focus
    // after the first character.
    if (ImGui::TreeNodeEx("agentTree", ImGuiTreeNodeFlags_DefaultOpen,
                          "%s", header)) {
      // The agent's name (its diagnostic label). Write-through, exactly
      // like the room name below: imgui needs a buffer with slack, and the
      // label is display-only — the agent list reads it on the next frame,
      // so no recompile and no dirty flag (placements are session state).
      char nameBuf[128];
      std::snprintf(nameBuf, sizeof(nameBuf), "%s", agent.label.c_str());
      ImGui::SetNextItemWidth(128);
      if (ImGui::InputText("Name##agent", nameBuf, IM_ARRAYSIZE(nameBuf))) {
        state.session.setPlacementLabel(agentIndex, nameBuf);
      }

      // The definition this agent spawns from. Kind-branched (SIM-106): a
      // character placement picks from the character pool, "Observer
      // (shared)" (kNoCharacterDefinition) included; a threat placement
      // picks from the threat pool, where no shared fallback exists (the
      // sentinel is refused for threats at placement, so it is never an
      // option here). The placement carries the session index, so the pick
      // lands at the next Apply & compile — the live agent keeps its
      // spawn-time definition until then (the catalog is immutable per
      // world).
      ImGui::SetNextItemWidth(128);
      if (agent.isThreat) {
        const std::vector<ThreatDefinitionSpec> &threatDefs =
            state.session.threatDefinitions();
        std::vector<std::string> optionNames;
        std::vector<std::size_t> optionDefinitions;
        for (std::size_t d = 0; d < threatDefs.size(); ++d) {
          if (!threatDefs[d].deleted) {
            optionNames.push_back(threatDefs[d].name);
            optionDefinitions.push_back(d);
          }
        }
        int currentOption = 0;
        for (std::size_t i = 0; i < optionDefinitions.size(); ++i) {
          if (optionDefinitions[i] == agent.definition) {
            currentOption = static_cast<int>(i);
            break;
          }
        }
        std::vector<const char *> previews;
        previews.reserve(optionNames.size());
        for (const std::string &optionName : optionNames) {
          previews.push_back(optionName.c_str());
        }
        if (!optionNames.empty() &&
            ImGui::Combo("Threat##agent", &currentOption, previews.data(),
                         static_cast<int>(previews.size()))) {
          const Status status = state.session.setPlacementDefinition(
              agentIndex,
              optionDefinitions[static_cast<std::size_t>(currentOption)]);
          state.statusMessage = ok(status)
              ? "threat changed - respawns at the next Apply & compile"
              : "threat change refused";
        } else if (optionNames.empty()) {
          ImGui::TextDisabled("(no threat definitions - add one first)");
        }
      } else {
        const std::vector<CharacterDefinitionSpec> &defs =
            state.session.characterDefinitions();
        std::vector<std::string> optionNames;
        std::vector<std::size_t> optionDefinitions;
        optionNames.emplace_back("Observer (shared)");
        optionDefinitions.push_back(kNoCharacterDefinition);
        for (std::size_t d = 0; d < defs.size(); ++d) {
          if (!defs[d].deleted) {
            optionNames.push_back(defs[d].name);
            optionDefinitions.push_back(d);
          }
        }
        int currentOption = 0;
        for (std::size_t i = 0; i < optionDefinitions.size(); ++i) {
          if (optionDefinitions[i] == agent.definition) {
            currentOption = static_cast<int>(i);
            break;
          }
        }
        std::vector<const char *> previews;
        previews.reserve(optionNames.size());
        for (const std::string &optionName : optionNames) {
          previews.push_back(optionName.c_str());
        }
        if (ImGui::Combo("Character##agent", &currentOption, previews.data(),
                         static_cast<int>(previews.size()))) {
          const Status status = state.session.setPlacementDefinition(
              agentIndex,
              optionDefinitions[static_cast<std::size_t>(currentOption)]);
          state.statusMessage = ok(status)
              ? "character changed - respawns at the next Apply & compile"
              : "character change refused";
        }
      }

      // --- Seed (starting state) ---------------------------------------------
      // The seed editor moved here from the Perception panel: the Inspector
      // is the editing surface, Perception keeps the read-only spec-vs-live
      // readout. Committed via SimSession::seedState (the controlled write
      // paths only, applied live) **on slider release** — one authoring
      // gesture, one seed write, one event (SIM-077 made the events
      // visible). Re-applied at every recompile: agents return to their
      // seed values like they return to their spec positions.
      if (ImGui::TreeNodeEx("Seed", ImGuiTreeNodeFlags_DefaultOpen)) {
        // Draft sync: the sliders own the draft ints; synced from the spec
        // when the selection changes.
        if (state.seedDraftOwner != state.selectedAgent) {
          state.seedDraftOwner = state.selectedAgent;
          state.seedDraftFear = static_cast<int>(agent.seed.fear);
          state.seedDraftHealth = static_cast<int>(agent.seed.health);
          state.seedDraftFatigue = static_cast<int>(agent.seed.fatigue);
        }
        if (agent.spawned) {
          // Kind-aware (SIM-106): a threat has no fear — the slider is
          // hidden and the seed's fear axis stays 0 (seedState refuses a
          // non-zero fear on a threat placement, honestly).
          bool fearActive = false;
          if (!agent.isThreat) {
            ImGui::SetNextItemWidth(160.0f);
            ImGui::SliderInt("Fear", &state.seedDraftFear, 0, 100);
            fearActive = ImGui::IsItemActive();
          } else {
            ImGui::TextDisabled("Fear: n/a (threats have no psychology)");
          }
          ImGui::SetNextItemWidth(160.0f);
          ImGui::SliderInt("Health", &state.seedDraftHealth, 0, 100);
          const bool healthActive = ImGui::IsItemActive();
          ImGui::SetNextItemWidth(160.0f);
          ImGui::SliderInt("Fatigue", &state.seedDraftFatigue, 0, 100);
          const bool fatigueActive = ImGui::IsItemActive();
          const AgentStateSeed draftSeed{
              agent.isThreat
                  ? static_cast<PsychologyValue>(0)
                  : static_cast<PsychologyValue>(state.seedDraftFear),
              static_cast<ConditionValue>(state.seedDraftHealth),
              static_cast<ConditionValue>(state.seedDraftFatigue)};
          // Commit-on-release: while a slider is being dragged (active),
          // the draft moves alone — no world contact, no event. When the
          // drag ends the seed fires once with the final value: one
          // gesture, one delta, one event per axis that moved. Keyboard
          // edits never make the item active, so they still commit per
          // key press — one event per key, as before.
          if (!(fearActive || healthActive || fatigueActive) &&
              !(draftSeed.fear == agent.seed.fear &&
                draftSeed.health == agent.seed.health &&
                draftSeed.fatigue == agent.seed.fatigue)) {
            if (ok(state.session.seedState(agentIndex, draftSeed))) {
              state.statusMessage = "seed applied - re-seeds at every compile";
            } else {
              // Unreachable with bounded sliders; snap back honestly anyway.
              // The message stays cause-neutral: seedState fails on an
              // invalid index too, not just on out-of-range values.
              state.seedDraftFear = static_cast<int>(agent.seed.fear);
              state.seedDraftHealth = static_cast<int>(agent.seed.health);
              state.seedDraftFatigue = static_cast<int>(agent.seed.fatigue);
              state.statusMessage = "seed not applied - invalid index or value";
            }
          }
        } else {
          // The library's contract: seeds need a placed agent — unspawned
          // placements refuse them (the spec stays untouched).
          ImGui::TextDisabled(
              "(not placed - fix the room, recompile, then seed)");
        }
        ImGui::TreePop();
      }

      // --- Relationships (authoring) -----------------------------------------
      // The target picker and the five dimension inputs, moved here from
      // the Perception panel (which keeps the read-only authored-pairs
      // readback). Draft + explicit Apply (five dimensions per pair is a
      // batch edit); written through via SimSession::setRelationship (the
      // module's single write path, applied live) and re-applied at every
      // recompile like seeds.
      if (ImGui::TreeNodeEx("Relationships", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (agent.isThreat) {
          // The holder guard (SIM-106): only characters hold
          // relationships — a threat placement answers the honest "not
          // applicable", never a dressed-up empty editor. Threats ride as
          // relationship *targets* (SIM-103 widened the target guard to
          // agents) — author those from a character's inspector.
          ImGui::TextDisabled(
              "(threats do not hold relationships - characters only; a "
              "character can hold one toward this threat)");
        } else if (!agent.spawned || !agent.character.valid() ||
                   state.session.world() == nullptr) {
          // The library's contract: pairs need both sides placed —
          // unspawned endpoints refuse without world contact (SIM-075's
          // strict contract): fix the room, recompile, then author.
          ImGui::TextDisabled(
              "(not placed - fix the room, recompile, then author)");
        } else {
          const auto &placements = state.session.placements();
          auto agentLabelOf =
              [&placements](std::size_t index) -> const char * {
            if (index >= placements.size()) {
              return "?";
            }
            const AgentPlacement &p = placements[index];
            return p.label.empty() ? "<agent>" : p.label.c_str();
          };

          // The pick, validated at use time: out of range, the selection
          // itself, or an unspawned placement read as unset (removals
          // reset the pick outright; this is the belt-and-braces). The
          // target guard spans both agent kinds (SIM-103/106): a threat
          // rides as a relationship target like any other agent.
          int chosenTarget = -1;
          if (state.relDraftTarget >= 0 &&
              state.relDraftTarget < static_cast<int>(placements.size()) &&
              state.relDraftTarget != state.selectedAgent &&
              placements[static_cast<std::size_t>(state.relDraftTarget)]
                  .spawned) {
            chosenTarget = state.relDraftTarget;
          }
          char targetPreview[192];
          std::snprintf(targetPreview, sizeof(targetPreview), "%s",
                        chosenTarget >= 0
                            ? agentLabelOf(
                                  static_cast<std::size_t>(chosenTarget))
                            : "(choose target)");
          if (ImGui::BeginCombo("Target##agentRel", targetPreview)) {
            // Every other placed agent, both kinds (SIM-103/106): the
            // library's strict contract needs both endpoints placed, so
            // unspawned placements are not offered (and a self-pair never
            // is). The holder stays a character (the panel's guard above);
            // the target spans characters and threats alike.
            for (std::size_t i = 0; i < placements.size(); ++i) {
              if (static_cast<int>(i) == state.selectedAgent) {
                continue;
              }
              const AgentPlacement &p = placements[i];
              if (!p.spawned) {
                continue;
              }
              const bool itemSelected =
                  chosenTarget >= 0 &&
                  static_cast<int>(i) == chosenTarget;
              // The id carries the index: duplicate labels (the viewport's
              // "agent-N" names repeat across delete/place cycles) would
              // otherwise collide in the combo and make the second
              // unreliable to pick. The display shows the label alone.
              char itemLabel[192];
              std::snprintf(itemLabel, sizeof(itemLabel), "%s##rel%zu",
                            agentLabelOf(i), i);
              if (ImGui::Selectable(itemLabel, itemSelected)) {
                state.relDraftTarget = static_cast<int>(i);
              }
              if (itemSelected) {
                ImGui::SetItemDefaultFocus();
              }
            }
            ImGui::EndCombo();
          }

          if (chosenTarget >= 0) {
            // Draft sync: the widgets own the draft ints; synced from the
            // session's specs when the selection or the target pick changes
            // (the seed draft's lesson: a stale draft must never write onto
            // a different agent's pair). Specs, not live values — what the
            // user is authoring.
            if (state.relDraftAgentOwner != state.selectedAgent ||
                state.relDraftTargetOwner != chosenTarget) {
              state.relDraftAgentOwner = state.selectedAgent;
              state.relDraftTargetOwner = chosenTarget;
              state.relDraftValues.fill(0);
              for (const RelationshipSpec &spec :
                   state.session.relationships()) {
                if (static_cast<int>(spec.fromPlacement) ==
                        state.selectedAgent &&
                    static_cast<int>(spec.toPlacement) == chosenTarget) {
                  state.relDraftValues[static_cast<std::size_t>(
                      spec.dimension)] = static_cast<int>(spec.value);
                }
              }
            }
            for (std::size_t d = 0; d < kRelationshipDimensionCount; ++d) {
              ImGui::SetNextItemWidth(160.0f);
              ImGui::SliderInt(
                  relationshipDimensionName(kAllRelationshipDimensions[d]),
                  &state.relDraftValues[d], 0, 100);
            }
            if (ImGui::Button("Apply relationship##agentRel")) {
              // One write per dimension, through the module's single write
              // path: applied live, re-applied at every recompile. The batch
              // is atomic in practice: every call's validity depends only on
              // the placements and the world, which the batch itself does
              // not disturb — with bounded sliders and a validated target all
              // five succeed or none fails (and a per-call refusal leaves
              // that spec untouched).
              bool allOk = true;
              for (std::size_t d = 0; d < kRelationshipDimensionCount; ++d) {
                if (!ok(state.session.setRelationship(
                        agentIndex,
                        static_cast<std::size_t>(chosenTarget),
                        kAllRelationshipDimensions[d],
                        static_cast<RelationshipValue>(
                            state.relDraftValues[d])))) {
                  allOk = false;
                }
              }
              if (allOk) {
                state.statusMessage =
                    "relationship applied - re-applies at every compile";
              } else {
                // Unreachable with bounded sliders and a validated target;
                // force the next frame's resync (snap back to the specs) and
                // say so honestly (the seed editor's posture).
                state.relDraftAgentOwner = -1;
                state.relDraftTargetOwner = -1;
                state.statusMessage =
                    "relationship not applied - invalid index or value";
              }
            }
          } else {
            ImGui::TextDisabled("(choose a placed target above)");
          }
        }
        ImGui::TreePop();
      }

      // Read-only context: where this agent stands and which room it
      // occupies (the spec's values — present whether or not it spawned).
      char row[128];
      std::snprintf(row, sizeof(row), "Position: (%.2f, %.2f)",
                    static_cast<double>(agent.position.x),
                    static_cast<double>(agent.position.y));
      ImGui::TextDisabled("%s", row);
      if (agent.bufferRoom < state.buffer.rooms().size()) {
        std::snprintf(row, sizeof(row), "Room: %s",
                      state.buffer.rooms()[agent.bufferRoom].name.c_str());
      } else {
        std::snprintf(row, sizeof(row), "Room: %zu (missing)",
                      agent.bufferRoom);
      }
      ImGui::TextDisabled("%s", row);
      if (!agent.spawned) {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f),
                           "Not placed in the current world.");
      }

      // The destructive action, next to the rest of the agent's editing
      // surface (moved here from the Perception panel): removes the
      // placement and drops every draft keyed to the freed index. The
      // label carries the kind (SIM-106).
      if (ImGui::Button(agent.isThreat ? "Delete selected threat"
                                       : "Delete selected agent")) {
        state.session.removeAgent(agentIndex);
        state.selectedAgent = -1;
        state.seedDraftOwner = -1; // The freed index is reusable; drop the draft.
        state.objDraftOwner = -1; // Nor the objectives draft.
        resetRelationshipDraft(state); // Nor the pair draft's picks.
        resetScenarioDraft(state); // Nor the scenario draft's picks (the
                                   // freed index is reusable).
        // The destroy event is queued, not delivered: other agents' beliefs
        // about it clear at the next resolve (the next turn) — D1's
        // eventual-consistency semantics, visible right here. The
        // relationship cleanup subscriber acts on the destroy at the next
        // resolve too: the survivor's maps go clean with the knowledge.
        state.statusMessage =
            "agent removed - knowledge of it clears on the next turn";
      }
      ImGui::TreePop();
    }
  }

  if (hasRoom) {
    const std::size_t r = static_cast<std::size_t>(state.selectedRoom);
    const RoomEntry &room = state.buffer.rooms()[r];

    char header[64];
    std::snprintf(header, sizeof(header), "Room %zu", r);
    if (ImGui::TreeNodeEx(header, ImGuiTreeNodeFlags_DefaultOpen)) {
      // A fixed buffer with slack (the definition field's pattern). imgui
      // caps insertions at the buffer it is given (STB_TEXTEDIT_INSERTCHARS:
      // avail = BufCapacity - 1 - TextLen), so a buffer sized to the current
      // name has zero slack: every keystroke is silently cancelled, and once
      // emptied the field can never accept input again. While focused imgui
      // ignores this buffer and edits its internal copy, writing back on
      // every edit; renameRoom fires on Enter/deactivate. Names over the cap
      // are truncated (diagnostic labels; the definition field accepts the
      // same limit).
      char nameBuf[128];
      std::snprintf(nameBuf, sizeof(nameBuf), "%s", room.name.c_str());
      ImGui::SetNextItemWidth(128);
      if (ImGui::InputText("Name##room", nameBuf, IM_ARRAYSIZE(nameBuf))) {
        state.buffer.renameRoom(r, nameBuf);
      }

      ImGui::Text("Vertices: %zu", room.vertices.size());
      if (room.valid) {
        ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f), "Ring: valid");
      } else {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "Ring: INVALID");
        ImGui::TextWrapped("%s", room.error.c_str());
      }

      for (std::size_t v = 0; v < room.vertices.size(); ++v) {
        char row[64];
        std::snprintf(row, sizeof(row), "v%zu: (%.2f, %.2f)", v,
                      static_cast<double>(room.vertices[v].x),
                      static_cast<double>(room.vertices[v].y));
        ImGui::TextDisabled("%s", row);
      }

      if (ImGui::Button("Remove room")) {
        state.buffer.removeRoom(r);
        state.session.onRoomRemoved(r); // Mirror the re-index for agents.
        state.selectedRoom = -1;
        state.selectedDoor = -1;
        state.selectedAgent = -1; // Placement indices shifted or dropped.
        state.seedDraftOwner = -1; // Nor the seed draft's owner.
        state.objDraftOwner = -1; // Nor the objectives draft.
        resetRelationshipDraft(state); // Nor the pair draft's picks.
        resetScenarioDraft(state); // Nor the scenario draft's picks.
        resetPathTool(state); // See the tree's Remove room: indices shift.
        resetDecisionView(state); // And for the decision view's picks.
        state.bufferDirty = true;
        state.fileDirty = true;
        state.statusMessage = "room removed";
      }
      ImGui::TreePop();
    }
  }

  if (hasDoor) {
    const std::size_t d = static_cast<std::size_t>(state.selectedDoor);
    const DoorEntry &door = state.buffer.doors()[d];

    char header[64];
    std::snprintf(header, sizeof(header), "Door %zu", d);
    if (ImGui::TreeNodeEx(header, ImGuiTreeNodeFlags_DefaultOpen)) {
      ImGui::Text("Room index: %zu  ·  edge: %zu", door.roomIndex,
                  door.edgeIndex);
      ImGui::TextDisabled("t and edge are the door's identity; "
                          "only width is editable.");
      ImGui::Text("t = %.4f", static_cast<double>(door.t));

      ImGui::SetNextItemWidth(128);
      float width = door.width;
      if (ImGui::DragFloat("Width##door", &width, 0.05f, 0.0f, 0.0f, "%.2f")) {
        state.buffer.setDoorWidth(d, width);
        state.bufferDirty = true;
        state.fileDirty = true;
      }

      // Live status toggle on the compiled environment (proposal §5).
      // The report maps buffer doors to runtime doors as of the last
      // compile; any mutation since — especially door or room removals,
      // which shift indices — makes that mapping stale, so the toggle
      // only runs against a clean compile.
      const bool mappingFresh = state.compiled && !state.bufferDirty;
      const std::size_t runtimeIndex =
          mappingFresh && d < state.report().doorRuntimeIndices.size()
              ? state.report().doorRuntimeIndices[d]
              : kNoRuntimeIndex;
      if (runtimeIndex != kNoRuntimeIndex &&
          runtimeIndex < state.env().doorsRuntime().size()) {
        const DoorRuntime &runtime = state.env().doorsRuntime()[runtimeIndex];
        const char *statusName = doorStatusName(runtime.status);
        ImGui::Text("Compiled status: %s", statusName);
        if (ImGui::Button("Open")) {
          const Status s =
              state.env().openDoor(runtime.room, runtime.edgeIndex, runtime.t);
          state.statusMessage = ok(s) ? "door opened"
                                      : "open failed (door unknown?)";
        }
        ImGui::SameLine();
        if (ImGui::Button("Close")) {
          const Status s =
              state.env().closeDoor(runtime.room, runtime.edgeIndex, runtime.t);
          state.statusMessage = ok(s) ? "door closed"
                                      : "close failed (door unknown?)";
        }
        ImGui::TextDisabled("(recompiling resets every status to closed)");
      } else if (state.compiled && state.bufferDirty) {
        ImGui::TextDisabled(
            "Stale - Apply & compile to refresh door status.");
      } else if (state.compiled) {
        // A clean compile exists, but this door has no runtime mapping:
        // the rebuild skipped it (its room was skipped, or its edge is no
        // longer shared / its position duplicates another door). The
        // report carries the specific reason, prefixed with the door's
        // identity ("door <d> ..."), so surface it instead of claiming
        // the world was never compiled.
        ImGui::TextDisabled("Skipped at the last compile - no runtime "
                            "mapping for this door.");
        const std::string prefix = "door " + std::to_string(d) + " ";
        for (const std::string &msg : state.report().messages) {
          if (msg.compare(0, prefix.size(), prefix) == 0) {
            ImGui::TextWrapped("%s", msg.c_str());
            break;
          }
        }
      } else {
        ImGui::TextDisabled("Not compiled - Apply & compile to toggle status.");
      }

      if (ImGui::Button("Remove door")) {
        state.buffer.removeDoor(d);
        state.selectedDoor = -1;
        state.bufferDirty = true;
        state.fileDirty = true;
        state.statusMessage = "door removed";
      }
      ImGui::TreePop();
    }
  }

  if (hasWall) {
    const std::size_t w = static_cast<std::size_t>(state.selectedWall);
    const WallRuntime &wall = state.env().walls()[w];

    char header[64];
    std::snprintf(header, sizeof(header), "Wall %zu", w);
    if (ImGui::TreeNodeEx(header, ImGuiTreeNodeFlags_DefaultOpen)) {
      ImGui::TextDisabled("Runtime geometry - compiled from the rooms, "
                          "read-only.");
      char row[96];
      std::snprintf(row, sizeof(row), "Start: (%.2f, %.2f)",
                    static_cast<double>(wall.start.x),
                    static_cast<double>(wall.start.y));
      ImGui::TextDisabled("%s", row);
      std::snprintf(row, sizeof(row), "End:   (%.2f, %.2f)",
                    static_cast<double>(wall.end.x),
                    static_cast<double>(wall.end.y));
      ImGui::TextDisabled("%s", row);
      ImGui::Text("Length: %.2f m",
                  static_cast<double>(length(wall.end - wall.start)));

      // Doors sitting on this wall. Runtime doors reference their wall by
      // index, so this is a direct scan; each line shows its live status.
      const std::vector<DoorRuntime> &doors = state.env().doorsRuntime();
      int onWall = 0;
      for (const DoorRuntime &d : doors) {
        if (d.wallIndex == w) {
          ++onWall;
        }
      }
      ImGui::Text("Doors on this wall: %d", onWall);
      for (std::size_t d = 0; d < doors.size(); ++d) {
        if (doors[d].wallIndex != w) {
          continue;
        }
        const char *statusName = doorStatusName(doors[d].status);
        std::snprintf(row, sizeof(row), "door %zu · w=%.2f · %s", d,
                      static_cast<double>(doors[d].width), statusName);
        ImGui::TextDisabled("%s", row);
      }
      ImGui::TreePop();
    }
  }
}

void drawStatusBar(AppState &state) {
  std::size_t validRooms = 0;
  for (const RoomEntry &room : state.buffer.rooms()) {
    validRooms += room.valid ? 1 : 0;
  }
  std::string text = std::to_string(validRooms) + "/" +
                     std::to_string(state.buffer.roomCount()) + " room(s)";
  if (state.compiled) {
    text += "  ·  " + std::to_string(state.env().walls().size()) + " wall(s)";
    text += "  ·  " + std::to_string(state.env().doorsRuntime().size()) +
            " door(s) compiled";
  } else {
    text += "  ·  " + std::to_string(state.buffer.doorCount()) + " door(s)";
  }
  if (state.bufferDirty) {
    text += "  ·  UNSAVED COMPILE (buffer newer than last compile)";
  }
  if (state.fileDirty) {
    text += "  ·  unsaved file";
  }
  ImGui::Text("%s", text.c_str());
  if (!state.statusMessage.empty()) {
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.75f, 0.8f, 0.9f, 1.0f), "|  %s",
                       state.statusMessage.c_str());
  }
}

void drawModals(AppState &state) {
  // Confirm modal: destructive New, or Load / Open Scenario over unsaved
  // work. Opened one-shot via openConfirmRequest so the popup is never
  // asked to open from inside another popup's frame. (Load/Save no longer
  // have imgui path modals — those are native dialogs, run outside the
  // frame.)
  if (state.openConfirmRequest) {
    ImGui::OpenPopup("Confirm");
    state.openConfirmRequest = false;
  }
  if (ImGui::BeginPopupModal("Confirm", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    if (state.confirmAction == AppState::ConfirmAction::kLoad) {
      ImGui::Text("Discard unsaved changes and load \"%s\"?",
                  state.pendingLoadPath.c_str());
      if (ImGui::Button("Discard & load", ImVec2(140, 0))) {
        const std::string path = state.pendingLoadPath;
        state.confirmAction = AppState::ConfirmAction::kNone;
        ImGui::CloseCurrentPopup();
        loadFile(state, path);
      }
    } else if (state.confirmAction ==
               AppState::ConfirmAction::kLoadScenario) {
      ImGui::Text("Discard unsaved changes and load scenario \"%s\"?",
                  state.pendingScenarioPath.c_str());
      if (ImGui::Button("Discard & load", ImVec2(140, 0))) {
        const std::string path = state.pendingScenarioPath;
        state.confirmAction = AppState::ConfirmAction::kNone;
        ImGui::CloseCurrentPopup();
        loadScenarioFile(state, path);
      }
    } else if (state.confirmAction ==
               AppState::ConfirmAction::kNewScenario) {
      ImGui::Text("Discard the session and start a new scenario? "
                  "The map (rooms and doors) is kept.");
      if (ImGui::Button("Discard & author", ImVec2(140, 0))) {
        newScenarioSession(state);
        state.confirmAction = AppState::ConfirmAction::kNone;
        ImGui::CloseCurrentPopup();
      }
    } else {
      ImGui::Text("Discard unsaved changes and start a new session?");
      if (ImGui::Button("Discard & new", ImVec2(140, 0))) {
        state.buffer.clear();
        state.compiled = false;
        state.bufferDirty = false;
        state.fileDirty = false;
        state.selectedRoom = -1;
        state.selectedDoor = -1;
        state.selectedWall = -1;
        state.selectedAgent = -1;
        state.selectedDefinition = -1;
        // Nor the threat definition's selection and draft (SIM-106): New
        // drops the threat pool with the world (session.reset).
        state.selectedThreatDefinition = -1;
        state.threatDefinitionDraftOwner = -1;
        state.seedDraftOwner = -1;
        state.objDraftOwner = -1; // Nor the objectives draft.
        resetRelationshipDraft(state); // Nor the pair draft's picks.
        resetScenarioDraft(state); // Nor the scenario draft's picks.
        state.placeAgentMode = false;
        state.placeAsThreat = false;
        state.session.reset(); // Agents and authored definitions are
                               // transient; New drops them with the world.
        resetPathTool(state);
        resetDecisionView(state); // Nor decision picks or snapshots.
        resetScenarioVerdicts(state); // Nor the verdict cache (New drops the
                                      // scenario — session.reset does).
        state.confirmAction = AppState::ConfirmAction::kNone;
        state.statusMessage = "new session";
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(110, 0))) {
      state.confirmAction = AppState::ConfirmAction::kNone;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  // Message dialog: the visible explanation for a refused operation (Save
  // Scenario's gates and export errors). Opened one-shot via
  // openMessageRequest, mirroring the confirm popup. TextWrapped needs a
  // width to wrap at — imgui warns it "won't work on an auto-resizing
  // window" — so the width is pinned (440) and the height auto-fits
  // (SetNextWindowSize's 0.0f means "auto-fit that axis").
  if (state.openMessageRequest) {
    ImGui::OpenPopup("Message");
    state.openMessageRequest = false;
  }
  ImGui::SetNextWindowSize(ImVec2(440.0f, 0.0f), ImGuiCond_Always);
  if (ImGui::BeginPopupModal("Message", nullptr, 0)) {
    ImGui::TextUnformatted(state.messageTitle.c_str());
    ImGui::Separator();
    ImGui::Spacing();
    for (const std::string &line : state.messageLines) {
      ImGui::TextWrapped("%s", line.c_str());
      ImGui::Spacing();
    }
    if (ImGui::Button("OK", ImVec2(110, 0))) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  // Play Scenario window (SIM-098): the play loop — a separate session,
  // manual pacing (one press = one canonical turn), verdicts at the turn
  // limit. Opened one-shot via openPlayRequest; closed via the Close button
  // — the vendored imgui's modals cannot be closed by the user (the close
  // button draws only with a non-null p_open, as in the Confirm/Message
  // dialogs here; Escape skips modals; outside input is blocked), exactly
  // as those dialogs require their button. The else-branch below is a
  // fail-closed guard for any future or programmatic close path. Closing
  // drops the play session entirely. The modal blocks the editor: no
  // blueprint edit can happen mid-play.
  if (state.openPlayRequest) {
    // The request is raised only after the play session is built (the
    // toolbar's contract); the null check is the fail-safe, never trusted
    // alone — a malformed request drops silently rather than crashing.
    if (state.play.session != nullptr) {
      ImGui::OpenPopup(playPopupTitle(state).c_str());
    }
    state.openPlayRequest = false;
  }
  if (state.play.session != nullptr) {
    const std::string title = playPopupTitle(state);
    // Resizable (the ticket): a fixed initial size — wide enough for the
    // two columns (the watch column's map pane, SIM-100's card column) and
    // the counter and button rows at the limit ("turn N / N · limit
    // reached"), tall enough for the map pane (SIM-099) plus a verdicts
    // preview — the user's resize honoured from then on (FirstUseEver,
    // never re-pinned over it).
    ImGui::SetNextWindowSize(ImVec2(840.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, 0)) {
      // The header row: the turn counter (the session's own count against
      // the held document's limit). The session is dereferenced fresh at
      // every use here and in the columns below — everything that reads it
      // renders BEFORE the run controls: Close (last) drops the session,
      // and nothing past the button row may touch it (SIM-098's discipline;
      // the map pane and the card column each carry their own fail-closed
      // guard on top — SIM-099/100).
      const scenario::ScenarioDocument *doc =
          state.play.session->scenario();
      const int limit = doc != nullptr ? doc->turnLimit : 0;
      const int turn = state.play.session->turnCount();
      const bool atLimit = turn >= limit;

      ImGui::Text("turn %d / %d%s", turn, limit,
                  atLimit ? "   ·   limit reached" : "");

      // --- The two columns (SIM-100) ------------------------------------------
      // The watch column (the map pane, SIM-099, plus the verdicts) and the
      // card column (SIM-100), side by side; the run controls span the
      // width below (watch the world and read the cards above, act below).
      const ImVec2 avail = ImGui::GetContentRegionAvail();
      const float spacing = ImGui::GetStyle().ItemSpacing.x;
      const float cardsW = std::clamp(avail.x * 0.38f, 180.0f, 360.0f);
      const float leftW = avail.x - cardsW - spacing;
      // The controls row's reservation: one button row plus the spacing
      // above it. The action log's reservation: a fixed strip below the
      // columns (what each agent did, turn by turn). A window shrunk past
      // either dimension collapses the columns (the degenerate case:
      // counter + log + controls only) rather than overlapping or clipping
      // them — a zero-size child falls back to filling the window, and a
      // negative width would overflow it.
      const float controlsH =
          ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
      constexpr float kLogH = 140.0f;
      const float logH = std::min(kLogH, std::max(0.0f, avail.y - controlsH));
      const float colsH = avail.y - controlsH - logH;
      if (colsH > 0.0f && leftW > 0.0f) {
        ImGui::BeginChild("##playWatch", ImVec2(leftW, colsH));
        // The map pane (SIM-099): the world through the shared helper — the
        // play pane's own camera, selection and gestures.
        drawPlayMapPane(state);

        if (!atLimit && !state.play.hasVerdicts) {
          ImGui::TextDisabled(
              "one press = one canonical turn; the verdicts arrive at the "
              "turn limit");
        }

        // --- Verdicts (at the turn limit) -------------------------------------
        // The evaluator's verdicts, rendered from the cache — the contract
        // strings verbatim (the detail is pinned by tests), the Scenario
        // panel's rendering pattern. A cache-only read: safe on either side
        // of the controls, and the column keeps the whole watch surface in
        // one scroll region.
        if (state.play.hasVerdicts) {
          ImGui::Separator();
          if (state.play.verdicts.empty()) {
            ImGui::TextDisabled(
                "(no assertions)"); // Defense-in-depth: the loader refuses
                                    // empty assertion lists.
          } else {
            ImGui::TextDisabled("verdicts   ·   evaluated at turn %d",
                                state.play.verdictsAtTurn);
            for (const scenario::AssertionResult &verdict :
                 state.play.verdicts) {
              const ImVec4 color = verdict.passed
                                       ? ImVec4(0.5f, 0.9f, 0.5f, 1.0f)
                                       : ImVec4(1.0f, 0.4f, 0.35f, 1.0f);
              ImGui::PushStyleColor(ImGuiCol_Text, color);
              ImGui::TextWrapped("%s / %s   ·   expect %s   ·   %s   ·   %s",
                                 verdict.instance.c_str(),
                                 verdict.objective.c_str(),
                                 scenarioOutcomeName(verdict.expect),
                                 verdict.passed ? "PASS" : "FAIL",
                                 verdict.detail.c_str());
              ImGui::PopStyleColor();
            }
          }
        }
        ImGui::EndChild();
        // The card column (SIM-100): one read-only card per placement.
        // drawPlayCards places itself on this line (SameLine, after its
        // own guard — so the guard can never leave a dangling SameLine).
        drawPlayCards(state, ImVec2(cardsW, colsH));
      }

      // --- The action log: what each agent did, turn by turn -----------------
      // Appended per stepped turn from the session's own turn log (the
      // action-execution, movement, room-entry and objective-lifecycle
      // families — the M3 state deltas stay out, they are not actions),
      // formatted through the shared turn-event formatter. The strip
      // follows the run: each append scrolls to the newest line (the
      // one-shot pattern, as the card column's) — the appends are
      // user-initiated (the Next turn press), so following is the expected
      // behaviour; the view can be scrolled back between steps.
      if (logH > 0.0f) {
        ImGui::BeginChild("##playLog", ImVec2(0.0f, logH),
                          ImGuiChildFlags_Borders);
        if (state.play.log.empty()) {
          ImGui::TextDisabled("(no events yet)");
        } else {
          for (const AppState::PlayState::LogLine &line : state.play.log) {
            ImGui::BulletText("turn %d   %s", line.turn, line.text.c_str());
          }
          if (state.play.logScrollPending) {
            state.play.logScrollPending = false;
            ImGui::SetScrollHereY(1.0f);
          }
        }
        ImGui::EndChild();
      }

      // The run controls: below the columns (watch the world and read the
      // cards above, act below).
      if (atLimit) {
        ImGui::BeginDisabled();
      }
      if (ImGui::Button("Next turn", ImVec2(110, 0))) {
        // One canonical turn, verbatim: the same stepTurn the Turn panel's
        // Step turn makes (SIM-016).
        state.play.session->stepTurn();
        if (state.play.session->turnCount() >= limit) {
          // The limit is reached: the verdicts are evaluated once, through
          // the session's own evaluator (the lifted evaluator's rule — the
          // shell renders, never re-derives), and cached for the run.
          state.play.verdicts = state.play.session->evaluateScenario();
          state.play.hasVerdicts = true;
          state.play.verdictsAtTurn = state.play.session->turnCount();
        }
        // The stepped turn's events land in the action log (the session's
        // per-turn log, formatted once here and tagged with the turn
        // number — the log strip renders it below the columns).
        appendPlayLog(state);
      }
      if (atLimit) {
        ImGui::EndDisabled();
      }
      ImGui::SameLine();
      if (ImGui::Button("Restart", ImVec2(110, 0))) {
        restartPlayScenario(state);
      }
      ImGui::SameLine();
      if (ImGui::Button("Close", ImVec2(110, 0))) {
        closePlayScenario(state);
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    } else {
      // Fail-closed guard — unreachable today: this vendored modal cannot
      // be closed by the user (no X without a p_open, Escape skips modals,
      // outside input is blocked), and the Close button drops the session
      // before closing the popup. If any future or programmatic close path
      // ever lands here, the ephemeral session drops exactly once.
      closePlayScenario(state);
    }
  }
}

/// \brief Display name for an \c ObservationKind — the log's "reason" field.
/// Shell-local: it is presentation, not logic, and the enum is closed and
/// append-only, so the fall-through future-proofs kinds added later (they
/// read "unknown" until given a name here). SIM-040's hearing kind is named
/// (SIM-106): threat hearing observations read as hearing, not "unknown".
const char *observationKindName(ObservationKind kind) {
  switch (kind) {
  case ObservationKind::kSameRoom:
    return "same room";
  case ObservationKind::kHearing:
    return "hearing"; // SIM-040 D2: same-room hearing, no sightline needed.
  case ObservationKind::kCount:
    break; // Sentinel: never carried by a real observation.
  }
  return "unknown";
}

// --- M3 state name tables (SIM-077) -------------------------------------------
// The turn log's delta readouts (PsychologyChanged / PhysicalConditionChanged
// / RelationshipChanged) name their axis from these tables — the
// relationshipDimensionName pattern: closed switches, explicit sentinel
// cases, fail-closed to "unknown" for future dimensions (the core keeps no
// name tables; presentation lives here).

/// \brief Human-readable psychology dimension name — the single
/// dimension→label mapping for the editor.
const char *psychologyDimensionName(PsychologyDimension dimension) {
  switch (dimension) {
  case PsychologyDimension::kFear:
    return "fear";
  case PsychologyDimension::kCount:
    break; // Sentinel: never a real dimension.
  }
  return "unknown"; // Fail-closed.
}

/// \brief Human-readable physical-condition dimension name — the single
/// dimension→label mapping for the editor.
const char *physicalDimensionName(PhysicalDimension dimension) {
  switch (dimension) {
  case PhysicalDimension::kHealth:
    return "health";
  case PhysicalDimension::kFatigue:
    return "fatigue";
  case PhysicalDimension::kCount:
    break; // Sentinel: never a real dimension.
  }
  return "unknown"; // Fail-closed.
}

// ---------------------------------------------------------------------------
// Perception panel: the simulation view's readout — the placed agents
// (select / delete), the latest turn's log, and the selected
// agent's knowledge. Agents and turns are session state and are
// never serialised; see sim_session.hpp. The sight-lines themselves are
// drawn in the viewport.
// ---------------------------------------------------------------------------

/// \brief A \c MovementInterruptReason as a short turn-log label.
const char *movementInterruptReasonName(MovementInterruptReason reason) {
  switch (reason) {
    case MovementInterruptReason::kNoRoute:
      return "no route";
    case MovementInterruptReason::kPathInvalid:
      return "path invalid";
    case MovementInterruptReason::kCancelled:
      return "cancelled";
    case MovementInterruptReason::kSuperseded:
      return "superseded";
  }
  return "unknown"; // Fail-closed.
}

// --- Decision-view name tables (SIM-018–025) --------------------------------
// The core keeps no name tables for the M2 enums — the editor owns its
// presentation, one closed switch per enum, fail-closed to "unknown" for
// future values (the same pattern as the panel's other name tables).

const char *objectiveTypeName(ObjectiveType type) {
  switch (type) {
    case ObjectiveType::kMoveToLocation:
      return "move to location";
    case ObjectiveType::kFollow:
      return "follow";
    case ObjectiveType::kStay:
      return "stay";
    case ObjectiveType::kInvestigate:
      return "investigate";
    case ObjectiveType::kAvoidArea:
      return "avoid area";
    // The M4 types (SIM-044/045): threats generate these autonomously,
    // so the Decision panel's candidate rows, the why-log's collection
    // rows and the play cards' holdings read them verbatim (SIM-106).
    case ObjectiveType::kAttack:
      return "attack";
    case ObjectiveType::kRetreat:
      return "retreat";
    case ObjectiveType::kHide:
      return "hide";
    case ObjectiveType::kSearchArea:
      return "search area";
    case ObjectiveType::kCount:
      break; // Sentinel: never a real type; fail closed to "unknown".
  }
  return "unknown"; // Fail-closed.
}

const char *objectiveStatusName(ObjectiveStatus status) {
  switch (status) {
    case ObjectiveStatus::kActive:
      return "active";
    case ObjectiveStatus::kSuspended:
      return "suspended";
    case ObjectiveStatus::kCompleted:
      return "completed";
    case ObjectiveStatus::kAbandoned:
      return "abandoned";
  }
  return "unknown"; // Fail-closed.
}

const char *objectiveSourceName(ObjectiveSource source) {
  switch (source) {
    case ObjectiveSource::kPlayer:
      return "player";
    case ObjectiveSource::kInternal:
      return "internal";
  }
  return "unknown"; // Fail-closed.
}

const char *objectiveAbandonReasonName(ObjectiveAbandonReason reason) {
  switch (reason) {
    case ObjectiveAbandonReason::kExplicit:
      return "cancelled";
    case ObjectiveAbandonReason::kTargetInvalid:
      return "target invalid";
    case ObjectiveAbandonReason::kSuperseded:
      return "superseded";
    case ObjectiveAbandonReason::kPlanFailed:
      return "plan failed";
  }
  return "unknown"; // Fail-closed.
}

const char *insertResultName(ObjectiveInsertResult result) {
  switch (result) {
    case ObjectiveInsertResult::kInserted:
      return "inserted";
    case ObjectiveInsertResult::kInvalidOwner:
      return "invalid owner";
    case ObjectiveInsertResult::kSlotsFull:
      return "slots full";
    case ObjectiveInsertResult::kInvalidPriority:
      return "invalid priority";
    case ObjectiveInsertResult::kIdExhausted:
      return "id exhausted";
    case ObjectiveInsertResult::kTargetKindMismatch:
      return "target does not fit the type";
    case ObjectiveInsertResult::kTargetInvalid:
      return "invalid target";
  }
  return "unknown"; // Fail-closed.
}

const char *planStatusName(PlanStatus status) {
  switch (status) {
    case PlanStatus::kSuccess:
      return "plan found";
    case PlanStatus::kNoPlan:
      return "no plan";
    case PlanStatus::kInvalidContext:
      return "invalid context";
  }
  return "unknown"; // Fail-closed.
}

const char *noPlanReasonName(NoPlanReason reason) {
  switch (reason) {
    case NoPlanReason::kGoalUnsupported:
      return "goal unsupported";
    case NoPlanReason::kGoalUnsatisfiable:
      return "goal unsatisfiable";
    case NoPlanReason::kNoRoute:
      return "no route";
    case NoPlanReason::kDepthLimit:
      return "depth limit";
  }
  return "unknown"; // Fail-closed.
}

const char *invalidContextReasonName(InvalidContextReason reason) {
  switch (reason) {
    case InvalidContextReason::kUnknownAgent:
      return "unknown agent";
    case InvalidContextReason::kUnknownRoom:
      return "unknown room";
    case InvalidContextReason::kTargetMismatch:
      return "target does not fit the type";
    case InvalidContextReason::kPointOutsideRooms:
      return "point lies in no room";
  }
  return "unknown"; // Fail-closed.
}

const char *selectionReasonName(SelectionReason reason) {
  switch (reason) {
    case SelectionReason::kNoCandidates:
      return "no candidates";
    case SelectionReason::kRetainPrimary:
      return "retain primary";
    case SelectionReason::kCommitNew:
      return "commit new";
    case SelectionReason::kReplacePrimary:
      return "replace primary";
    case SelectionReason::kPromoteHeld:
      return "promote held";
  }
  return "unknown"; // Fail-closed.
}

const char *commitResultName(SelectionCommitResult result) {
  switch (result) {
    case SelectionCommitResult::kCommitted:
      return "committed";
    case SelectionCommitResult::kRetained:
      return "retained";
    case SelectionCommitResult::kNoCandidates:
      return "no candidates";
    case SelectionCommitResult::kFailed:
      return "failed";
  }
  return "unknown"; // Fail-closed.
}

const char *generationRuleName(GenerationRuleId rule) {
  switch (rule) {
    case GenerationRuleId::kRemainWithGroup:
      return "remain with group";
    // The threat rules (SIM-042/044/045): named so a threat's pooled
    // candidates read as rules, not "unknown" (SIM-106 — the Decision
    // panel's and why-log's generation rows show these verbatim).
    case GenerationRuleId::kPursueTarget:
      return "pursue target";
    case GenerationRuleId::kInvestigateDisturbance:
      return "investigate disturbance";
    case GenerationRuleId::kSearchLastKnown:
      return "search last known";
    case GenerationRuleId::kGuardLocation:
      return "guard location";
    case GenerationRuleId::kAttackTarget:
      return "attack target";
    case GenerationRuleId::kRetreatTarget:
      return "retreat from target";
    case GenerationRuleId::kSearchHidden:
      return "search hidden";
    case GenerationRuleId::kHideSelf:
      return "hide self";
    case GenerationRuleId::kCount:
      break; // Sentinel: never a real rule.
  }
  return "unknown"; // Fail-closed.
}

const char *actionKindName(ActionKind kind) {
  switch (kind) {
    case ActionKind::kMove:
      return "move";
    case ActionKind::kOpenDoor:
      return "open door";
    case ActionKind::kCloseDoor:
      return "close door";
    case ActionKind::kWait:
      return "wait";
    case ActionKind::kFollow:
      return "follow";
    case ActionKind::kStop:
      return "stop";
    // The M4 kinds (SIM-044/045): named so the attack/hide/search beats
    // read in the turn log and the play window's action log (SIM-106).
    case ActionKind::kAttack:
      return "attack";
    case ActionKind::kHide:
      return "hide";
    case ActionKind::kSearch:
      return "search";
    case ActionKind::kCount:
      break; // Sentinel: never a real kind.
  }
  return "unknown"; // Fail-closed.
}

// --- Why-log name tables (SIM-086) ---------------------------------------------
// The diagnostics store's kind and reason vocabularies (decision_diagnostics
// .hpp and the layers its records mirror): closed switches, one per enum,
// fail-closed to "unknown" for future values — the same pattern as the
// panel's other name tables (the core keeps no name tables; presentation
// lives here).

const char *diagnosticKindName(DiagnosticKind kind) {
  switch (kind) {
    case DiagnosticKind::kSelection:
      return "selection";
    case DiagnosticKind::kHold:
      return "hold";
    case DiagnosticKind::kPlanReconciliation:
      return "reconciliation";
    case DiagnosticKind::kPlanFailure:
      return "plan failure";
    case DiagnosticKind::kActionInterrupted:
      return "interrupted";
    case DiagnosticKind::kActionFailed:
      return "action failed";
    case DiagnosticKind::kShare:
      return "share";
  }
  return "unknown"; // Fail-closed.
}

/// \brief The information channel's content kind name (SIM-047) —
/// communication.hpp's closed vocabulary, the same fail-closed posture.
const char *contentKindName(ContentKind kind) {
  switch (kind) {
    case ContentKind::kSighting:
      return "sighting";
    case ContentKind::kDanger:
      return "danger";
    case ContentKind::kCondition:
      return "condition";
    case ContentKind::kCount:
      break; // Sentinel: never a real kind.
  }
  return "unknown"; // Fail-closed.
}

/// \brief The share gate's withhold reason name (SIM-047) — the same
/// fail-closed posture.
const char *shareWithholdReasonName(ShareWithholdReason reason) {
  switch (reason) {
    case ShareWithholdReason::kNone:
      return "admitted";
    case ShareWithholdReason::kHostile:
      return "hostile";
    case ShareWithholdReason::kPanicked:
      return "panicked";
    case ShareWithholdReason::kUnreadable:
      return "unreadable";
  }
  return "unknown"; // Fail-closed.
}

const char *reconciliationOutcomeName(ReconciliationOutcome outcome) {
  switch (outcome) {
    case ReconciliationOutcome::kNoHoldings:
      return "no holdings";
    case ReconciliationOutcome::kSuspendedPrimary:
      return "suspended primary";
    case ReconciliationOutcome::kInitialPlan:
      return "initial plan";
    case ReconciliationOutcome::kInFlightSkip:
      return "in flight";
    case ReconciliationOutcome::kEngagedValid:
      return "engaged valid";
    case ReconciliationOutcome::kStaleReplan:
      return "stale replan";
    case ReconciliationOutcome::kObjectiveInvalid:
      return "objective invalid";
    case ReconciliationOutcome::kInterruptedReplan:
      return "interrupted replan";
    case ReconciliationOutcome::kFailedRetry:
      return "failed retry";
    case ReconciliationOutcome::kCompleted:
      return "completed";
  }
  return "unknown"; // Fail-closed.
}

const char *collectionFilterReasonName(CollectionFilterReason reason) {
  switch (reason) {
    case CollectionFilterReason::kSuspended:
      return "suspended";
    case CollectionFilterReason::kTargetInvalid:
      return "target invalid";
    case CollectionFilterReason::kPremiseFails:
      return "premise fails";
  }
  return "unknown"; // Fail-closed.
}

const char *planFailureReasonName(PlanFailureReason reason) {
  switch (reason) {
    case PlanFailureReason::kPlannerNoPlan:
      return "planner no plan";
    case PlanFailureReason::kPlannerInvalidContext:
      return "planner invalid context";
    case PlanFailureReason::kExecutionFailed:
      return "execution failed";
  }
  return "unknown"; // Fail-closed.
}

/// \brief The search outcome's name (SIM-045/106) — the M4 search line's
/// sub-reason table (the planFailureReasonName pattern).
const char *searchOutcomeReasonName(SearchOutcomeReason reason) {
  switch (reason) {
    case SearchOutcomeReason::kFound:
      return "found";
    case SearchOutcomeReason::kNoConcealed:
      return "no concealed contender";
    case SearchOutcomeReason::kMissed:
      return "missed";
  }
  return "unknown"; // Fail-closed.
}

const char *actionInterruptReasonName(ActionInterruptReason reason) {
  switch (reason) {
    case ActionInterruptReason::kExplicit:
      return "explicit";
    case ActionInterruptReason::kPlanInterrupted:
      return "plan interrupted";
    case ActionInterruptReason::kPlanReplaced:
      return "plan replaced";
    case ActionInterruptReason::kCancelled:
      return "cancelled";
    case ActionInterruptReason::kObjectiveEnded:
      return "objective ended";
  }
  return "unknown"; // Fail-closed.
}

const char *actionFailureReasonName(ActionFailureReason reason) {
  switch (reason) {
    case ActionFailureReason::kPreconditionFailed:
      return "precondition failed";
    case ActionFailureReason::kNoRoute:
      return "no route";
    case ActionFailureReason::kDoorTransitionRejected:
      return "door transition rejected";
    case ActionFailureReason::kMovementInterrupted:
      return "movement interrupted";
    case ActionFailureReason::kTargetUnavailable:
      return "target unavailable"; // SIM-044 D8: the world moved under the swing.
  }
  return "unknown"; // Fail-closed.
}

const char *objectiveValidityName(ObjectiveValidity validity) {
  switch (validity) {
    case ObjectiveValidity::kValid:
      return "valid";
    case ObjectiveValidity::kEntityDestroyed:
      return "entity destroyed";
    case ObjectiveValidity::kRoomMissing:
      return "room missing";
    case ObjectiveValidity::kMalformedGeometry:
      return "malformed geometry";
  }
  return "unknown"; // Fail-closed.
}

// SIM-087: the planner-detail vocabularies the reconciliation record's
// validity verdict and replan result carry (plan_manager.hpp). Same closed
// switches, fail-closed to "unknown" - the enums ship no kCount sentinel, so
// the switch over every enumerator *is* the exhaustiveness discipline.
const char *planReplanResultName(PlanReplanResult result) {
  switch (result) {
    case PlanReplanResult::kReplanned:
      return "replanned";
    case PlanReplanResult::kUnknownObjective:
      return "unknown objective";
    case PlanReplanResult::kObjectiveNotActive:
      return "objective not active";
    case PlanReplanResult::kWrongState:
      return "wrong state";
    case PlanReplanResult::kObjectiveInvalid:
      return "objective invalid";
    case PlanReplanResult::kPlannerNoPlan:
      return "planner no plan";
    case PlanReplanResult::kPlannerInvalidContext:
      return "planner invalid context";
  }
  return "unknown"; // Fail-closed.
}

const char *planValidityName(PlanValidity validity) {
  switch (validity) {
    case PlanValidity::kValid:
      return "valid";
    case PlanValidity::kStaleAssumption:
      return "stale assumption";
    case PlanValidity::kObjectiveInvalid:
      return "objective invalid";
  }
  return "unknown"; // Fail-closed.
}

/// \brief An \c ObjectiveId as a short display token (\c #<raw>).
std::string objectiveIdText(ObjectiveId id) {
  return "#" + std::to_string(static_cast<unsigned long long>(id.raw()));
}

/// \brief An \c ActionId as a short display token (\c #<raw>) - the same
/// shape as \c objectiveIdText, for the outcome records' action field.
std::string actionIdText(ActionId id) {
  return "#" + std::to_string(static_cast<unsigned long long>(id.raw()));
}

/// \brief An \c EntityId as a short display token (\c #<raw>) - the same
/// shape, for the share records' subject/receiver fields (SIM-047).
std::string entityIdText(EntityId id) {
  return "#" + std::to_string(static_cast<unsigned long long>(id.raw()));
}

/// \brief The action kind's name for an action event — the registry
/// resolves the id to its definition. The event payload carries no
/// parameters, so the kind is the honest maximum of the action's identity
/// (the why-log carries the full records). Fail-closed to "<action>" for
/// an unresolvable id or a missing registry.
std::string actionEventText(const ActionRegistry *actions, ActionId id) {
  if (actions == nullptr) {
    return "<action>";
  }
  const ActionDefinition *def = actions->get(id);
  return def != nullptr ? actionKindName(def->kind) : std::string("<action>");
}

/// \brief One turn-log entry as one readable line — the shared formatter
/// (the Turn panel's log and the play window's action log render through
/// it, so an event reads one way in every surface).
///
/// Fail-closed format chain over the collected types: every type the
/// collector subscribes carries a line, and an unknown future type reads
/// "<event>" rather than vanishing silently. The M3 state family
/// (Psychology/Condition/Relationship deltas) is the one family
/// \c agentActionsOnly drops: those are state changes, not actions an
/// agent took — the play window's log is an action log, the Turn panel's
/// log keeps them.
std::string formatTurnEvent(const TurnEventCollector::Entry &entry,
                            const std::map<EntityId, std::string> &labelById,
                            const std::map<RoomId, std::string> &nameByRoom,
                            const ActionRegistry *actions,
                            bool agentActionsOnly) {
  auto labelOf = [&labelById](EntityId id) -> const char * {
    const auto it = labelById.find(id);
    return it != labelById.end() ? it->second.c_str() : "<agent>";
  };
  auto roomNameOf = [&nameByRoom](RoomId room) -> const char * {
    const auto it = nameByRoom.find(room);
    return it != nameByRoom.end() ? it->second.c_str() : "<room>";
  };

  // The action-execution family: the executor's own lifecycle — what each
  // agent started, completed, lost and failed. The payload carries no
  // parameters, so the line names the action's kind (the movement and
  // room-entry lines below carry the room context around each move).
  if (const ActionStarted *e = std::get_if<ActionStarted>(&entry.event)) {
    return std::string(labelOf(e->actor)) + ": " +
           actionEventText(actions, e->action) + " started";
  }
  if (const ActionCompleted *e = std::get_if<ActionCompleted>(&entry.event)) {
    return std::string(labelOf(e->actor)) + ": " +
           actionEventText(actions, e->action) + " completed";
  }
  if (const ActionInterrupted *e =
          std::get_if<ActionInterrupted>(&entry.event)) {
    return std::string(labelOf(e->actor)) + ": " +
           actionEventText(actions, e->action) + " interrupted (" +
           actionInterruptReasonName(e->reason) + ")";
  }
  if (const ActionFailed *e = std::get_if<ActionFailed>(&entry.event)) {
    return std::string(labelOf(e->actor)) + ": " +
           actionEventText(actions, e->action) + " failed (" +
           actionFailureReasonName(e->reason) + ")";
  }

  // The M3 state family (SIM-077): cause-agnostic delta readouts — not
  // actions, so the action-scoped caller drops them (the Turn panel's log
  // keeps them; the payloads are cause-agnostic by design — the producer
  // knows, and the diagnostics read the stream).
  if (agentActionsOnly &&
      (std::holds_alternative<PsychologyChanged>(entry.event) ||
       std::holds_alternative<PhysicalConditionChanged>(entry.event) ||
       std::holds_alternative<RelationshipChanged>(entry.event))) {
    return "";
  }

  // Fail-closed format chain over the collected types.
  std::string text;
  if (const MovementCompleted *e =
          std::get_if<MovementCompleted>(&entry.event)) {
    text = std::string(labelOf(e->character)) + " arrived in " +
           roomNameOf(e->destination);
  } else if (const MovementInterrupted *e =
                 std::get_if<MovementInterrupted>(&entry.event)) {
    text = std::string(labelOf(e->character)) + " interrupted (" +
           movementInterruptReasonName(e->reason) + ")";
  } else if (const CharacterEnteredRoom *e =
                 std::get_if<CharacterEnteredRoom>(&entry.event)) {
    text = std::string(labelOf(e->character)) + " entered " +
           roomNameOf(e->room);
  } else if (const ObjectiveStarted *e =
                 std::get_if<ObjectiveStarted>(&entry.event)) {
    text = std::string(labelOf(e->owner)) + " started objective " +
           objectiveIdText(e->objective);
  } else if (const ObjectiveSuspended *e =
                 std::get_if<ObjectiveSuspended>(&entry.event)) {
    text = std::string(labelOf(e->owner)) + " suspended objective " +
           objectiveIdText(e->objective);
  } else if (const ObjectiveResumed *e =
                 std::get_if<ObjectiveResumed>(&entry.event)) {
    text = std::string(labelOf(e->owner)) + " resumed objective " +
           objectiveIdText(e->objective);
  } else if (const ObjectiveCompleted *e =
                 std::get_if<ObjectiveCompleted>(&entry.event)) {
    text = std::string(labelOf(e->owner)) + " completed objective " +
           objectiveIdText(e->objective);
  } else if (const ObjectiveAbandoned *e =
                 std::get_if<ObjectiveAbandoned>(&entry.event)) {
    text = std::string(labelOf(e->owner)) + " abandoned objective " +
           objectiveIdText(e->objective) + " (" +
           objectiveAbandonReasonName(e->reason) + ")";
  } else if (const ObjectiveSelected *e =
                 std::get_if<ObjectiveSelected>(&entry.event)) {
    // ObjectiveSelected carries no owner (SIM-023's payload is the
    // objective + the reason): no label can be routed, so the line
    // names the objective and the reason only.
    text = "selected objective " + objectiveIdText(e->objective) + " - " +
           selectionReasonName(e->reason);
  } else if (const PlanFailed *e = std::get_if<PlanFailed>(&entry.event)) {
    // The plan-failure signal (SIM-090): whose plan failed, why (the
    // payload's structured sub-reason — no string parsing) and for
    // which objective. A transient objective's abandonment follows as
    // its own line (the differential: cause before effect).
    text = std::string(labelOf(e->agent)) + " plan failed (" +
           planFailureReasonName(e->reason) + ") for objective " +
           objectiveIdText(e->objective);
  } else if (const PsychologyChanged *e =
                 std::get_if<PsychologyChanged>(&entry.event)) {
    // Dimension names from the shell's table; ASCII arrow (the default
    // font carries no glyph beyond ASCII).
    text = std::string(labelOf(e->agent)) + ": " +
           psychologyDimensionName(e->dimension) + " " +
           std::to_string(e->before) + " -> " + std::to_string(e->after);
  } else if (const PhysicalConditionChanged *e =
                 std::get_if<PhysicalConditionChanged>(&entry.event)) {
    text = std::string(labelOf(e->agent)) + ": " +
           physicalDimensionName(e->dimension) + " " +
           std::to_string(e->before) + " -> " + std::to_string(e->after);
  } else if (const RelationshipChanged *e =
                 std::get_if<RelationshipChanged>(&entry.event)) {
    // The holder is the agent feeling, the target the one felt
    // toward — directed by construction, like the pair specs.
    text = std::string(labelOf(e->holder)) + " -> " + labelOf(e->target) +
           ": " + relationshipDimensionName(e->dimension) + " " +
           std::to_string(e->before) + " -> " + std::to_string(e->after);
  } else if (const ThreatDetected *e =
                 std::get_if<ThreatDetected>(&entry.event)) {
    // The M4 detection line (SIM-106): the threat spotted the observer —
    // both sides named (the payload's kinds differ; the label map is the
    // agent domain, so either token resolves through it).
    text = std::string(labelOf(e->threat)) + " detected " +
           labelOf(e->observer);
  } else if (const AttackResolved *e =
                 std::get_if<AttackResolved>(&entry.event)) {
    // The M4 attack line: hit and miss both read (the resolution is the
    // event; the damage rides only on a hit — a miss deals none).
    text = std::string(labelOf(e->attacker)) +
           (e->hit ? " attacked " : " missed ") + labelOf(e->target) +
           (e->hit ? " (" + std::to_string(e->damage) + " damage)" : "");
  } else if (const SearchResolved *e =
                 std::get_if<SearchResolved>(&entry.event)) {
    // The M4 search line: every outcome publishes (the search resolved;
    // the outcome says how). A kNoConcealed payload carries the invalid
    // target marker — the line names the searcher and the outcome only.
    text = std::string(labelOf(e->searcher)) + " searched (" +
           searchOutcomeReasonName(e->outcome) + ")" +
           (e->outcome == SearchOutcomeReason::kNoConcealed
                ? ""
                : std::string(" - ") + labelOf(e->target));
  } else {
    text = "<event>";
  }
  return text;
}

/// \brief The objective target, as text — the single target→string mapping
/// for the editor (the Decision panel's holdings rows, probe readouts and
/// plan assumptions; the play cards' holdings rows, SIM-100). The maps name
/// the targets: compiled room names and placed-agent labels, both built by
/// the caller per frame (the panels own their label maps). Fail-closed to
/// "<target>" for a variant shape the type table doesn't cover.
std::string objectiveTargetText(
    const std::map<RoomId, std::string> &nameByRoom,
    const std::map<EntityId, std::string> &labelById,
    const ObjectiveTarget &target) {
  if (const RoomTarget *t = std::get_if<RoomTarget>(&target)) {
    const auto it = nameByRoom.find(t->room);
    return it != nameByRoom.end() ? it->second : std::string("<room>");
  }
  if (const EntityTarget *t = std::get_if<EntityTarget>(&target)) {
    const auto it = labelById.find(t->entity);
    return std::string("follows ") +
           (it != labelById.end() ? it->second : std::string("<agent>"));
  }
  if (std::get_if<StayTarget>(&target) != nullptr) {
    return "stay put";
  }
  if (std::get_if<HideTarget>(&target) != nullptr) {
    return "conceal"; // SIM-108: hide's empty payload, like stay's.
  }
  if (const PointTarget *t = std::get_if<PointTarget>(&target)) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "(%.1f, %.1f)",
                  static_cast<double>(t->point.x),
                  static_cast<double>(t->point.y));
    return buf;
  }
  if (const AreaTarget *t = std::get_if<AreaTarget>(&target)) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "(%.1f, %.1f) r=%.1f",
                  static_cast<double>(t->center.x),
                  static_cast<double>(t->center.y),
                  static_cast<double>(t->radius));
    return buf;
  }
  return "<target>"; // Fail-closed.
}

/// \brief Display name for a scenario assertion's expected \c Outcome —
/// the Scenario panel's "expect" column (SIM-090). The same vocabulary the
/// CLI runner prints (scenario_runner's outcomeName), kept shell-local for
/// the same reason: presentation, not logic.
const char *scenarioOutcomeName(scenario::Outcome outcome) {
  switch (outcome) {
  case scenario::Outcome::kCompleted:
    return "completed";
  case scenario::Outcome::kRejected:
    return "rejected";
  case scenario::Outcome::kPlanFailed:
    return "planFailed";
  case scenario::Outcome::kNoPlan:
    return "noPlan";
  }
  return "?"; // Fail-closed.
}

/// \brief Display name for a scenario objective's \c ObjectiveKind — the
/// Scenario panel's cast readout (SIM-090). The format's executable subset
/// (the loader's D2 vocabulary); ASCII, like every rendered string here.
const char *scenarioObjectiveKindName(scenario::ObjectiveKind kind) {
  switch (kind) {
  case scenario::ObjectiveKind::kMoveToLocation:
    return "moveToLocation";
  case scenario::ObjectiveKind::kFollow:
    return "follow";
  case scenario::ObjectiveKind::kStay:
    return "stay";
  case scenario::ObjectiveKind::kInvestigate:
    return "investigate";
  case scenario::ObjectiveKind::kHide:
    return "hide";
  }
  return "?"; // Fail-closed.
}

// ---------------------------------------------------------------------------
// Characters panel (SIM-074): authored character definitions.
//
// The panel authors the session's definition list (sim_session.hpp's
// authored character definitions) and drives the two places that read it:
// the list's selection is what the Place-agent tool places from, and the
// editor widgets write through to the session (validate-once lives in the
// library — the sliders are bounded to the valid ranges, so a rejection is
// the empty-name case in practice). Definitions are session state: they
// apply at the next Apply & compile, like every other authoring change.
// ---------------------------------------------------------------------------

/// \brief Forward declaration (SIM-106): the threat definitions section
/// lives after the character editor in this file; both selection paths of
/// the Characters panel reach it.
void drawThreatDefinitionsSection(AppState &state);

void drawCharactersPanel(AppState &state) {
  // The attribute/trait display labels are file-scope now (the Characters
  // panel and the State panel share them — see kAttributeLabel above).

  const auto &defs = state.session.characterDefinitions();

  ImGui::TextDisabled(
      "Authored character definitions - session state (never serialised).\n"
      "Place agent (kind pick: Agent) places the selected definition; none\n"
      "selected places the shared Observer. Definitions and edits apply at\n"
      "the next Apply & compile - placed agents respawn from the edited\n"
      "definition. Threat definitions live below (SIM-106).");

  // --- Selection resolution + draft sync ----------------------------------
  // Tombstoned and stale indices resolve to "none" (the Observer fallback),
  // so a deleted definition can never stay selected or be placed from.
  int sel = state.selectedDefinition;
  if (sel < 0 || static_cast<std::size_t>(sel) >= defs.size() ||
      defs[static_cast<std::size_t>(sel)].deleted) {
    sel = -1;
    state.selectedDefinition = -1;
  }
  if (sel != state.definitionDraftOwner) {
    // Selection changed: resync the draft from the session's copy (the
    // session is the validated source of truth; the draft only absorbs
    // typed values between frames).
    state.definitionDraftOwner = sel;
    if (sel >= 0) {
      const CharacterDefinitionSpec &spec =
          defs[static_cast<std::size_t>(sel)];
      state.definitionDraftName = spec.name;
      for (std::size_t i = 0; i < kAttributeCount; ++i) {
        state.definitionDraftAttributes[i] =
            static_cast<int>(spec.attributes.get(kAllAttributes[i]));
      }
      for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
        state.definitionDraftTraits[i] =
            static_cast<int>(spec.personality.get(kAllPersonalityTraits[i]));
      }
    } else {
      state.definitionDraftName.clear();
    }
  }

  // --- Add ------------------------------------------------------------------
  if (ImGui::Button("Add definition")) {
    // "character-N" over the live definitions (tombstones excluded — names
    // are diagnostic labels and duplicates are allowed, so the count need
    // not stay unique). New definitions start neutral; the sliders below
    // author them.
    std::size_t live = 0;
    for (const CharacterDefinitionSpec &d : defs) {
      live += d.deleted ? 0 : 1;
    }
    std::array<AttributeValue, kAttributeCount> neutralAttrs{};
    neutralAttrs.fill(kNeutralAttributeValue);
    std::array<PersonalityTendency, kPersonalityTraitCount> neutralTraits{};
    neutralTraits.fill(kNeutralPersonalityTendency);
    if (const auto index = state.session.addCharacterDefinition(
            "character-" + std::to_string(live), neutralAttrs,
            neutralTraits)) {
      state.selectedDefinition = static_cast<int>(*index);
      state.definitionDraftOwner = -1; // Force the draft resync.
      state.statusMessage =
          "definition added - Apply & compile to place from it";
    }
  }

  // --- List ------------------------------------------------------------------
  ImGui::Separator();
  bool anyLive = false;
  for (const CharacterDefinitionSpec &d : defs) {
    anyLive = anyLive || !d.deleted;
  }
  if (!anyLive) {
    ImGui::TextDisabled("(no definitions yet - add one, or place agents from "
                        "the shared Observer)");
  }
  for (std::size_t i = 0; i < defs.size(); ++i) {
    const CharacterDefinitionSpec &spec = defs[i];
    if (spec.deleted) {
      continue; // Tombstoned: hidden (the slot stays for index stability).
    }
    const bool selected = static_cast<int>(i) == sel;
    const std::size_t uses = state.session.characterDefinitionUseCount(i);
    char label[256];
    std::snprintf(label, sizeof(label), "%s - %zu agent(s)%s",
                  spec.name.c_str(), uses, uses == 0 ? "" : "  [in use]");
    if (ImGui::Selectable(label, selected)) {
      state.selectedDefinition = selected ? -1 : static_cast<int>(i);
    }
  }

  // --- Editor (selected definition) ------------------------------------------
  if (sel < 0) {
    ImGui::TextDisabled("(select a character definition to edit)");
    // The threat section rides below even with no character selected (the
    // two kinds author side by side; SIM-106).
    ImGui::Separator();
    drawThreatDefinitionsSection(state);
    return;
  }
  ImGui::Separator();
  // Write-through: the widgets own the draft; anything that differs from
  // the session's copy goes through updateCharacterDefinition (validate-
  // once lives in the library; a rejection leaves the session's copy
  // untouched and says why).
  char nameBuf[128];
  std::snprintf(nameBuf, sizeof(nameBuf), "%s",
                state.definitionDraftName.c_str());
  if (ImGui::InputText("Name", nameBuf, IM_ARRAYSIZE(nameBuf))) {
    state.definitionDraftName = nameBuf;
  }

  ImGui::Text("Attributes (0-100)");
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderInt(kAttributeLabel[i], &state.definitionDraftAttributes[i],
                     static_cast<int>(kMinAttributeValue),
                     static_cast<int>(kMaxAttributeValue));
  }

  ImGui::Text("Personality (-100...+100)");
  for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderInt(kTraitLabel[i], &state.definitionDraftTraits[i],
                     static_cast<int>(kMinPersonalityTendency),
                     static_cast<int>(kMaxPersonalityTendency));
  }

  // Write through when the draft differs from the session's copy (value
  // equality against the validated instances is the honest "changed" test).
  const CharacterDefinitionSpec &spec = defs[static_cast<std::size_t>(sel)];
  std::array<AttributeValue, kAttributeCount> attrs{};
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    attrs[i] =
        static_cast<AttributeValue>(state.definitionDraftAttributes[i]);
  }
  std::array<PersonalityTendency, kPersonalityTraitCount> traits{};
  for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
    traits[i] =
        static_cast<PersonalityTendency>(state.definitionDraftTraits[i]);
  }
  bool draftDiffers = state.definitionDraftName != spec.name;
  for (std::size_t i = 0; i < kAttributeCount && !draftDiffers; ++i) {
    draftDiffers = attrs[i] != spec.attributes.get(kAllAttributes[i]);
  }
  for (std::size_t i = 0; i < kPersonalityTraitCount && !draftDiffers; ++i) {
    draftDiffers =
        traits[i] != spec.personality.get(kAllPersonalityTraits[i]);
  }
  if (draftDiffers &&
      !state.session.updateCharacterDefinition(
          static_cast<std::size_t>(sel), state.definitionDraftName, attrs,
          traits)) {
    state.statusMessage =
        "definition not updated - the name cannot be empty";
  }

  // Delete — the session refuses while in use (the guard lives there); the
  // button is disabled up front so the refusal is rare, not routine.
  const std::size_t uses =
      state.session.characterDefinitionUseCount(static_cast<std::size_t>(sel));
  if (uses != 0) {
    ImGui::BeginDisabled();
  }
  const bool removeClicked = ImGui::Button("Delete definition");
  if (uses != 0) {
    ImGui::EndDisabled();
    ImGui::TextDisabled("in use by %zu agent(s) - remove or re-place them "
                        "first",
                        uses);
  }
  if (removeClicked) {
    if (ok(state.session.removeCharacterDefinition(
            static_cast<std::size_t>(sel)))) {
      state.selectedDefinition = -1;
      state.definitionDraftOwner = -1;
      state.statusMessage = "definition removed";
    } else {
      state.statusMessage =
          "definition in use - remove or re-place its agents first";
    }
  }

  ImGui::Separator();
  drawThreatDefinitionsSection(state);
}

/// \brief The threat definitions section of the Characters panel (SIM-106).
///
/// The threat analogue of the character trio above, for the second agent
/// kind: author, edit and delete the threat definitions the Place-threat
/// tool places from. Same discipline throughout — the session is the
/// validated source of truth, the draft absorbs typed values between frames
/// and writes through \c updateThreatDefinition when it differs (a
/// rejection leaves the session's copy untouched and says why), deletion
/// refuses while in use, and edits land at the next Apply & compile.
///
/// The widget set mirrors the definition's fields: name, the seven
/// attributes, the five capability flags, the two senses with their ranges,
/// the eight runnable priority scales (kAvoidArea's slot stays neutral —
/// the format refuses that scale by name) and the attack's damage and
/// accuracy.
void drawThreatDefinitionsSection(AppState &state) {
  const auto &defs = state.session.threatDefinitions();

  ImGui::Text("Threat definitions (SIM-106)");
  ImGui::TextDisabled(
      "Authored threat definitions - session state (never serialised).\n"
      "Place threat (kind pick: Threat) places the selected definition -\n"
      "threats have no shared fallback. Definitions and edits apply at the\n"
      "next Apply & compile - placed threats respawn from the edit.");

  // --- Selection resolution + draft sync (the character trio's shape) --------
  int sel = state.selectedThreatDefinition;
  if (sel < 0 || static_cast<std::size_t>(sel) >= defs.size() ||
      defs[static_cast<std::size_t>(sel)].deleted) {
    sel = -1;
    state.selectedThreatDefinition = -1;
  }
  if (sel != state.threatDefinitionDraftOwner) {
    state.threatDefinitionDraftOwner = sel;
    if (sel >= 0) {
      const ThreatDefinitionSpec &spec =
          defs[static_cast<std::size_t>(sel)];
      state.threatDefinitionDraftName = spec.name;
      for (std::size_t i = 0; i < kAttributeCount; ++i) {
        state.threatDefinitionDraftAttributes[i] =
            static_cast<int>(spec.attributes.get(kAllAttributes[i]));
      }
      state.threatDefinitionDraftCanAttack = spec.capabilities.canAttack;
      state.threatDefinitionDraftCanHide = spec.capabilities.canHide;
      state.threatDefinitionDraftCanRetreat = spec.capabilities.canRetreat;
      state.threatDefinitionDraftCanSearch = spec.capabilities.canSearch;
      state.threatDefinitionDraftCanGuard = spec.capabilities.canGuard;
      state.threatDefinitionDraftVision = spec.senses.vision;
      state.threatDefinitionDraftVisionRange = spec.senses.visionRange;
      state.threatDefinitionDraftHearing = spec.senses.hearing;
      state.threatDefinitionDraftHearingRange = spec.senses.hearingRange;
      state.threatDefinitionDraftPriorityScale = spec.priorityScale;
      state.threatDefinitionDraftDamage = spec.attack.damage;
      state.threatDefinitionDraftAccuracy = spec.attack.accuracy;
    } else {
      state.threatDefinitionDraftName.clear();
    }
  }

  // --- Add -------------------------------------------------------------------
  if (ImGui::Button("Add threat definition")) {
    // "threat-N" over the live definitions (tombstones excluded; names are
    // diagnostic labels and duplicates are allowed). New definitions start
    // neutral — the widgets below author them.
    std::size_t live = 0;
    for (const ThreatDefinitionSpec &d : defs) {
      live += d.deleted ? 0 : 1;
    }
    std::array<AttributeValue, kAttributeCount> neutralAttrs{};
    neutralAttrs.fill(kNeutralAttributeValue);
    if (const auto index = state.session.addThreatDefinition(
            "threat-" + std::to_string(live), neutralAttrs,
            ThreatCapabilities{}, ThreatSenses{},
            makeNeutralPriorityScale(), ThreatAttackProperties{})) {
      state.selectedThreatDefinition = static_cast<int>(*index);
      state.threatDefinitionDraftOwner = -1; // Force the draft resync.
      state.statusMessage =
          "threat definition added - Apply & compile to place from it";
    } else {
      state.statusMessage = "threat definition rejected";
    }
  }

  // --- List -------------------------------------------------------------------
  ImGui::Separator();
  bool anyLive = false;
  for (const ThreatDefinitionSpec &d : defs) {
    anyLive = anyLive || !d.deleted;
  }
  if (!anyLive) {
    ImGui::TextDisabled("(no threat definitions yet - add one to place "
                        "threats)");
  }
  for (std::size_t i = 0; i < defs.size(); ++i) {
    const ThreatDefinitionSpec &spec = defs[i];
    if (spec.deleted) {
      continue; // Tombstoned: hidden (the slot stays for index stability).
    }
    const bool selected = static_cast<int>(i) == sel;
    const std::size_t uses = state.session.threatDefinitionUseCount(i);
    char label[256];
    std::snprintf(label, sizeof(label), "%s - %zu threat(s)%s",
                  spec.name.c_str(), uses, uses == 0 ? "" : "  [in use]");
    if (ImGui::Selectable(label, selected)) {
      state.selectedThreatDefinition = selected ? -1 : static_cast<int>(i);
    }
  }

  // --- Editor (selected definition) ---------------------------------------------
  if (sel < 0) {
    ImGui::TextDisabled("(select a threat definition to edit)");
    return;
  }
  ImGui::Separator();
  char nameBuf[128];
  std::snprintf(nameBuf, sizeof(nameBuf), "%s",
                state.threatDefinitionDraftName.c_str());
  if (ImGui::InputText("Name##threat", nameBuf, IM_ARRAYSIZE(nameBuf))) {
    state.threatDefinitionDraftName = nameBuf;
  }

  ImGui::Text("Attributes (0-100)");
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderInt(kAttributeLabel[i],
                     &state.threatDefinitionDraftAttributes[i],
                     static_cast<int>(kMinAttributeValue),
                     static_cast<int>(kMaxAttributeValue));
  }

  ImGui::Text("Capabilities");
  ImGui::Checkbox("Can attack", &state.threatDefinitionDraftCanAttack);
  ImGui::Checkbox("Can hide", &state.threatDefinitionDraftCanHide);
  ImGui::Checkbox("Can retreat", &state.threatDefinitionDraftCanRetreat);
  ImGui::Checkbox("Can search", &state.threatDefinitionDraftCanSearch);
  ImGui::Checkbox("Can guard", &state.threatDefinitionDraftCanGuard);

  ImGui::Text("Senses");
  ImGui::Checkbox("Vision", &state.threatDefinitionDraftVision);
  ImGui::SetNextItemWidth(160.0f);
  ImGui::DragFloat("Vision range (m)",
                   &state.threatDefinitionDraftVisionRange, 0.5f, 0.0f,
                   100.0f, "%.1f");
  ImGui::Checkbox("Hearing", &state.threatDefinitionDraftHearing);
  ImGui::SetNextItemWidth(160.0f);
  ImGui::DragFloat("Hearing range (m)",
                   &state.threatDefinitionDraftHearingRange, 0.5f, 0.0f,
                   100.0f, "%.1f");

  // The eight runnable priority scales (kAvoidArea's slot is never edited
  // and never exported — the format refuses that scale by name; it stays
  // at the neutral value).
  ImGui::Text("Priority scales (per objective type)");
  for (int t = 0; t < static_cast<int>(ObjectiveType::kCount); ++t) {
    const auto type = static_cast<ObjectiveType>(t);
    if (type == ObjectiveType::kAvoidArea) {
      continue;
    }
    ImGui::SetNextItemWidth(160.0f);
    ImGui::DragFloat(
        objectiveTypeName(type),
        &state.threatDefinitionDraftPriorityScale[static_cast<std::size_t>(t)],
        0.05f, 0.0f, 2.0f, "%.2f");
  }

  ImGui::Text("Attack");
  ImGui::SetNextItemWidth(160.0f);
  ImGui::DragInt("Damage (0-100)", &state.threatDefinitionDraftDamage, 1, 0,
                 100);
  ImGui::SetNextItemWidth(160.0f);
  ImGui::DragFloat("Accuracy (0-1)", &state.threatDefinitionDraftAccuracy,
                   0.05f, 0.0f, 1.0f, "%.2f");

  // --- Write-through (the character trio's shape) --------------------------------
  const ThreatDefinitionSpec &spec = defs[static_cast<std::size_t>(sel)];
  std::array<AttributeValue, kAttributeCount> attrs{};
  for (std::size_t i = 0; i < kAttributeCount; ++i) {
    attrs[i] =
        static_cast<AttributeValue>(state.threatDefinitionDraftAttributes[i]);
  }
  ThreatCapabilities caps{};
  caps.canAttack = state.threatDefinitionDraftCanAttack;
  caps.canHide = state.threatDefinitionDraftCanHide;
  caps.canRetreat = state.threatDefinitionDraftCanRetreat;
  caps.canSearch = state.threatDefinitionDraftCanSearch;
  caps.canGuard = state.threatDefinitionDraftCanGuard;
  ThreatSenses senses{};
  senses.vision = state.threatDefinitionDraftVision;
  senses.visionRange = state.threatDefinitionDraftVisionRange;
  senses.hearing = state.threatDefinitionDraftHearing;
  senses.hearingRange = state.threatDefinitionDraftHearingRange;
  ThreatAttackProperties attack{};
  attack.damage = static_cast<ConditionValue>(state.threatDefinitionDraftDamage);
  attack.accuracy = state.threatDefinitionDraftAccuracy;

  bool draftDiffers = state.threatDefinitionDraftName != spec.name;
  for (std::size_t i = 0; i < kAttributeCount && !draftDiffers; ++i) {
    draftDiffers = attrs[i] != spec.attributes.get(kAllAttributes[i]);
  }
  draftDiffers = draftDiffers || caps.canAttack != spec.capabilities.canAttack ||
                 caps.canHide != spec.capabilities.canHide ||
                 caps.canRetreat != spec.capabilities.canRetreat ||
                 caps.canSearch != spec.capabilities.canSearch ||
                 caps.canGuard != spec.capabilities.canGuard;
  draftDiffers = draftDiffers || senses.vision != spec.senses.vision ||
                 senses.visionRange != spec.senses.visionRange ||
                 senses.hearing != spec.senses.hearing ||
                 senses.hearingRange != spec.senses.hearingRange;
  draftDiffers =
      draftDiffers ||
      state.threatDefinitionDraftPriorityScale != spec.priorityScale;
  draftDiffers = draftDiffers || attack.damage != spec.attack.damage ||
                 attack.accuracy != spec.attack.accuracy;
  if (draftDiffers &&
      !state.session.updateThreatDefinition(
          static_cast<std::size_t>(sel), state.threatDefinitionDraftName,
          attrs, caps, senses, state.threatDefinitionDraftPriorityScale,
          attack)) {
    state.statusMessage =
        "threat definition not updated - check the name, attributes, sense "
        "ranges, priority scales and attack values";
  }

  // Delete — the session refuses while in use (the guard lives there); the
  // button is disabled up front so the refusal is rare, not routine.
  const std::size_t uses =
      state.session.threatDefinitionUseCount(static_cast<std::size_t>(sel));
  if (uses != 0) {
    ImGui::BeginDisabled();
  }
  const bool removeClicked = ImGui::Button("Delete threat definition");
  if (uses != 0) {
    ImGui::EndDisabled();
    ImGui::TextDisabled("in use by %zu threat(s) - remove or re-place them "
                        "first",
                        uses);
  }
  if (removeClicked) {
    if (ok(state.session.removeThreatDefinition(
            static_cast<std::size_t>(sel)))) {
      state.selectedThreatDefinition = -1;
      state.threatDefinitionDraftOwner = -1;
      state.statusMessage = "threat definition removed";
    } else {
      state.statusMessage =
          "threat definition in use - remove or re-place its threats first";
    }
  }
}

void drawPerceptionPanel(AppState &state) {
  if (!state.compiled) {
    ImGui::TextDisabled("Compile a blueprint, then place agents\n"
                        "(Place agent) and Step turn to run the sim.");
    return;
  }

  const auto &placements = state.session.placements();
  const auto &observations = state.session.observations();

  ImGui::Text("Turn %d   ·   t=%lds   ·   %zu agent(s)   ·   %zu observation(s)",
              state.session.turnCount(),
              static_cast<long>(state.session.world()->now()
                                    .time_since_epoch()
                                    .count()),
              placements.size(), observations.size());

  // Readable label maps, shared by the observation log and the knowledge
  // section. Observations and knowledge records carry EntityIds (R1: the
  // record shape survives threats and world objects unchanged), so the
  // label map is keyed by EntityId — a placed agent's CharacterId upcasts
  // to it. Room names come from the compiled blueprint.
  std::map<EntityId, std::string> labelById;
  for (const AgentPlacement &p : placements) {
    // Kind-aware (SIM-106): both agent kinds ride the map — the threat's
    // token upcasts to EntityId like the character's, and the surfaces
    // below (follow targets, M4 event lines) name either kind.
    const EntityId token =
        p.isThreat ? static_cast<EntityId>(p.threat)
                   : static_cast<EntityId>(p.character);
    if (p.spawned && token.valid()) {
      labelById[token] = p.label.empty() ? std::string("<agent>") : p.label;
    }
  }
  std::map<RoomId, std::string> nameByRoom;
  for (const auto &entry : state.report().blueprint.rooms()) {
    nameByRoom.emplace(entry.first, entry.second.name());
  }
  auto roomNameOf = [&nameByRoom](RoomId room) -> const char * {
    const auto it = nameByRoom.find(room);
    return it != nameByRoom.end() ? it->second.c_str() : "<room>";
  };

  // --- Agents -------------------------------------------------------------
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Agents", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (placements.empty()) {
      ImGui::TextDisabled("(none - use the Place agent toggle)");
    }
    // The definition each agent was placed from (SIM-074): the shared
    // Observer is the fallback; a stale or tombstoned index reads as "?"
    // (deletion refuses while in use, so it should not occur). The naming
    // is file-scope now — the State panel's Authored section shares it —
    // and kind-aware (SIM-106): a threat row reads the threat pool and
    // carries the kind tag.
    for (std::size_t i = 0; i < placements.size(); ++i) {
      const AgentPlacement &p = placements[i];
      const bool selected = static_cast<int>(i) == state.selectedAgent;
      char label[192];
      std::snprintf(label, sizeof(label), "%s (%s%s)%s",
                    p.label.empty() ? "<agent>" : p.label.c_str(),
                    agentDefinitionName(state.session, p),
                    p.isThreat ? ", threat" : "",
                    p.spawned ? "" : "  [not placed]");
      if (ImGui::Selectable(label, selected)) {
        state.selectedAgent = selected ? -1 : static_cast<int>(i);
        if (state.selectedAgent >= 0) {
          // Mutually exclusive: selecting an agent clears any geometry pick.
          state.selectedRoom = -1;
          state.selectedDoor = -1;
          state.selectedWall = -1;
        }
        // Any selection change forces a draft resync: the seed draft must
        // never outlive the placement it was synced to — placement indices
        // are reused by remove/place cycles, and a stale draft would write
        // the old agent's seed onto the new one.
        state.seedDraftOwner = -1;
        state.objDraftOwner = -1; // Nor the objectives draft.
        // Nor the decision probe's snapshots (SIM-084): they describe the
        // agent that was selected when the pipeline ran — the staged Score
        // resolves that agent's decision context, so a probe surviving a
        // selection change would score one agent's set under another's
        // context, and the context readout's snapshot with it. The
        // type/point/priority preferences survive (document-independent
        // configuration); the plan result rides the compile-bound resets.
        state.hasProbeGenerated = false;
        state.probeGenerated.clear();
        state.hasProbeSet = false;
        state.probeSet = ObjectiveCandidateSet{};
        state.hasProbeScores = false;
        state.probeScores = ObjectiveScoreSet{};
        state.probeContext.reset();
        state.hasProbeDecision = false;
        state.probeDecision = SelectionDecision{};
        state.hasProbeCommit = false;
        state.probeCommit = SelectionCommitResult::kFailed;
      }
      if (!p.spawned && !p.error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.38f, 1.0f));
        ImGui::TextWrapped("    %s", p.error.c_str());
        ImGui::PopStyleColor();
      }
      // The spawned-but-objective-flagged mirror of keep-and-flag: the
      // placement lives, its authored objective did not insert (SIM-089).
      if (p.spawned && !p.objectiveError.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.38f, 1.0f));
        ImGui::TextWrapped("    %s", p.objectiveError.c_str());
        ImGui::PopStyleColor();
      }
    }
    if (state.selectedAgent >= 0 &&
        state.selectedAgent < static_cast<int>(placements.size())) {
      const AgentPlacement &sel =
          placements[static_cast<std::size_t>(state.selectedAgent)];
      // Spec vs. live: the spec is the spawn definition; the live readout is
      // the agent's current world state (turns move it). After a crossing
      // the two differ — showing both is the point. Kind-aware (SIM-106):
      // both kinds carry an AgentState and a MovementState — the token
      // upcasts from either kind's own id.
      if (sel.spawned && state.session.world() != nullptr) {
        const EntityId liveToken =
            sel.isThreat ? static_cast<EntityId>(sel.threat)
                         : static_cast<EntityId>(sel.character);
        if (liveToken.valid()) {
          if (const AgentState *agentState =
                  findAgent(*state.session.world(), liveToken)) {
            const MovementState *ms =
                findMovement(*state.session.world(),
                             sel.isThreat
                                 ? static_cast<AgentId>(sel.threat)
                                 : static_cast<AgentId>(sel.character));
            ImGui::TextDisabled("    live: (%.1f, %.1f) in %s · %s",
                                agentState->position.x,
                                agentState->position.y,
                                roomNameOf(agentState->room),
                                ms != nullptr &&
                                            ms->status == MovementStatus::kMoving
                                    ? "moving"
                                    : "idle");
          }
        }
      }
      // The spec half of the readout: the spawn definition the spec carries
      // (room via the report's mapping, position as authored).
      {
        const RoomId specRoom =
            sel.bufferRoom < state.report().roomIds.size()
                ? state.report().roomIds[sel.bufferRoom]
                : invalidId<RoomId>();
        ImGui::TextDisabled("    spec: (%.1f, %.1f) in %s", sel.position.x,
                            sel.position.y,
                            specRoom.valid() ? roomNameOf(specRoom) : "<room>");
      }
      // --- Starting runtime state (SIM-075) ----------------------------------
      // Seed vs. live: the spec-vs-live pattern the positions established,
      // extended to fear/health/fatigue. Read-only here: the seed editor
      // lives in the Inspector, committed via SimSession::seedState on
      // slider release — one authoring gesture, one seed write, one event
      // (SIM-077 made the events visible), re-applied at every recompile:
      // agents return to their seed values like they return to their spec
      // positions.
      {
        if (sel.isThreat) {
          // The kind's honest shape (SIM-106): a threat's seed is health
          // and fatigue only — the fear axis does not exist for the kind,
          // so it does not ride the readout.
          ImGui::TextDisabled("    seed: health %d · fatigue %d",
                              static_cast<int>(sel.seed.health),
                              static_cast<int>(sel.seed.fatigue));
        } else {
          ImGui::TextDisabled("    seed: fear %d · health %d · fatigue %d",
                              static_cast<int>(sel.seed.fear),
                              static_cast<int>(sel.seed.health),
                              static_cast<int>(sel.seed.fatigue));
        }
        if (sel.spawned && state.session.world() != nullptr) {
          const EntityId stateToken =
              sel.isThreat ? static_cast<EntityId>(sel.threat)
                           : static_cast<EntityId>(sel.character);
          if (stateToken.valid()) {
            // Kind-aware (SIM-106): the psychology read answers nullopt for
            // a threat (the component does not exist for the kind) — the
            // condition half rides for both.
            const PsychologyState *psy =
                findPsychologyState(*state.session.world(), stateToken);
            const PhysicalCondition *cond =
                findPhysicalCondition(*state.session.world(), stateToken);
            if (cond != nullptr) {
              if (psy != nullptr) {
                ImGui::TextDisabled(
                    "    live: fear %d · health %d · fatigue %d",
                    static_cast<int>(psy->get(PsychologyDimension::kFear)),
                    static_cast<int>(cond->get(PhysicalDimension::kHealth)),
                    static_cast<int>(cond->get(PhysicalDimension::kFatigue)));
              } else {
                ImGui::TextDisabled(
                    "    live: health %d · fatigue %d",
                    static_cast<int>(cond->get(PhysicalDimension::kHealth)),
                    static_cast<int>(cond->get(PhysicalDimension::kFatigue)));
              }
            }
          }
        }
      }
    }
    ImGui::TreePop();
  }

  // --- Relationships (selected agent) -----------------------------------------
  // SIM-076: directed relationships between placed agents — the five
  // dimensions, 0–100, asymmetric by construction (A→B need not equal B→A).
  // The selected agent is the holder; the target picker chooses whom it
  // feels toward. Draft + explicit Apply (five dimensions per pair is a
  // batch edit); written through via SimSession::setRelationship (the
  // module's single write path, applied live) and re-applied at every
  // recompile like seeds. Relationships ship with no producers yet, so
  // authored seeding is the only way they move — and the SIM-036/037
  // relationshipAffinityPull consumes them from here.
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Relationships (selected agent)",
                        ImGuiTreeNodeFlags_DefaultOpen)) {
    const bool hasSelection =
        state.selectedAgent >= 0 &&
        state.selectedAgent < static_cast<int>(placements.size());
    if (!hasSelection) {
      ImGui::TextDisabled("(select an agent above)");
    } else {
      const std::size_t selIndex =
          static_cast<std::size_t>(state.selectedAgent);
      const AgentPlacement &sel = placements[selIndex];
      // Kind-aware (SIM-106): the readback spans both directions — a
      // threat holds no pairs of its own (the holder guard), but pairs
      // felt *toward* it ride here like any other target's. The guard is
      // the spawn contract for both kinds.
      if (!sel.spawned || state.session.world() == nullptr) {
        // The library's contract: pairs need both sides placed — unspawned
        // endpoints refuse without world contact (SIM-075's strict
        // contract, extended to pairs): fix the room, recompile, then
        // author.
        ImGui::TextDisabled(
            "(not placed - fix the room, recompile, then author)");
      } else {
        auto agentLabelOf = [&placements](std::size_t index) -> const char * {
          if (index >= placements.size()) {
            return "?";
          }
          const AgentPlacement &p = placements[index];
          return p.label.empty() ? "<agent>" : p.label.c_str();
        };

        // The authored pairs involving the selection — one line per spec,
        // holder -> target, the dimension's live value read back through
        // the session's helper over findRelationship. A pair whose entry
        // was never materialised (authored 0, or nothing moved yet) reads
        // "(unset)" — absence is neutral, and the helper keeps that
        // distinction honest instead of dressing it up as a stored 0.
        bool anyPair = false;
        for (const RelationshipSpec &spec : state.session.relationships()) {
          if (spec.fromPlacement != selIndex && spec.toPlacement != selIndex) {
            continue;
          }
          if (spec.fromPlacement >= placements.size() ||
              spec.toPlacement >= placements.size()) {
            continue; // Belt-and-braces: specs are re-indexed on removal.
          }
          anyPair = true;
          if (const std::optional<RelationshipValue> value =
                  state.session.relationshipValue(spec.fromPlacement,
                                                  spec.toPlacement,
                                                  spec.dimension)) {
            ImGui::TextDisabled("    %s -> %s: %s %d",
                                agentLabelOf(spec.fromPlacement),
                                agentLabelOf(spec.toPlacement),
                                relationshipDimensionName(spec.dimension),
                                static_cast<int>(*value));
          } else if (placements[spec.fromPlacement].spawned &&
                     placements[spec.toPlacement].spawned) {
            // Both placed: nullopt means the entry was never materialised
            // (authored 0 — absence is neutral: honest, not lost).
            ImGui::TextDisabled("    %s -> %s: %s (unset)",
                                agentLabelOf(spec.fromPlacement),
                                agentLabelOf(spec.toPlacement),
                                relationshipDimensionName(spec.dimension));
          } else {
            // An unspawned endpoint has no live read-back — show the
            // spec's authored value marked (unplaced), so a non-zero
            // author never reads as lost: the spec survives and resumes
            // on repair.
            ImGui::TextDisabled("    %s -> %s: %s %d (unplaced)",
                                agentLabelOf(spec.fromPlacement),
                                agentLabelOf(spec.toPlacement),
                                relationshipDimensionName(spec.dimension),
                                static_cast<int>(spec.value));
          }
        }
        if (!anyPair) {
          ImGui::TextDisabled("(no authored pairs involving this agent)");
        }
      }
    }
    ImGui::TreePop();
  }

  // --- Knowledge (selected agent) ------------------------------------------
  // SIM-014: the selected agent's KnowledgeBase, read live from the world
  // (findKnowledge is a query, so a turn's beliefs appear as soon as they
  // land). Turns advance simulation time (SIM-016), so ages and staleness
  // below are the honest ones — a belief ages exactly as fast as the sim.
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Knowledge (selected agent)",
                        ImGuiTreeNodeFlags_DefaultOpen)) {
    const bool hasSelection =
        state.selectedAgent >= 0 &&
        state.selectedAgent < static_cast<int>(placements.size());
    if (!hasSelection) {
      ImGui::TextDisabled("(select an agent above)");
    } else {
      const AgentPlacement &p =
          placements[static_cast<std::size_t>(state.selectedAgent)];
      // Kind-aware (SIM-106): threats carry a KnowledgeBase like any other
      // agent — the detection story (ThreatDetected, the knowledge records
      // the R1 shape survives threats unchanged) reads through the same
      // query. The token upcasts from either kind's own id.
      const EntityId knowledgeToken =
          p.isThreat ? static_cast<EntityId>(p.threat)
                     : static_cast<EntityId>(p.character);
      if (!p.spawned || !knowledgeToken.valid()) {
        ImGui::TextDisabled("(not placed%s)",
                            p.error.empty() ? "" : p.error.c_str());
      } else if (state.session.world() == nullptr) {
        // Defensive: compiled implies a world (apply always recreates it),
        // but the session's other consumers null-check too.
        ImGui::TextDisabled("(no world)");
      } else {
        const KnowledgeBase *kb =
            findKnowledge(*state.session.world(), knowledgeToken);
        if (kb == nullptr) {
          ImGui::TextDisabled("(no knowledge base on the entity)");
        } else {
          ImGui::Text(
              "entity id %u   ·   %zu known entit%s   ·   %zu room(s)   ·   "
              "log: %zu record(s)",
              static_cast<unsigned>(knowledgeToken.raw()), kb->known.size(),
              kb->known.size() == 1u ? "y" : "ies", kb->knownRooms.size(),
              kb->observations.size());
          if (kb->known.empty() && kb->observations.empty()) {
            ImGui::TextDisabled("(nothing yet - Step turn)");
          }
          const SimTimePoint now = state.session.world()->now();
          // Belief index: one row per known entity (ascending token order —
          // std::map iteration is deterministic).
          for (const auto &entry : kb->known) {
            const KnownEntity &known = entry.second;
            const auto lab = labelById.find(entry.first);
            const char *label =
                lab != labelById.end() ? lab->second.c_str() : "<entity>";
            const SimDuration age = now - known.lastObserved;
            // "At least one fact aged" — with M1's single lastObserved
            // timestamp and identical per-kind windows this coincides
            // exactly with entryIsStale (the prune rule).
            const bool stale =
                factIsStale(known, KnowledgeFact::kPosition, now) ||
                factIsStale(known, KnowledgeFact::kRoom, now);
            ImGui::BulletText("%s - %s · (%.1f, %.1f) · age %.0fs · conf "
                              "%.2f%s",
                              label, roomNameOf(known.lastKnownRoom),
                              known.lastKnownPosition.x,
                              known.lastKnownPosition.y,
                              static_cast<double>(age.count()),
                              known.confidence, stale ? "  [STALE]" : "");
          }
          // Rooms ever observed (cumulative, never aged).
          if (!kb->knownRooms.empty()) {
            std::string rooms;
            for (const RoomId room : kb->knownRooms) {
              if (!rooms.empty()) {
                rooms += ", ";
              }
              rooms += roomNameOf(room);
            }
            ImGui::TextDisabled("known rooms: %s", rooms.c_str());
          }
          // The channel history this agent has accumulated: newest first,
          // capped so a long session stays readable.
          constexpr std::size_t kLogShown = 8;
          const std::size_t total = kb->observations.size();
          const std::size_t shown = std::min(total, kLogShown);
          if (total > shown) {
            ImGui::TextDisabled("... %zu earlier record(s)", total - shown);
          }
          for (std::size_t n = 0; n < shown; ++n) {
            const Observation &o = kb->observations[total - 1 - n];
            const auto lob = labelById.find(o.observed);
            const char *observedLabel =
                lob != labelById.end() ? lob->second.c_str() : "<entity>";
            ImGui::TextDisabled("  saw %s · %s · %s · t=%lds",
                                observedLabel, observationKindName(o.reason),
                                roomNameOf(o.room),
                                static_cast<long>(o.time.time_since_epoch()
                                                      .count()));
          }
        }
      }
    }
    ImGui::TreePop();
  }

  // --- Observation log ----------------------------------------------------
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Observations (last turn)",
                        ImGuiTreeNodeFlags_DefaultOpen)) {
    if (observations.empty()) {
      ImGui::TextDisabled("(none - Step turn)");
    } else {
      for (const Observation &o : observations) {
        const auto lab = labelById.find(o.observer);
        const auto lob = labelById.find(o.observed);
        const char *observerLabel =
            lab != labelById.end() ? lab->second.c_str() : "<agent>";
        const char *observedLabel =
            lob != labelById.end() ? lob->second.c_str() : "<agent>";
        ImGui::BulletText("%s sees %s   ·   %s   ·   %s", observerLabel,
                          observedLabel, observationKindName(o.reason),
                          roomNameOf(o.room));
      }
    }
    ImGui::TreePop();
  }

  // --- Turn log (last turn) --------------------------------------------------
  // The events that make a turn readable (SIM-015/016 integration):
  // arrivals, interruptions and room entries — plus the action-execution
  // lifecycle: starts, completions, interruptions and failures — plus the
  // objective lifecycle (SIM-018–025 integration): starts, suspends,
  // resumes, completions, abandons and the decision record — plus the M3
  // state dynamics (SIM-077): psychology, condition and relationship
  // deltas. Formatted through the shared turn-event formatter (the
  // library stores the payloads by value; presentation lives in the
  // shell). Capped for readability — the editor is not a replay recorder.
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Turn log (last turn)",
                        ImGuiTreeNodeFlags_DefaultOpen)) {
    const auto &log = state.session.turnLog();
    if (log.empty()) {
      ImGui::TextDisabled("(none - Step turn)");
    } else {
      // The M3 legend (SIM-077): the events record what moved, not why
      // (the payloads are cause-agnostic by design — the producer knows,
      // and the diagnostics read the stream), so the log carries its own
      // reference: what produces a line, in what order, and why several
      // per agent are normal. The reasons stay out of the payloads on
      // purpose; guessing them here would be a dressed-up guess (a
      // recovery and a group reassurance are both negative fear deltas).
      // Grey + wrapped — chrome, not data. ASCII-only (the default font
      // carries no glyph beyond it).
      ImGui::PushStyleColor(ImGuiCol_Text,
                            ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
      ImGui::TextWrapped(
          "Each line records one movement (the events are cause-agnostic). "
          "Fear, in turn order: an authored seed, the recovery tick "
          "(-3..-11/turn), group influence (same room, within 5 m - fear "
          "spreads, bravery reassures). Several fear lines per agent per "
          "turn are normal. Condition and relationship lines come from "
          "authored seeds.");
      ImGui::PopStyleColor();
      constexpr std::size_t kLogShown = 16;
      const std::size_t total = log.size();
      const std::size_t shown = std::min(total, kLogShown);
      if (total > shown) {
        ImGui::TextDisabled("... %zu earlier event(s)", total - shown);
      }
      for (std::size_t n = total - shown; n < total; ++n) {
        const TurnEventCollector::Entry &entry = log[n];
        // The shared formatter (the play window's action log renders
        // through it too): every collected type carries a line, and the
        // M3 state family stays in this log (agentActionsOnly = false).
        const std::string text =
            formatTurnEvent(entry, labelById, nameByRoom,
                            state.session.world() != nullptr
                                ? &state.session.world()->actions()
                                : nullptr,
                            /*agentActionsOnly=*/false);
        ImGui::BulletText("t=%lds   %s",
                          static_cast<long>(entry.when.time_since_epoch()
                                                .count()),
                          text.c_str());
      }
    }
    ImGui::TreePop();
  }
}

// ---------------------------------------------------------------------------
// Decision panel (SIM-018–025): what the selected agent wants, how it comes
// to that decision, and what the planner would do for it.
// ---------------------------------------------------------------------------

/// \brief A \c UtilityFactor as its full column name (the core keeps no
/// name table — the editor owns its presentation), addressed by index in
/// \c kAllUtilityFactors order.
const char *utilityFactorName(std::size_t factor) {
  static constexpr const char *kFull[] = {
      "Priority", "Urgency", "Expected benefit", "Risk", "Time/effort",
      "Commitment"};
  // The label table must track the core's factor count exactly (the
  // kAllUtilityFactors precedent): a new factor without a name here would
  // read out of bounds, so the mismatch is a build-breaking act.
  static_assert(sizeof(kFull) / sizeof(kFull[0]) == kUtilityFactorCount,
                "utilityFactorName needs one full name per utility factor, "
                "in kAllUtilityFactors order");
  if (factor >= kUtilityFactorCount) {
    return "unknown"; // Fail-closed.
  }
  return kFull[factor];
}

// ---------------------------------------------------------------------------
// Turn panel: the scheduler's turn lifecycle, phase by phase (the editor's
// turn-mechanics view). Mirrors the decision pipeline's table — one row per
// phase, a Run button that runs up to it, past phases disabled (the walk
// never rewinds). Phase 4 (system update) expands to its seven systems, each
// individually runnable. Every string here is ASCII: the editor runs on
// imgui's default font, which carries no glyph beyond it.
// ---------------------------------------------------------------------------

void drawTurnPanel(AppState &state) {
  if (!state.compiled) {
    ImGui::TextDisabled("Compile a blueprint, then step through a\n"
                        "turn phase by phase (Turn view).");
    return;
  }

  // The same staleness discipline as the decision panel and the toolbar's
  // Step turn: stepping a stale world would show something that does not
  // match the buffer being edited.
  const bool canAct = !state.bufferDirty;

  SimSession &session = state.session;
  const int walkPhase = session.walkPhase(); // 0 idle, 1..5 active, 6 done.
  const bool walkActive = session.walkActive();
  const std::size_t systemCount = session.walkSystemCount();
  const std::size_t systemsDone = session.walkSystemsDone();

  // The status-bar message after a click: the walk's new position, plus the
  // clock (the same readout the toolbar's Step turn gives).
  auto statusNow = [&session]() {
    const int phase = session.walkPhase();
    std::string msg = "turn " + std::to_string(session.turnCount());
    if (phase == 6) {
      msg += ": complete";
    } else {
      msg += ": phase " + std::to_string(phase) + " of 5 next";
      if (phase == 4) {
        msg += " (" + std::to_string(session.walkSystemsDone()) + " / " +
               std::to_string(session.walkSystemCount()) + " systems run)";
      }
    }
    if (session.world() != nullptr) {
      msg += ", t=" +
             std::to_string(
                 session.world()->now().time_since_epoch().count()) +
             "s";
    }
    return msg;
  };

  // The canonical phase labels + what each does (docs/systems/scheduler.md).
  static constexpr const char *kPhaseLabel[5] = {
      "1  Snapshot prep", "2  Time advance", "3  Scheduled work",
      "4  System update", "5  Event resolve"};
  static constexpr const char *kPhaseDesc[5] = {
      "no-op (the SIM-065 snapshot slot)",
      "the world advances one step; time-driven state ages",
      "due one-shot tasks run",
      "the registered systems, in order",
      "the event bus delivers the turn's queued events"};

  // The phase-4 systems, in installSimulationSystems' registration order.
  static constexpr const char *kSystemLabel[10] = {
      "Movement", "Actions", "Perception", "Beliefs", "Knowledge",
      "Fear", "Group fear", "Objectives", "Threat objectives",
      "Decision loop"};
  static constexpr const char *kSystemDesc[10] = {
      "updateMovement: positions, door crossings, arrivals finalize",
      "updateActions: start / progress / clear against final movement",
      "updatePerception: read-only; enqueues ObservationMade",
      "resolveObservations: this turn's observations become beliefs now",
      "updateKnowledge: time-driven belief prune",
      "updateFear: fear recovery toward calm (SIM-033)",
      "updateGroupFear: group fear influence and reassurance (SIM-034)",
      "generatePersonalObjectives: per-agent self-generated objectives",
      "generateThreatObjectives: per-threat self-generated objectives",
      "runDecisionLoop: selection + reconciliation (the M2 pipeline)"};

  // --- Status line ----------------------------------------------------------
  if (!walkActive && walkPhase == 0) {
    ImGui::Text("Turn %d - ready; click a phase to begin",
                session.turnCount() + 1);
  } else if (walkPhase == 6) {
    ImGui::Text("Turn %d - complete; click a phase to start the next",
                session.turnCount());
  } else {
    ImGui::Text("Turn %d - phase %d of 5 is next", session.turnCount(),
                walkPhase);
  }
  if (walkActive && walkPhase == 4) {
    ImGui::SameLine();
    ImGui::TextDisabled("(%zu / %zu systems run)", systemsDone, systemCount);
  }
  ImGui::TextDisabled("one phase (or system) per click - a click runs up to "
                      "that point; phases already run cannot be re-run");

  // --- The phase table ------------------------------------------------------
  if (ImGui::BeginTable("turn_phases", 3,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable |
                            ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Phase", ImGuiTableColumnFlags_WidthFixed, 165.0f);
    ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 80.0f);
    ImGui::TableSetupColumn("What it does", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();

    // Every "Run" button needs a unique ID: imgui derives a button's ID
    // from its label, so five (or eleven) buttons labelled "Run" would
    // collide as one conflicting ID. A per-row PushID gives each its own
    // scope.
    int rowId = 0;
    for (int phase = 1; phase <= 5; ++phase) {
      ImGui::TableNextRow();
      ImGui::PushID(rowId++);

      // Column 0: the phase label. Phase 3 carries a toggle to its due
      // scheduled tasks; phase 4 a toggle to its systems. Phase 3's toggle
      // is always present (the queue is usually empty - expanding then
      // reads "none scheduled"); phase 4's only when there are systems.
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(kPhaseLabel[phase - 1]);
      const bool schedExpandable = phase == 3;
      const bool sysExpandable = phase == 4 && systemCount > 0;
      if (schedExpandable || sysExpandable) {
        ImGui::SameLine();
        const bool expanded = schedExpandable ? state.turnScheduledExpanded
                                              : state.turnPhase4Expanded;
        if (ImGui::SmallButton(expanded ? "[-]" : "[+]")) {
          if (schedExpandable) {
            state.turnScheduledExpanded = !state.turnScheduledExpanded;
          } else {
            state.turnPhase4Expanded = !state.turnPhase4Expanded;
          }
        }
      }

      // Column 1: the Run button. Disabled when the phase is already past
      // (no rewind) or the buffer is dirty (stale-world guard).
      ImGui::TableSetColumnIndex(1);
      const bool phasePast = walkActive && phase < walkPhase;
      if (!canAct || phasePast) {
        ImGui::BeginDisabled();
      }
      if (ImGui::Button("Run")) {
        session.runUntilPhase(phase);
        state.statusMessage = statusNow();
      }
      if (!canAct || phasePast) {
        ImGui::EndDisabled();
      }

      // Column 2: what the phase does; a past phase is dimmed and marked.
      ImGui::TableSetColumnIndex(2);
      if (phasePast) {
        ImGui::TextDisabled("%s  - done", kPhaseDesc[phase - 1]);
      } else if (walkActive && phase == walkPhase) {
        ImGui::TextUnformatted(kPhaseDesc[phase - 1]);
      } else {
        ImGui::TextDisabled("%s", kPhaseDesc[phase - 1]);
      }
      ImGui::PopID();

      // Phase 3's due scheduled tasks, nested right under it. The queue is
      // an extension point - nothing in the shipped sim schedules tasks -
      // so this usually reads "none scheduled". Tasks run as one batch in
      // phase 3, so there are no per-task Run buttons.
      if (schedExpandable && state.turnScheduledExpanded) {
        const std::vector<Scheduler::ScheduledTaskInfo> due =
            session.dueScheduledTasks();
        if (due.empty()) {
          ImGui::TableNextRow();
          ImGui::PushID(rowId++);
          ImGui::TableSetColumnIndex(0);
          ImGui::TextDisabled("    none scheduled");
          ImGui::TableSetColumnIndex(2);
          ImGui::TextDisabled("phase 3 runs the due batch as one substep");
          ImGui::PopID();
        } else {
          for (std::size_t t = 0; t < due.size(); ++t) {
            ImGui::TableNextRow();
            ImGui::PushID(rowId++);
            ImGui::TableSetColumnIndex(0);
            ImGui::TextDisabled("    - task #%zu", due[t].index);
            // Column 1 (Action) stays empty: a task has no individual run
            // - phase 3's Run button executes the whole due batch.
            ImGui::TableSetColumnIndex(2);
            ImGui::TextDisabled(
                "due at %ss",
                std::to_string(due[t].when.time_since_epoch().count()).c_str());
            ImGui::PopID();
          }
        }
      }

      // Phase 4's expandable systems, nested right under it.
      if (sysExpandable && state.turnPhase4Expanded) {
        for (std::size_t sys = 0; sys < systemCount; ++sys) {
          ImGui::TableNextRow();
          ImGui::PushID(rowId++);

          ImGui::TableSetColumnIndex(0);
          ImGui::TextDisabled("    - %s",
                              sys < 10 ? kSystemLabel[sys] : "System");

          // A system is past when the walk is through it: already in phase
          // 5, or in phase 4 with this system's index below the run count.
          ImGui::TableSetColumnIndex(1);
          const bool systemPast =
              walkActive &&
              (walkPhase > 4 ||
               (walkPhase == 4 &&
                static_cast<int>(sys) < static_cast<int>(systemsDone)));
          if (!canAct || systemPast) {
            ImGui::BeginDisabled();
          }
          if (ImGui::Button("Run")) {
            session.runSystemThrough(static_cast<int>(sys));
            state.statusMessage = statusNow();
          }
          if (!canAct || systemPast) {
            ImGui::EndDisabled();
          }

          ImGui::TableSetColumnIndex(2);
          const char *desc =
              sys < 10 ? kSystemDesc[sys] : "a registered system";
          if (systemPast) {
            ImGui::TextDisabled("%s  - done", desc);
          } else {
            ImGui::TextDisabled("%s", desc);
          }
          ImGui::PopID();
        }
      }
    }
    ImGui::EndTable();
  }
}

// ---------------------------------------------------------------------------
// Scenario panel (SIM-090): the loaded scenario's run and verdict surface.
//
// The scenario's payoff: the loaded document (name, notes, seed, turn
// limit, cast, instances, assertions), the run control (the manual
// "Run to turn limit" — no auto-play, the established rule — and the
// "Evaluate now" for mid-run honesty) and the live verdicts the session's
// evaluator answers. The panel renders verdicts; it never re-derives them
// (the lifted evaluator's rule, SIM-088 — every detail string is the
// evaluator's own contract text, rendered verbatim). Rendered strings stay
// ASCII with the middot separator, like every other panel here.
// ---------------------------------------------------------------------------

void drawScenarioPanel(AppState &state) {
  const scenario::ScenarioDocument *doc = state.session.scenario();
  if (doc == nullptr) {
    ImGui::TextDisabled("no scenario held - File > New Scenario starts "
                        "authoring one\n(File > Open Scenario loads one; the "
                        "run and verdict surfaces follow the hold).");
    return;
  }

  SimSession &session = state.session;
  // The same staleness discipline as the Turn panel: acting on a stale
  // world would show a run that does not match the buffer being edited.
  const bool canAct = state.compiled && !state.bufferDirty;

  // --- Header ---------------------------------------------------------------
  ImGui::Text("Scenario   ·   %s",
              doc->name.empty() ? "<unnamed>" : doc->name.c_str());
  if (!doc->notes.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", doc->notes.c_str());
    ImGui::PopStyleColor();
  }
  ImGui::Text(
      "seed %llu   ·   turn limit %d   ·   %zu character(s), %zu instance(s),"
      " %zu assertion(s)",
      static_cast<unsigned long long>(doc->seed), doc->turnLimit,
      doc->characters.size(), doc->instances.size(), doc->assertions.size());
  ImGui::Text("turn %d / %d%s", session.turnCount(), doc->turnLimit,
              session.turnCount() >= doc->turnLimit ? "   ·   limit reached"
                                                    : "");

  // --- Actions ---------------------------------------------------------------
  // Manual by design: one press runs the whole run (the session steps its
  // turns to the scenario's limit), stepping stays available turn by turn
  // (the Turn panel), and Evaluate now answers honestly at any point.
  if (!canAct) {
    ImGui::BeginDisabled();
  }
  if (ImGui::Button("Run to turn limit")) {
    const Status runStatus = session.runScenarioToLimit();
    if (runStatus != Status::kOk) {
      // The runner's pattern (scenario_runner.cpp's loop): the failing
      // turn is 0-based; the session counts started turns, so the failed
      // turn's index sits one below the count (belt-and-braces floor at 0
      // for a failure with no turn started — a compile without a world
      // cannot reach here: the buttons are gated above).
      state.statusMessage = "simulation step failed at turn " +
                            std::to_string(session.turnCount() > 0
                                               ? session.turnCount() - 1
                                               : 0);
    } else {
      // The run is complete (or the limit was already reached): the
      // verdicts refresh with it — Evaluate now stays for mid-run honesty.
      state.scenarioVerdicts = session.evaluateScenario();
      state.hasScenarioVerdicts = true;
      state.scenarioVerdictsAtTurn = session.turnCount();
      state.statusMessage = "scenario run to turn limit " +
                            std::to_string(doc->turnLimit) + " (" +
                            std::to_string(session.turnCount()) +
                            " turn(s) run)";
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Evaluate now")) {
    // The honest read at any point: a not-yet-decided objective reads as
    // its expectation not held, with the evaluator's own detail saying so.
    state.scenarioVerdicts = session.evaluateScenario();
    state.hasScenarioVerdicts = true;
    state.scenarioVerdictsAtTurn = session.turnCount();
    state.statusMessage =
        "scenario evaluated at turn " + std::to_string(session.turnCount());
  }
  if (!canAct) {
    ImGui::EndDisabled();
    ImGui::TextDisabled("(buffer edited - Apply & compile first)");
  }

  // --- Authoring (SIM-091): assertions, seed, turn limit ----------------------
  // The expectation side edits the held document in place (the session's
  // mutators), so the next run or verdict reads the edits with no reload —
  // and every successful edit resets the verdict cache: the cached verdicts
  // describe the run these edits changed. Not gated on canAct: authoring is
  // document-level (the specs exist whether or not the world compiled).
  // The panel splits the two kinds of field into their own trees: Scenario
  // holds the document-level fields (one value for the whole run — the seed
  // is not per-assertion), Assertions holds the per-assertion fields (the
  // add form and the authored list).
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Authoring", 0)) {
    // The scenario-level fields: the document's own metadata and run knobs.
    if (ImGui::TreeNodeEx("Scenario (name, notes, seed, turn limit)",
                          ImGuiTreeNodeFlags_DefaultOpen)) {
      // Name and notes (SIM-092's mutators): the document's metadata,
      // authored in place — the header's title and the export's fields
      // follow live. The inputs draw from the session every frame and write
      // on every edit; neither mutator can fail while a document is held,
      // and neither changes the run, so no verdict reset and no status
      // spam.
      char nameBuf[256];
      std::snprintf(nameBuf, sizeof(nameBuf), "%s", doc->name.c_str());
      if (ImGui::InputText("Name##scenarioAuthoring", nameBuf,
                           sizeof(nameBuf))) {
        session.setScenarioName(nameBuf);
      }
      char notesBuf[1024];
      std::snprintf(notesBuf, sizeof(notesBuf), "%s", doc->notes.c_str());
      if (ImGui::InputTextMultiline("Notes##scenarioAuthoring", notesBuf,
                                    sizeof(notesBuf), ImVec2(0, 60))) {
        session.setScenarioNotes(notesBuf);
      }
      // Seed and turn limit: the inputs draw from the session every frame, so
      // a rejected value snaps back to the session's own (validate-once — the
      // mutator refuses, never clamps). The seed is the scenario's own: one
      // value seeds the whole run every assertion is judged against.
      std::uint64_t seedInput = doc->seed;
      if (ImGui::InputScalar("Seed", ImGuiDataType_U64, &seedInput, nullptr,
                             nullptr, "%llu")) {
        if (session.setScenarioSeed(seedInput) == Status::kOk) {
          resetScenarioVerdicts(state);
          state.statusMessage =
              "scenario seed set to " + std::to_string(seedInput);
        } else {
          // The mutator refuses a seed above the signed 64-bit range (the
          // loader reads it back signed); the value snaps back to the
          // session's own.
          state.statusMessage =
              "seed must fit a signed 64-bit integer (max 9223372036854775807)";
        }
      }
      int turnLimitInput = doc->turnLimit;
      if (ImGui::InputInt("Turn limit", &turnLimitInput)) {
        if (session.setScenarioTurnLimit(turnLimitInput) == Status::kOk) {
          resetScenarioVerdicts(state);
          state.statusMessage = "scenario turn limit set to " +
                                std::to_string(turnLimitInput);
        } else {
          state.statusMessage = "turn limit must be 1..1000000 - keeping " +
                                std::to_string(doc->turnLimit);
        }
      }
      ImGui::TreePop();
    }
    // The per-assertion fields: the add form and the authored list.
    if (ImGui::TreeNodeEx("Assertions", ImGuiTreeNodeFlags_DefaultOpen)) {
      // The add-assertion form: pick an instance (a placement), one of its
      // objectives (the holdings the writer binds), the expected outcome —
      // the author's choice, the editor never guesses it.
      const std::vector<AgentPlacement> &placements = session.placements();
      // Bounds-checked picks: a removal re-indexes or drops (the removal
      // sites drop the picks outright — this is the belt-and-braces).
      const bool instanceValid =
          state.scenarioDraftInstance >= 0 &&
          static_cast<std::size_t>(state.scenarioDraftInstance) <
              placements.size();
      // The instance label with the kind tag (SIM-106): a threat instance
      // reads as one in the pick, so the noPlan refusal (the diagnostics
      // are character-keyed until SIM-066) is visible before the click.
      auto instanceLabelOf = [&placements](std::size_t p) -> std::string {
        std::string label =
            placements[p].label.empty() ? std::string("(no label)")
                                        : placements[p].label;
        if (placements[p].isThreat) {
          label += " (threat)";
        }
        return label;
      };
      const std::string instancePreview =
          instanceValid
              ? instanceLabelOf(
                    static_cast<std::size_t>(state.scenarioDraftInstance))
              : std::string("(pick an instance)");
      if (ImGui::BeginCombo("Instance##scenarioAuthoring",
                            instancePreview.c_str())) {
        for (std::size_t p = 0; p < placements.size(); ++p) {
          const std::string label = instanceLabelOf(p);
          const bool selected =
              instanceValid && p == static_cast<std::size_t>(
                                        state.scenarioDraftInstance);
          if (ImGui::Selectable(label.c_str(), selected)) {
            state.scenarioDraftInstance = static_cast<int>(p);
            state.scenarioDraftObjective = -1; // The pick follows the instance.
          }
        }
        ImGui::EndCombo();
      }
      const std::vector<scenario::Objective> *holdings =
          instanceValid
              ? &placements[static_cast<std::size_t>(state.scenarioDraftInstance)]
                    .objectives
              : nullptr;
      const bool objectiveValid =
          holdings != nullptr && state.scenarioDraftObjective >= 0 &&
          static_cast<std::size_t>(state.scenarioDraftObjective) <
              holdings->size();
      std::string objectivePreview = "(pick an objective)";
      if (objectiveValid) {
        objectivePreview =
            (*holdings)[static_cast<std::size_t>(state.scenarioDraftObjective)]
                .label;
        if (objectivePreview.empty()) {
          objectivePreview = "(no label)";
        }
      }
      if (ImGui::BeginCombo("Objective##scenarioAuthoring",
                            objectivePreview.c_str())) {
        if (holdings != nullptr) {
          for (std::size_t o = 0; o < holdings->size(); ++o) {
            const std::string label =
                (*holdings)[o].label.empty() ? std::string("(no label)")
                                             : (*holdings)[o].label;
            const bool selected = objectiveValid &&
                                  o == static_cast<std::size_t>(
                                           state.scenarioDraftObjective);
            if (ImGui::Selectable(label.c_str(), selected)) {
              state.scenarioDraftObjective = static_cast<int>(o);
            }
          }
        }
        ImGui::EndCombo();
      }
      const std::string expectPreview =
          scenarioOutcomeName(static_cast<scenario::Outcome>(
              state.scenarioDraftExpect));
      if (ImGui::BeginCombo("Expect##scenarioAuthoring", expectPreview.c_str())) {
        // The range runs to the format's last outcome enumerator. The
        // vocabulary is the loader's closed table, pinned by the format's
        // drift guard (tests/test_scenario_format.cpp): a future enumerator
        // needs a loader change first, which the drift guard fails on — the
        // wiring work would surface this loop in the same pass.
        for (int e = 0; e <= static_cast<int>(scenario::Outcome::kNoPlan); ++e) {
          if (ImGui::Selectable(scenarioOutcomeName(
                                    static_cast<scenario::Outcome>(e)),
                                state.scenarioDraftExpect == e)) {
            state.scenarioDraftExpect = e;
          }
        }
        ImGui::EndCombo();
      }
      if (!instanceValid || !objectiveValid) {
        ImGui::BeginDisabled();
      }
      if (ImGui::Button("Add assertion")) {
        scenario::Assertion assertion;
        assertion.instance =
            placements[static_cast<std::size_t>(state.scenarioDraftInstance)]
                .label;
        assertion.objective =
            (*holdings)[static_cast<std::size_t>(state.scenarioDraftObjective)]
                .label;
        assertion.expect = static_cast<scenario::Outcome>(
            state.scenarioDraftExpect);
        if (session.addScenarioAssertion(assertion) == Status::kOk) {
          resetScenarioVerdicts(state); // The cache describes the old list.
          state.statusMessage = "assertion added: " + assertion.instance +
                                " / " + assertion.objective + " - expect " +
                                scenarioOutcomeName(assertion.expect);
        } else {
          state.statusMessage =
              "assertion refused: the references do not resolve - pick again";
        }
      }
      if (!instanceValid || !objectiveValid) {
        ImGui::EndDisabled();
      }

      // The authored list, with the document's own references (a dangling
      // one after an agent removal rides as authored — the export refuses
      // it, the honest read).
      ImGui::Separator();
      // Draw from a snapshot: a Remove click mutates the session's list, and
      // erasing mid-iteration would shift the rows not yet drawn (a
      // one-frame skip). At most one button lands per frame, so the
      // snapshot's indices stay the session's indices for this pass.
      const std::vector<scenario::Assertion> drawn = doc->assertions;
      for (std::size_t a = 0; a < drawn.size(); ++a) {
        const scenario::Assertion &assertion = drawn[a];
        ImGui::Text("%s / %s   ·   expect %s", assertion.instance.c_str(),
                    assertion.objective.c_str(),
                    scenarioOutcomeName(assertion.expect));
        ImGui::SameLine();
        const std::string removeLabel =
            "Remove##scenarioAssert" + std::to_string(a);
        if (ImGui::Button(removeLabel.c_str())) {
          if (session.removeScenarioAssertion(a) == Status::kOk) {
            resetScenarioVerdicts(state);
            state.statusMessage = "assertion removed";
          }
        }
      }
      if (doc->assertions.empty()) {
        ImGui::TextDisabled("(no assertions - add one above; the format "
                            "requires at least one)");
      }
      ImGui::TreePop();
    }
    ImGui::TreePop();
  }

  // --- Assertions (live verdicts) ---------------------------------------------
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Assertions (live verdicts)",
                        ImGuiTreeNodeFlags_DefaultOpen)) {
    if (!state.hasScenarioVerdicts) {
      ImGui::TextDisabled("(not evaluated yet - Run to turn limit, or Evaluate\n"
                          "now for mid-run honesty: a not-yet-decided objective\n"
                          "reads as its expectation not held, with the detail\n"
                          "saying so)");
    } else if (state.scenarioVerdicts.empty()) {
      ImGui::TextDisabled("(no assertions)"); // Defense-in-depth: the loader
                                              // refuses empty assertion lists.
    } else {
      ImGui::TextDisabled("evaluated at turn %d%s",
                          state.scenarioVerdictsAtTurn,
                          state.scenarioVerdictsAtTurn != session.turnCount()
                              ? "   ·   turns have run since - Evaluate now "
                                "refreshes"
                              : "");
      for (const scenario::AssertionResult &verdict : state.scenarioVerdicts) {
        // The evaluator's contract strings rendered verbatim (the detail
        // is pinned by tests — a refactor may not reword them).
        const ImVec4 color = verdict.passed
                                 ? ImVec4(0.5f, 0.9f, 0.5f, 1.0f)
                                 : ImVec4(1.0f, 0.4f, 0.35f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextWrapped("%s / %s   ·   expect %s   ·   %s   ·   %s",
                           verdict.instance.c_str(), verdict.objective.c_str(),
                           scenarioOutcomeName(verdict.expect),
                           verdict.passed ? "PASS" : "FAIL",
                           verdict.detail.c_str());
        ImGui::PopStyleColor();
      }
    }
    ImGui::TreePop();
  }

  // --- Cast & instances (the document as authored) ------------------------------
  // The scenario's own readout: what the format carries, rendered from the
  // held document — the placements' live state (and their keep-and-flag
  // errors) live in the Agents panel.
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Cast (characters)", 0)) {
    for (const scenario::CharacterType &character : doc->characters) {
      ImGui::BulletText(
          "%s   ·   bravery %d · intelligence %d · awareness %d · strength %d"
          " · agility %d · stealth %d · leadership %d",
          character.name.c_str(), character.attributes.bravery,
          character.attributes.intelligence, character.attributes.awareness,
          character.attributes.strength, character.attributes.agility,
          character.attributes.stealth, character.attributes.leadership);
    }
    ImGui::TreePop();
  }
  // The threat types (SIM-106): the format's threats[] surface, rendered
  // from the held document — the type catalogue instances spawn from.
  if (ImGui::TreeNodeEx("Threat types", 0)) {
    if (doc->threats.empty()) {
      ImGui::TextDisabled("(none)");
    }
    for (const scenario::ThreatType &threat : doc->threats) {
      ImGui::BulletText(
          "%s   ·   bravery %d · intelligence %d · awareness %d · strength %d"
          " · agility %d · stealth %d · leadership %d",
          threat.name.c_str(), threat.attributes.bravery,
          threat.attributes.intelligence, threat.attributes.awareness,
          threat.attributes.strength, threat.attributes.agility,
          threat.attributes.stealth, threat.attributes.leadership);
      std::string caps;
      if (threat.capabilities.canAttack) {
        caps += "attack ";
      }
      if (threat.capabilities.canHide) {
        caps += "hide ";
      }
      if (threat.capabilities.canRetreat) {
        caps += "retreat ";
      }
      if (threat.capabilities.canSearch) {
        caps += "search ";
      }
      if (threat.capabilities.canGuard) {
        caps += "guard";
      }
      ImGui::TextDisabled("    capabilities: %s",
                          caps.empty() ? "(none)" : caps.c_str());
      std::string senses;
      if (threat.senses.vision) {
        senses += "vision " + std::to_string(threat.senses.visionRange) +
                  "m";
      }
      if (threat.senses.hearing) {
        if (!senses.empty()) {
          senses += " · ";
        }
        senses += "hearing " + std::to_string(threat.senses.hearingRange) +
                  "m";
      }
      ImGui::TextDisabled("    senses: %s",
                          senses.empty() ? "(none)" : senses.c_str());
      ImGui::TextDisabled("    attack: %d damage · %.2f accuracy",
                          threat.attack.damage, threat.attack.accuracy);
    }
    ImGui::TreePop();
  }
  if (ImGui::TreeNodeEx("Instances", 0)) {
    for (const scenario::Instance &instance : doc->instances) {
      // Kind-aware (SIM-106): a threat instance names its threat type and
      // carries health and fatigue only (the format's state shape for the
      // kind — no fear axis); a character instance names its character
      // type and carries the full state.
      if (!instance.threat.empty()) {
        ImGui::BulletText(
            "%s [%s, threat] in %s at (%.1f, %.1f)   ·   health %d · "
            "fatigue %d",
            instance.name.c_str(), instance.threat.c_str(),
            instance.room.c_str(), instance.x, instance.y,
            instance.state.health, instance.state.fatigue);
      } else {
        ImGui::BulletText(
            "%s [%s] in %s at (%.1f, %.1f)   ·   fear %d · health %d · "
            "fatigue %d",
            instance.name.c_str(), instance.character.c_str(),
            instance.room.c_str(), instance.x, instance.y,
            instance.state.fear, instance.state.health,
            instance.state.fatigue);
      }
      for (const scenario::Objective &objective : instance.objectives) {
        // The target in the format's own vocabulary, ASCII only.
        std::string target;
        switch (objective.target.kind) {
        case scenario::TargetKind::kRoom:
          target = "room " + objective.target.room;
          break;
        case scenario::TargetKind::kPoint:
          target = "point (" + std::to_string(objective.target.x) + ", " +
                   std::to_string(objective.target.y) + ")";
          break;
        case scenario::TargetKind::kInstance:
          target = "follows " + objective.target.instance;
          break;
        case scenario::TargetKind::kNone:
          target = "no target";
          break;
        }
        ImGui::TextDisabled("    \"%s\": %s -> %s", objective.label.c_str(),
                            scenarioObjectiveKindName(objective.type),
                            target.c_str());
      }
    }
    ImGui::TreePop();
  }
}

// The closed five-kind vocabulary, in the enum's declared order and the
// format's own strings (the loader's objective types — SIM-095's type
// combo and the holdings rows' type readout). hide joined in SIM-108.
constexpr scenario::ObjectiveKind kObjectiveTypeKinds[] = {
    scenario::ObjectiveKind::kMoveToLocation,
    scenario::ObjectiveKind::kFollow,
    scenario::ObjectiveKind::kStay,
    scenario::ObjectiveKind::kInvestigate,
    scenario::ObjectiveKind::kHide};
constexpr const char *kObjectiveTypeLabels[] = {
    "moveToLocation", "follow", "stay", "investigate", "hide"};

/// \brief The format's string for an objective type; "<unknown>" outside
/// the closed five-kind range (a spec can only carry a validated type —
/// the loader and the mutator both refuse — but honesty is cheap).
const char *objectiveTypeLabel(scenario::ObjectiveKind kind) {
  if (kind < scenario::ObjectiveKind::kMoveToLocation ||
      kind > scenario::ObjectiveKind::kHide) {
    return "<unknown>";
  }
  return kObjectiveTypeLabels[static_cast<int>(kind)];
}

/// \brief The Objectives panel (SIM-095): the authoring surface for
/// objective holdings — the selected agent's objectives and the form that
/// authors new ones.
///
/// A twelfth panel, driven by the existing selection; not gated on
/// compiling — authoring happens before any run, like the Characters
/// panel. The holdings list reads the session's specs every frame (the
/// panel never caches); the add form's draft lives in AppState with the
/// seed/relationship draft's owner-stamp discipline (reset on selection
/// change, never clobbering an edit in flight). Refusals surface in the
/// status bar and the message dialog (the Save Scenario pattern).
void drawObjectivesPanel(AppState &state) {
  const auto &placements = state.session.placements();
  const bool hasSelection =
      state.selectedAgent >= 0 &&
      state.selectedAgent < static_cast<int>(placements.size());
  if (!hasSelection) {
    ImGui::Text("Objectives   ·   no agent selected");
    ImGui::TextDisabled("select an agent to author its objectives\n"
                        "(pick an agent in the Perception panel's Agents\n"
                        "list - authoring happens before any run)");
    return;
  }

  const std::size_t selIndex = static_cast<std::size_t>(state.selectedAgent);
  const AgentPlacement &sel = placements[selIndex];
  // The kind rides the header (SIM-106): threat objectives author through
  // the same form — the spec is kind-agnostic, and the threat's runtime
  // objectives ride the same issuance path.
  ImGui::Text("Objectives   ·   %s%s",
              sel.label.empty() ? "<agent>" : sel.label.c_str(),
              sel.isThreat ? " (threat)" : "");

  // --- Holdings list ---------------------------------------------------------
  // The session's specs, read every frame — the panel never caches. Each
  // row: label · type · target, the insertion state where it matters, and
  // the Remove button.
  if (sel.objectives.empty()) {
    ImGui::TextDisabled("(no objectives - the form below authors one)");
  } else {
    for (std::size_t i = 0; i < sel.objectives.size(); ++i) {
      const scenario::Objective &obj = sel.objectives[i];
      ImGui::PushID(static_cast<int>(i));

      // The Remove button leads the row; the description follows and
      // wraps within the remaining width (the panel is narrow).
      bool removed = false;
      if (ImGui::SmallButton("Remove")) {
        if (ok(state.session.removePlacementObjective(selIndex, i))) {
          state.statusMessage = "objective removed";
        } else {
          // Unreachable through the widgets (the index comes from the
          // list just drawn) — but it surfaces like every refusal.
          state.statusMessage = "objective not removed - the mutator refused";
          raiseMessageDialog(state, "Objective not removed",
                             {"The mutator refused the removal - the index "
                              "is out of range (the list changed under it?)."});
        }
        removed = true;
      }
      if (removed) {
        ImGui::PopID();
        break; // The list re-renders from the session next frame.
      }
      ImGui::SameLine();

      std::string desc = obj.label;
      desc += " · ";
      desc += objectiveTypeLabel(obj.type);
      desc += " · ";
      switch (obj.target.kind) {
      case scenario::TargetKind::kRoom:
        desc += "room ";
        desc += obj.target.room;
        break;
      case scenario::TargetKind::kInstance:
        desc += obj.target.instance;
        break;
      case scenario::TargetKind::kPoint: {
        char point[48];
        std::snprintf(point, sizeof(point), "(%.1f, %.1f)", obj.target.x,
                      obj.target.y);
        desc += point;
        break;
      }
      default:
        desc += "-"; // stay carries no target.
        break;
      }
      // The insertion state: pending compile while the placement is
      // unspawned (the spec lands at the next apply); inserted/flagged
      // once it has spawned (the index-parallel id is the record).
      if (!sel.spawned) {
        desc += "  ·  pending compile";
      } else if (i < sel.objectiveIds.size() && sel.objectiveIds[i].valid()) {
        desc += "  ·  inserted";
      } else {
        desc += "  ·  flagged";
      }
      ImGui::TextWrapped("%s", desc.c_str());
      ImGui::PopID();
    }
  }

  // The keep-and-flag made visible: the first insertion failure, when the
  // placement spawned and one objective was refused (SIM-093's
  // objectiveError). The placement stays spawned — the flag names the
  // failure, never drops it.
  if (!sel.objectiveError.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.38f, 1.0f));
    ImGui::TextWrapped("%s", sel.objectiveError.c_str());
    ImGui::PopStyleColor();
  }

  // --- Add form ---------------------------------------------------------------
  // Draft sync (the seed/relationship draft pattern): the owner stamp
  // differs from the selection → reset to defaults. An edit in flight
  // (stamp matches) is never clobbered; a new selection shows the new
  // agent's holdings (above, read live) and a fresh form.
  if (state.objDraftOwner != state.selectedAgent) {
    state.objDraftOwner = state.selectedAgent;
    state.objDraftLabel.clear();
    state.objDraftType = 0; // kMoveToLocation — the enum's first.
    state.objDraftRoom.clear();
    state.objDraftInstance = -1;
    state.objDraftX = 0.0;
    state.objDraftY = 0.0;
  }

  char labelBuf[128];
  std::snprintf(labelBuf, sizeof(labelBuf), "%s",
                state.objDraftLabel.c_str());
  if (ImGui::InputText("Label##objectives", labelBuf, sizeof(labelBuf))) {
    state.objDraftLabel = labelBuf;
  }

  const int typeIdx =
      (state.objDraftType >= 0 &&
       state.objDraftType < static_cast<int>(IM_ARRAYSIZE(kObjectiveTypeLabels)))
          ? state.objDraftType
          : 0;
  if (ImGui::BeginCombo("Type##objectives", kObjectiveTypeLabels[typeIdx])) {
    for (int t = 0; t < static_cast<int>(IM_ARRAYSIZE(kObjectiveTypeLabels));
         ++t) {
      if (ImGui::Selectable(kObjectiveTypeLabels[t], t == typeIdx)) {
        state.objDraftType = t;
      }
    }
    ImGui::EndCombo();
  }

  // The target widget, switched by type: room combo / instance combo /
  // x·y inputs / nothing.
  switch (kObjectiveTypeKinds[typeIdx]) {
  case scenario::ObjectiveKind::kMoveToLocation: {
    if (state.buffer.rooms().empty()) {
      ImGui::TextDisabled("(no rooms in the buffer)");
    } else {
      const std::string roomPreview = state.objDraftRoom.empty()
                                           ? std::string("(pick a room)")
                                           : state.objDraftRoom;
      if (ImGui::BeginCombo("Room##objectiveTarget", roomPreview.c_str())) {
        for (const RoomEntry &room : state.buffer.rooms()) {
          const bool selected =
              !room.name.empty() && room.name == state.objDraftRoom;
          if (ImGui::Selectable(room.name.empty() ? "(no name)"
                                                  : room.name.c_str(),
                                selected)) {
            state.objDraftRoom = room.name;
          }
        }
        ImGui::EndCombo();
      }
    }
    break;
  }
  case scenario::ObjectiveKind::kFollow: {
    if (placements.size() <= 1) {
      ImGui::TextDisabled("(no other agents to follow)");
    } else {
      std::string instancePreview = "(pick an instance)";
      if (state.objDraftInstance >= 0 &&
          static_cast<std::size_t>(state.objDraftInstance) <
              placements.size()) {
        const std::string &label =
            placements[static_cast<std::size_t>(state.objDraftInstance)].label;
        instancePreview = label.empty() ? "(no label)" : label;
      }
      if (ImGui::BeginCombo("Instance##objectiveTarget",
                            instancePreview.c_str())) {
        for (std::size_t p = 0; p < placements.size(); ++p) {
          if (p == selIndex) {
            continue; // Self-follow: the combo never offers it.
          }
          const std::string &label = placements[p].label;
          const bool selected =
              state.objDraftInstance >= 0 &&
              static_cast<std::size_t>(state.objDraftInstance) == p;
          if (ImGui::Selectable(label.empty() ? "(no label)" : label.c_str(),
                                selected)) {
            state.objDraftInstance = static_cast<int>(p);
          }
        }
        ImGui::EndCombo();
      }
    }
    break;
  }
  case scenario::ObjectiveKind::kInvestigate: {
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputDouble("X##objectivePoint", &state.objDraftX, 0.0, 0.0,
                       "%.2f");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputDouble("Y##objectivePoint", &state.objDraftY, 0.0, 0.0,
                       "%.2f");
    break;
  }
  case scenario::ObjectiveKind::kStay:
    ImGui::TextDisabled("(stay carries no target)");
    break;
  case scenario::ObjectiveKind::kHide:
    ImGui::TextDisabled("(hide carries no target)"); // SIM-108.
    break;
  }

  if (ImGui::Button("Add objective")) {
    const scenario::ObjectiveKind kind = kObjectiveTypeKinds[typeIdx];
    const bool instancePicked =
        state.objDraftInstance >= 0 &&
        static_cast<std::size_t>(state.objDraftInstance) < placements.size();

    // Resolve the refusal reason panel-side, for the message: the mutator
    // is the authority (it re-validates everything), but it answers with
    // a bare Status, so the panel mirrors the two checks the UI can
    // actually reach (empty/duplicate label) and guards the incomplete
    // picks before building the objective. (The mutator would accept an
    // unset room/instance — it validates the pairing, not the value —
    // and the unset target would flag at the mirror or dangle at export;
    // the panel asks for the pick instead.)
    std::string refusal;
    if (kind == scenario::ObjectiveKind::kFollow && !instancePicked) {
      refusal = "A follow objective targets another agent - pick the "
                "instance in the list above.";
    } else if (kind == scenario::ObjectiveKind::kMoveToLocation &&
               state.objDraftRoom.empty()) {
      refusal = "A moveToLocation objective targets a room - pick the room "
                "in the list above.";
    } else if (state.objDraftLabel.empty()) {
      refusal = "The label is empty - objective labels must be non-empty "
                "and unique within the instance.";
    } else {
      for (const scenario::Objective &existing : sel.objectives) {
        if (existing.label == state.objDraftLabel) {
          refusal = "An objective labelled \"" + state.objDraftLabel +
                    "\" already exists - labels must be unique within the "
                    "instance.";
          break;
        }
      }
    }

    if (!refusal.empty()) {
      state.statusMessage = "objective not added";
      raiseMessageDialog(state, "Objective not added", {refusal});
    } else {
      scenario::Objective objective;
      objective.label = state.objDraftLabel;
      objective.type = kind;
      switch (kind) {
      case scenario::ObjectiveKind::kMoveToLocation:
        objective.target.kind = scenario::TargetKind::kRoom;
        objective.target.room = state.objDraftRoom;
        break;
      case scenario::ObjectiveKind::kFollow:
        objective.target.kind = scenario::TargetKind::kInstance;
        objective.target.instance =
            placements[static_cast<std::size_t>(state.objDraftInstance)].label;
        break;
      case scenario::ObjectiveKind::kStay:
        objective.target.kind = scenario::TargetKind::kNone;
        break;
      case scenario::ObjectiveKind::kInvestigate:
        objective.target.kind = scenario::TargetKind::kPoint;
        objective.target.x = state.objDraftX;
        objective.target.y = state.objDraftY;
        break;
      case scenario::ObjectiveKind::kHide:
        objective.target.kind = scenario::TargetKind::kNone; // SIM-108.
        break;
      }
      if (ok(state.session.addPlacementObjective(state.buffer, selIndex,
                                                 objective))) {
        // The insertion state, read back from the session: pending
        // compile while unspawned, flagged where the mirror refused the
        // new objective (the index-parallel id is the record).
        const AgentPlacement &after = state.session.placements()[selIndex];
        if (!after.spawned) {
          state.statusMessage = "objective added - pending compile";
        } else if (!after.objectiveIds.empty() &&
                   !after.objectiveIds.back().valid()) {
          state.statusMessage = "objective added - flagged (see the list)";
        } else {
          state.statusMessage = "objective added";
        }
        state.objDraftLabel.clear(); // The form is ready for the next one.
      } else {
        // The mutator's own refusals (type/pairing/index): unreachable
        // through the widgets, but they surface like every other refusal.
        state.statusMessage = "objective not added - the mutator refused";
        raiseMessageDialog(state, "Objective not added",
                           {"The mutator refused the objective - the label "
                            "must be non-empty and unique within the "
                            "instance, the type must be one of the five, and "
                            "the target must pair with the type."});
      }
    }
  }
}

void drawDecisionPanel(AppState &state) {
  if (!state.compiled) {
    ImGui::TextDisabled("Compile a blueprint, then place agents\n"
                        "(Place agent) to explore their objectives and\n"
                        "how they come to decide (Decision view).");
    return;
  }

  const auto &placements = state.session.placements();
  // The same staleness discipline as the perception panel: acting on a
  // stale world would show something that does not match the buffer being
  // edited.
  const bool canAct = !state.bufferDirty;

  // Readable label maps — the perception panel's: entity labels (a placed
  // agent's CharacterId upcasts to EntityId) and compiled room names.
  std::map<EntityId, std::string> labelById;
  for (const AgentPlacement &p : placements) {
    // Kind-aware (SIM-106): both agent kinds ride the map — the threat's
    // token upcasts to EntityId like the character's, and the surfaces
    // below (follow targets, M4 event lines) name either kind.
    const EntityId token =
        p.isThreat ? static_cast<EntityId>(p.threat)
                   : static_cast<EntityId>(p.character);
    if (p.spawned && token.valid()) {
      labelById[token] = p.label.empty() ? std::string("<agent>") : p.label;
    }
  }
  std::map<RoomId, std::string> nameByRoom;
  for (const auto &entry : state.report().blueprint.rooms()) {
    nameByRoom.emplace(entry.first, entry.second.name());
  }
  auto roomNameOf = [&nameByRoom](RoomId room) -> const char * {
    const auto it = nameByRoom.find(room);
    return it != nameByRoom.end() ? it->second.c_str() : "<room>";
  };
  auto agentLabelOf = [&labelById](EntityId id) -> const char * {
    const auto it = labelById.find(id);
    return it != labelById.end() ? it->second.c_str() : "<agent>";
  };

  // The configured target, built from the controls below. \c ok is false
  // when the type's pick is incomplete (no room / no placed agent) — the
  // Issue/Plan buttons gate on it; the core's own validation (kTargetInvalid,
  // kPointOutsideRooms) answers the rest, and its result names the reason.
  auto buildTarget = [&state, &placements](bool &ok) -> ObjectiveTarget {
    ok = true;
    switch (state.decisionObjectiveType) {
      case ObjectiveType::kMoveToLocation: {
        if (state.decisionTargetRoom < 0 ||
            state.decisionTargetRoom >=
                static_cast<int>(state.buffer.roomCount())) {
          ok = false;
          return {};
        }
        return RoomTarget{state.report().roomIds[static_cast<std::size_t>(
            state.decisionTargetRoom)]};
      }
      case ObjectiveType::kFollow: {
        if (state.decisionFollowAgent < 0 ||
            state.decisionFollowAgent >= static_cast<int>(placements.size())) {
          ok = false;
          return {};
        }
        const AgentPlacement &p =
            placements[static_cast<std::size_t>(state.decisionFollowAgent)];
        // The target spans both agent kinds (SIM-103/106): a threat rides
        // as a follow target like any other agent; the token upcasts from
        // either kind's own id.
        if (!p.spawned) {
          ok = false;
          return {};
        }
        const EntityId targetToken =
            p.isThreat ? static_cast<EntityId>(p.threat)
                       : static_cast<EntityId>(p.character);
        if (!targetToken.valid()) {
          ok = false;
          return {};
        }
        return EntityTarget{targetToken};
      }
      case ObjectiveType::kStay:
        return StayTarget{};
      case ObjectiveType::kInvestigate:
        return PointTarget{state.decisionPoint};
      case ObjectiveType::kAvoidArea:
        return AreaTarget{state.decisionPoint, state.decisionRadius};
      case ObjectiveType::kHide:
        return HideTarget{}; // SIM-108: no target, like stay.
      // kAttack/kRetreat/kSearchArea are deliberately absent: this
      // surface authors the runtime six only (kDecisionObjectiveTypes).
      case ObjectiveType::kAttack:
      case ObjectiveType::kRetreat:
      case ObjectiveType::kSearchArea:
        break;
      case ObjectiveType::kCount:
        break; // Sentinel: never a real type.
    }
    return {}; // Fail-closed: an unknown type builds nothing.
  };

  // The target, as text (holdings rows, probe readouts, plan assumptions) —
  // the shared mapping (objectiveTargetText): the play cards read it too,
  // so a target renders one way in every surface (SIM-100). roomNameOf /
  // agentLabelOf stay for the probe and plan readouts below.
  auto targetText = [&nameByRoom, &labelById](const ObjectiveTarget &target) {
    return objectiveTargetText(nameByRoom, labelById, target);
  };

  const bool hasSelection =
      state.selectedAgent >= 0 &&
      state.selectedAgent < static_cast<int>(placements.size());
  // Kind-aware (SIM-106): the gate spans both kinds — a threat placement
  // spawns on its own token, and the decision surfaces (holdings,
  // generation, the chain) operate on it like any other agent.
  const bool placed =
      hasSelection &&
      (placements[static_cast<std::size_t>(state.selectedAgent)].spawned &&
       (placements[static_cast<std::size_t>(state.selectedAgent)].isThreat
            ? placements[static_cast<std::size_t>(state.selectedAgent)]
                  .threat.valid()
            : placements[static_cast<std::size_t>(state.selectedAgent)]
                  .character.valid()));

  // The header: whose decisions are on display.
  std::string selectedLabel = "(select an agent in Perception)";
  if (hasSelection) {
    const AgentPlacement &sel =
        placements[static_cast<std::size_t>(state.selectedAgent)];
    selectedLabel = sel.label.empty() ? "<agent>" : sel.label;
  }
  ImGui::Text("Decision view   ·   %s", selectedLabel.c_str());
  if (!canAct) {
    ImGui::TextDisabled("Stale - Apply & compile to act");
  }

  // --- Objectives (holdings, selected agent) ---------------------------------
  // The manager's live query, per frame: holdings change with every
  // decision, and the pointer is only valid until then (sim_session.hpp's
  // billing — never cache across mutations).
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Objectives (selected agent)",
                        ImGuiTreeNodeFlags_DefaultOpen)) {
    if (!hasSelection) {
      ImGui::TextDisabled("(select an agent in the Perception panel)");
    } else {
      const std::size_t selIndex =
          static_cast<std::size_t>(state.selectedAgent);
      const ObjectiveSet *set = state.session.holdings(selIndex);
      if (set == nullptr) {
        ImGui::TextDisabled(
            "(holds nothing - issue one below, generate, or run the chain)");
      } else {
        auto drawEntry = [&targetText](const ObjectiveEntry &entry) {
          ImGui::BulletText(
              "%s · %s %s · priority %.2f · %s · %s",
              entry.slot == ObjectiveSlot::kPrimary ? "[primary]"
                                                    : "[secondary]",
              objectiveTypeName(entry.instance.definition.type),
              objectiveIdText(entry.instance.id).c_str(),
              static_cast<double>(entry.priority),
              objectiveStatusName(entry.instance.status),
              objectiveSourceName(entry.instance.source));
          ImGui::TextDisabled("    target: %s",
                              targetText(entry.instance.target).c_str());
        };
        if (set->primary.has_value()) {
          drawEntry(*set->primary);
        }
        for (const std::optional<ObjectiveEntry> &secondary :
             set->secondaries) {
          if (secondary.has_value()) {
            drawEntry(*secondary);
          }
        }
      }
    }
    ImGui::TreePop();
  }

  // --- Objective configuration (shared by Issue and Plan) --------------------
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Objective (issue / plan config)",
                        ImGuiTreeNodeFlags_DefaultOpen)) {
    // The type combo.
    if (ImGui::BeginCombo("Type##decision",
                          objectiveTypeName(state.decisionObjectiveType))) {
      for (std::size_t t = 0; t < std::size(kDecisionObjectiveTypes); ++t) {
        const bool itemSelected =
            kDecisionObjectiveTypes[t] == state.decisionObjectiveType;
        if (ImGui::Selectable(objectiveTypeName(kDecisionObjectiveTypes[t]),
                              itemSelected)) {
          state.decisionObjectiveType = kDecisionObjectiveTypes[t];
        }
        if (itemSelected) {
          ImGui::SetItemDefaultFocus();
        }
      }
      ImGui::EndCombo();
    }

    // The target controls, by type.
    switch (state.decisionObjectiveType) {
      case ObjectiveType::kMoveToLocation: {
        auto destinationLabel = [&state](std::size_t r, char *out,
                                         std::size_t cap) {
          const RoomEntry &room = state.buffer.rooms()[r];
          std::snprintf(out, cap, "%s%s",
                        room.name.empty() ? "<unnamed>" : room.name.c_str(),
                        room.valid ? "" : "  [INVALID]");
        };
        const bool hasTarget =
            state.decisionTargetRoom >= 0 &&
            state.decisionTargetRoom < static_cast<int>(
                                           state.buffer.roomCount());
        char preview[160] = "(pick a room)";
        if (hasTarget) {
          destinationLabel(static_cast<std::size_t>(state.decisionTargetRoom),
                           preview, sizeof(preview));
        }
        if (ImGui::BeginCombo("Destination##decision", preview)) {
          for (std::size_t r = 0; r < state.buffer.roomCount(); ++r) {
            char label[160];
            destinationLabel(r, label, sizeof(label));
            const bool itemSelected =
                static_cast<int>(r) == state.decisionTargetRoom;
            if (ImGui::Selectable(label, itemSelected)) {
              state.decisionTargetRoom = static_cast<int>(r);
            }
            if (itemSelected) {
              ImGui::SetItemDefaultFocus();
            }
          }
          ImGui::EndCombo();
        }
        break;
      }
      case ObjectiveType::kFollow: {
        const bool hasTarget =
            state.decisionFollowAgent >= 0 &&
            state.decisionFollowAgent < static_cast<int>(placements.size());
        // Both agent kinds are offered (SIM-103/106 — a threat rides as a
        // follow target like any other agent), tagged for the pick.
        char preview[192] = "(pick an agent)";
        if (hasTarget) {
          const AgentPlacement &p =
              placements[static_cast<std::size_t>(state.decisionFollowAgent)];
          std::snprintf(preview, sizeof(preview), "%s%s%s",
                        p.label.empty() ? "<agent>" : p.label.c_str(),
                        p.isThreat ? " (threat)" : "",
                        p.spawned ? "" : "  [not placed]");
        }
        if (ImGui::BeginCombo("Follow##decision", preview)) {
          for (std::size_t i = 0; i < placements.size(); ++i) {
            const AgentPlacement &p = placements[i];
            char label[192];
            std::snprintf(label, sizeof(label), "%s%s%s",
                          p.label.empty() ? "<agent>" : p.label.c_str(),
                          p.isThreat ? " (threat)" : "",
                          p.spawned ? "" : "  [not placed]");
            const bool itemSelected =
                static_cast<int>(i) == state.decisionFollowAgent;
            if (ImGui::Selectable(label, itemSelected)) {
              state.decisionFollowAgent = static_cast<int>(i);
            }
            if (itemSelected) {
              ImGui::SetItemDefaultFocus();
            }
          }
          ImGui::EndCombo();
        }
        break;
      }
      case ObjectiveType::kStay:
        ImGui::TextDisabled("(no target - staying put)");
        break;
      case ObjectiveType::kHide:
        ImGui::TextDisabled("(no target - concealing)"); // SIM-108.
        break;
      case ObjectiveType::kInvestigate:
        ImGui::DragFloat("Point x##decision", &state.decisionPoint.x, 0.5f,
                         0.0f, 0.0f, "%.1f");
        ImGui::DragFloat("Point y##decision", &state.decisionPoint.y, 0.5f,
                         0.0f, 0.0f, "%.1f");
        break;
      case ObjectiveType::kAvoidArea:
        ImGui::DragFloat("Center x##decision", &state.decisionPoint.x, 0.5f,
                         0.0f, 0.0f, "%.1f");
        ImGui::DragFloat("Center y##decision", &state.decisionPoint.y, 0.5f,
                         0.0f, 0.0f, "%.1f");
        ImGui::DragFloat("Radius##decision", &state.decisionRadius, 0.1f,
                         0.1f, 100.0f, "%.1f m");
        break;
      // kAttack/kRetreat/kSearchArea are deliberately absent: this
      // surface authors the runtime six only (kDecisionObjectiveTypes).
      case ObjectiveType::kAttack:
      case ObjectiveType::kRetreat:
      case ObjectiveType::kSearchArea:
        break; // No controls — not in the authored subset.
      case ObjectiveType::kCount:
        break; // Sentinel: never a real type; no controls.
    }

    // The configured priority (the manual issuance's explicit priority).
    ImGui::DragFloat("Priority##decision", &state.issuePriority, 0.05f, 0.0f,
                     1.0f, "%.2f");

    // The built target, as a read-only summary (the fail-closed answer
    // when the pick is incomplete).
    bool targetOk = false;
    const ObjectiveTarget built = buildTarget(targetOk);
    if (targetOk) {
      ImGui::TextDisabled("target: %s", targetText(built).c_str());
    } else {
      ImGui::TextDisabled("(pick the target above)");
    }

    // Plan: the planner query for the configured objective above. It sits
    // with its config because it plans *this* draft - a pure query, writes
    // nothing, fires nothing. (Issue, in the pipeline below, is what adds
    // it to the holdings.)
    const bool planReady = hasSelection && placed && canAct && targetOk;
    if (!planReady) {
      ImGui::BeginDisabled();
    }
    if (ImGui::Button("Plan")) {
      const std::size_t selIndex =
          static_cast<std::size_t>(state.selectedAgent);
      bool ok = false;
      const ObjectiveTarget target = buildTarget(ok);
      if (ok) {
        // The bounds the plan runs under (SIM-085): captured with the
        // result, so the readout below is the applied bounds, not a later
        // re-resolution. The session resolves them through one rule for
        // the planner and this query, so the two can never disagree.
        state.planBounds = state.session.planningBoundsFor(selIndex);
        state.planResult =
            state.session.planFor(selIndex, state.decisionObjectiveType,
                                  target);
        state.hasPlanResult = true;
        state.statusMessage = std::string("planned: ") +
                              planStatusName(state.planResult.status);
      }
    }
    if (!planReady) {
      ImGui::EndDisabled();
    }

    // The last plan result, as a snapshot of the compile it was computed
    // against (dropped by the next Apply & compile).
    if (state.hasPlanResult && hasSelection && placed && canAct) {
      ImGui::Separator();
      ImGui::Text("Plan: %s", planStatusName(state.planResult.status));
      // The search reach the plan ran under (SIM-085): the agent's own,
      // intelligence-scaled through the shipped rule. Only the statuses
      // where a search ran show it — kInvalidContext's context was
      // malformed before any search, so there is no reach to report. A
      // depth-limit verdict below reads against these numbers — the
      // mechanism, visible.
      if (state.planResult.status == PlanStatus::kSuccess ||
          state.planResult.status == PlanStatus::kNoPlan) {
        ImGui::TextDisabled("search reach: maxSteps %zu · maxStates %zu",
                            state.planBounds.maxSteps,
                            state.planBounds.maxStates);
      }
      switch (state.planResult.status) {
        case PlanStatus::kSuccess: {
          if (state.planResult.plan.has_value()) {
            const Plan &plan = *state.planResult.plan;
            ImGui::TextDisabled("%zu step(s) · total cost %.2f",
                                plan.steps.size(),
                                static_cast<double>(plan.totalCost));
            for (std::size_t i = 0; i < plan.steps.size(); ++i) {
              const PlannedAction &step = plan.steps[i];
              const ActionDefinition *def =
                  state.session.world()->actions().get(step.action);
              const char *kind =
                  def != nullptr ? actionKindName(def->kind) : "<action>";
              std::string param = "-";
              if (const RoomParameter *p =
                      std::get_if<RoomParameter>(&step.parameter)) {
                param = roomNameOf(p->room);
              } else if (const DoorParameter *p =
                             std::get_if<DoorParameter>(&step.parameter)) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "door @%s edge %zu t=%.2f",
                              roomNameOf(p->door.room), p->door.edgeIndex,
                              static_cast<double>(p->door.t));
                param = buf;
              } else if (const EntityParameter *p =
                             std::get_if<EntityParameter>(&step.parameter)) {
                param = agentLabelOf(p->entity);
              }
              ImGui::BulletText("%zu. %s -> %s · cost %.2f", i + 1, kind,
                                param.c_str(),
                                static_cast<double>(step.cost));
            }
            if (!plan.assumptions.empty()) {
              std::string assumes;
              for (const Assumption &a : plan.assumptions) {
                if (!assumes.empty()) {
                  assumes += ", ";
                }
                assumes += std::string(agentLabelOf(a.entity)) + " @ " +
                           roomNameOf(a.room);
              }
              ImGui::TextDisabled("assumes: %s", assumes.c_str());
            }
          }
          break;
        }
        case PlanStatus::kNoPlan: {
          ImGui::TextDisabled("reason: %s",
                              noPlanReasonName(
                                  state.planResult.diagnostics.noPlan));
          // The depth-limit verdict reads as search-reach exhaustion (SIM-
          // 085): the caps above ended the search, not the goal being
          // unsatisfiable — the mechanism, named.
          if (state.planResult.diagnostics.noPlan ==
              NoPlanReason::kDepthLimit) {
            ImGui::TextDisabled(
                "search reach exhausted: the caps above ended the search");
          }
          const RoomId room = state.planResult.diagnostics.room;
          const EntityId entity = state.planResult.diagnostics.entity;
          if (room.valid()) {
            ImGui::TextDisabled("centre: %s", roomNameOf(room));
          }
          if (entity.valid()) {
            ImGui::TextDisabled("centre: %s", agentLabelOf(entity));
          }
          break;
        }
        case PlanStatus::kInvalidContext:
          ImGui::TextDisabled(
              "reason: %s",
              invalidContextReasonName(state.planResult.diagnostics.invalid));
          break;
      }
      ImGui::Checkbox("Show plan in viewport", &state.showPlanOverlay);
    }

    ImGui::TreePop();
  }

  // --- Decision pipeline (the buttons, in series) -----------------------------
  // The M2 decision chain as one linear pipeline: objectives enter via Issue
  // (player) or Generate (agent), then Collect -> Score -> Select -> Commit
  // decide among them. Each stage button is disabled until its turn comes (the
  // stage before it has produced its snapshot), so nothing can be pressed out
  // of sequence. Nothing executes (SIM-026-029's billing); the simulation runs
  // none of it automatically - the editor drives it.
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Decision pipeline (selected agent)",
                        ImGuiTreeNodeFlags_DefaultOpen)) {
    if (!hasSelection) {
      ImGui::TextDisabled("(select an agent in the Perception panel)");
    } else if (!placed) {
      ImGui::TextDisabled("(not placed)");
    } else if (!canAct) {
      ImGui::TextDisabled("Stale - Apply & compile to act");
    } else {
      const std::size_t selIndex =
          static_cast<std::size_t>(state.selectedAgent);

      // Gating, computed per frame:
      //  - targetOk: the configured objective's target is complete (Issue/Plan).
      //  - canCollect: there is something to evaluate - a held objective or a
      //    pooled candidate (flexible: Issue or Generate, or already held).
      bool targetOk = false;
      (void)buildTarget(targetOk);
      const ObjectiveSet *holdings = state.session.holdings(selIndex);
      const bool hasHoldings =
          holdings != nullptr && holdings->heldCount() > 0;
      const bool hasPool =
          !state.session.generatedCandidates(selIndex).empty();
      const bool canCollect = hasHoldings || hasPool;

      ImGui::TextDisabled("in order - each stage unlocks when the one before "
                          "it is done; pressing a stage invalidates the ones "
                          "downstream of it");

      // The pipeline table: one row per action, in series.
      if (ImGui::BeginTable("decision_pipeline", 3,
                            ImGuiTableFlags_Borders |
                                ImGuiTableFlags_Resizable |
                                ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthFixed,
                                100.0f);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed,
                                120.0f);
        ImGui::TableSetupColumn("Unlocks when / does",
                                ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        // Issue (player): adds the configured objective.
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("Add player");
        ImGui::TableSetColumnIndex(1);
        if (!targetOk) {
          ImGui::BeginDisabled();
        }
        if (ImGui::Button("Issue")) {
          bool ok = false;
          const ObjectiveTarget target = buildTarget(ok);
          if (ok) {
            ObjectiveId id{};
            const ObjectiveDefinition def{
                state.decisionObjectiveType, 0.0f, 0.0f,
                ObjectivePersistence::kPersistent};
            const ObjectiveInsertResult result =
                state.session.issueObjective(selIndex, def, target,
                                             state.issuePriority, id);
            state.statusMessage =
                std::string("objective: ") + insertResultName(result);
            if (result == ObjectiveInsertResult::kInserted) {
              // Holdings changed - the decision snapshots are stale.
              state.hasProbeSet = false;
              state.probeSet = ObjectiveCandidateSet{};
              state.hasProbeScores = false;
              state.probeScores = ObjectiveScoreSet{};
              state.probeContext.reset();
              state.hasProbeDecision = false;
              state.probeDecision = SelectionDecision{};
              state.hasProbeCommit = false;
              state.probeCommit = SelectionCommitResult::kFailed;
            }
          }
        }
        if (!targetOk) {
          ImGui::EndDisabled();
        }
        ImGui::TableSetColumnIndex(2);
        ImGui::TextDisabled("a valid target is set (config above)");

        // Generate (agent): the agent proposes an objective from beliefs.
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("Add agent");
        ImGui::TableSetColumnIndex(1);
        if (ImGui::Button("Generate")) {
          // Per-agent generation (this agent's rules over its own fresh
          // beliefs): it commits directly when the agent's set has room -
          // the pool is the overflow path - so holdings changed and every
          // downstream snapshot is stale.
          state.session.runGeneration(selIndex);
          state.probeGenerated = state.session.generatedCandidates(selIndex);
          state.hasProbeGenerated = true;
          state.hasProbeSet = false;
          state.probeSet = ObjectiveCandidateSet{};
          state.hasProbeScores = false;
          state.probeScores = ObjectiveScoreSet{};
          state.probeContext.reset();
          state.hasProbeDecision = false;
          state.probeDecision = SelectionDecision{};
          state.hasProbeCommit = false;
          state.probeCommit = SelectionCommitResult::kFailed;
          state.statusMessage =
              "generation ran - committed objectives appear in Objectives";
        }
        ImGui::TableSetColumnIndex(2);
        ImGui::TextDisabled(
            "always - this agent's rules run on its own fresh beliefs");

        // Collect: assembles the evaluation set.
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("1 Collect");
        ImGui::TableSetColumnIndex(1);
        if (!canCollect) {
          ImGui::BeginDisabled();
        }
        if (ImGui::Button("Collect")) {
          state.probeSet = state.session.collectCandidates(selIndex);
          state.hasProbeSet = true;
          state.hasProbeScores = false;
          state.probeScores = ObjectiveScoreSet{};
          state.probeContext.reset();
          state.hasProbeDecision = false;
          state.probeDecision = SelectionDecision{};
          state.hasProbeCommit = false;
          state.probeCommit = SelectionCommitResult::kFailed;
        }
        if (!canCollect) {
          ImGui::EndDisabled();
        }
        ImGui::TableSetColumnIndex(2);
        ImGui::TextDisabled("an objective exists (held or pooled)");

        // Score.
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("2 Score");
        ImGui::TableSetColumnIndex(1);
        if (!state.hasProbeSet) {
          ImGui::BeginDisabled();
        }
        if (ImGui::Button("Score")) {
          // SIM-084: through the selected agent's real decision context -
          // the staged probe answers what the turn's real decision sees.
          state.probeScores =
              state.session.scoreCandidates(selIndex, state.probeSet);
          // The context snapshot (SIM-084): the inputs and per-candidate
          // pulls the Score just resolved, captured at press time so the
          // readout matches the factor table it explains (the panel's
          // snapshot discipline — live reads would drift across a slider
          // drag or a Step turn). The pulls ride the session's accessor —
          // the same mirror the scoring uses — never re-derived here.
          ProbeContextSnapshot context;
          context.psychology = state.session.agentPsychology(selIndex);
          context.condition = state.session.agentCondition(selIndex);
          for (const ObjectiveEntry &entry : state.probeSet.held) {
            context.pulls.push_back(
                state.session.affinityPull(selIndex, entry.instance.target));
          }
          for (const ObjectiveCandidate &candidate :
               state.probeSet.generated) {
            context.pulls.push_back(
                state.session.affinityPull(selIndex, candidate.target));
          }
          state.probeContext = context;
          state.hasProbeScores = true;
          state.hasProbeDecision = false;
          state.probeDecision = SelectionDecision{};
          state.hasProbeCommit = false;
          state.probeCommit = SelectionCommitResult::kFailed;
        }
        if (!state.hasProbeSet) {
          ImGui::EndDisabled();
        }
        ImGui::TableSetColumnIndex(2);
        ImGui::TextDisabled(
            "Collect has run - scored through the agent's live state");

        // Select.
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("3 Select");
        ImGui::TableSetColumnIndex(1);
        if (!state.hasProbeScores) {
          ImGui::BeginDisabled();
        }
        if (ImGui::Button("Select")) {
          state.probeDecision =
              state.session.selectCandidates(state.probeSet,
                                             state.probeScores);
          state.hasProbeDecision = true;
          state.hasProbeCommit = false;
          state.probeCommit = SelectionCommitResult::kFailed;
        }
        if (!state.hasProbeScores) {
          ImGui::EndDisabled();
        }
        ImGui::TableSetColumnIndex(2);
        ImGui::TextDisabled("Score has run");

        // Commit.
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("4 Commit");
        ImGui::TableSetColumnIndex(1);
        if (!state.hasProbeDecision) {
          ImGui::BeginDisabled();
        }
        if (ImGui::Button("Commit")) {
          state.probeCommit =
              state.session.commitDecision(selIndex, state.probeDecision);
          state.hasProbeCommit = true;
          state.statusMessage = std::string("decision: ") +
                                commitResultName(state.probeCommit);
        }
        if (!state.hasProbeDecision) {
          ImGui::EndDisabled();
        }
        ImGui::TableSetColumnIndex(2);
        ImGui::TextDisabled("Select has run");

        // Run full chain: the shortcut (Collect -> Commit in one call).
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("Shortcut");
        ImGui::TableSetColumnIndex(1);
        if (ImGui::Button("Run full chain")) {
          // The core composition (SIM-023's per-agent chain): sweep ->
          // collect -> score -> select -> commit in one call. It commits
          // internally - the decision event lands in the turn log at the
          // next resolve, and (SIM-086) the pipeline record joins the
          // agent's why-log now - and the pre-chain snapshots describe the
          // world before it ran, so they drop.
          state.probeDecision = state.session.runDecisionChain(selIndex);
          state.hasProbeDecision = true;
          state.hasProbeGenerated = false;
          state.probeGenerated.clear();
          state.hasProbeSet = false;
          state.probeSet = ObjectiveCandidateSet{};
          state.hasProbeScores = false;
          state.probeScores = ObjectiveScoreSet{};
          state.probeContext.reset();
          state.hasProbeCommit = false;
          state.probeCommit = SelectionCommitResult::kFailed;
          state.statusMessage =
              "full chain ran - the event lands in the turn log, the "
              "record in the why-log";
        }
        ImGui::TableSetColumnIndex(2);
        ImGui::TextDisabled("always - Collect to Commit in one call");

        ImGui::EndTable();
      }

      // The readouts, gated per stage.
      if (state.hasProbeGenerated) {
        ImGui::Separator();
        if (state.probeGenerated.empty()) {
          ImGui::TextDisabled(
              "pooled: none - with a free slot the new objective commits "
              "straight into Objectives; the pool only fills when the set "
              "is full");
        } else {
          ImGui::TextDisabled("pooled: %zu candidate(s)",
                              state.probeGenerated.size());
          for (const ObjectiveCandidate &c : state.probeGenerated) {
            ImGui::BulletText(
                "%s · %s · priority %.2f · %s",
                generationRuleName(c.rule),
                objectiveTypeName(c.definition.type),
                static_cast<double>(c.priority), targetText(c.target).c_str());
          }
        }
      }
      if (state.hasProbeSet) {
        ImGui::TextDisabled("evaluation set: %zu held · %zu pooled",
                            state.probeSet.held.size(),
                            state.probeSet.generated.size());
      }
      if (state.hasProbeScores && state.hasProbeSet) {
        // Context readout (SIM-084): the agent-state inputs the staged
        // Score resolved - the "why was risk damped?" answers. From the
        // Score-press snapshot, so it matches the factor table it explains
        // (the panel's snapshot discipline - a live read would drift from
        // the snapshot across a slider drag or a Step turn). The strain
        // inputs (health/fatigue) show raw; the factor table below shows
        // what they did to the score (no editor-side re-derivation).
        ImGui::Separator();
        if (state.probeContext.has_value() &&
            state.probeContext->psychology.has_value() &&
            state.probeContext->condition.has_value()) {
          ImGui::TextDisabled(
              "context: fear fraction %.2f · health %d · fatigue %d",
              static_cast<double>(
                  state.probeContext->psychology->fearFraction),
              static_cast<int>(state.probeContext->condition->health),
              static_cast<int>(state.probeContext->condition->fatigue));
        } else if (state.probeContext.has_value() &&
                   state.probeContext->condition.has_value() &&
                   state.selectedAgent >= 0 &&
                   static_cast<std::size_t>(state.selectedAgent) <
                       placements.size() &&
                   placements[static_cast<std::size_t>(state.selectedAgent)]
                       .isThreat) {
          // The kind's honest read (SIM-106): threats have no fear — the
          // resolver reads the absent axis as 0 (the scoring's own
          // fail-safe, never a dressed-up fraction), and the condition
          // half rides like any agent's.
          ImGui::TextDisabled(
              "context: fear n/a (threat) · health %d · fatigue %d",
              static_cast<int>(state.probeContext->condition->health),
              static_cast<int>(state.probeContext->condition->fatigue));
        } else {
          // The session helpers' fail-safe contract: unreachable for a
          // placed, spawned agent, answered honestly if it ever happens.
          ImGui::TextDisabled("context: (fail-safe read)");
        }
        // Index-aligned with the set (the scorer's contract); the zipping
        // is defensive — the stage gating keeps the pair consistent. One
        // table: the candidate, then each factor's weighted contribution
        // (the score's own accounting, raw × weight — the six sum to the
        // total), then the total, then the per-candidate affinity pull the
        // Score resolved (SIM-084: from the Score-press snapshot, resolved
        // by the session's affinityPull - the same mirror the scoring
        // uses - so the readout and the factor table can never diverge.
        // nullopt ("-"): no relationship to consult, a non-entity target;
        // an absent pair is neutral - pull 0, the documented rule).
        auto pullAt = [&state](std::size_t index) -> std::optional<float> {
          if (state.probeContext.has_value() &&
              index < state.probeContext->pulls.size()) {
            return state.probeContext->pulls[index];
          }
          return std::nullopt;
        };
        if (ImGui::BeginTable("score_table", kUtilityFactorCount + 3,
                              ImGuiTableFlags_Borders |
                                  ImGuiTableFlags_Resizable |
                                  ImGuiTableFlags_SizingStretchProp)) {
          ImGui::TableSetupColumn("Candidate",
                                  ImGuiTableColumnFlags_WidthFixed, 140.0f);
          for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
            ImGui::TableSetupColumn(utilityFactorName(f),
                                    ImGuiTableColumnFlags_WidthStretch);
          }
          ImGui::TableSetupColumn("Total", ImGuiTableColumnFlags_WidthFixed,
                                  64.0f);
          ImGui::TableSetupColumn("Pull", ImGuiTableColumnFlags_WidthFixed,
                                  56.0f);
          ImGui::TableHeadersRow();

          auto scoreRow = [](const char *origin, const char *typeName,
                             const UtilityScore &score,
                             std::optional<float> pull) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%s %s", origin, typeName);
            char buf[32];
            for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
              ImGui::TableSetColumnIndex(static_cast<int>(f) + 1);
              std::snprintf(buf, sizeof(buf), "%.2f",
                            static_cast<double>(score.factors[f].weighted));
              ImGui::Text("%s", buf);
            }
            ImGui::TableSetColumnIndex(static_cast<int>(kUtilityFactorCount) +
                                       1);
            std::snprintf(buf, sizeof(buf), "%.3f",
                          static_cast<double>(score.total));
            ImGui::Text("%s", buf);
            ImGui::TableSetColumnIndex(static_cast<int>(kUtilityFactorCount) +
                                       2);
            if (pull.has_value()) {
              std::snprintf(buf, sizeof(buf), "%+.2f",
                            static_cast<double>(*pull));
              ImGui::Text("%s", buf);
            } else {
              ImGui::TextDisabled("-");
            }
          };

          for (std::size_t i = 0;
               i < state.probeSet.held.size() &&
               i < state.probeScores.held.size(); ++i) {
            scoreRow("held",
                     objectiveTypeName(
                         state.probeSet.held[i].instance.definition.type),
                     state.probeScores.held[i], pullAt(i));
          }
          for (std::size_t i = 0;
               i < state.probeSet.generated.size() &&
               i < state.probeScores.generated.size(); ++i) {
            scoreRow("pooled",
                     objectiveTypeName(
                         state.probeSet.generated[i].definition.type),
                     state.probeScores.generated[i],
                     pullAt(state.probeSet.held.size() + i));
          }
          ImGui::EndTable();
        }
      }
      if (state.hasProbeDecision) {
        ImGui::Separator();
        ImGui::Text("Decision: %s",
                    selectionReasonName(state.probeDecision.reason));
        if (state.probeDecision.incumbent.has_value()) {
          ImGui::TextDisabled("  incumbent %s · total %.3f",
                              objectiveIdText(*state.probeDecision.incumbent)
                                  .c_str(),
                              static_cast<double>(
                                  state.probeDecision.incumbentTotal));
        }
        if (state.probeDecision.challenger.has_value()) {
          const ObjectiveCandidate &c = *state.probeDecision.challenger;
          ImGui::TextDisabled(
              "  challenger %s (%s, priority %.2f) · total %.3f",
              objectiveTypeName(c.definition.type),
              generationRuleName(c.rule), static_cast<double>(c.priority),
              static_cast<double>(state.probeDecision.challengerTotal));
        }
        ImGui::TextDisabled("  margin %.2f",
                            static_cast<double>(state.probeDecision.margin));
      }
      if (state.hasProbeCommit) {
        ImGui::TextDisabled("commit: %s",
                            commitResultName(state.probeCommit));
      }
    }
    ImGui::TreePop();
  }

  // --- Why-log (SIM-086) ------------------------------------------------------
  // The SIM-029 diagnostics store read through the session's snapshot: what
  // the pipeline *actually did* - the records beside the turn log's events.
  // Per-selected-agent like the Objectives section, queried per frame (the
  // holdings posture - the store is the source of truth; the session answers
  // a value copy, safe to hold across frames). Every rendered field traces
  // to a record member - no editor-side re-derivation (the pull column is
  // the public relationshipAffinityPull over the record's own resolved
  // relationship, the one blessed computation).
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Why-log (selected agent)", 0)) {
    ImGui::TextDisabled(
        "the turn log carries the decision events; the why-log carries the "
        "reasons beside them - what the pipeline actually did, newest-first");
    if (!hasSelection) {
      ImGui::TextDisabled("(select an agent in the Perception panel)");
    } else {
      const std::size_t selIndex =
          static_cast<std::size_t>(state.selectedAgent);
      const std::vector<DiagnosticRecord> records =
          state.session.diagnosticsFor(selIndex);
      if (records.empty()) {
        // The hint is honest per placement state: an unspawned selection
        // records nothing from stepping or the chain (the write guard), so
        // it reads the flag instead of promising records that never come.
        // A threat reads its own honest empty (SIM-106): the diagnostics
        // store is character-keyed until SIM-066, so a threat's why-log
        // stays empty by construction — the panel says so rather than
        // promising records that never come.
        if (placements[selIndex].isThreat) {
          ImGui::TextDisabled(
              "(threats record no diagnostics - the store is "
              "character-keyed until SIM-066)");
        } else if (placed) {
          ImGui::TextDisabled(
              "(no records yet - step a turn or run the chain)");
        } else {
          ImGui::TextDisabled("(placement not spawned - no records)");
        }
      }

      // The selection record's full shape: collection, scores, context,
      // suppressions, decision, commit - the whole decision in one value,
      // rendered field by field. rowIndex scopes the score table's id: two
      // same-label sibling records (two identical decisions in one turn -
      // indistinguishable rows, shared tree-node state by content) keep
      // their details' tables distinct. The trade is cosmetic: a prepended
      // record shifts every row's index and resets that table's column
      // widths - the open state, which must follow the record, is the
      // label's, never this.
      auto drawSelectionDetail = [&targetText](const SelectionDiagnostics &sel,
                                               std::size_t rowIndex) {
        // --- Collection: what was considered - and what wasn't, and why ---
        const CollectionRecord &col = sel.collection;
        std::string swept;
        for (const ObjectiveId id : col.sweptInvalid) {
          if (!swept.empty()) {
            swept += ", ";
          }
          swept += objectiveIdText(id);
        }
        ImGui::TextDisabled(
            "collection: %zu evaluated · %zu swept · %zu held excluded · "
            "%zu pooled excluded",
            col.evaluated.size(), col.sweptInvalid.size(),
            col.excludedHeld.size(), col.excludedGenerated.size());
        ImGui::TextDisabled("swept invalid: %s",
                            swept.empty() ? "none" : swept.c_str());
        for (std::size_t i = 0; i < col.evaluated.size(); ++i) {
          const EvaluatedEntry &entry = col.evaluated[i];
          if (entry.generated && entry.candidate.has_value()) {
            const ObjectiveCandidate &c = *entry.candidate;
            ImGui::BulletText(
                "evaluated %zu: pooled %s · rule %s · priority %.2f · "
                "target %s",
                i, objectiveTypeName(c.definition.type),
                generationRuleName(c.rule),
                static_cast<double>(c.priority), targetText(c.target).c_str());
          } else if (entry.heldId.has_value()) {
            ImGui::BulletText(
                "evaluated %zu: held %s (%s)", i,
                objectiveIdText(*entry.heldId).c_str(),
                entry.slot.has_value() &&
                            *entry.slot == ObjectiveSlot::kPrimary
                        ? "primary"
                        : "secondary");
          } else {
            // Defensive: the kind/payload invariant is by construction; a
            // breached entry still renders honestly.
            ImGui::TextDisabled("evaluated %zu: (no identity)", i);
          }
        }
        for (const ExcludedHeld &ex : col.excludedHeld) {
          std::string verdict;
          if (ex.validity.has_value()) {
            verdict = std::string(" · verdict: ") +
                      objectiveValidityName(*ex.validity);
          }
          ImGui::TextDisabled(
              "  excluded held: %s %s · %s%s",
              objectiveTypeName(ex.entry.instance.definition.type),
              objectiveIdText(ex.entry.instance.id).c_str(),
              collectionFilterReasonName(ex.reason), verdict.c_str());
        }
        for (const ExcludedGenerated &ex : col.excludedGenerated) {
          ImGui::TextDisabled(
              "  excluded pooled: %s · rule %s · %s · target %s",
              objectiveTypeName(ex.candidate.definition.type),
              generationRuleName(ex.candidate.rule),
              collectionFilterReasonName(ex.reason),
              targetText(ex.candidate.target).c_str());
        }

        // --- Scores: the per-factor breakdown, the staged probe's table
        // shape reused. Cells are the FactorTerm's own accounting - raw ×
        // weight = weighted, all three read from the member (the scorer's
        // single multiply; no editor-side arithmetic) - and the six weighted
        // values sum to the total (the enum-order fact, core contract).
        // Rows zip the mirror's three index-aligned vectors defensively
        // (the record assembles them aligned; the zip is honesty, not
        // trust). The pull column is the public relationshipAffinityPull
        // over the record's own resolved relationship.
        if (!sel.scores.empty()) {
          ImGui::PushID(static_cast<int>(rowIndex));
          if (ImGui::BeginTable("whylog_scores", kUtilityFactorCount + 3,
                                ImGuiTableFlags_Borders |
                                    ImGuiTableFlags_Resizable |
                                    ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Candidate",
                                    ImGuiTableColumnFlags_WidthFixed, 140.0f);
            for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
              ImGui::TableSetupColumn(utilityFactorName(f),
                                      ImGuiTableColumnFlags_WidthStretch);
            }
            ImGui::TableSetupColumn("Total", ImGuiTableColumnFlags_WidthFixed,
                                    64.0f);
            ImGui::TableSetupColumn("Pull", ImGuiTableColumnFlags_WidthFixed,
                                    56.0f);
            ImGui::TableHeadersRow();
            for (std::size_t i = 0; i < sel.collection.evaluated.size() &&
                                      i < sel.scores.size();
                 ++i) {
              const EvaluatedEntry &entry = sel.collection.evaluated[i];
              const UtilityScore &score = sel.scores[i];
              ImGui::TableNextRow();
              ImGui::TableSetColumnIndex(0);
              if (entry.generated && entry.candidate.has_value()) {
                ImGui::Text("pooled %s",
                            objectiveTypeName(
                                entry.candidate->definition.type));
              } else if (entry.heldId.has_value()) {
                ImGui::Text("held %s",
                            objectiveIdText(*entry.heldId).c_str());
              } else {
                ImGui::TextDisabled("entry %zu", i);
              }
              char buf[48];
              for (std::size_t f = 0; f < kUtilityFactorCount; ++f) {
                ImGui::TableSetColumnIndex(static_cast<int>(f) + 1);
                std::snprintf(buf, sizeof(buf), "%.2f × %.2f = %.2f",
                              static_cast<double>(score.factors[f].raw),
                              static_cast<double>(score.factors[f].weight),
                              static_cast<double>(score.factors[f].weighted));
                ImGui::Text("%s", buf);
              }
              ImGui::TableSetColumnIndex(static_cast<int>(kUtilityFactorCount) +
                                         1);
              std::snprintf(buf, sizeof(buf), "%.3f",
                            static_cast<double>(score.total));
              ImGui::Text("%s", buf);
              ImGui::TableSetColumnIndex(static_cast<int>(kUtilityFactorCount) +
                                         2);
              if (i < sel.towardTargets.size()) {
                std::snprintf(buf, sizeof(buf), "%+.2f",
                              static_cast<double>(relationshipAffinityPull(
                                  sel.towardTargets[i])));
                ImGui::Text("%s", buf);
              } else {
                ImGui::TextDisabled("-");
              }
            }
            ImGui::EndTable();
          }
          ImGui::PopID();
        }

        // --- Context: the resolved inputs the scoring ran under (the
        // record's own resolved values - the SIM-084 context row's fields,
        // now from the record, extended to attributes and personality).
        ImGui::TextDisabled(
            "context: fear fraction %.2f · health %d · fatigue %d",
            static_cast<double>(sel.context.fearFraction),
            static_cast<int>(
                sel.context.condition.get(PhysicalDimension::kHealth)),
            static_cast<int>(
                sel.context.condition.get(PhysicalDimension::kFatigue)));
        std::string attrs;
        for (std::size_t i = 0; i < kAttributeCount; ++i) {
          if (i > 0) {
            attrs += " · ";
          }
          attrs += kAttributeLabel[i];
          attrs += " ";
          attrs += std::to_string(static_cast<int>(
              sel.context.attributes.get(kAllAttributes[i])));
        }
        ImGui::TextWrapped("attributes (%d-%d): %s",
                           static_cast<int>(kMinAttributeValue),
                           static_cast<int>(kMaxAttributeValue), attrs.c_str());
        std::string traits;
        for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
          if (i > 0) {
            traits += " · ";
          }
          traits += kTraitLabel[i];
          traits += " ";
          traits += std::to_string(static_cast<int>(sel.context.personality.get(
              kAllPersonalityTraits[i])));
        }
        ImGui::TextWrapped("traits (%d..%d): %s",
                           static_cast<int>(kMinPersonalityTendency),
                           static_cast<int>(kMaxPersonalityTendency),
                           traits.c_str());
        // The per-candidate relationship values the chain resolved -
        // index-aligned with the evaluated entries (the mirror contract);
        // an absent pair is neutral (the documented rule), and the pull it
        // exerts reads in the table's Pull column above.
        ImGui::TextDisabled(
            "per-candidate relationships (index-aligned with the evaluated "
            "entries; an absent pair reads neutral):");
        for (std::size_t i = 0; i < sel.towardTargets.size(); ++i) {
          std::string identity = "entry " + std::to_string(i);
          if (i < col.evaluated.size()) {
            const EvaluatedEntry &entry = col.evaluated[i];
            if (entry.generated && entry.candidate.has_value()) {
              identity = std::string("pooled ") +
                         objectiveTypeName(entry.candidate->definition.type);
            } else if (entry.heldId.has_value()) {
              identity = "held " + objectiveIdText(*entry.heldId);
            }
          }
          std::string dims;
          for (std::size_t d = 0; d < kRelationshipDimensionCount; ++d) {
            if (d > 0) {
              dims += " · ";
            }
            dims += relationshipDimensionName(kAllRelationshipDimensions[d]);
            dims += " ";
            dims += std::to_string(static_cast<int>(sel.towardTargets[i]
                                                        .get(kAllRelationshipDimensions[d])));
          }
          ImGui::TextWrapped("%s: %s", identity.c_str(), dims.c_str());
        }

        // --- Suppressed: the same-type declines (selection-side).
        if (sel.suppressed.empty()) {
          ImGui::TextDisabled("suppressed: none");
        }
        for (const SuppressedCandidate &sup : sel.suppressed) {
          ImGui::TextDisabled(
              "suppressed: %s · rule %s · priority %.2f · against held %s",
              objectiveTypeName(sup.candidate.definition.type),
              generationRuleName(sup.candidate.rule),
              static_cast<double>(sup.candidate.priority),
              objectiveIdText(sup.matchedHeld).c_str());
        }

        // --- The decision and the commit outcome (the record never claims
        // a commit the manager rejected).
        ImGui::Text("decision: %s",
                    selectionReasonName(sel.decision.reason));
        if (sel.decision.incumbent.has_value()) {
          ImGui::TextDisabled("  incumbent %s · total %.3f",
                              objectiveIdText(*sel.decision.incumbent).c_str(),
                              static_cast<double>(sel.decision.incumbentTotal));
        }
        if (sel.decision.challenger.has_value()) {
          const ObjectiveCandidate &c = *sel.decision.challenger;
          ImGui::TextDisabled(
              "  challenger %s (%s, priority %.2f) · total %.3f",
              objectiveTypeName(c.definition.type),
              generationRuleName(c.rule),
              static_cast<double>(c.priority),
              static_cast<double>(sel.decision.challengerTotal));
        }
        ImGui::TextDisabled("  margin %.2f",
                            static_cast<double>(sel.decision.margin));
        ImGui::TextDisabled("commit: %s",
                            commitResultName(sel.commit));
      };

      // SIM-087: the five remaining kinds render flat - the record's own
      // payload fields, one line each, every field a member read (the name
      // tables above give the closed reasons; nothing is re-derived). The
      // kind/payload invariant is by construction, so each renderer reads
      // only its own kind's payload.
      auto drawHoldDetail = [](const HoldRecord &hold) {
        ImGui::TextDisabled("suspended primary: %s",
                            objectiveIdText(hold.suspendedPrimary).c_str());
      };

      auto drawReconciliationDetail =
          [](const PlanReconciliationRecord &plan) {
            if (plan.primary.has_value()) {
              ImGui::TextDisabled("primary: %s",
                                  objectiveIdText(*plan.primary).c_str());
            }
            ImGui::TextDisabled("outcome: %s",
                                reconciliationOutcomeName(plan.outcome));
            // The validity verdict rides the engaged rows only, and its
            // payloads are meaningful per verdict (PlanValidityCheck's own
            // contract): the stale assumption's index, the invalid objective's
            // world-lens verdict.
            if (plan.validity.has_value()) {
              const PlanValidityCheck &check = *plan.validity;
              std::string line =
                  std::string("validity: ") + planValidityName(check.validity);
              if (check.validity == PlanValidity::kStaleAssumption) {
                line += " · assumption #" +
                        std::to_string(static_cast<unsigned long long>(
                            check.assumption));
              }
              if (check.validity == PlanValidity::kObjectiveInvalid) {
                line += std::string(" · objective: ") +
                        objectiveValidityName(check.objective);
              }
              ImGui::TextDisabled("%s", line.c_str());
            }
            if (plan.replan.has_value()) {
              ImGui::TextDisabled("replan: %s",
                                  planReplanResultName(*plan.replan));
            }
          };

      auto drawPlanFailureDetail = [](const PlanFailureRecord &failure) {
        ImGui::TextDisabled("objective: %s",
                            objectiveIdText(failure.objective).c_str());
        ImGui::TextDisabled("reason: %s",
                            planFailureReasonName(failure.reason));
        // The planner's sub-reason rides the record only for its reason
        // class (the event's own pairing) - render it exactly there, never
        // for a reason class it does not belong to.
        if (failure.reason == PlanFailureReason::kPlannerNoPlan) {
          ImGui::TextDisabled("no plan: %s", noPlanReasonName(failure.noPlan));
        }
        if (failure.reason == PlanFailureReason::kPlannerInvalidContext) {
          ImGui::TextDisabled("invalid context: %s",
                              invalidContextReasonName(failure.invalidContext));
        }
      };

      auto drawActionInterruptedDetail =
          [](const ActionInterruptRecord &interrupted) {
            ImGui::TextDisabled("action: %s",
                                actionIdText(interrupted.action).c_str());
            ImGui::TextDisabled("reason: %s",
                                actionInterruptReasonName(interrupted.reason));
          };

      auto drawActionFailedDetail = [](const ActionFailedRecord &failed) {
        ImGui::TextDisabled("action: %s", actionIdText(failed.action).c_str());
        ImGui::TextDisabled("reason: %s",
                            actionFailureReasonName(failed.reason));
      };

      auto drawShareDetail = [](const ShareRecord &share) {
        ImGui::TextDisabled("content: %s", contentKindName(share.content));
        ImGui::TextDisabled("subject: %s", entityIdText(share.subject).c_str());
        ImGui::TextDisabled("receiver: %s",
                            entityIdText(share.receiver).c_str());
        ImGui::TextDisabled("%s", share.admitted ? "admitted" : "withheld");
        if (!share.admitted) {
          ImGui::TextDisabled("reason: %s",
                              shareWithholdReasonName(share.reason));
        }
      };

      // One row per record, newest-first (the snapshot's own order). The
      // row's label carries the record's identity - agent-scoped by the
      // PushID below, then time, kind and the one-line summary - so imgui's
      // own per-id state tracks the expansion across frames, appends and
      // selection changes (a row's open state follows the record's content,
      // never its display position - a later append cannot shift it onto
      // the wrong record). SIM-087: every kind with its payload engaged
      // expands into its flat detail above; the timeline reads in the
      // store's order - phase-4 decision records then phase-5 outcome
      // records, newest-first - so a turn's trace is coherent.
      ImGui::PushID(static_cast<int>(selIndex));
      for (std::size_t i = 0; i < records.size(); ++i) {
        const DiagnosticRecord &record = records[i];
        char head[40];
        std::snprintf(head, sizeof(head), "t=%llds",
                      static_cast<long long>(
                          record.time.time_since_epoch().count()));
        std::string label =
            std::string(head) + " · " + diagnosticKindName(record.kind);
        switch (record.kind) {
          case DiagnosticKind::kSelection:
            if (record.selection.has_value()) {
              label += " · ";
              label += selectionReasonName(record.selection->decision.reason);
              label += " · ";
              label += commitResultName(record.selection->commit);
            }
            break;
          case DiagnosticKind::kHold:
            if (record.hold.has_value()) {
              label += " · suspended ";
              label += objectiveIdText(record.hold->suspendedPrimary);
            }
            break;
          case DiagnosticKind::kPlanReconciliation:
            if (record.plan.has_value()) {
              label += " · ";
              label += reconciliationOutcomeName(record.plan->outcome);
              if (record.plan->primary.has_value()) {
                label += " · primary ";
                label += objectiveIdText(*record.plan->primary);
              }
            }
            break;
          case DiagnosticKind::kPlanFailure:
            if (record.planFailure.has_value()) {
              label += " · ";
              label += planFailureReasonName(record.planFailure->reason);
              label += " · objective ";
              label += objectiveIdText(record.planFailure->objective);
            }
            break;
          case DiagnosticKind::kActionInterrupted:
            if (record.actionInterrupted.has_value()) {
              label += " · ";
              label += actionInterruptReasonName(record.actionInterrupted->reason);
              label += " · action ";
              label += actionIdText(record.actionInterrupted->action);
            }
            break;
          case DiagnosticKind::kActionFailed:
            if (record.actionFailed.has_value()) {
              label += " · ";
              label += actionFailureReasonName(record.actionFailed->reason);
              label += " · action ";
              label += actionIdText(record.actionFailed->action);
            }
            break;
          case DiagnosticKind::kShare:
            if (record.share.has_value()) {
              label += " · ";
              label += contentKindName(record.share->content);
              label += record.share->admitted ? " · shared" : " · withheld";
              if (!record.share->admitted) {
                label += ": ";
                label += shareWithholdReasonName(record.share->reason);
              }
              label += " · subject ";
              label += entityIdText(record.share->subject);
              label += " · receiver ";
              label += entityIdText(record.share->receiver);
            }
            break;
        }
        // SIM-087: every kind with its payload engaged expands into its
        // flat detail; a breached record - the kind/payload invariant says
        // impossible - still renders its label as a bullet rather than
        // vanish. The tree node's open state follows the label (the record's
        // content), scoped by the PushID above.
        bool expanded = false;
        switch (record.kind) {
          case DiagnosticKind::kSelection:
            if (record.selection.has_value()) {
              expanded = ImGui::TreeNodeEx(label.c_str());
              if (expanded) {
                drawSelectionDetail(*record.selection, i);
                ImGui::TreePop();
              }
            }
            break;
          case DiagnosticKind::kHold:
            if (record.hold.has_value()) {
              expanded = ImGui::TreeNodeEx(label.c_str());
              if (expanded) {
                drawHoldDetail(*record.hold);
                ImGui::TreePop();
              }
            }
            break;
          case DiagnosticKind::kPlanReconciliation:
            if (record.plan.has_value()) {
              expanded = ImGui::TreeNodeEx(label.c_str());
              if (expanded) {
                drawReconciliationDetail(*record.plan);
                ImGui::TreePop();
              }
            }
            break;
          case DiagnosticKind::kPlanFailure:
            if (record.planFailure.has_value()) {
              expanded = ImGui::TreeNodeEx(label.c_str());
              if (expanded) {
                drawPlanFailureDetail(*record.planFailure);
                ImGui::TreePop();
              }
            }
            break;
          case DiagnosticKind::kActionInterrupted:
            if (record.actionInterrupted.has_value()) {
              expanded = ImGui::TreeNodeEx(label.c_str());
              if (expanded) {
                drawActionInterruptedDetail(*record.actionInterrupted);
                ImGui::TreePop();
              }
            }
            break;
          case DiagnosticKind::kActionFailed:
            if (record.actionFailed.has_value()) {
              expanded = ImGui::TreeNodeEx(label.c_str());
              if (expanded) {
                drawActionFailedDetail(*record.actionFailed);
                ImGui::TreePop();
              }
            }
            break;
          case DiagnosticKind::kShare:
            if (record.share.has_value()) {
              expanded = ImGui::TreeNodeEx(label.c_str());
              if (expanded) {
                drawShareDetail(*record.share);
                ImGui::TreePop();
              }
            }
            break;
        }
        if (!expanded) {
          ImGui::BulletText("%s", label.c_str());
        }
      }
      ImGui::PopID();
    }
    ImGui::TreePop();
  }

  // --- Action vocabulary ------------------------------------------------------
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Action vocabulary", 0)) {
    const auto &defs = state.session.world()->actions().definitions();
    if (defs.empty()) {
      ImGui::TextDisabled("(registry empty)");
    }
    for (const auto &[id, def] : defs) {
      ImGui::BulletText("#%llu · %s · cost %.2f · dur %lds",
                        static_cast<unsigned long long>(id.raw()),
                        actionKindName(def.kind),
                        static_cast<double>(def.estimatedCost),
                        static_cast<long>(def.estimatedDuration.count()));
    }
    ImGui::TreePop();
  }
}

// ---------------------------------------------------------------------------
// State panel (SIM-078)
// ---------------------------------------------------------------------------

void drawStatePanel(AppState &state) {
  // The face of M3: the selected agent's live state, the dynamics SIM-077
  // made readable, readable by eye. Four sections — Psychology, Condition,
  // Relationships, Authored — all queried per frame through SIM-077's
  // session helpers (never cached), so every readout traces to a public
  // query and none is re-derived here. Pure inspection: nothing in this
  // panel writes, so the selection is never gated and reads fail safe
  // against a stale buffer like the rest of the simulation view. The
  // no-selection and no-world states are facts, not errors (the
  // holdings-panel precedent).
  //
  // Rendered strings stay ASCII plus the middle dot (the default font
  // covers ASCII + Latin-1 only — an em dash would render as a fallback
  // glyph; the same rule the perception header's "·" already follows).

  if (!state.compiled) {
    ImGui::TextDisabled("not compiled - Apply & compile to read an agent's\n"
                        "live state (Psychology, Condition, Relationships,\n"
                        "Authored).");
    return;
  }

  const auto &placements = state.session.placements();
  const bool hasSelection =
      state.selectedAgent >= 0 &&
      state.selectedAgent < static_cast<int>(placements.size());
  if (!hasSelection) {
    ImGui::Text("State   ·   no agent selected");
    ImGui::TextDisabled("(pick an agent in the Perception panel's Agents\n"
                        "list - this panel only reads; it never writes)");
    return;
  }

  const std::size_t selIndex = static_cast<std::size_t>(state.selectedAgent);
  const AgentPlacement &sel = placements[selIndex];
  // The kind rides the header (SIM-106), the inspector's convention.
  ImGui::Text("State   ·   %s (%s)",
              sel.label.empty() ? "<agent>" : sel.label.c_str(),
              sel.isThreat ? "threat" : "agent");

  // The spawn guard is kind-aware (SIM-106): a threat placement spawns on
  // its own token — the character token stays invalid by construction, so
  // checking it would read a spawned threat as "not placed".
  const EntityId liveToken = sel.isThreat
                                 ? static_cast<EntityId>(sel.threat)
                                 : static_cast<EntityId>(sel.character);
  if (!sel.spawned || !liveToken.valid()) {
    // A fact, not an error: the placement exists but never spawned into
    // the world, so there is no live state to read — the helpers answer
    // nullopt/empty for exactly this, and the panel says so rather than
    // pretending the read failed.
    ImGui::TextDisabled("(not placed - no live state to read)");
    if (!sel.error.empty()) {
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.38f, 1.0f));
      ImGui::TextWrapped("    %s", sel.error.c_str());
      ImGui::PopStyleColor();
    }
    return;
  }

  // --- Psychology -----------------------------------------------------------
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Psychology", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (sel.isThreat) {
      // The kind's honest answer (SIM-106): threats have no psychology —
      // the component genuinely does not exist for the kind, so the
      // readout says so rather than dressing up a zero.
      ImGui::TextDisabled("(threats have no psychology)");
    } else if (const auto psych = state.session.agentPsychology(selIndex)) {
      // The value and its fraction: the readout carries both (the
      // fraction is the decision seam's resolver's own arithmetic — the
      // panel shows what the helper answers, it does not recompute it).
      // The scale cap is the public constant, read from its source — the
      // same honesty rule as the condition gates below.
      ImGui::Text("Fear   %d / %d   ·   fraction %.2f",
                  static_cast<int>(psych->fear),
                  static_cast<int>(kMaxPsychologyValue),
                  static_cast<double>(psych->fearFraction));
    } else {
      // The helper's fail-safe contract: unreachable for a spawned
      // character in practice, answered honestly if it ever happens.
      ImGui::TextDisabled("(no live psychology - fail-safe read)");
    }
    ImGui::TreePop();
  }

  // --- Condition -------------------------------------------------------------
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Condition", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (const auto cond = state.session.agentCondition(selIndex)) {
      // The action gates marked in place — the public constants themselves
      // (physical_condition.hpp; the same honesty argument as the
      // perception-range circle: the gates the sim actually applies, read
      // from their source, never re-typed here).
      const int health = static_cast<int>(cond->health);
      const int fatigue = static_cast<int>(cond->fatigue);
      ImGui::Text("Health    %3d / %d   ·   action gate: >= %d", health,
                  static_cast<int>(kMaxConditionValue),
                  static_cast<int>(kMinHealthForAction));
      if (health < static_cast<int>(kMinHealthForAction)) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.38f, 1.0f));
        ImGui::TextWrapped("    below the gate - gated actions cannot start");
        ImGui::PopStyleColor();
      }
      ImGui::Text("Fatigue   %3d / %d   ·   action gate: <  %d", fatigue,
                  static_cast<int>(kMaxConditionValue),
                  static_cast<int>(kMaxFatigueForAction));
      if (fatigue >= static_cast<int>(kMaxFatigueForAction)) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.38f, 1.0f));
        ImGui::TextWrapped("    at or above the gate - gated actions cannot start");
        ImGui::PopStyleColor();
      }
    } else {
      ImGui::TextDisabled("(no live condition - fail-safe read)");
    }
    ImGui::TreePop();
  }

  // --- Concealment (SIM-045/106) -----------------------------------------------
  // The hidden flag when the agent carries the component — the kHide
  // action's write and the detection gate's read (SIM-045). A null answer
  // means the agent has no ConcealmentState at all (the component does not
  // exist for it): the readout says nothing rather than dressing up a
  // false. Both kinds ride — a threat's hide is the concealment story the
  // search contest reads.
  if (state.session.world() != nullptr) {
    if (const ConcealmentState *conceal =
            findConcealment(*state.session.world(), liveToken)) {
      ImGui::Separator();
      if (ImGui::TreeNodeEx("Concealment", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (conceal->hidden) {
          ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.75f, 0.95f, 1.0f));
          ImGui::Text("hidden - excluded from same-room vision detection");
          ImGui::PopStyleColor();
        } else {
          ImGui::Text("visible");
        }
        ImGui::TreePop();
      }
    }
  }

  // --- Relationships -----------------------------------------------------------
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Relationships", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (sel.isThreat) {
      // The kind's honest answer (SIM-106): only characters hold
      // relationships. Threats ride as targets — the outgoing readout a
      // character's inspector carries is where they show up.
      ImGui::TextDisabled("(threats do not hold relationships - characters only)");
    } else {
      // One entry per other spawned placement, in placement-index order —
      // the complete picture, queried per frame. An absent pair answers
      // neutral (the library's lazy-entry fill: absence *is* neutral), so
      // every pair reads, materialised or not.
      ImGui::TextDisabled("(outgoing, per other agent; an unwritten pair reads neutral)");
      const auto rels = state.session.agentRelationships(selIndex);
      if (rels.empty()) {
        ImGui::TextDisabled("(no other placed agents)");
      }
      for (const AgentRelationshipReadout &rel : rels) {
        // The target's label comes from its placement (the readout carries
        // the index and the live token); bounds-checked — a held copy's
        // index can in principle go stale across a removeAgent re-index,
        // and honesty is cheap.
        const char *targetLabel = "<agent>";
        if (rel.targetPlacement < placements.size()) {
          const AgentPlacement &t = placements[rel.targetPlacement];
          if (!t.label.empty()) {
            targetLabel = t.label.c_str();
          }
        }
        std::string dims;
        for (std::size_t d = 0; d < kRelationshipDimensionCount; ++d) {
          if (d > 0) {
            dims += " · ";
          }
          dims += relationshipDimensionName(kAllRelationshipDimensions[d]);
          dims += " ";
          dims += std::to_string(rel.values[d]);
        }
        // The target's kind tag (SIM-106): a threat target reads as one —
        // bounds-checked like the label above (a held copy's index can in
        // principle go stale across a removeAgent re-index).
        const bool targetIsThreat =
            rel.targetPlacement < placements.size() &&
            placements[rel.targetPlacement].isThreat;
        ImGui::Text("toward %s%s", targetLabel,
                    targetIsThreat ? " (threat)" : "");
        ImGui::TextWrapped("    %s", dims.c_str());
      }
    }
    ImGui::TreePop();
  }

  // --- Authored ------------------------------------------------------------------
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Authored", ImGuiTreeNodeFlags_DefaultOpen)) {
    // The definition the agent was placed from, and the definition's
    // properties as the current world's catalog holds them. An Observer
    // agent (no authored definition — SIM-074's fallback) answers the
    // neutral properties the Observer definition carries, until a
    // definition is authored and the agent re-spawns from it.
    if (sel.isThreat) {
      // The threat kind (SIM-106): the definition pool is the read source
      // — the spec the threat spawned from (the session's copy; edits land
      // at the next compile, matching the world's own cadence). Threats
      // carry attributes, capabilities, senses and the attack — no
      // personality half (the character readout's shape does not apply).
      const auto &threatDefs = state.session.threatDefinitions();
      const bool hasDef = sel.definition < threatDefs.size() &&
                          !threatDefs[sel.definition].deleted;
      ImGui::TextDisabled("from definition: %s (threat)",
                          hasDef ? threatDefs[sel.definition].name.c_str() : "?");
      if (hasDef) {
        const ThreatDefinitionSpec &spec = threatDefs[sel.definition];
        std::string attrs;
        for (std::size_t i = 0; i < kAttributeCount; ++i) {
          if (i > 0) {
            attrs += " · ";
          }
          attrs += kAttributeLabel[i];
          attrs += " ";
          attrs += std::to_string(static_cast<int>(spec.attributes.get(kAllAttributes[i])));
        }
        ImGui::TextWrapped("Attributes (%d-%d): %s",
                           static_cast<int>(kMinAttributeValue),
                           static_cast<int>(kMaxAttributeValue),
                           attrs.c_str());
        std::string caps;
        if (spec.capabilities.canAttack) {
          caps += "attack · ";
        }
        if (spec.capabilities.canHide) {
          caps += "hide · ";
        }
        if (spec.capabilities.canRetreat) {
          caps += "retreat · ";
        }
        if (spec.capabilities.canSearch) {
          caps += "search · ";
        }
        if (spec.capabilities.canGuard) {
          caps += "guard";
        }
        ImGui::TextWrapped("Capabilities: %s",
                           caps.empty() ? "(none)" : caps.c_str());
        std::string senses;
        if (spec.senses.vision) {
          senses += "vision ";
          senses += std::to_string(static_cast<double>(spec.senses.visionRange));
          senses += "m";
        }
        if (spec.senses.hearing) {
          if (!senses.empty()) {
            senses += " · ";
          }
          senses += "hearing ";
          senses +=
              std::to_string(static_cast<double>(spec.senses.hearingRange));
          senses += "m";
        }
        ImGui::TextWrapped("Senses: %s",
                           senses.empty() ? "(none)" : senses.c_str());
        ImGui::Text("Attack: %d damage · %.0f%% accuracy",
                    static_cast<int>(spec.attack.damage),
                    static_cast<double>(spec.attack.accuracy) * 100.0);
      }
    } else {
      ImGui::TextDisabled("from definition: %s",
                          characterDefinitionName(
                              state.session.characterDefinitions(), sel));
      if (const auto authored = state.session.agentAuthoredProperties(selIndex)) {
        std::string attrs;
        for (std::size_t i = 0; i < kAttributeCount; ++i) {
          if (i > 0) {
            attrs += " · ";
          }
          attrs += kAttributeLabel[i];
          attrs += " ";
          attrs += std::to_string(static_cast<int>(authored->attributes[i]));
        }
        ImGui::TextWrapped("Attributes (%d-%d): %s",
                           static_cast<int>(kMinAttributeValue),
                           static_cast<int>(kMaxAttributeValue),
                           attrs.c_str());
        std::string traits;
        for (std::size_t i = 0; i < kPersonalityTraitCount; ++i) {
          if (i > 0) {
            traits += " · ";
          }
          traits += kTraitLabel[i];
          traits += " ";
          traits += std::to_string(static_cast<int>(authored->personality[i]));
        }
        ImGui::TextWrapped("Traits (%d..%d): %s",
                           static_cast<int>(kMinPersonalityTendency),
                           static_cast<int>(kMaxPersonalityTendency),
                           traits.c_str());
      } else {
        ImGui::TextDisabled("(no authored properties - fail-safe read)");
      }
    }
    ImGui::TreePop();
  }
}

} // namespace

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

int runApp(const std::string &loadPath, const std::string &scenarioPath) {
  // --- GLFW -----------------------------------------------------------------
  if (!glfwInit()) {
    std::fprintf(stderr, "blueprint_editor: glfwInit failed\n");
    return 1;
  }

  // --- NFDe (native file dialogs) ---------------------------------------------
  // A failed init is not fatal: the editor still runs, File > Open
  // Blueprint / Save Blueprint / Open Scenario just report the dialog
  // error in the status bar.
  if (NFD::Init() != NFD_OKAY) {
    const char *error = NFD::GetError();
    std::fprintf(stderr,
                 "blueprint_editor: NFD_Init failed (%s) — file dialogs "
                 "will not work\n",
                 error ? error : "unknown");
  }
  // Compatibility 2.1: the widest desktop GL context imgui's OpenGL3
  // backend accepts; the backend's own shader is #version 130.
  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
  glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 1);
  GLFWwindow *window =
      glfwCreateWindow(1280, 800, "Blueprint editor — barricade", nullptr,
                       nullptr);
  if (!window) {
    std::fprintf(stderr,
                 "blueprint_editor: window creation failed (no display / "
                 "no GL?)\n");
    glfwTerminate();
    return 1;
  }
  // GLFW 3.3+ made this void; there is no failure to report here.
  glfwMakeContextCurrent(window);
  glfwSwapInterval(1);

  // --- imgui ------------------------------------------------------------------
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  (void)io;
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  io.IniFilename = nullptr; // No stray imgui.ini in the working directory.
  ImGui::StyleColorsDark();

  ImGui_ImplGlfw_InitForOpenGL(window, true);
  ImGui_ImplOpenGL3_Init("#version 130");

  AppState state;
  if (!scenarioPath.empty()) {
    // SIM-089: the scenario (and its blueprint) load at startup; a failed
    // load shows its errors in the status bar like any load.
    loadScenarioFile(state, scenarioPath);
  } else if (!loadPath.empty()) {
    loadFile(state, loadPath);
  } else {
    state.statusMessage =
        "empty session - Add room, or open a blueprint / scenario file";
  }

  bool layoutDone = false;
  while (!glfwWindowShouldClose(window)) {
    glfwPollEvents();

    // Native file dialogs (File > Open Blueprint / Save Blueprint / Open
    // Scenario) run here, outside the imgui frame: they block in the
    // platform's own modal loop.
    runPendingFileDialog(state, window);

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();

    // Main menu bar (File / View). Raised before the dockspace host so the
    // host's WorkPos/WorkSize account for its height.
    drawMenuBar(state);

    // Full-viewport dockspace host.
    {
      const ImGuiViewport *viewport = ImGui::GetMainViewport();
      ImGui::SetNextWindowPos(viewport->WorkPos);
      ImGui::SetNextWindowSize(viewport->WorkSize);
      ImGui::SetNextWindowViewport(viewport->ID);
      ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
      ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
      ImGui::Begin("DockSpaceHost", nullptr,
                   ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                       ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoDocking |
                       ImGuiWindowFlags_NoBringToFrontOnFocus |
                       ImGuiWindowFlags_NoNavFocus);
      ImGui::PopStyleVar(3);

      // One-time dock layout: Blueprint left, Viewport centre, Inspector
      // right, Status bottom (proposal §5). Must run inside a window (the
      // dockspace host) and before the dockspace node itself is submitted;
      // the layout is never reapplied, so the user can rearrange freely.
      if (!layoutDone) {
        layoutDone = true;
        const ImGuiID dockspaceId = ImGui::GetID("MainDockSpace");
        const ImGuiID rootId =
            ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(rootId, viewport->WorkSize);
        ImGuiID leftId = 0;
        ImGuiID rightId = 0;
        ImGui::DockBuilderSplitNode(rootId, ImGuiDir_Left, 0.22f, &leftId,
                                    &rightId);
        // Perception panel: bottom half of the Blueprint (left) column.
        ImGuiID blueprintId = 0;
        ImGuiID perceptionId = 0;
        ImGui::DockBuilderSplitNode(leftId, ImGuiDir_Down, 0.5f, &perceptionId,
                                    &blueprintId);
        ImGuiID bottomId = 0;
        ImGuiID centreId = 0;
        ImGui::DockBuilderSplitNode(rightId, ImGuiDir_Down, 0.08f, &bottomId,
                                    &centreId);
        ImGuiID inspectorId = 0;
        ImGui::DockBuilderSplitNode(centreId, ImGuiDir_Right, 0.26f,
                                    &inspectorId, &centreId);
        // Paths panel: bottom half of the Inspector column.
        ImGuiID pathsId = 0;
        ImGui::DockBuilderSplitNode(inspectorId, ImGuiDir_Down, 0.5f,
                                    &pathsId, &inspectorId);
        ImGui::DockBuilderDockWindow(kWindowBlueprint, blueprintId);
        ImGui::DockBuilderDockWindow(kWindowPerception, perceptionId);
        // Decision + Turn + State panels: tabs with Perception (same node =
        // tab group), so the simulation views stay one docked region.
        ImGui::DockBuilderDockWindow(kWindowDecision, perceptionId);
        ImGui::DockBuilderDockWindow(kWindowTurn, perceptionId);
        // State panel (SIM-078): the selected agent's live M3 state — a
        // tab with the simulation views too (it reads what they produce).
        ImGui::DockBuilderDockWindow(kWindowState, perceptionId);
        // Scenario panel (SIM-090): the loaded scenario's run and verdict
        // surface — a tab with the simulation views too (it drives the
        // turns they show and renders the verdicts they earn).
        ImGui::DockBuilderDockWindow(kWindowScenario, perceptionId);
        // Characters panel (SIM-074): authored character definitions — a
        // tab with the simulation views too (it is what Place agent places
        // from, and it is authored session state like the placements).
        ImGui::DockBuilderDockWindow(kWindowCharacters, perceptionId);
        // Objectives panel (SIM-095): the objective holdings' authoring
        // surface — a tab with the simulation views too (it authors the
        // specs the runs read, like the Characters panel authors the
        // definitions).
        ImGui::DockBuilderDockWindow(kWindowObjectives, perceptionId);
        ImGui::DockBuilderDockWindow(kWindowStatus, bottomId);
        ImGui::DockBuilderDockWindow(kWindowInspector, inspectorId);
        ImGui::DockBuilderDockWindow(kWindowPaths, pathsId);
        ImGui::DockBuilderDockWindow(kWindowViewport, centreId);
        ImGui::DockBuilderFinish(rootId);
      }

      ImGui::DockSpace(ImGui::GetID("MainDockSpace"), ImVec2(0.0f, 0.0f),
                       ImGuiDockNodeFlags_None);
      ImGui::End();
    }

    // Blueprint panel: toolbar + tree.
    ImGui::Begin(kWindowBlueprint);
    drawToolbar(state);
    ImGui::Separator();
    drawBlueprintTree(state);
    ImGui::End();

    // Viewport panel.
    ImGui::Begin(kWindowViewport);
    renderViewportPanel(state);
    ImGui::End();

    // A load that happened before the first frame fitted against a
    // placeholder panel size; refit now that the viewport reports its
    // real size.
    if (state.cameraFitPending && state.viewportSize.x > 0.0f) {
      fitCameraToBuffer(state);
      state.cameraFitPending = false;
    }

    // Inspector panel.
    ImGui::Begin(kWindowInspector);
    drawInspector(state);
    ImGui::End();

    // Paths panel (path tool): endpoint pickers + waypoint readout. The
    // route itself is drawn in the viewport's Runtime view only.
    ImGui::Begin(kWindowPaths);
    drawPathsPanel(state);
    ImGui::End();

    // Perception panel: agent list + observation and turn logs +
    // knowledge (simulation view).
    ImGui::Begin(kWindowPerception);
    drawPerceptionPanel(state);
    ImGui::End();

    // Decision panel: wants + the decision probe + planner + action
    // vocabulary (SIM-018–025 integration; a tab with Perception).
    // Hidden until the turn walk reaches the Objectives system (Turn tab,
    // phase 4): before that the agents hold no fresh beliefs, so the
    // pipeline could only ever come back empty.
    if (state.session.walkSystemsDone() >= kSystemIndexObjectives) {
      ImGui::Begin(kWindowDecision);
      drawDecisionPanel(state);
      ImGui::End();
    }

    // Turn panel: the scheduler's turn lifecycle, phase by phase (a tab with
    // Perception / Decision).
    ImGui::Begin(kWindowTurn);
    drawTurnPanel(state);
    ImGui::End();

    // Scenario panel (SIM-090): the loaded scenario's run and verdict
    // surface — a tab with the simulation views. Not gated on the turn walk:
    // the run control steps the turns itself (the Turn panel stays the
    // manual, phase-by-phase view), and the reads fail safe without a
    // scenario (the panel says so).
    ImGui::Begin(kWindowScenario);
    drawScenarioPanel(state);
    ImGui::End();

    // State panel (SIM-078): the selected agent's live M3 state - a tab with
    // Perception / Decision / Turn. Not gated on the turn walk or on buffer
    // staleness: inspection only, and the reads fail safe.
    ImGui::Begin(kWindowState);
    drawStatePanel(state);
    ImGui::End();

    // Characters panel: authored character definitions (SIM-074) — the cast
    // Place agent places from (a tab with the simulation views). Not gated
    // on compiling: definitions are session state, authored before or after
    // the compile they take effect at.
    ImGui::Begin(kWindowCharacters);
    drawCharactersPanel(state);
    ImGui::End();

    // Objectives panel (SIM-095): the objective holdings' authoring
    // surface — a tab with the simulation views. Not gated on the turn
    // walk or on compiling: authoring happens before any run, like the
    // Characters panel (the specs land at the next compile).
    ImGui::Begin(kWindowObjectives);
    drawObjectivesPanel(state);
    ImGui::End();

    // Status bar.
    ImGui::Begin(kWindowStatus, nullptr,
                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    drawStatusBar(state);
    ImGui::End();

    drawModals(state);

    // --- Render ----------------------------------------------------------------
    ImGui::Render();
    glClearColor(0.09f, 0.10f, 0.12f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(window);
  }

  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplGlfw_Shutdown();
  ImGui::DestroyContext();
  // NFD before glfwTerminate: on Wayland NFD may still reference the
  // wl_display GLFW owns.
  NFD::Quit();
  glfwDestroyWindow(window);
  glfwTerminate();
  return 0;
}

} // namespace editor
} // namespace barricade
