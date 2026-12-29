// Issue #69: the viewport panel — ImDrawList rendering of the compiled
// environment plus all authoring interaction (vertex dragging, vertex
// insert/remove, ghost-door preview, door placement, pan/zoom/fit).
//
// Thin-shell rule (proposal §8): everything with teeth lives in
// editor_lib; this file maps screen ↔ world, draws, and forwards intent.

#include "barricade_editor/app.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/psychology.hpp" // kGroupInfluenceRadiusMetres (SIM-079).
#include "barricade_editor/editor_geometry.hpp"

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

// Colours.
constexpr ImU32 kGridColor = IM_COL32(46, 50, 60, 255);
constexpr ImU32 kGridMajorColor = IM_COL32(62, 68, 82, 255);
constexpr ImU32 kWallColor = IM_COL32(216, 226, 240, 255);
constexpr ImU32 kStaleWallColor =
    IM_COL32(235, 80, 70, 255); ///< Runtime walls when stale.
constexpr ImU32 kRoomFill = IM_COL32(64, 110, 160, 40);
constexpr ImU32 kRoomOutline = IM_COL32(110, 156, 210, 220);
constexpr ImU32 kRoomOutlineSelected = IM_COL32(160, 200, 255, 255);
constexpr ImU32 kRoomOutlineInvalid = IM_COL32(235, 80, 70, 255);
constexpr ImU32 kVertexColor = IM_COL32(180, 200, 230, 255);
constexpr ImU32 kVertexColorSelected = IM_COL32(255, 255, 255, 255);
constexpr ImU32 kGhostColor = IM_COL32(120, 230, 140, 160);
/// Authored (buffer) door in the Definition view. Buffer doors carry no
/// runtime status, so they use the closed-door amber rather than a status
/// colour; the Runtime view colours doors by live status.
constexpr ImU32 kDoorColor = IM_COL32(240, 176, 60, 255);
/// Path tool route colour (Runtime view only): a ring marks each door the
/// last query used, and a soft line traces the route through the door
/// positions. Rooms are deliberately never highlighted.
constexpr ImU32 kPathDoorColor = IM_COL32(90, 220, 235, 255);
constexpr ImU32 kPathRouteColor = IM_COL32(90, 220, 235, 150);
constexpr ImU32 kTextColor = IM_COL32(170, 178, 190, 255);

// Observation view (agents + perception).
constexpr float kAgentSnapPx = 10.0f; ///< Grab radius for an agent dot.
constexpr ImU32 kAgentColor = IM_COL32(120, 220, 130, 255); ///< Spawned agent.
constexpr ImU32 kAgentColorSelected =
    IM_COL32(255, 255, 255, 255); ///< Selected agent dot.
constexpr ImU32 kAgentUnspawnedColor =
    IM_COL32(235, 80, 70, 255); ///< Flagged agent (re-spawn failed).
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
/// Fear tint (SIM-079): the calm → alarm run for a spawned agent's dot,
/// read through SIM-077's \c agentPsychology. Two linear segments (calm →
/// amber → alarm) keep the mid-scale a readable "elevated" amber rather
/// than a muddy green-red mix; the alarm stop is an orange-red distinct
/// from the flagged agent's red, so "panicking" never reads as "broken".
constexpr ImU32 kAgentFearMidColor =
    IM_COL32(246, 190, 72, 255); ///< Half-fear: elevated amber.
constexpr ImU32 kAgentAlarmColor =
    IM_COL32(245, 110, 55, 255); ///< Full fear: alarm.
constexpr ImU32 kPlanPathColor =
    IM_COL32(225, 130, 210, 220); ///< Selected agent's plan route.
constexpr ImU32 kPlanArrivalColor =
    IM_COL32(225, 130, 210, 255); ///< Plan's arrival-point marker.
constexpr ImU32 kPlanGoalColor =
    IM_COL32(225, 130, 210, 130); ///< Planner move step's goal-room walls.
constexpr ImU32 kPlanDoorStepColor =
    IM_COL32(255, 170, 235, 255); ///< Planner open/close door step marker.

