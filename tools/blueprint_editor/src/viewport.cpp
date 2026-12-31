// Issue #69: the viewport panel — ImDrawList rendering of the compiled
// environment plus all authoring interaction (vertex dragging, vertex
// insert/remove, ghost-door preview, door placement, pan/zoom/fit).
//
// Thin-shell rule (proposal §8): everything with teeth lives in
// editor_lib; this file maps screen ↔ world, draws, and forwards intent.
//
// SIM-097: the world → ImDrawList map rendering (rooms, walls, doors,
// agents) moved to the shared map-draw helper (map_render.cpp /
// map_render.hpp) — the Viewport and the play-window map pane (SIM-099)
// call one renderer. What stays here is the Viewport's own: the camera,
// all interaction and selection, and the layers only the Viewport has —
// the grid, the path-tool overlay, the Runtime view's selected-room ring,
// the ghost-door preview, the perception circles and sight-lines, the plan
// overlay and the cursor readout.

#include "barricade_editor/app.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/psychology.hpp" // kGroupInfluenceRadiusMetres (SIM-079).
#include "barricade_editor/editor_geometry.hpp"
#include "barricade_editor/map_render.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <vector>

namespace barricade {
namespace editor {

namespace {

// Interaction tuning (screen pixels).
constexpr float kVertexSnapPx = 9.0f;  ///< Grab radius for a vertex dot.
constexpr float kEdgeSnapPx = 12.0f;   ///< Reach for edge clicks / ghost door.
constexpr float kDragThresholdPx = 4.0f; ///< Right-press → pan cutoff.
constexpr float kZoomMin = 2.0f;
constexpr float kZoomMax = 2000.0f;

// Colours — the Viewport's own layers (SIM-097 moved the map's colours —
// walls, rooms, doors, the agent dots — to map_render.cpp).
constexpr ImU32 kGridColor = IM_COL32(46, 50, 60, 255);
constexpr ImU32 kGridMajorColor = IM_COL32(62, 68, 82, 255);
/// Selection highlight — the Runtime view's selected-room ring (which stays
/// here, drawn over the path overlay); map_render.cpp keeps its own copy for
/// the selected wall/door it draws — the two values must not drift apart.
constexpr ImU32 kRoomOutlineSelected = IM_COL32(160, 200, 255, 255);
constexpr ImU32 kGhostColor = IM_COL32(120, 230, 140, 160);
/// Path tool route colour (Runtime view only): a ring marks each door the
/// last query used, and a soft line traces the route through the door
/// positions. Rooms are deliberately never highlighted.
constexpr ImU32 kPathDoorColor = IM_COL32(90, 220, 235, 255);
constexpr ImU32 kPathRouteColor = IM_COL32(90, 220, 235, 150);
/// UI text colour (the cursor readout); the agent labels the shared helper
/// draws use the same colour — the two values must not drift apart.
constexpr ImU32 kTextColor = IM_COL32(170, 178, 190, 255);

// Observation view (agents + perception).
constexpr float kAgentSnapPx = 10.0f; ///< Grab radius for an agent dot.
constexpr ImU32 kSightLineColor =
    IM_COL32(250, 220, 90, 210); ///< One observation's sight-line.
constexpr ImU32 kRangeCircleColor =
    IM_COL32(120, 220, 130, 90); ///< Selected agent's perception range.
/// \brief The selected agent's group-fear influence radius (SIM-079): the
/// fear-family hue at the perception circle's translucency — distinct from
/// the perception green, the plan magenta and the path cyan, and the same
/// family as the alarmed dot tint, so the circle and the tint read as one
/// colour story.
constexpr ImU32 kGroupFearCircleColor =
    IM_COL32(245, 120, 60, 90);
/// \brief The selected threat's vision-range circle (SIM-106): the threat
/// glyph's violet at the perception circle's translucency — the same colour
/// story as the dot, so the circle and the diamond read as one kind.
constexpr ImU32 kThreatRangeCircleColor =
    IM_COL32(190, 120, 240, 90);
constexpr ImU32 kPlanPathColor =
    IM_COL32(225, 130, 210, 220); ///< Selected agent's plan route.
constexpr ImU32 kPlanArrivalColor =
    IM_COL32(225, 130, 210, 255); ///< Plan's arrival-point marker.
constexpr ImU32 kPlanGoalColor =
    IM_COL32(225, 130, 210, 130); ///< Planner move step's goal-room walls.
constexpr ImU32 kPlanDoorStepColor =
    IM_COL32(255, 170, 235, 255); ///< Planner open/close door step marker.

/// \brief Index of the wall whose segment is nearest \c p, within
/// \c maxDist (world units); -1 when no wall is close enough. Walls are
/// thin segments, so this is the Runtime-view analogue of an edge grab:
/// the caller converts a screen-pixel reach with \c / cam.zoom, exactly
/// like the edge/ghost-door snapping.
int wallAt(const std::vector<WallRuntime> &walls, const Vec2 &p,
           float maxDist) {
  int best = -1;
  float bestDist = maxDist;
  for (std::size_t i = 0; i < walls.size(); ++i) {
    const float d =
        projectPointOntoSegment(p, walls[i].start, walls[i].end).distance;
    if (d < bestDist) {
      bestDist = d;
      best = static_cast<int>(i);
    }
  }
  return best;
}

/// \brief The topmost buffer room whose ring contains \p p, or -1.
///
/// Rooms are tested in buffer order and the last one containing the point
/// wins. \c pointInPolygon has strict-interior semantics, so a click exactly
/// on a shared wall matches neither neighbour. Shared by the Definition and
/// Runtime views so room picking — and the selection it persists across the
/// view switch — behaves identically in both.
int roomAt(const EditBuffer &buffer, const Vec2 &p) {
  int picked = -1;
  for (std::size_t r = 0; r < buffer.roomCount(); ++r) {
    if (pointInPolygon(p, buffer.rooms()[r].vertices)) {
      picked = static_cast<int>(r);
    }
  }
  return picked;
}

/// \brief Snap a door's edge parameter so its centre lands on a grid-cell
/// centre.
///
/// The door centre must stay on its wall, so it is moved to the centre of
/// the grid cell nearest the raw position and projected back onto the edge
/// [a, b]; \p t (the raw parameter along the edge) is returned clamped to
/// [0, 1]. Grid lines sit at whole multiples of \p step, so a cell centre is
/// offset half a step from that lattice. With \p snap off, or a non-positive
/// \p step, \p t is returned unchanged.
float snapDoorParameter(const Vec2 &a, const Vec2 &b, float t, float step,
                        bool snap) {
  if (!snap || step <= 0.0f) {
    return t;
  }
  const Vec2 raw = a + (b - a) * t;
  const Vec2 cellCentre((std::floor(raw.x / step) + 0.5f) * step,
                        (std::floor(raw.y / step) + 0.5f) * step);
  return projectPointOntoSegment(cellCentre, a, b).t;
}

} // namespace

// ---------------------------------------------------------------------------
// Camera fitting (also used by the toolbar / F key).
// ---------------------------------------------------------------------------

ViewportCamera fitCameraForBuffer(const EditBuffer &buffer, float panelW,
                                  float panelH) {
  ViewportCamera cam;

  if (buffer.roomCount() == 0) {
    cam.center = Vec2(0.0f, 0.0f);
    cam.zoom = 40.0f;
    return cam;
  }

  // Bounds over every vertex; rooms with an empty ring (possible after a
  // hand-edited file load) contribute nothing.
  bool found = false;
  float minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;
  for (const RoomEntry &room : buffer.rooms()) {
    for (const Vec2 &v : room.vertices) {
      if (!found) {
        minX = maxX = v.x;
        minY = maxY = v.y;
        found = true;
      }
      minX = std::min(minX, v.x);
      maxX = std::max(maxX, v.x);
      minY = std::min(minY, v.y);
      maxY = std::max(maxY, v.y);
    }
  }
  if (!found) {
    cam.center = Vec2(0.0f, 0.0f);
    cam.zoom = 40.0f;
    return cam;
  }

  const float worldW = std::max(maxX - minX, 1.0f);
  const float worldH = std::max(maxY - minY, 1.0f);
  const float margin = 60.0f; // Screen pixels kept around the content.
  cam.zoom = std::clamp(
      std::min((panelW - 2.0f * margin) / worldW, (panelH - 2.0f * margin) / worldH),
      kZoomMin, kZoomMax);
  cam.center = Vec2((minX + maxX) * 0.5f, (minY + maxY) * 0.5f);
  return cam;
}

void fitCameraToBuffer(AppState &state) {
  const float panelW = state.viewportSize.x > 0.0f ? state.viewportSize.x : 800.0f;
  const float panelH = state.viewportSize.y > 0.0f ? state.viewportSize.y : 600.0f;
  state.camera = fitCameraForBuffer(state.buffer, panelW, panelH);
}

// ---------------------------------------------------------------------------
// The viewport panel body (called inside the dockable "Viewport" window).
// ---------------------------------------------------------------------------

void renderViewportPanel(AppState &state) {
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImVec2 size = ImGui::GetContentRegionAvail();
  if (size.x <= 0.0f || size.y <= 0.0f) {
    return; // Panel collapsed; nothing to do.
  }
  ImGui::InvisibleButton("##viewport_canvas", size);
  state.viewportSize = size;

  const bool hovered = ImGui::IsItemHovered();
  const ImVec2 mouse = ImGui::GetMousePos();
  ViewportCamera &cam = state.camera;
  ViewportInteraction &in = state.interaction;

  // World ↔ screen (screen y grows down; world y grows north/up).
  const auto worldToScreen = [&](const Vec2 &w) {
    return ImVec2(origin.x + (w.x - cam.center.x) * cam.zoom + size.x * 0.5f,
                  origin.y - (w.y - cam.center.y) * cam.zoom + size.y * 0.5f);
  };
  const auto screenToWorld = [&](const ImVec2 &p) {
    return Vec2((p.x - origin.x - size.x * 0.5f) / cam.zoom + cam.center.x,
                -(p.y - origin.y - size.y * 0.5f) / cam.zoom + cam.center.y);
  };

  const Vec2 mouseWorld = screenToWorld(mouse);
  if (hovered) {
    state.lastMouseWorld = mouseWorld;
    state.hasMouseWorld = true;
  }

  // Which representation is on screen. The two views have distinct click
  // semantics: Definition authoring (doors, rooms, vertices) vs Runtime
  // inspection (selecting compiled walls). Computed once so input and draw
  // agree.
  const bool runtimeView =
      state.viewMode == AppState::ViewMode::kRuntime;

  // --- Vertex lookup (screen-space radius) ---------------------------------
  auto vertexAt = [&](const ImVec2 &p, int &roomOut, int &vertOut) {
    bool found = false;
    float best = kVertexSnapPx;
    for (std::size_t r = 0; r < state.buffer.roomCount(); ++r) {
      const std::vector<Vec2> &ring = state.buffer.rooms()[r].vertices;
      for (std::size_t v = 0; v < ring.size(); ++v) {
        const ImVec2 s = worldToScreen(ring[v]);
        const float d =
            std::hypot(s.x - p.x, s.y - p.y);
        if (d < best) {
          best = d;
          roomOut = static_cast<int>(r);
          vertOut = static_cast<int>(v);
          found = true;
        }
      }
    }
    return found;
  };

  // --- Live agent position ---------------------------------------------------
  // An agent's current world position when it is spawned (turns move it),
  // its spec position otherwise. Picking uses this; the shared map-draw
  // helper (SIM-097) draws at the very same read, so a walking agent is
  // drawn — and picked — where it actually is. The spec remains the spawn
  // definition (see sim_session.hpp).
  auto livePositionOf = [&](const AgentPlacement &pl) -> Vec2 {
    return agentLivePosition(state.session, pl);
  };

  // --- Agent lookup (screen-space radius) ---------------------------------
  // The nearest placed agent within the grab radius, for click-to-select.
  // All placements are candidates (including flagged / unspawned ones, so
  // they can still be selected and deleted); an agent is picked at its live
  // position — the same place it is drawn.
  auto agentAt = [&](const ImVec2 &p, int &agentOut) {
    bool found = false;
    float best = kAgentSnapPx;
    const auto &placements = state.session.placements();
    for (std::size_t i = 0; i < placements.size(); ++i) {
      const ImVec2 s = worldToScreen(livePositionOf(placements[i]));
      const float d = std::hypot(s.x - p.x, s.y - p.y);
      if (d < best) {
        best = d;
        agentOut = static_cast<int>(i);
        found = true;
      }
    }
    return found;
  };

  // --- Input ----------------------------------------------------------------
  // Presses and new gestures start only while the cursor is over the
  // canvas, but release handling and drag continuation run even when the
  // cursor left the panel mid-gesture: imgui reports the release
  // regardless of where the cursor is, and stranding a mode would leave a
  // vertex following the mouse with no button held — silent geometry
  // mutation the user believes is over.
  const bool leftHeld = ImGui::IsMouseDown(ImGuiMouseButton_Left);
  const bool rightHeld = ImGui::IsMouseDown(ImGuiMouseButton_Right);

  if (hovered) {
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      // A left press never steals the press anchor or the mode from an
      // in-flight right pan — the symmetric guard the right press below has
      // for a left vertex drag. Without it, a left click during a pan would
      // freeze the pan (mode forced to kNone) and the release would fire the
      // click action mid-gesture.
      const bool rightPanInProgress =
          in.mode == ViewportInteraction::kRightPending ||
          in.mode == ViewportInteraction::kPan;
      if (!rightPanInProgress) {
        in.pressX = mouse.x;
        in.pressY = mouse.y;
        in.moved = false;
        // Place-agent mode takes over the left click: no vertex dragging (the
        // user toggles it off to edit geometry). The release places an agent,
        // or explains why it cannot — even while the buffer is dirty, so the
        // click never falls through to door placement / room selection (which
        // would mutate the document under a placement tool).
        if (state.placeAgentMode) {
          in.mode = ViewportInteraction::kNone;
        } else {
          int room = -1;
          int vert = -1;
          int agent = -1;
          if (agentAt(mouse, agent)) {
            // Clicking an agent never starts a vertex drag, so the release can
            // select it — agents are selectable in every mode.
            in.mode = ViewportInteraction::kNone;
          } else if (vertexAt(mouse, room, vert)) {
            in.mode = ViewportInteraction::kDragVertex;
            in.dragRoom = room;
            in.dragVertex = vert;
            state.selectedRoom = room;
            state.selectedDoor = -1;
            state.selectedWall = -1;
            state.selectedAgent = -1;
          } else {
            in.mode = ViewportInteraction::kNone;
          }
        }
      }
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
      // A right press never steals the press anchor or the mode from an
      // in-flight left drag: the two gestures stay independent.
      if (in.mode != ViewportInteraction::kDragVertex) {
        in.pressX = mouse.x;
        in.pressY = mouse.y;
        in.moved = false;
        in.mode = ViewportInteraction::kRightPending;
      }
    }
  }

