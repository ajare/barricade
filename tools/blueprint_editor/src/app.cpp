// Issue #69: the editor app shell — imgui docking panels, toolbar,
// blueprint tree, inspector, status bar, and the document operations
// (New / Load / Save / Apply & compile). Thin shell: all logic lives in
// editor_lib (proposal §4.1, §8). File > Open / Save use native file
// dialogs (NFDe, vendored in third_party/nfd).

#define GLFW_INCLUDE_NONE // No system GL headers: imgui's own loader is used.
#include "barricade_editor/app.hpp"

#include "barricade_editor/editor_file.hpp"
#include "barricade_editor/editor_geometry.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/orders.hpp"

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
constexpr const char *kWindowStatus = "Status";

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
/// The same discipline as \c resetPathTool: room removal re-indexes the
/// later rooms (and load/new replace the document), so a surviving
/// destination index would silently point at a *different* room — the
/// order would go to a room the user never picked. The pick survives agent
/// switches and buffer edits (it is per-document, not per-agent), so only
/// these reset sites drop it.
void resetOrderTarget(AppState &state) { state.orderTargetRoom = -1; }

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
    out += " — skipped: " + report.messages.front();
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
        " — WARNING: compiled door count does not match accepted doors";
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
  state.placeAgentMode = false;
  state.session.reset(); // Agents are transient; a load drops the runtime world.
  resetPathTool(state);
  resetOrderTarget(state); // The new document's rooms are unrelated.
  state.pathInput = path;
  state.statusMessage = "loaded " + path + " (" +
                        std::to_string(state.buffer.roomCount()) + " room(s), " +
                        std::to_string(state.buffer.doorCount()) +
                        " door(s)) — Apply & compile to see it";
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