/// \brief Door marker colour by runtime status (proposal §5).
ImU32 doorStatusColor(DoorStatus status) {
  switch (status) {
  case DoorStatus::kClosed:
    return IM_COL32(240, 176, 60, 255); // Amber.
  case DoorStatus::kOpen:
    return IM_COL32(110, 220, 120, 255); // Green.
  default:
    return IM_COL32(140, 140, 150, 255); // Locked / broken / destroyed: grey.
  }
}

/// \brief One channel of an IM_COL32 colour at \c shift (0–255).
///
/// The shifts are imgui's own macros — the packing layout is imgui's to
/// decide (BGRA is opt-in; the default packs R at shift 0), never this
/// file's to assume.
int colourChannel(const ImU32 colour, const int shift) {
  return static_cast<int>((colour >> shift) & 0xFFu);
}

/// \brief \c from mixed toward \c to by \c u in [0, 1], channel-wise,
/// alpha kept at 255.
///
/// A per-channel float lerp truncated to an integer with a half-step
/// rounding: exact at \c u = 0 and \c u = 1 whatever the packing layout,
/// so a tint's endpoints are its endpoint colours bit-for-bit (the calm
/// baseline and the alarm both render exactly, never a rounding
/// artifact).
ImU32 mixChannelColor(const ImU32 from, const ImU32 to, const float u) {
  const auto mix = [&](const int shift) {
    const float a = static_cast<float>(colourChannel(from, shift));
    const float b = static_cast<float>(colourChannel(to, shift));
    return static_cast<int>(a + (b - a) * u + 0.5f);
  };
  return IM_COL32(mix(IM_COL32_R_SHIFT), mix(IM_COL32_G_SHIFT),
                  mix(IM_COL32_B_SHIFT), 255);
}

/// \brief The dot colour for a fear fraction (SIM-079).
///
/// Calm (0) is \c kAgentColor bit-for-bit — the neutral agent renders
/// exactly as today — and full fear (1) is \c kAgentAlarmColor exactly,
/// through \c kAgentFearMidColor at the halfway point. The guards are the
/// defensive floor, not a re-derivation (SIM-077 owns the fraction's
/// arithmetic — the fear value over the scale's cap, [0, 1]), and they
/// are NaN-safe: every comparison against NaN is false, so \c !(fraction
/// > 0) sends NaN — a broken read — to the calm baseline alongside
/// negatives and -0, never into the ramp's float→int conversions.
ImU32 fearTint(const float fraction) {
  if (!(fraction > 0.0f)) {
    return kAgentColor; // NaN, -0 and negatives: the calm baseline.
  }
  if (fraction >= 1.0f) {
    return kAgentAlarmColor; // Full fear — and +inf, past the top.
  }
  if (fraction <= 0.5f) {
    return mixChannelColor(kAgentColor, kAgentFearMidColor, fraction * 2.0f);
  }
  return mixChannelColor(kAgentFearMidColor, kAgentAlarmColor,
                         (fraction - 0.5f) * 2.0f);
}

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

