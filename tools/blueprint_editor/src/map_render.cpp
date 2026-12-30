// Issue SIM-097: the shared map-draw helper — the world → ImDrawList
// rendering extracted from the Viewport (viewport.cpp) so the Viewport and
// the play-window map pane (SIM-099) call one renderer instead of growing
// two. The drawing moved; the logic did not: the caller keeps its camera,
// interaction and selection, and this file draws exactly what it is told.
//
// The two entry points are the map's two draw layers (see map_render.hpp):
// the representation (rooms / walls / doors + selection highlights) and the
// agent dots over it. The Viewport interleaves its own overlays between the
// two; a pane with none calls them back to back.

#include "barricade_editor/map_render.hpp"

#include "barricade/core/geometry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/concealment.hpp"

#include "imgui.h"

#include <algorithm>
#include <cstddef>
#include <vector>

namespace barricade {
namespace editor {

namespace {

// Colours (the map's own; moved verbatim from viewport.cpp, SIM-097).
constexpr ImU32 kWallColor = IM_COL32(216, 226, 240, 255);
constexpr ImU32 kStaleWallColor =
    IM_COL32(235, 80, 70, 255); ///< Runtime walls when stale.
constexpr ImU32 kRoomFill = IM_COL32(64, 110, 160, 40);
constexpr ImU32 kRoomOutline = IM_COL32(110, 156, 210, 220);
/// Selection highlight; the Viewport's Runtime-view selected-room ring
/// (which stays there, drawn over the path overlay) draws the same colour —
/// the two files keep their own copies, the values must not drift apart.
constexpr ImU32 kRoomOutlineSelected = IM_COL32(160, 200, 255, 255);
constexpr ImU32 kRoomOutlineInvalid = IM_COL32(235, 80, 70, 255);
constexpr ImU32 kVertexColor = IM_COL32(180, 200, 230, 255);
constexpr ImU32 kVertexColorSelected = IM_COL32(255, 255, 255, 255);
/// Authored (buffer) door in the Definition view. Buffer doors carry no
/// runtime status, so they use the closed-door amber rather than a status
/// colour; the Runtime view colours doors by live status.
constexpr ImU32 kDoorColor = IM_COL32(240, 176, 60, 255);
/// UI text colour (the agent labels); the Viewport's cursor readout draws
/// the same colour — the two files keep their own copies, the values must
/// not drift apart.
constexpr ImU32 kTextColor = IM_COL32(170, 178, 190, 255);

constexpr ImU32 kAgentColor = IM_COL32(120, 220, 130, 255); ///< Spawned agent.
constexpr ImU32 kAgentColorSelected =
    IM_COL32(255, 255, 255, 255); ///< Selected agent dot.
constexpr ImU32 kAgentUnspawnedColor =
    IM_COL32(235, 80, 70, 255); ///< Flagged agent (re-spawn failed).
/// The threat glyph's colour (SIM-106): a violet distinct from the
/// character green, the flagged red and the alarm orange — the threat kind
/// reads as its own at a glance. Threats carry no fear, so the glyph never
/// tints (there is no psychology to tint from); the diamond shape carries
/// the kind separation even where colour does not.
constexpr ImU32 kThreatColor = IM_COL32(190, 120, 240, 255);
/// Fear tint (SIM-079): the calm → alarm run for a spawned agent's dot,
/// read through SIM-077's \c agentPsychology. Two linear segments (calm →
/// amber → alarm) keep the mid-scale a readable "elevated" amber rather
/// than a muddy green-red mix; the alarm stop is an orange-red distinct
/// from the flagged agent's red, so "panicking" never reads as "broken".
constexpr ImU32 kAgentFearMidColor =
    IM_COL32(246, 190, 72, 255); ///< Half-fear: elevated amber.
constexpr ImU32 kAgentAlarmColor =
    IM_COL32(245, 110, 55, 255); ///< Full fear: alarm.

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
// The live-position read (shared with picking — see map_render.hpp).
// ---------------------------------------------------------------------------

Vec2 agentLivePosition(const SimSession &session,
                       const AgentPlacement &placement) {
  // Kind-aware (SIM-106): both agent kinds carry an AgentState — a threat's
  // position rides its own token, upcast to EntityId like the character's.
  // The fallback is the spec position (an unspawned placement has no live
  // state to read).
  if (placement.spawned && session.world() != nullptr) {
    const EntityId token =
        placement.isThreat ? static_cast<EntityId>(placement.threat)
                           : static_cast<EntityId>(placement.character);
    if (token.valid()) {
      if (const AgentState *agentState = findAgent(*session.world(), token)) {
        return agentState->position;
      }
    }
  }
  return placement.position;
}

// ---------------------------------------------------------------------------
// The map's representation layer.
// ---------------------------------------------------------------------------

void drawMapGeometry(ImDrawList *dl, const ViewportCamera &camera,
                     const ImVec2 &origin, const ImVec2 &size,
                     const MapDrawParams &params) {
  // World ↔ screen (screen y grows down; world y grows north/up) — the
  // Viewport's own transform, parameterised by the pane frame.
  const auto worldToScreen = [&](const Vec2 &w) {
    return ImVec2(origin.x + (w.x - camera.center.x) * camera.zoom +
                      size.x * 0.5f,
                  origin.y - (w.y - camera.center.y) * camera.zoom +
                      size.y * 0.5f);
  };

  // The map renders one of two representations (the Viewport's View >
  // Runtime view toggle):
  //   Definition — the edit buffer (authored rooms), or
  //   Runtime    — the compiled environment (walls + doors).
  // In the Runtime view the walls are drawn red when the definitions have
  // changed since the last compile, i.e. what is shown is stale.
  if (params.runtimeView) {
    if (params.environment != nullptr) {
      const std::vector<WallRuntime> &walls = params.environment->walls();
      const ImU32 wallColor =
          params.wallsStale ? kStaleWallColor : kWallColor;

      // Compiled walls (the compile output — the visual-validation payload),
      // each with endpoint markers at its runtime corners. The selected wall
      // (Runtime-view click) is skipped here and drawn last, thicker, so it
      // reads as highlighted even where walls cross.
      for (std::size_t i = 0; i < walls.size(); ++i) {
        if (static_cast<int>(i) == params.selectedWall) {
          continue;
        }
        const WallRuntime &wall = walls[i];
        dl->AddLine(worldToScreen(wall.start), worldToScreen(wall.end),
                    wallColor, 2.5f);
        dl->AddCircleFilled(worldToScreen(wall.start), 3.5f, wallColor);
        dl->AddCircleFilled(worldToScreen(wall.end), 3.5f, wallColor);
      }
      if (params.selectedWall >= 0 &&
          static_cast<std::size_t>(params.selectedWall) < walls.size()) {
        const WallRuntime &wall =
            walls[static_cast<std::size_t>(params.selectedWall)];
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
      if (params.selectedDoor >= 0 && !params.wallsStale &&
          params.report != nullptr) {
        const std::size_t bd = static_cast<std::size_t>(params.selectedDoor);
        if (bd < params.report->doorRuntimeIndices.size()) {
          const std::size_t ri = params.report->doorRuntimeIndices[bd];
          if (ri != kNoRuntimeIndex &&
              ri < params.environment->doorsRuntime().size()) {
            runtimeSelected = static_cast<int>(ri);
          }
        }
      }

      // Compiled door markers, coloured by live status. The selected door
      // is skipped here and drawn last in the selection colour, mirroring
      // the selected-wall treatment.
      const std::vector<DoorRuntime> &runtimeDoors =
          params.environment->doorsRuntime();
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
    }
  } else if (params.buffer != nullptr) {
    // Definition view: room interiors + outlines + vertex dots (the buffer).
    for (std::size_t r = 0; r < params.buffer->roomCount(); ++r) {
      const RoomEntry &room = params.buffer->rooms()[r];
      const std::vector<Vec2> &ring = room.vertices;
      if (ring.empty()) {
        continue;
      }
      const bool selected = static_cast<int>(r) == params.selectedRoom;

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
    for (std::size_t d = 0; d < params.buffer->doorCount(); ++d) {
      if (static_cast<int>(d) == params.selectedDoor) {
        continue;
      }
      const DoorEntry &door = params.buffer->doors()[d];
      if (!params.buffer->hasRoom(door.roomIndex)) {
        continue; // Defensive: door outliving its room.
      }
      const RoomEntry &room = params.buffer->rooms()[door.roomIndex];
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
    if (params.selectedDoor >= 0 &&
        static_cast<std::size_t>(params.selectedDoor) <
            params.buffer->doorCount()) {
      const DoorEntry &door =
          params.buffer->doors()[static_cast<std::size_t>(params.selectedDoor)];
      if (params.buffer->hasRoom(door.roomIndex)) {
        const RoomEntry &room = params.buffer->rooms()[door.roomIndex];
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
}

// ---------------------------------------------------------------------------
// The map's agent layer (topmost).
// ---------------------------------------------------------------------------

void drawMapAgents(ImDrawList *dl, const ViewportCamera &camera,
                   const ImVec2 &origin, const ImVec2 &size,
                   const MapDrawParams &params) {
  if (params.session == nullptr) {
    return;
  }
  const auto worldToScreen = [&](const Vec2 &w) {
    return ImVec2(origin.x + (w.x - camera.center.x) * camera.zoom +
                      size.x * 0.5f,
                  origin.y - (w.y - camera.center.y) * camera.zoom +
                      size.y * 0.5f);
  };

  // Agent dots + labels (topmost). A spawned character's dot tints with
  // its fear fraction (SIM-079): calm is the dot's existing green, rising
  // through amber to alarm — the group-fear story visible at a glance. A
  // threat draws as a violet diamond instead (SIM-106): threats carry no
  // fear, so there is nothing to tint — the shape and colour carry the
  // kind. The selected dot stays white (the selection cue outranks the
  // tint; the State panel reads the selected agent's fear exactly), and a
  // flagged (unspawned) agent stays red so it reads as "needs attention"
  // rather than simply missing — it has no live state to tint from. The
  // tint reads through SIM-077's helper, never re-derived; a nullopt
  // read — which the session's own lifecycle never produces for a
  // spawned placement — falls back to the calm colour, never a dressed-
  // up fear. Drawn at the live position: turns move the dot through
  // doors and rooms.
  const std::vector<AgentPlacement> &placements = params.session->placements();
  for (std::size_t i = 0; i < placements.size(); ++i) {
    const AgentPlacement &pl = placements[i];
    const bool selected = static_cast<int>(i) == params.selectedAgent;
    const ImVec2 s = worldToScreen(agentLivePosition(*params.session, pl));
    if (pl.isThreat) {
      // The threat glyph (SIM-106): a diamond in its own violet — no fear
      // tint (threats have no psychology; the tint would be a dressed-up
      // zero), the shape carrying the kind separation. Selected stays
      // white (the selection cue outranks the kind colour, the characters'
      // rule); unspawned stays the flagged red.
      ImU32 color = kThreatColor;
      if (!pl.spawned) {
        color = kAgentUnspawnedColor;
      } else if (selected) {
        color = kAgentColorSelected;
      }
      const float r = selected ? 8.0f : 7.0f;
      const ImVec2 diamond[4] = {
          ImVec2(s.x, s.y - r), ImVec2(s.x + r, s.y), ImVec2(s.x, s.y + r),
          ImVec2(s.x - r, s.y)};
      dl->AddConvexPolyFilled(diamond, 4, color);
    } else {
      ImU32 color = kAgentUnspawnedColor;
      if (pl.spawned) {
        if (selected) {
          color = kAgentColorSelected;
        } else if (const auto psych = params.session->agentPsychology(i)) {
          color = fearTint(psych->fearFraction);
        } else {
          color = kAgentColor; // Defensive: no read, today's colour.
        }
      }
      dl->AddCircleFilled(s, selected ? 7.0f : 6.0f, color);
    }
    // The concealment ring (SIM-045/106): a hidden agent carries a thin
    // outer ring — the detection gate's own state (SIM-045's ConcealmentState),
    // visible at a glance in both the editor and the play window. Read per
    // frame through findConcealment; a null answer (the agent carries no
    // ConcealmentState at all) draws no ring — never a dressed-up false.
    if (pl.spawned && params.session->world() != nullptr) {
      const EntityId token =
          pl.isThreat ? static_cast<EntityId>(pl.threat)
                      : static_cast<EntityId>(pl.character);
      if (token.valid()) {
        if (const ConcealmentState *conceal =
                findConcealment(*params.session->world(), token)) {
          if (conceal->hidden) {
            dl->AddCircle(s, (pl.isThreat ? 8.0f : 7.0f) + 3.0f,
                          IM_COL32(140, 190, 240, 210), 32, 1.5f);
          }
        }
      }
    }
    if (!pl.label.empty()) {
      const ImVec2 textSize = ImGui::CalcTextSize(pl.label.c_str());
      dl->AddText(ImVec2(s.x - textSize.x * 0.5f, s.y - textSize.y - 7.0f),
                  kTextColor, pl.label.c_str());
    }
  }
}

} // namespace editor
} // namespace barricade