  // Right-drag panning continues even outside the panel (the cursor may
  // cross another dock while panning); the drag threshold is measured
  // from the press anchor taken over the canvas.
  if (rightHeld &&
      (in.mode == ViewportInteraction::kRightPending ||
       in.mode == ViewportInteraction::kPan)) {
    if (!in.moved &&
        std::hypot(mouse.x - in.pressX, mouse.y - in.pressY) >
            kDragThresholdPx) {
      in.moved = true;
      in.mode = ViewportInteraction::kPan;
    }
    if (in.mode == ViewportInteraction::kPan) {
      const float dx = mouse.x - in.lastX;
      const float dy = mouse.y - in.lastY;
      cam.center.x -= dx / cam.zoom;
      cam.center.y += dy / cam.zoom;
    }
  }

  // Left release: ends the gesture wherever it happened. The click action
  // (door placement / room selection) only fires for releases over the
  // canvas.
  if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    const bool wasDrag = in.mode == ViewportInteraction::kDragVertex;
    const bool stayed =
        !in.moved &&
        std::hypot(mouse.x - in.pressX, mouse.y - in.pressY) <=
            kDragThresholdPx;
    in.mode = ViewportInteraction::kNone;
    in.dragRoom = -1;
    in.dragVertex = -1;
    if (!wasDrag && stayed && hovered) {
      // Clicking an agent selects it (or deselects it) in every mode,
      // regardless of buffer state — selecting is inspection, not mutation.
      // Agents draw on top, so a click on one means "this agent"; it takes
      // priority over the actions below (agents sit strictly inside rooms,
      // so door placement on shared edges is never affected).
      int agent = -1;
      if (agentAt(mouse, agent)) {
        state.selectedAgent = state.selectedAgent == agent ? -1 : agent;
        if (state.selectedAgent >= 0) {
          // Mutually exclusive: selecting an agent clears any geometry pick.
          state.selectedRoom = -1;
          state.selectedDoor = -1;
          state.selectedWall = -1;
        }
        state.statusMessage =
            state.selectedAgent >= 0
                ? "agent " + std::to_string(agent) + " selected"
                : "agent deselected";
      } else if (state.placeAgentMode) {
        // Place-agent mode owns the left click for *placing*: a clean compile
        // places an agent; otherwise explain why it cannot — it never falls
        // through to door placement / room selection (which would mutate the
        // document while a tool claims to be placing transient agents).
        if (state.compiled && !state.bufferDirty) {
          const int room = roomAt(state.buffer, mouseWorld);
          if (room >= 0) {
            if (state.placeAsThreat) {
              // The threat kind (SIM-106): places from the threat
              // definition pool. Threats have no shared fallback
              // definition, so no usable selection refuses the click with
              // an explanation (the Characters panel's threat section
              // authors and selects the definitions).
              const std::size_t definition =
                  state.placeThreatDefinitionIndex();
              if (definition == kNoCharacterDefinition) {
                state.statusMessage =
                    "select a threat definition first (Characters panel)";
              } else {
                const std::string label =
                    "threat-" +
                    std::to_string(state.session.placements().size());
                const auto placed = state.session.placeAgent(
                    static_cast<std::size_t>(room), mouseWorld, label,
                    definition, /*asThreat=*/true);
                if (ok(placed)) {
                  state.selectedAgent =
                      static_cast<int>(state.session.placements().size()) - 1;
                  state.selectedRoom = -1;
                  state.selectedDoor = -1;
                  state.selectedWall = -1;
                  state.statusMessage =
                      "threat placed in room " + std::to_string(room) +
                      " - definition " +
                      state.session.threatDefinitions()[definition].name;
                } else {
                  state.statusMessage = "could not place a threat there";
                }
              }
            } else {
              const std::string label =
                  "agent-" + std::to_string(state.session.placements().size());
              // The selected authored definition (SIM-074); none selected
              // places from the shared Observer, exactly as before.
              const std::size_t definition = state.placeDefinitionIndex();
              const auto placed = state.session.placeAgent(
                  static_cast<std::size_t>(room), mouseWorld, label, definition);
              if (ok(placed)) {
                state.selectedAgent =
                    static_cast<int>(state.session.placements().size()) - 1;
                // Mutually exclusive: placing auto-selects the agent, clearing
                // any geometry pick.
                state.selectedRoom = -1;
                state.selectedDoor = -1;
                state.selectedWall = -1;
                state.statusMessage =
                    "agent placed in room " + std::to_string(room);
                if (definition != kNoCharacterDefinition) {
                  state.statusMessage += " - definition " +
                      state.session.characterDefinitions()[definition].name;
                }
              } else {
                // Generic wording: placeAgent can fail for several reasons
                // (room skipped as invalid, position not strictly interior,
                // ...) and Status does not carry the cause, so the message
                // does not pin it to one.
                state.statusMessage = "could not place an agent there";
              }
            }
          } else {
            state.statusMessage = state.placeAsThreat
                ? "click inside a room to place a threat"
                : "click inside a room to place an agent";
          }
        } else {
          state.statusMessage = state.compiled
              ? "buffer changed - Apply & compile to place agents"
              : "not compiled - Apply & compile to place agents";
        }
      } else if (runtimeView) {
        // Runtime view: a left click inspects the compiled geometry. The
        // nearest wall (within snap) keeps priority — this view's analogue
        // of the Definition view's door-placement priority — and failing
        // that the click picks the room whose authored ring contains it, so
        // rooms are selectable here too. Selection is a buffer index that
        // both views draw, so it persists across the view switch.
        const int wall = state.compiled
                             ? wallAt(state.env().walls(), mouseWorld,
                                      kEdgeSnapPx / cam.zoom)
                             : -1;
        state.selectedWall = wall;
        if (wall >= 0) {
          state.selectedRoom = -1;
          state.selectedDoor = -1;
          state.selectedAgent = -1;
          state.statusMessage = "wall " + std::to_string(wall) + " selected";
        } else {
          // No wall near: fall back to room picking, exactly as the
          // Definition view does (topmost room containing the click).
          const int picked = roomAt(state.buffer, mouseWorld);
          state.selectedRoom = picked;
          if (picked >= 0) {
            state.selectedDoor = -1;
            state.selectedAgent = -1;
            state.statusMessage =
                "room " + std::to_string(picked) + " selected";
          } else {
            state.statusMessage =
                state.compiled
                    ? "no wall near the cursor"
                    : "not compiled - Apply & compile to inspect walls";
          }
        }
      } else {
        // Definition view: place a door on a shared edge, or select a room.
        const std::vector<SharedEdgeHit> hits =
            findSharedEdgesNear(state.buffer, mouseWorld,
                                kEdgeSnapPx / cam.zoom);
        if (!hits.empty()) {
          const SharedEdgeHit &hit = hits.front();
          const RoomEntry &room = state.buffer.rooms()[hit.roomIndex];
          const std::size_t n = room.vertices.size();
          const Vec2 a = room.vertices[hit.edgeIndex];
          const Vec2 b = room.vertices[(hit.edgeIndex + 1) % n];
          // Grid snapping moves the door centre to the nearest grid-cell
          // centre — the same rule the ghost preview uses.
          const float t =
              snapDoorParameter(a, b, hit.t, state.gridSizeMeters,
                                state.snapToGrid);
          const BufferResult added = state.buffer.addDoor(
              hit.roomIndex, hit.edgeIndex, t, 1.0f);
          state.statusMessage = added.ok
                                    ? "door placed (room " +
                                          std::to_string(hit.roomIndex) +
                                          ", edge " +
                                          std::to_string(hit.edgeIndex) +
                                          ", t=" + std::to_string(t) + ")"
                                    : std::string("door rejected: ") +
                                          added.message;
          if (added.ok) {
            state.selectedDoor =
                static_cast<int>(state.buffer.doorCount()) - 1;
            state.selectedWall = -1;
            state.selectedAgent = -1;
            state.bufferDirty = true;
            state.fileDirty = true;
          }
        } else {
          // Select the topmost room containing the click.
          const int picked = roomAt(state.buffer, mouseWorld);
          state.selectedRoom = picked;
          if (picked >= 0) {
            state.selectedDoor = -1;
            state.selectedWall = -1;
            state.selectedAgent = -1;
          }
        }
      }
    }
  }