/// \brief Ear-clip triangulation of a simple-polygon ring, for the faint
/// interior fill. Display-only geometry: the ring is already validated
/// (invalid rings are drawn as red outlines, never filled).
///
/// \return triangle index triples into \c ring, or an empty vector when
///   the ring cannot be triangulated (defensive; a validated ring always
///   can be).
std::vector<std::size_t> triangulateRing(const std::vector<Vec2> &ring) {
  std::vector<std::size_t> out;
  const std::size_t n = ring.size();
  if (n < 3) {
    return out;
  }

  // Work on a mutable index list, oriented CCW (ear tests assume it).
  std::vector<std::size_t> idx(n);
  for (std::size_t i = 0; i < n; ++i) {
    idx[i] = i;
  }
  if (signedArea(ring) < 0.0f) {
    std::reverse(idx.begin(), idx.end());
  }

  const auto crossAt = [&](std::size_t a, std::size_t b,
                           std::size_t c) {
    return cross(ring[b] - ring[a], ring[c] - ring[a]);
  };
  const auto pointInTri = [&](std::size_t p, std::size_t a, std::size_t b,
                              std::size_t c) {
    const float d1 = crossAt(a, b, p);
    const float d2 = crossAt(b, c, p);
    const float d3 = crossAt(c, a, p);
    return (d1 >= 0.0f && d2 >= 0.0f && d3 >= 0.0f) ||
           (d1 <= 0.0f && d2 <= 0.0f && d3 <= 0.0f);
  };

  // Guard against pathological inputs: at most n ears can be clipped.
  std::size_t guard = n * n + 16;
  while (idx.size() > 3 && guard-- > 0) {
    bool clipped = false;
    for (std::size_t i = 0; i < idx.size(); ++i) {
      const std::size_t prev = idx[(i + idx.size() - 1) % idx.size()];
      const std::size_t curr = idx[i];
      const std::size_t next = idx[(i + 1) % idx.size()];
      if (crossAt(prev, curr, next) <= 0.0f) {
        continue; // Reflex (or degenerate) corner: not an ear.
      }
      bool containsVertex = false;
      for (const std::size_t other : idx) {
        if (other == prev || other == curr || other == next) {
          continue;
        }
        if (pointInTri(other, prev, curr, next)) {
          containsVertex = true;
          break;
        }
      }
      if (containsVertex) {
        continue;
      }
      out.push_back(prev);
      out.push_back(curr);
      out.push_back(next);
      idx.erase(idx.begin() + static_cast<std::ptrdiff_t>(i));
      clipped = true;
      break;
    }
    if (!clipped) {
      break; // Defensive: cannot happen for a simple polygon.
    }
  }
  if (idx.size() == 3) {
    out.push_back(idx[0]);
    out.push_back(idx[1]);
    out.push_back(idx[2]);
  }
  return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Camera fitting (also used by the toolbar / F key).
// ---------------------------------------------------------------------------

void fitCameraToBuffer(AppState &state) {
  const float panelW = state.viewportSize.x > 0.0f ? state.viewportSize.x : 800.0f;
  const float panelH = state.viewportSize.y > 0.0f ? state.viewportSize.y : 600.0f;

  if (state.buffer.roomCount() == 0) {
    state.camera.center = Vec2(0.0f, 0.0f);
    state.camera.zoom = 40.0f;
    return;
  }

  // Bounds over every vertex; rooms with an empty ring (possible after a
  // hand-edited file load) contribute nothing.
  bool found = false;
  float minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;
  for (const RoomEntry &room : state.buffer.rooms()) {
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
    state.camera.center = Vec2(0.0f, 0.0f);
    state.camera.zoom = 40.0f;
    return;
  }

  const float worldW = std::max(maxX - minX, 1.0f);
  const float worldH = std::max(maxY - minY, 1.0f);
  const float margin = 60.0f; // Screen pixels kept around the content.
  state.camera.zoom = std::clamp(
      std::min((panelW - 2.0f * margin) / worldW, (panelH - 2.0f * margin) / worldH),
      kZoomMin, kZoomMax);
  state.camera.center = Vec2((minX + maxX) * 0.5f, (minY + maxY) * 0.5f);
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
  // its spec position otherwise. Drawing and picking both use this, so a
  // walking agent is drawn — and picked — where it actually is. The spec
  // remains the spawn definition (see sim_session.hpp).
  auto livePositionOf = [&](const AgentPlacement &pl) -> Vec2 {
    if (pl.spawned && pl.character.valid() &&
        state.session.world() != nullptr) {
      if (const CharacterState *cs =
              findCharacter(*state.session.world(), pl.character)) {
        return cs->agent.position;
      }
    }
    return pl.position;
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
          } else {
            state.statusMessage = "click inside a room to place an agent";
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

  if (runtimeView) {
    if (state.compiled) {
      const std::vector<WallRuntime> &walls = state.env().walls();
      const ImU32 wallColor =
          state.bufferDirty ? kStaleWallColor : kWallColor;

      // Compiled walls (the compile output — the visual-validation payload),
      // each with endpoint markers at its runtime corners. The selected wall
      // (Runtime-view click) is skipped here and drawn last, thicker, so it
      // reads as highlighted even where walls cross.
      for (std::size_t i = 0; i < walls.size(); ++i) {
        if (static_cast<int>(i) == state.selectedWall) {
          continue;
        }
        const WallRuntime &wall = walls[i];
        dl->AddLine(worldToScreen(wall.start), worldToScreen(wall.end),
                    wallColor, 2.5f);
        dl->AddCircleFilled(worldToScreen(wall.start), 3.5f, wallColor);
        dl->AddCircleFilled(worldToScreen(wall.end), 3.5f, wallColor);
      }
      if (state.selectedWall >= 0 &&
          static_cast<std::size_t>(state.selectedWall) < walls.size()) {
        const WallRuntime &wall =
            walls[static_cast<std::size_t>(state.selectedWall)];
        dl->AddLine(worldToScreen(wall.start), worldToScreen(wall.end),
                    kRoomOutlineSelected, 4.0f);
        dl->AddCircleFilled(worldToScreen(wall.start), 4.5f,
                            kRoomOutlineSelected);
        dl->AddCircleFilled(worldToScreen(wall.end), 4.5f,
                            kRoomOutlineSelected);
      }

      // The selected door is a buffer index; in this view it maps to a
      // runtime door through the last compile's report, and only while the
      // mapping is fresh (the same discipline as the Inspector's status
      // toggle). A stale or skipped selection has no runtime door to
      // highlight — the stale walls and the Inspector explain that state.
      int runtimeSelected = -1;
      if (state.selectedDoor >= 0 && state.compiled && !state.bufferDirty) {
        const std::size_t bd = static_cast<std::size_t>(state.selectedDoor);
        if (bd < state.report().doorRuntimeIndices.size()) {
          const std::size_t ri = state.report().doorRuntimeIndices[bd];
          if (ri != kNoRuntimeIndex && ri < state.env().doorsRuntime().size()) {
            runtimeSelected = static_cast<int>(ri);
          }
        }
      }

      // Compiled door markers, coloured by live status. The selected door
      // is skipped here and drawn last in the selection colour, mirroring
      // the selected-wall treatment.
      const std::vector<DoorRuntime> &runtimeDoors =
          state.env().doorsRuntime();
      for (std::size_t i = 0; i < runtimeDoors.size(); ++i) {
        if (static_cast<int>(i) == runtimeSelected) {
          continue;
        }
        const DoorRuntime &door = runtimeDoors[i];
        if (door.wallIndex >= walls.size()) {
          continue; // Defensive; compile keeps indices in range.
        }
        const WallRuntime &wall = walls[door.wallIndex];
        const Vec2 point = wall.start + (wall.end - wall.start) * door.wallT;
        const Vec2 dirRaw = wall.end - wall.start;
        const float dirLen = length(dirRaw);
        const Vec2 dir =
            dirLen > 0.0f ? dirRaw * (1.0f / dirLen) : Vec2(1.0f, 0.0f);
        const Vec2 half = dir * (door.width * 0.5f);
        const ImU32 color = doorStatusColor(door.status);
        dl->AddLine(worldToScreen(point - half), worldToScreen(point + half),
                    color, 5.0f);
        dl->AddCircleFilled(worldToScreen(point), 3.5f, color);
      }
      if (runtimeSelected >= 0) {
        const DoorRuntime &door =
            runtimeDoors[static_cast<std::size_t>(runtimeSelected)];
        if (door.wallIndex < walls.size()) {
          const WallRuntime &wall = walls[door.wallIndex];
          const Vec2 point = wall.start + (wall.end - wall.start) * door.wallT;
          const Vec2 dirRaw = wall.end - wall.start;
          const float dirLen = length(dirRaw);
          const Vec2 dir =
              dirLen > 0.0f ? dirRaw * (1.0f / dirLen) : Vec2(1.0f, 0.0f);
          const Vec2 half = dir * (door.width * 0.5f);
          dl->AddLine(worldToScreen(point - half), worldToScreen(point + half),
                      kRoomOutlineSelected, 7.0f);
          dl->AddCircleFilled(worldToScreen(point), 5.0f,
                              kRoomOutlineSelected);
        }
      }

      // Path tool (Runtime view only): ring the doors the last query used
      // and trace the route through the door positions. Rooms are never
      // highlighted, and nothing path-related renders in the Definition
      // view. Defensive throughout: a result computed against an older
      // compile may carry indices this geometry no longer has, and those
      // doors simply drop out of the drawing.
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
  } else {
    // Definition view: room interiors + outlines + vertex dots (the buffer).
    for (std::size_t r = 0; r < state.buffer.roomCount(); ++r) {
      const RoomEntry &room = state.buffer.rooms()[r];
      const std::vector<Vec2> &ring = room.vertices;
      if (ring.empty()) {
        continue;
      }
      const bool selected = static_cast<int>(r) == state.selectedRoom;

      // Faint interior fill (validated rings only; ear-clipped).
      if (room.valid) {
        const std::vector<std::size_t> tris = triangulateRing(ring);
        for (std::size_t t = 0; t + 2 < tris.size(); t += 3) {
          ImVec2 pts[3] = {worldToScreen(ring[tris[t]]),
                           worldToScreen(ring[tris[t + 1]]),
                           worldToScreen(ring[tris[t + 2]])};
          dl->AddConvexPolyFilled(pts, 3, kRoomFill);
        }
      }

      // Outline: red when the ring is invalid, brighter when selected.
      std::vector<ImVec2> screenRing;
      screenRing.reserve(ring.size() + 1);
      for (const Vec2 &v : ring) {
        screenRing.push_back(worldToScreen(v));
      }
      screenRing.push_back(screenRing.front()); // Close the loop visually.
      dl->AddPolyline(screenRing.data(),
                      static_cast<int>(screenRing.size()),
                      room.valid ? (selected ? kRoomOutlineSelected
                                             : kRoomOutline)
                                 : kRoomOutlineInvalid,
                      ImDrawFlags_Closed, selected ? 2.5f : 1.5f);

      // Vertex dots.
      for (const Vec2 &v : ring) {
        dl->AddCircleFilled(worldToScreen(v), selected ? 5.0f : 4.0f,
                            selected ? kVertexColorSelected : kVertexColor);
      }

      // Invalid-ring label.
      if (!room.valid) {
        dl->AddText(ImVec2(screenRing.front().x + 8.0f,
                           screenRing.front().y - 16.0f),
                    kRoomOutlineInvalid, "invalid");
      }
    }

    // Authored doors (the buffer): a bar across the shared edge at each
    // door's position, sized to its width. Buffer doors carry no runtime
    // status, so they use the authored colour; the Runtime view colours
    // doors by live status. Geometry mirrors the runtime door markers so
    // the two views read consistently. The selected door is skipped here
    // and drawn last, highlighted.
    for (std::size_t d = 0; d < state.buffer.doorCount(); ++d) {
      if (static_cast<int>(d) == state.selectedDoor) {
        continue;
      }
      const DoorEntry &door = state.buffer.doors()[d];
      if (!state.buffer.hasRoom(door.roomIndex)) {
        continue; // Defensive: door outliving its room.
      }
      const RoomEntry &room = state.buffer.rooms()[door.roomIndex];
      const std::size_t n = room.vertices.size();
      if (n == 0 || door.edgeIndex >= n) {
        continue; // Defensive: edge index out of range.
      }
      const Vec2 a = room.vertices[door.edgeIndex];
      const Vec2 b = room.vertices[(door.edgeIndex + 1) % n];
      const Vec2 point = a + (b - a) * door.t;
      const Vec2 dirRaw = b - a;
      const float dirLen = length(dirRaw);
      const Vec2 dir =
          dirLen > 0.0f ? dirRaw * (1.0f / dirLen) : Vec2(1.0f, 0.0f);
      const Vec2 half = dir * (door.width * 0.5f);
      dl->AddLine(worldToScreen(point - half), worldToScreen(point + half),
                  kDoorColor, 5.0f);
      dl->AddCircleFilled(worldToScreen(point), 3.5f, kDoorColor);
    }

    // Selected authored door: redrawn last in the selection colour, thicker
    // with a larger centre dot, so the viewport shows which door is selected
    // (mirrors the selected-wall treatment). Placement auto-selects the new
    // door, so this also confirms a placement immediately.
    if (state.selectedDoor >= 0 &&
        static_cast<std::size_t>(state.selectedDoor) <
            state.buffer.doorCount()) {
      const DoorEntry &door =
          state.buffer.doors()[static_cast<std::size_t>(state.selectedDoor)];
      if (state.buffer.hasRoom(door.roomIndex)) {
        const RoomEntry &room = state.buffer.rooms()[door.roomIndex];
        const std::size_t n = room.vertices.size();
        if (n != 0 && door.edgeIndex < n) {
          const Vec2 a = room.vertices[door.edgeIndex];
          const Vec2 b = room.vertices[(door.edgeIndex + 1) % n];
          const Vec2 point = a + (b - a) * door.t;
          const Vec2 dirRaw = b - a;
          const float dirLen = length(dirRaw);
          const Vec2 dir =
              dirLen > 0.0f ? dirRaw * (1.0f / dirLen) : Vec2(1.0f, 0.0f);
          const Vec2 half = dir * (door.width * 0.5f);
          dl->AddLine(worldToScreen(point - half), worldToScreen(point + half),
                      kRoomOutlineSelected, 7.0f);
          dl->AddCircleFilled(worldToScreen(point), 5.0f,
                              kRoomOutlineSelected);
        }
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

  // --- Observation view: agents + perception ------------------------------
  // Placed agents (both views), the selected agent's perception-range and
  // group-fear circles, and the latest turn's sight-lines. Agents are
  // transient session state and the sight-lines show only what perception
  // actually detected (successful observations); agents are drawn at their
  // live positions, so turns move them through the map; see sim_session.hpp.
  {
    const auto &placements = state.session.placements();
    const auto &observations = state.session.observations();

    // Map each spawned agent's EntityId to its live position so an
    // observation's observer/observed (EntityIds — R1 keeps the record shape
    // threat-agnostic) can be resolved back to drawable endpoints.
    std::map<EntityId, Vec2> positionById;
    for (const AgentPlacement &pl : placements) {
      if (pl.spawned && pl.character.valid()) {
        positionById[static_cast<EntityId>(pl.character)] = livePositionOf(pl);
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
        if (sel.spawned && sel.character.valid()) {
          const std::vector<Vec2> route = planRoutePreview(
              *state.session.world(), state.session.nav(), plan,
              sel.character);
          for (std::size_t i = 0; i + 1 < route.size(); ++i) {
            dl->AddLine(worldToScreen(route[i]), worldToScreen(route[i + 1]),
                        kPlanPathColor, 2.0f);
          }
          if (!route.empty()) {
            dl->AddCircleFilled(worldToScreen(route.back()), 4.0f,
                                kPlanArrivalColor);
          }
        }
      }
    }

    // Agent dots + labels (topmost). A spawned agent's dot tints with its
    // fear fraction (SIM-079): calm is the dot's existing green, rising
    // through amber to alarm — the group-fear story visible at a glance.
    // The selected dot stays white (the selection cue outranks the tint;
    // the State panel reads the selected agent's fear exactly), and a
    // flagged (unspawned) agent stays red so it reads as "needs attention"
    // rather than simply missing — it has no live state to tint from. The
    // tint reads through SIM-077's helper, never re-derived; a nullopt
    // read — which the session's own lifecycle never produces for a
    // spawned placement — falls back to the calm colour, never a dressed-
    // up fear. Drawn at the live position: turns move the dot through
    // doors and rooms.
    for (std::size_t i = 0; i < placements.size(); ++i) {
      const AgentPlacement &pl = placements[i];
      const bool selected = static_cast<int>(i) == state.selectedAgent;
      const ImVec2 s = worldToScreen(livePositionOf(pl));
      ImU32 color = kAgentUnspawnedColor;
      if (pl.spawned) {
        if (selected) {
          color = kAgentColorSelected;
        } else if (const auto psych = state.session.agentPsychology(i)) {
          color = fearTint(psych->fearFraction);
        } else {
          color = kAgentColor; // Defensive: no read, today's colour.
        }
      }
      dl->AddCircleFilled(s, selected ? 7.0f : 6.0f, color);
      if (!pl.label.empty()) {
        const ImVec2 textSize = ImGui::CalcTextSize(pl.label.c_str());
        dl->AddText(ImVec2(s.x - textSize.x * 0.5f, s.y - textSize.y - 7.0f),
                    kTextColor, pl.label.c_str());
      }
    }
  }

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