/// \brief Run the file dialog requested by File > Open / File > Save.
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
        "Open blueprint");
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

  const std::string defaultPath = directoryOf(state.pathInput);
  const std::string defaultName = baseNameOf(state.pathInput);
  nfdnchar_t *raw = nullptr;
  const nfdresult_t result = NFD::SaveDialog(
      raw, blueprintFilter, 1,
      defaultPath.empty() ? nullptr : defaultPath.c_str(),
      defaultName.empty() ? nullptr : defaultName.c_str(), parent,
      "Save blueprint");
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
/// File > Open / Save raise the one-shot native-dialog flag handled by
/// runPendingFileDialog outside the imgui frame; File > New raises the
/// confirm popup. View carries the grid toggles.
void drawMenuBar(AppState &state) {
  if (!ImGui::BeginMainMenuBar()) {
    return;
  }
  if (ImGui::BeginMenu("File")) {
    if (ImGui::MenuItem("New")) {
      state.confirmAction = AppState::ConfirmAction::kNew;
      state.openConfirmRequest = true;
    }
    if (ImGui::MenuItem("Open")) {
      state.pendingFileDialog = AppState::FileDialog::kOpen;
    }
    if (ImGui::MenuItem("Save")) {
      state.pendingFileDialog = AppState::FileDialog::kSave;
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
  if (ImGui::Button(state.placeAgentMode ? "Place agent: ON" : "Place agent")) {
    state.placeAgentMode = !state.placeAgentMode;
    state.statusMessage =
        state.placeAgentMode
            ? (canPlace ? "place agent: click inside a room"
                        : "place agent: on — Apply & compile to place")
            : "place agent: off";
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
          resetPathTool(state); // Removal re-indexes rooms: endpoints would
                                // silently point at different rooms.
          resetOrderTarget(state); // Same drift hazard for the order target.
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
      ImGui::TextDisabled("(no rooms — Add room, or Load a file)");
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
      ImGui::TextDisabled("(no doors — click a shared edge in the viewport)");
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
                       "Route found — total cost %.2f", liveTotal);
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
                       "Stale — buffer is newer than the last compile");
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

  if (!hasRoom && !hasDoor && !hasWall) {
    ImGui::TextDisabled("Select a room, door, or wall.");
    ImGui::Spacing();
    ImGui::TextWrapped(
        "Left-drag vertices to move them; right-click an edge to insert a "
        "vertex; right-click a vertex to remove it; click a shared edge to "
        "place a door. Wheel zooms, right-drag pans, F fits.");
    ImGui::Spacing();
    ImGui::TextWrapped("In the Runtime view, click a wall or a room to "
                       "inspect it.");
    return;
  }

  if (hasRoom) {
    const std::size_t r = static_cast<std::size_t>(state.selectedRoom);
    const RoomEntry &room = state.buffer.rooms()[r];

    char header[64];
    std::snprintf(header, sizeof(header), "Room %zu", r);
    if (ImGui::TreeNodeEx(header, ImGuiTreeNodeFlags_DefaultOpen)) {
      // Sized from the value: a fixed buffer would truncate long names
      // and drop the tail on the first keystroke.
      std::vector<char> nameBuf(room.name.size() + 1);
      std::memcpy(nameBuf.data(), room.name.data(), room.name.size() + 1);
      ImGui::SetNextItemWidth(-1);
      if (ImGui::InputText("Name##room", nameBuf.data(), nameBuf.size())) {
        state.buffer.renameRoom(r, nameBuf.data());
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
        resetPathTool(state); // See the tree's Remove room: indices shift.
        resetOrderTarget(state); // Same drift hazard for the order target.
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

      ImGui::SetNextItemWidth(-1);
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
            "Stale — Apply & compile to refresh door status.");
      } else {
        ImGui::TextDisabled("Not compiled — Apply & compile to toggle status.");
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
      ImGui::TextDisabled("Runtime geometry — compiled from the rooms, "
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
  // Confirm modal: destructive New, or Load over unsaved work. Opened
  // one-shot via openConfirmRequest so the popup is never asked to open
  // from inside another popup's frame. (Load/Save no longer have imgui
  // path modals — those are native dialogs, run outside the frame.)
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
        state.placeAgentMode = false;
        state.session.reset(); // Agents are transient; New drops the runtime world.
        resetPathTool(state);
        resetOrderTarget(state); // No document: no order target.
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
}

/// \brief Display name for an \c ObservationKind — the log's "reason" field.
/// Shell-local: it is presentation, not logic, and the enum is closed and
/// append-only, so the fall-through future-proofs kinds added with
/// SIM-039/040 (they read "unknown" until given a name here).
const char *observationKindName(ObservationKind kind) {
  switch (kind) {
  case ObservationKind::kSameRoom:
    return "same room";
  case ObservationKind::kCount:
    break; // Sentinel: never carried by a real observation.
  }
  return "unknown";
}

// Plan-entry progress colours (the Orders section's Plan details):
// complete / current / pending. The green matches the agent-dot family,
// the white is the default text colour, and the grey is lighter than
// TextDisabled so the three states stay distinct.
constexpr ImU32 kPlanDoneColor = IM_COL32(110, 215, 125, 255);
constexpr ImU32 kPlanCurrentColor = IM_COL32(255, 255, 255, 255);
constexpr ImU32 kPlanPendingColor = IM_COL32(175, 180, 190, 255);

// ---------------------------------------------------------------------------
// Perception panel: the simulation view's readout — the placed agents
// (select / delete / order), the latest turn's log, and the selected
// agent's knowledge. Agents, orders and turns are session state and are
// never serialised; see sim_session.hpp. The sight-lines themselves are
// drawn in the viewport.
// ---------------------------------------------------------------------------

/// \brief An \c OrderResult as a short status-bar label (the core keeps no
/// name table — the editor owns its presentation).
const char *orderResultName(OrderResult result) {
  switch (result) {
    case OrderResult::kOk:
      return "ok";
    case OrderResult::kAlreadyTrue:
      return "already true";
    case OrderResult::kInvalidCharacter:
      return "invalid character";
    case OrderResult::kInvalidTarget:
      return "invalid target room";
    case OrderResult::kUnreachable:
      return "unreachable (no route)";
    case OrderResult::kRouteRejected:
      return "route rejected";
  }
  return "unknown"; // Fail-closed.
}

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

void drawPerceptionPanel(AppState &state) {
  if (!state.compiled) {
    ImGui::TextDisabled("Compile a blueprint, then place agents\n"
                        "(Place agent), order them around the map\n"
                        "(Orders) and Step turn to run the sim.");
    return;
  }

  const auto &placements = state.session.placements();
  const auto &observations = state.session.observations();
  // The same staleness discipline as the toolbar: stepping a stale world
  // would show something that does not match the buffer being edited.
  const bool canStep = !state.bufferDirty;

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
    if (p.spawned && p.character.valid()) {
      labelById[static_cast<EntityId>(p.character)] =
          p.label.empty() ? std::string("<agent>") : p.label;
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
      ImGui::TextDisabled("(none — use the Place agent toggle)");
    }
    for (std::size_t i = 0; i < placements.size(); ++i) {
      const AgentPlacement &p = placements[i];
      const bool selected = static_cast<int>(i) == state.selectedAgent;
      char label[192];
      std::snprintf(label, sizeof(label), "%s%s",
                    p.label.empty() ? "<agent>" : p.label.c_str(),
                    p.spawned ? "" : "  [not placed]");
      if (ImGui::Selectable(label, selected)) {
        state.selectedAgent = selected ? -1 : static_cast<int>(i);
      }
      if (!p.spawned && !p.error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.38f, 1.0f));
        ImGui::TextWrapped("    %s", p.error.c_str());
        ImGui::PopStyleColor();
      }
    }
    if (state.selectedAgent >= 0 &&
        state.selectedAgent < static_cast<int>(placements.size())) {
      const AgentPlacement &sel =
          placements[static_cast<std::size_t>(state.selectedAgent)];
      // Spec vs. live: the spec is the spawn definition; the live readout is
      // the character's current world state (turns move it). After a crossing
      // the two differ — showing both is the point.
      if (sel.spawned && sel.character.valid() &&
          state.session.world() != nullptr) {
        if (const CharacterState *cs =
                findCharacter(*state.session.world(), sel.character)) {
          const MovementState *ms =
              findMovement(*state.session.world(), sel.character);
          ImGui::TextDisabled("    live: (%.1f, %.1f) in %s · %s",
                              cs->agent.position.x, cs->agent.position.y,
                              roomNameOf(cs->agent.room),
                              ms != nullptr &&
                                          ms->status == MovementStatus::kMoving
                                  ? "moving"
                                  : "idle");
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
      if (ImGui::Button("Delete selected agent")) {
        state.session.removeAgent(static_cast<std::size_t>(state.selectedAgent));
        state.selectedAgent = -1;
        // The destroy event is queued, not delivered: other agents' beliefs
        // about it clear at the next resolve (the next turn) — D1's
        // eventual-consistency semantics, visible right here.
        state.statusMessage =
            "agent removed — knowledge of it clears on the next turn";
      }
    }
    ImGui::TreePop();
  }

  // --- Orders (selected agent) ---------------------------------------------
  // SIM-015/SIM-016: issue player orders to the selected agent. MoveToRoom
  // routes at issue time; the plan is consumed across turns (Step turn). The
  // OrderResult lands in the status bar; OrderRejected joins the turn log —
  // the rejection channel works through the bus, no special-casing.
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Orders (selected agent)",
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
      const bool orderable = sel.spawned && sel.character.valid() &&
                             state.session.world() != nullptr;
      if (!orderable) {
        ImGui::TextDisabled("(not placed%s — Apply & compile to place)",
                            sel.error.empty() ? "" : sel.error.c_str());
      } else if (!canStep) {
        // Placed, but the buffer is ahead of the world — the door panel's
        // staleness pattern, for orders (the agent is placed; the order is
        // merely gated as stale).
        ImGui::TextDisabled("Stale — Apply & compile to order");
      } else {
        // The destination label, shared by the combo preview and the items:
        // the same <unnamed>/[INVALID] discipline as the room tree, so the
        // closed preview never diverges from what the list says.
        auto destinationLabel = [&state](std::size_t r, char *out,
                                         std::size_t cap) {
          const RoomEntry &room = state.buffer.rooms()[r];
          std::snprintf(out, cap, "%s%s",
                        room.name.empty() ? "<unnamed>" : room.name.c_str(),
                        room.valid ? "" : "  [INVALID]");
        };
        const bool hasTarget =
            state.orderTargetRoom >= 0 &&
            state.orderTargetRoom < static_cast<int>(state.buffer.roomCount());
        char preview[160] = "(pick a room)";
        if (hasTarget) {
          destinationLabel(static_cast<std::size_t>(state.orderTargetRoom),
                           preview, sizeof(preview));
        }
        if (ImGui::BeginCombo("Destination", preview)) {
          for (std::size_t r = 0; r < state.buffer.roomCount(); ++r) {
            char label[160];
            destinationLabel(r, label, sizeof(label));
            const bool itemSelected =
                static_cast<int>(r) == state.orderTargetRoom;
            // Mark invalid rooms like the room tree does — an order to an
            // invalid room fails closed (kInvalidTarget) and the label says
            // why before the click.
            if (ImGui::Selectable(label, itemSelected)) {
              state.orderTargetRoom = static_cast<int>(r);
            }
            if (itemSelected) {
              ImGui::SetItemDefaultFocus();
            }
          }
          ImGui::EndCombo();
        }
        if (!hasTarget) {
          ImGui::BeginDisabled();
        }
        if (ImGui::Button("Move to room")) {
          const RoomId room =
              state.report().roomIds[static_cast<std::size_t>(
                  state.orderTargetRoom)];
          state.statusMessage = std::string("order: ") +
                                orderResultName(state.session.issueOrder(
                                    selIndex, MoveToRoom{room}));
        }
        if (!hasTarget) {
          ImGui::EndDisabled();
        }
        ImGui::SameLine();
        if (ImGui::Button("Stay put")) {
          state.statusMessage = std::string("order: ") +
                                orderResultName(state.session.issueOrder(
                                    selIndex, StayPut{}));
        }
        // The committed plan, broken down: the room chain, the current
        // phase's progress, and the per-leg / per-crossing detail. The
        // checkbox below draws the same plan as a route overlay in the
        // viewport (plannedRoutePoints).
        if (const MovementState *ms =
                findMovement(*state.session.world(), sel.character)) {
          if (ms->status == MovementStatus::kMoving) {
            // Room chain: a → b → c.
            std::string chain;
            for (const RoomId room : ms->path) {
              if (!chain.empty()) {
                chain += " → ";
              }
              chain += roomNameOf(room);
            }
            ImGui::TextDisabled("plan: %s", chain.c_str());

            // Current phase: which leg / crossing is being paid for, and
            // how much is left in it. legs and crossings share indices:
            // crossing i is the doorway hop after leg i.
            const MovementLeg &leg = ms->legs[ms->legIndex];
            std::string phaseText =
                ms->phase == MovementPhase::kLeg
                    ? std::string("walking")
                    : "crossing into " + std::string(
                                              roomNameOf(ms->crossings[ms->legIndex].to));
            ImGui::TextDisabled("  leg %zu/%zu (%s) · %s · %.1f m left",
                                ms->legIndex + 1, ms->legs.size(),
                                roomNameOf(leg.room), phaseText.c_str(),
                                static_cast<double>(ms->distanceRemaining));

            // The full breakdown, in execution order: leg 0, crossing 0,
            // leg 1, crossing 1, … — legs and crossings share indices
            // (crossing i is the doorway hop after leg i), so one loop
            // walks the plan in the order the character walks it. Entries
            // are coloured by progress: complete (green), current (white),
            // pending (light grey).
            if (ImGui::TreeNodeEx("Plan details",
                                  ImGuiTreeNodeFlags_DefaultOpen)) {
              for (std::size_t i = 0; i < ms->legs.size(); ++i) {
                const MovementLeg &l = ms->legs[i];
                float legLength = 0.0f;
                for (std::size_t w = 0; w + 1 < l.waypoints.size(); ++w) {
                  legLength += length(l.waypoints[w + 1] - l.waypoints[w]);
                }
                // The leg's *walk* is complete once the plan has moved past
                // it — including while its crossing is being paid (legIndex
                // still names this leg, but the walk itself ended at its
                // last waypoint). Exactly one entry is "current" at a time:
                // the leg while kLeg, its crossing while kCrossing.
                const bool legDone =
                    ms->legIndex > i ||
                    (ms->legIndex == i &&
                     ms->phase == MovementPhase::kCrossing);
                const bool legCurrent =
                    ms->legIndex == i && ms->phase == MovementPhase::kLeg;
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      legDone
                                          ? kPlanDoneColor
                                          : legCurrent ? kPlanCurrentColor
                                                       : kPlanPendingColor);
                ImGui::BulletText("leg %zu: %s · %.2f m · %zu waypoint(s)%s",
                                  i + 1, roomNameOf(l.room),
                                  static_cast<double>(legLength),
                                  l.waypoints.size(),
                                  legCurrent ? "  ← current" : "");
                ImGui::PopStyleColor();
                if (i < ms->crossings.size()) {
                  const DoorCrossing &c = ms->crossings[i];
                  const DoorRuntime *door =
                      state.env().doorByIndex(c.doorIndex);
                  char doorDesc[96] = "";
                  if (door != nullptr) {
                    std::snprintf(doorDesc, sizeof(doorDesc),
                                  " (t=%.2f, w=%.2f)", door->t, door->width);
                  }
                  // The crossing is complete once the plan has moved past
                  // it (the next leg exists); it is current while it is
                  // being paid.
                  const bool crossDone = ms->legIndex > i;
                  const bool crossCurrent =
                      ms->legIndex == i &&
                      ms->phase == MovementPhase::kCrossing;
                  ImGui::PushStyleColor(ImGuiCol_Text,
                                        crossDone
                                            ? kPlanDoneColor
                                            : crossCurrent ? kPlanCurrentColor
                                                           : kPlanPendingColor);
                  ImGui::BulletText("crossing %zu: door #%zu%s → %s%s",
                                    i + 1, c.doorIndex, doorDesc,
                                    roomNameOf(c.to),
                                    crossCurrent ? "  ← current" : "");
                  ImGui::PopStyleColor();
                }
              }
              // The arrival is the plan's last entry: pending until the
              // plan completes — and a completed plan replaces the
              // breakdown with "plan: idle".
              ImGui::PushStyleColor(ImGuiCol_Text, kPlanPendingColor);
              ImGui::BulletText("arrival: (%.1f, %.1f) in %s", ms->arrivalPoint.x,
                                ms->arrivalPoint.y, roomNameOf(ms->destination));
              ImGui::PopStyleColor();
              ImGui::TreePop();
            }

            // Viewport toggle: draw the plan as a route overlay.
            ImGui::Checkbox("Show plan in viewport", &state.showPlanPath);
          } else {
            ImGui::TextDisabled("plan: idle");
          }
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
      if (!p.spawned || !p.character.valid()) {
        ImGui::TextDisabled("(not placed%s)",
                            p.error.empty() ? "" : p.error.c_str());
      } else if (state.session.world() == nullptr) {
        // Defensive: compiled implies a world (apply always recreates it),
        // but the session's other consumers null-check too.
        ImGui::TextDisabled("(no world)");
      } else {
        const KnowledgeBase *kb =
            findKnowledge(*state.session.world(),
                          static_cast<EntityId>(p.character));
        if (kb == nullptr) {
          ImGui::TextDisabled("(no knowledge base on the entity)");
        } else {
          ImGui::Text(
              "entity id %u   ·   %zu known entit%s   ·   %zu room(s)   ·   "
              "log: %zu record(s)",
              static_cast<unsigned>(p.character.raw()), kb->known.size(),
              kb->known.size() == 1u ? "y" : "ies", kb->knownRooms.size(),
              kb->observations.size());
          if (kb->known.empty() && kb->observations.empty()) {
            ImGui::TextDisabled("(nothing yet — Step turn)");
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
            ImGui::BulletText("%s — %s · (%.1f, %.1f) · age %.0fs · conf "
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
            ImGui::TextDisabled("… %zu earlier record(s)", total - shown);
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
      ImGui::TextDisabled("(none — Step turn)");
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
  // The events that make a turn readable (SIM-015/016 integration): arrivals,
  // interruptions, room entries and order rejections, formatted here from the
  // typed payloads (the library stores them by value; presentation lives in
  // the shell). Capped for readability — the editor is not a replay recorder.
  ImGui::Separator();
  if (ImGui::TreeNodeEx("Turn log (last turn)",
                        ImGuiTreeNodeFlags_DefaultOpen)) {
    const auto &log = state.session.turnLog();
    if (log.empty()) {
      ImGui::TextDisabled("(none — Step turn)");
    } else {
      auto labelOf = [&labelById](EntityId id) -> const char * {
        const auto it = labelById.find(id);
        return it != labelById.end() ? it->second.c_str() : "<agent>";
      };
      constexpr std::size_t kLogShown = 16;
      const std::size_t total = log.size();
      const std::size_t shown = std::min(total, kLogShown);
      if (total > shown) {
        ImGui::TextDisabled("… %zu earlier event(s)", total - shown);
      }
      for (std::size_t n = total - shown; n < total; ++n) {
        const TurnEventCollector::Entry &entry = log[n];
        // Fail-closed format chain over the four collected types.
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
        } else if (const OrderRejected *e =
                       std::get_if<OrderRejected>(&entry.event)) {
          text = std::string(labelOf(e->character)) +
                 " order rejected: " + orderResultName(e->reason);
        } else {
          text = "<event>";
        }
        ImGui::BulletText("t=%lds   %s",
                          static_cast<long>(entry.when.time_since_epoch()
                                                .count()),
                          text.c_str());
      }
    }
    ImGui::TreePop();
  }
}

} // namespace

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

int runApp(const std::string &loadPath) {
  // --- GLFW -----------------------------------------------------------------
  if (!glfwInit()) {
    std::fprintf(stderr, "blueprint_editor: glfwInit failed\n");
    return 1;
  }

  // --- NFDe (native file dialogs) ---------------------------------------------
  // A failed init is not fatal: the editor still runs, File > Open / Save
  // just report the dialog error in the status bar.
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
  if (!loadPath.empty()) {
    loadFile(state, loadPath);
  } else {
    state.statusMessage =
        "empty session — Add room, or Load a blueprint file";
  }

  bool layoutDone = false;
  while (!glfwWindowShouldClose(window)) {
    glfwPollEvents();

    // Native file dialogs (File > Open / Save) run here, outside the imgui
    // frame: they block in the platform's own modal loop.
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

    // Perception panel: agent list + orders + observation and turn logs +
    // knowledge (simulation view).
    ImGui::Begin(kWindowPerception);
    drawPerceptionPanel(state);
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