  // Right release: right-click surgery only over the canvas. Never
  // cancels a left-button gesture — kDragVertex belongs to the left
  // button.
  if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
    if (in.mode == ViewportInteraction::kRightPending && hovered) {
      // Right click (no drag): vertex surgery.
      int room = -1;
      int vert = -1;
      if (vertexAt(mouse, room, vert)) {
        const BufferResult removed =
            state.buffer.removeVertex(static_cast<std::size_t>(room),
                                      static_cast<std::size_t>(vert));
        state.statusMessage = removed.ok
                                  ? "vertex removed"
                                  : std::string("vertex removal: ") +
                                        removed.message;
        if (removed.ok) {
          state.bufferDirty = true;
          state.fileDirty = true;
        }
      } else {
        // Nearest edge of any room: insert a vertex at the click point.
        float best = kEdgeSnapPx / cam.zoom;
        int bestRoom = -1;
        int bestEdge = -1;
        for (std::size_t r = 0; r < state.buffer.roomCount(); ++r) {
          const std::vector<Vec2> &ring =
              state.buffer.rooms()[r].vertices;
          for (std::size_t e = 0; e < ring.size(); ++e) {
            const SegmentProjection projection = projectPointOntoSegment(
                mouseWorld, ring[e], ring[(e + 1) % ring.size()]);
            if (projection.distance < best) {
              best = projection.distance;
              bestRoom = static_cast<int>(r);
              bestEdge = static_cast<int>(e);
            }
          }
        }
        if (bestRoom >= 0) {
          const BufferResult inserted = state.buffer.insertVertex(
              static_cast<std::size_t>(bestRoom),
              static_cast<std::size_t>(bestEdge), mouseWorld);
          state.statusMessage = inserted.ok
                                    ? "vertex inserted"
                                    : std::string("vertex insert: ") +
                                          inserted.message;
          if (inserted.ok) {
            state.bufferDirty = true;
            state.fileDirty = true;
          }
        } else {
          state.statusMessage = "no room edge near the cursor";
        }
      }
    }
    if (in.mode == ViewportInteraction::kRightPending ||
        in.mode == ViewportInteraction::kPan) {
      in.mode = ViewportInteraction::kNone;
    }
  }

  // Stranded-gesture recovery: the release event can be lost entirely
  // (focus change mid-drag). If the left button is no longer held but the
  // mode still claims a drag, drop it.
  if (in.mode == ViewportInteraction::kDragVertex && !leftHeld) {
    in.mode = ViewportInteraction::kNone;
    in.dragRoom = -1;
    in.dragVertex = -1;
  }

  // Vertex drag: only while the left button is actually held and the
  // cursor is over the canvas (leaving the panel mid-drag pauses the
  // vertex instead of extrapolating it off-canvas). A click that lands on
  // a vertex without dragging it must not move — or dirty — the geometry:
  // the vertex only starts following the cursor once the mouse has moved
  // past the drag threshold from the press anchor, so a plain click (which
  // selects the room on press) never marks the definitions stale.
  if (in.mode == ViewportInteraction::kDragVertex && leftHeld && hovered) {
    if (!in.moved &&
        std::hypot(mouse.x - in.pressX, mouse.y - in.pressY) >
            kDragThresholdPx) {
      in.moved = true;
    }
    if (!state.buffer.hasRoom(static_cast<std::size_t>(in.dragRoom))) {
      in.mode = ViewportInteraction::kNone; // Room vanished mid-drag.
    } else if (in.moved) {
      std::vector<Vec2> ring =
          state.buffer.rooms()[in.dragRoom].vertices;
      if (in.dragVertex >= 0 &&
          static_cast<std::size_t>(in.dragVertex) < ring.size()) {
        Vec2 target = mouseWorld;
        if (state.snapToGrid) {
          // Snap to the visible grid: its lines sit at integer multiples of
          // the current spacing, so round each axis to the nearest multiple.
          const float step = state.gridSizeMeters;
          target.x = std::round(mouseWorld.x / step) * step;
          target.y = std::round(mouseWorld.y / step) * step;
        }
        ring[static_cast<std::size_t>(in.dragVertex)] = target;
        // Live validation: an invalid shape is kept and flagged, never
        // hidden (proposal §4.2).
        state.buffer.setRoomVertices(
            static_cast<std::size_t>(in.dragRoom), std::move(ring));
        const RoomEntry &entry =
            state.buffer.rooms()[in.dragRoom];
        state.statusMessage = entry.valid
                                  ? "vertex moved"
                                  : "invalid ring: " + entry.error;
        state.bufferDirty = true;
        state.fileDirty = true;
      }
    }
  }

  if (hovered) {
    // Wheel zoom around the cursor.
    const float wheel = ImGui::GetIO().MouseWheel;
    if (wheel != 0.0f) {
      const Vec2 before = screenToWorld(mouse);
      cam.zoom = std::clamp(
          cam.zoom * (wheel > 0.0f ? 1.12f : 1.0f / 1.12f), kZoomMin,
          kZoomMax);
      const Vec2 after = screenToWorld(mouse);
      cam.center.x += before.x - after.x;
      cam.center.y += before.y - after.y;
    }

    // F fits everything — unless a text field has focus (typing "f" in
    // the room-name field must not jump the camera).
    if (ImGui::IsKeyPressed(ImGuiKey_F) &&
        !ImGui::GetIO().WantTextInput) {
      fitCameraToBuffer(state);
    }
  }

  // Track the previous mouse position for pan deltas.
  in.lastX = mouse.x;
  in.lastY = mouse.y;

  // --- Draw ------------------------------------------------------------------
  if (state.showGrid) {
    // Visible world rectangle (for grid bounds).
    const Vec2 worldMin = screenToWorld(ImVec2(origin.x, origin.y + size.y));
    const Vec2 worldMax = screenToWorld(ImVec2(origin.x + size.x, origin.y));

    // Grid.
    const float step = state.gridSizeMeters;
    const float startX = std::floor(worldMin.x / step) * step;
    const float startY = std::floor(worldMin.y / step) * step;
    for (float x = startX; x <= worldMax.x; x += step) {
      const ImVec2 a = worldToScreen(Vec2(x, worldMin.y));
      const ImVec2 b = worldToScreen(Vec2(x, worldMax.y));
      const bool major =
          std::fabs(std::fmod(x, step * 5.0f)) < step * 0.01f ||
          std::fabs(std::fmod(x, step * 5.0f) - step * 5.0f) < step * 0.01f;
      dl->AddLine(a, b, major ? kGridMajorColor : kGridColor, 1.0f);
    }
    for (float y = startY; y <= worldMax.y; y += step) {
      const ImVec2 a = worldToScreen(Vec2(worldMin.x, y));
      const ImVec2 b = worldToScreen(Vec2(worldMax.x, y));
      const bool major =
          std::fabs(std::fmod(y, step * 5.0f)) < step * 0.01f ||
          std::fabs(std::fmod(y, step * 5.0f) - step * 5.0f) < step * 0.01f;
      dl->AddLine(a, b, major ? kGridMajorColor : kGridColor, 1.0f);
    }
  }

  // The viewport renders one of two views (View > Runtime view):
  //   Definition — the edit buffer (authored rooms), or
  //   Runtime    — the compiled environment (walls + doors).
  // In the Runtime view the walls are drawn red when the definitions have
  // changed since the last compile, i.e. what is shown is stale.
  // (`runtimeView` itself is computed near the top of this function.)
  //
  // The representation itself — rooms / walls / doors, each with its
  // selection highlight — is the shared map-draw helper's (SIM-097): one
  // renderer for the Viewport and the play-window map pane (SIM-099),
  // parameterised by the camera and the pane frame. The Viewport keeps the
  // layers only it has, in the same draw order as before: the path-tool
  // overlay over the Runtime view's doors, the selected-room ring over
  // that, then — further down — the ghost door, the perception circles and
  // sight-lines, the plan overlay, and the agent dots (drawMapAgents,
  // topmost).

  MapDrawParams mapParams;
  mapParams.buffer = &state.buffer;
  mapParams.environment = state.compiled ? &state.env() : nullptr;
  mapParams.report = &state.report();
  mapParams.session = &state.session;
  mapParams.runtimeView = runtimeView;
  mapParams.wallsStale = state.bufferDirty;
  mapParams.selectedRoom = state.selectedRoom;
  mapParams.selectedDoor = state.selectedDoor;
  mapParams.selectedWall = state.selectedWall;
  mapParams.selectedAgent = state.selectedAgent;

  drawMapGeometry(dl, cam, origin, size, mapParams);

  if (runtimeView && state.compiled) {
    // Path tool (Runtime view only): ring the doors the last query used
    // and trace the route through the door positions. Rooms are never
    // highlighted, and nothing path-related renders in the Definition
    // view. Defensive throughout: a result computed against an older
    // compile may carry indices this geometry no longer has, and those
    // doors simply drop out of the drawing.
    const std::vector<WallRuntime> &walls = state.env().walls();
    if (state.hasPathResult &&
        state.pathResult.status == PathResult::kOk) {
      const EditorPathResult &path = state.pathResult;
      std::vector<ImVec2> route;
      route.reserve(path.hops.size());
      for (const PathHop &hop : path.hops) {
        const DoorRuntime *door = state.env().doorByIndex(hop.edge.doorIndex);
        if (door == nullptr || door->wallIndex >= walls.size()) {
          continue;
        }
        const WallRuntime &wall = walls[door->wallIndex];
        const Vec2 point = wall.start + (wall.end - wall.start) * door->wallT;
        // The ring sits over the status-coloured marker, so open/closed
        // stays readable while the route's doors stand out.
        dl->AddCircle(worldToScreen(point), 9.0f, kPathDoorColor, 24, 2.5f);
        route.push_back(worldToScreen(point));
      }
      if (route.size() >= 2) {
        dl->AddPolyline(route.data(), static_cast<int>(route.size()),
                        kPathRouteColor, ImDrawFlags_None, 2.0f);
      }
    }
  }

  // Selected room: highlight its authored ring in this view as well, so a
  // room picked in either view reads as selected across the switch (and a
  // room picked here is visible immediately). Rooms are otherwise not
  // drawn in the Runtime view — it shows the compile output. Drawn last so
  // the highlight reads on top of the walls.
  //
  // Stays Viewport-side (SIM-097): it draws over the path-tool overlay,
  // which is Viewport-side too — the helper's geometry layer draws under
  // the path overlay, so moving the ring into it would flip the two.
  if (runtimeView) {
    if (state.selectedRoom >= 0 &&
        static_cast<std::size_t>(state.selectedRoom) <
            state.buffer.roomCount()) {
      const RoomEntry &room =
          state.buffer.rooms()[static_cast<std::size_t>(state.selectedRoom)];
      const std::vector<Vec2> &ring = room.vertices;
      if (!ring.empty()) {
        std::vector<ImVec2> screenRing;
        screenRing.reserve(ring.size() + 1);
        for (const Vec2 &v : ring) {
          screenRing.push_back(worldToScreen(v));
        }
        screenRing.push_back(screenRing.front()); // Close the loop visually.
        dl->AddPolyline(screenRing.data(), static_cast<int>(screenRing.size()),
                        kRoomOutlineSelected, ImDrawFlags_Closed, 2.5f);
      }
    }
  }

  // Ghost door: preview at the hovered shared edge (the authority for
  // placement remains Blueprint::addDoor / EditBuffer::addDoor). This is a
  // door-placement affordance, so it only shows in the Definition view —
  // the Runtime view selects walls or rooms instead and never places doors —
  // and never while place-agent mode owns the click (the ghost would promise
  // a door the click will not create).
  const bool idle =
      hovered && in.mode == ViewportInteraction::kNone;
  if (idle && !runtimeView && !state.placeAgentMode) {
    int ignoredRoom = -1;
    int ignoredVert = -1;
    if (!vertexAt(mouse, ignoredRoom, ignoredVert)) {
      const std::vector<SharedEdgeHit> hits =
          findSharedEdgesNear(state.buffer, mouseWorld,
                              kEdgeSnapPx / cam.zoom);
      if (!hits.empty()) {
        const SharedEdgeHit &hit = hits.front();
        const RoomEntry &room = state.buffer.rooms()[hit.roomIndex];
        const std::size_t n = room.vertices.size();
        const Vec2 a = room.vertices[hit.edgeIndex];
        const Vec2 b = room.vertices[(hit.edgeIndex + 1) % n];
        // Grid snapping moves the door centre to the nearest grid-cell
        // centre before validating and previewing, so the ghost shows
        // exactly where a click would land.
        const float t =
            snapDoorParameter(a, b, hit.t, state.gridSizeMeters,
                              state.snapToGrid);
        // Only preview where a click would actually succeed: the same
        // validation addDoor applies (fits entirely within the wall, no
        // overlap with another door on this wall). Otherwise the ghost would
        // promise a placement the buffer rejects.
        const BufferResult check = state.buffer.checkDoorPlacement(
            hit.roomIndex, hit.edgeIndex, t, 1.0f);
        if (check.ok) {
          const Vec2 point = a + (b - a) * t;
          const Vec2 dirRaw = b - a;
          const float dirLen = length(dirRaw);
          const Vec2 dir =
              dirLen > 0.0f ? dirRaw * (1.0f / dirLen) : Vec2(1.0f, 0.0f);
          const Vec2 half = dir * 0.5f; // Default width 1.0 preview.
          dl->AddLine(worldToScreen(point - half), worldToScreen(point + half),
                      kGhostColor, 5.0f);
          dl->AddCircleFilled(worldToScreen(point), 3.5f, kGhostColor);
        }
      }
    }
  }

  // --- Observation view: perception -----------------------------------------
  // The selected agent's perception-range and group-fear circles, the
  // latest turn's sight-lines, and the plan overlay. The sight-lines show
  // only what perception actually detected (successful observations). The
  // agent dots themselves draw just after this block, through the shared
  // map-draw helper (SIM-097), at their live positions, so turns move them
  // through the map; see sim_session.hpp.
  {
    const auto &placements = state.session.placements();
    const auto &observations = state.session.observations();

    // Map each spawned agent's EntityId to its live position so an
    // observation's observer/observed (EntityIds — R1 keeps the record shape
    // threat-agnostic) can be resolved back to drawable endpoints. Kind-aware
    // (SIM-106): threats are observation endpoints like any other agent —
    // the detection story draws its sight-lines through the same map.
    std::map<EntityId, Vec2> positionById;
    for (const AgentPlacement &pl : placements) {
      const EntityId token =
          pl.isThreat ? static_cast<EntityId>(pl.threat)
                      : static_cast<EntityId>(pl.character);
      if (pl.spawned && token.valid()) {
        positionById[token] = livePositionOf(pl);
      }
    }

    // Sight-lines (under the agent dots): one line per observation.
    for (const Observation &o : observations) {
      const auto from = positionById.find(o.observer);
      const auto to = positionById.find(o.observed);
      if (from == positionById.end() || to == positionById.end()) {
        continue; // Defensive: an endpoint is not a placed agent.
      }
      dl->AddLine(worldToScreen(from->second), worldToScreen(to->second),
                  kSightLineColor, 1.5f);
    }

    // Selected agent's perception-range circle: an honest radius — the
    // agent's own effective range against a neutral-stealth target
    // (SIM-080: the detection gate's own calculation through the session
    // helper, replacing the bare constant the pre-SIM-036 circle drew),
    // so the range rule is legible on real geometry. Centred on the
    // agent's live position (it walks with the circle). SIM-079 adds the
    // group-fear influence radius in the same pattern: both circles are
    // compile-bound — the spawned gate *is* the compile gate, since a
    // placement is spawned only against the current world — and defensive
    // the same way: bounds-checked selection, spawned-only.
    if (state.selectedAgent >= 0 &&
        state.selectedAgent < static_cast<int>(placements.size())) {
      const AgentPlacement &sel =
          placements[static_cast<std::size_t>(state.selectedAgent)];
      if (sel.spawned) {
        const ImVec2 selScreen = worldToScreen(livePositionOf(sel));
        if (sel.isThreat) {
          // The threat's own sense range (SIM-106): the vision range its
          // definition authors, in the threat's violet — the detection
          // footprint reads spatially. No group-fear circle: threats carry
          // no fear to influence. Hearing draws no circle: since SIM-048
          // hearing is a noise-arrival budget (reach depends on the sound's
          // range, the doors between, and the listener's sensitivity), not a
          // fixed radius — no single circle represents it honestly.
          const auto &threatDefs = state.session.threatDefinitions();
          if (sel.definition < threatDefs.size() &&
              !threatDefs[sel.definition].deleted &&
              threatDefs[sel.definition].senses.vision &&
              threatDefs[sel.definition].senses.visionRange > 0.0f) {
            dl->AddCircle(
                selScreen,
                static_cast<float>(threatDefs[sel.definition].senses.visionRange) *
                    cam.zoom,
                kThreatRangeCircleColor, 48, 1.5f);
          }
        } else {
          // The effective range: awareness 50 answers kPerceptionRange
          // bit-exactly (the shipped neutral anchor), so neutral and
          // Observer agents render exactly as before; an authored awareness
          // 100 widens the circle to the 13 m the gate actually applies.
          // The helper's nullopt is unreachable behind the spawned gate (the
          // registry-dead case the session's own lifecycle never produces
          // for a spawned placement); answered defensively by drawing no
          // circle rather than a dressed-up radius. (The group-fear circle
          // below draws independently of this read — the two circles share
          // no optional.)
          if (const auto range = state.session.agentEffectivePerceptionRange(
                   static_cast<std::size_t>(state.selectedAgent))) {
            dl->AddCircle(selScreen, *range * cam.zoom, kRangeCircleColor, 48,
                          1.5f);
          }
          // The group-fear influence radius — kGroupInfluenceRadiusMetres,
          // the very distance updateGroupFear reads (same room and within
          // the radius): the selected agent's fear-influence footprint, so
          // the group-fear story (SIM-034) reads spatially — who is near
          // whom when fear spreads. A fixed honest radius from the public
          // constant, like the perception circle: the footprint of the rule,
          // shown whether or not the selected agent currently carries fear.
          dl->AddCircle(selScreen, kGroupInfluenceRadiusMetres * cam.zoom,
                        kGroupFearCircleColor, 48, 1.5f);
        }
      }
    }

    // The planner's result shape (the Decision panel's "Show plan in
    // viewport" toggle): the GOAP plan's geometry — a move step's goal
    // room reads as its walls drawn thicker in the plan colour, an
    // open/close door step reads as a marker over the door's position (the
    // runtime door marker's geometry, in the plan's own colour so the live
    // status underneath stays readable), and the move steps' route reads
    // as a polyline — the agent's position through every hop's door to the
    // destination's centre, the path the agent will take if the plan runs.
    // A compile-bound snapshot: the result drops on the next Apply &
    // compile, and any geometry this compile no longer matches simply drops
    // out of the drawing (the path tool's defensive posture). Drawn in both
    // views, like the agents.
    if (state.showPlanOverlay && state.hasPlanResult &&
        state.planResult.status == PlanStatus::kSuccess &&
        state.planResult.plan.has_value() &&
        state.session.world() != nullptr) {
      const Plan &plan = *state.planResult.plan;
      const auto &walls = state.env().walls();
      for (const PlannedAction &step : plan.steps) {
        const ActionDefinition *def =
            state.session.world()->actions().get(step.action);
        if (def == nullptr) {
          continue; // Defensive: the registry always carries the step's id.
        }
        if (def->kind == ActionKind::kMove) {
          if (const RoomParameter *p =
                  std::get_if<RoomParameter>(&step.parameter)) {
            const auto room = state.env().roomsRuntime().find(p->room);
            if (room == state.env().roomsRuntime().end()) {
              continue; // Defensive: a room this compile no longer has.
            }
            for (const std::size_t wallIndex : room->second.wallIndices) {
              if (wallIndex >= walls.size()) {
                continue; // Defensive; compile keeps indices in range.
              }
              const WallRuntime &wall = walls[wallIndex];
              dl->AddLine(worldToScreen(wall.start), worldToScreen(wall.end),
                          kPlanGoalColor, 4.5f);
            }
          }
        } else if (def->kind == ActionKind::kOpenDoor ||
                   def->kind == ActionKind::kCloseDoor) {
          if (const DoorParameter *p =
                  std::get_if<DoorParameter>(&step.parameter)) {
            // findDoor is private; the public route is the scan over the
            // compiled doors on the authoring triple — the same match the
            // environment makes internally, epsilon included.
            const DoorRuntime *door = nullptr;
            for (const DoorRuntime &candidate :
                 state.env().doorsRuntime()) {
              if (candidate.room == p->door.room &&
                  candidate.edgeIndex == p->door.edgeIndex &&
                  std::fabs(candidate.t - p->door.t) <= kGeometryEpsilon) {
                door = &candidate;
                break;
              }
            }
            if (door == nullptr || door->wallIndex >= walls.size()) {
              continue; // Defensive: a door this compile no longer has.
            }
            const WallRuntime &wall = walls[door->wallIndex];
            const Vec2 point =
                wall.start + (wall.end - wall.start) * door->wallT;
            const Vec2 dirRaw = wall.end - wall.start;
            const float dirLen = length(dirRaw);
            const Vec2 dir =
                dirLen > 0.0f ? dirRaw * (1.0f / dirLen) : Vec2(1.0f, 0.0f);
            const Vec2 half = dir * (door->width * 0.5f);
            dl->AddLine(worldToScreen(point - half),
                        worldToScreen(point + half), kPlanDoorStepColor, 5.0f);
            dl->AddCircleFilled(worldToScreen(point), 3.5f,
                                kPlanDoorStepColor);
          }
        }
      }

      // The route the move steps imply: the agent's live position through
      // every hop's door position, ending at the destination's centre (the
      // straight in-room segments are the preview's honest approximation,
      // like the committed-plan overlay's doorway bridges). The route needs
      // the plan's owner — the selected agent: without one the shape still
      // draws, the route does not.
      if (state.selectedAgent >= 0 &&
          state.selectedAgent < static_cast<int>(placements.size())) {
        const AgentPlacement &sel =
            placements[static_cast<std::size_t>(state.selectedAgent)];
        if (sel.spawned) {
          // Kind-aware (SIM-106): the route preview takes the agent token —
          // a threat's plan routes through its own token like any other
          // agent's.
          const AgentId routeAgent =
              sel.isThreat ? static_cast<AgentId>(sel.threat)
                           : static_cast<AgentId>(sel.character);
          if (routeAgent.valid()) {
            const std::vector<Vec2> route = planRoutePreview(
                *state.session.world(), state.session.nav(), plan, routeAgent);
            for (std::size_t i = 0; i + 1 < route.size(); ++i) {
              dl->AddLine(worldToScreen(route[i]),
                          worldToScreen(route[i + 1]), kPlanPathColor, 2.0f);
            }
            if (!route.empty()) {
              dl->AddCircleFilled(worldToScreen(route.back()), 4.0f,
                                  kPlanArrivalColor);
            }
          }
        }
      }
    }
  }

  // Agent dots + labels (topmost): the shared map-draw helper's second
  // layer (SIM-097) — drawn here, after the perception circles,
  // sight-lines and plan overlay above, exactly where the dots used to
  // draw.
  drawMapAgents(dl, cam, origin, size, mapParams);

  // Cursor readout, bottom-right of the panel.
  if (state.hasMouseWorld && hovered) {
    char readout[64];
    std::snprintf(readout, sizeof(readout), "x=%.2f  y=%.2f",
                  state.lastMouseWorld.x, state.lastMouseWorld.y);
    const ImVec2 textSize = ImGui::CalcTextSize(readout);
    dl->AddText(ImVec2(origin.x + size.x - textSize.x - 10.0f,
                       origin.y + size.y - textSize.y - 8.0f),
                kTextColor, readout);
  }
}

} // namespace editor
} // namespace barricade