#pragma once

/// \file
/// \brief The shared map-draw helper (SIM-097): the world → ImDrawList
/// rendering the Viewport and the play-window map pane (SIM-099) both call.
///
/// The map drawing used to live welded into the Viewport window
/// (viewport.cpp), where the camera, interaction and selection state all
/// sat in \c AppState — a second surface (the play modal's map pane) could
/// not reuse it without growing a second renderer. This file extracts the
/// drawing only: the two entry points below take the camera, the pane's
/// screen frame and a \c MapDrawParams description of what to draw, and
/// touch nothing else. The caller keeps its own camera, input and selection
/// — the helper draws what it is told and changes no state.
///
/// Tool-side (shell layer, like viewport.cpp itself): \c editor_lib and
/// \c barricade_core are untouched.
///
/// ## Why two entry points
///
/// The Viewport's draw order interleaves the map with overlays that are
/// Viewport-only (the path-tool route, the ghost-door preview, the
/// perception circles and sight-lines, the plan overlay): the map's
/// representation draws under those, the agent dots over them. One call
/// could not preserve that order, so the helper ships the map's two layers
/// as they draw: \c drawMapGeometry (rooms / walls / doors and their
/// selection highlights) and \c drawMapAgents (the dots and labels, topmost).
/// A pane with no interleaved overlays — the play window's map pane — calls
/// the two back to back and sees the whole map.

#include "barricade_editor/app.hpp"

#include "imgui.h"

namespace barricade {
namespace editor {

/// \brief What one map draw renders, and how.
///
/// One description of a map surface, shared by both entry points; each
/// reads the fields it needs and ignores the rest. All pointers are
/// optional: a null member simply draws nothing from that source (a
/// description without a buffer draws no rooms, without a session no
/// agents). The selection indices follow the Viewport's \c AppState
/// discipline: room / door are buffer indices, wall a runtime index, agent
/// a placement index; -1 is none.
struct MapDrawParams {
  /// The authored rooms and doors (the edit buffer). The Definition view
  /// draws them in full; the Runtime view draws only its selected-room
  /// ring from them. Null draws none.
  const EditBuffer *buffer = nullptr;

  /// The compiled environment (walls + runtime doors) — the Runtime view's
  /// representation. Null stands for "not compiled": the Runtime view then
  /// draws no walls and no doors (the Viewport's \c compiled gate, verbatim).
  const Environment *environment = nullptr;

  /// The last rebuild's report. The Runtime view resolves the selected
  /// buffer door to its runtime door through \c doorRuntimeIndices, and only
  /// while the compile is fresh (the staleness discipline the Inspector's
  /// status toggle follows). Null skips the mapping — the selection then has
  /// no runtime door to highlight.
  const RebuildReport *report = nullptr;

  /// The session the agent dots read through: the placements, their live
  /// positions (\c agentLivePosition) and their fear fractions
  /// (\c SimSession::agentPsychology). The play pane passes its own session
  /// — the helper is session-agnostic. Null draws no agents.
  const SimSession *session = nullptr;

  /// Which representation the map draws: false = the Definition view (the
  /// buffer's rooms and authored doors), true = the Runtime view (the
  /// compiled walls and status-coloured doors). The Viewport's View >
  /// Runtime toggle; the play pane always draws the compiled world.
  bool runtimeView = false;

  /// Draw the walls stale-red: the buffer is newer than the compile the
  /// walls came from (the Viewport's \c bufferDirty). Also gates the
  /// selected door's buffer→runtime mapping — a stale mapping has no fresh
  /// runtime door to highlight.
  bool wallsStale = false;

  // --- Selection (-1 = none; the renderer highlights exactly these, never
  // changes them — the selection lives in the caller) ------------------------
  int selectedRoom = -1;  ///< Buffer room index; the Definition view's
                          ///< outline. (The Runtime view's selected-room
                          ///< ring is a caller-side overlay — see
                          ///< drawMapGeometry.)
  int selectedDoor = -1;  ///< Buffer door index; highlighted in both views.
  int selectedWall = -1;  ///< Runtime wall index; Runtime view only.
  int selectedAgent = -1; ///< Placement index; the agent dot draws white.
};

/// \brief The world position an agent's dot draws at — and picking must use.
///
/// A spawned agent's live position (turns move it), its spec position
/// otherwise; resolved through \c findCharacter exactly as the Viewport's
/// picking has always done, so a walking agent is drawn — and picked —
/// where it actually is. Exposed so a click-to-select surface (the play
/// pane's, SIM-099) picks at the very position the shared renderer draws
/// the dot at; the two can never drift apart.
Vec2 agentLivePosition(const SimSession &session,
                       const AgentPlacement &placement);

/// \brief Draw the map's representation: rooms, walls and doors, each with
/// its selection highlight.
///
/// The world → screen mapping is the pane frame's: \c camera centres the
/// world at \c size's centre, scaled by pixels per metre, with \c origin
/// the pane's top-left in screen space (screen y grows down; world y grows
/// north/up) — the Viewport's own transform, parameterised.
///
/// \c params.runtimeView selects the representation: the Definition view
/// draws the buffer's rooms (faint fill on validated rings, outline — red
/// when invalid, brighter when selected — vertex dots, "invalid" label) and
/// its authored doors; the Runtime view draws the compiled walls (endpoint
/// markers; stale-red while \c params.wallsStale) and its status-coloured
/// doors. A selected door or wall draws last, thicker, in the selection
/// colour, so it reads as highlighted even where geometry crosses.
///
/// The Runtime view's selected-room ring is deliberately *not* this
/// function's: the Viewport draws it over its path-tool overlay (which
/// draws over this layer's doors), and a ring drawn here would land under
/// that overlay. A caller that interleaves overlays of its own draws its
/// room highlight itself, between the two layers; a caller that draws
/// nothing between them (the play pane) gets the whole map from the two
/// calls back to back. Agent dots are \c drawMapAgents' layer — they draw
/// over this one's.
void drawMapGeometry(ImDrawList *dl, const ViewportCamera &camera,
                     const ImVec2 &origin, const ImVec2 &size,
                     const MapDrawParams &params);

/// \brief Draw the map's agent layer: the placed agents' dots and labels,
/// topmost.
///
/// Every placement draws — including flagged (unspawned) ones, which stay
/// red so they read as "needs attention" rather than simply missing (they
/// have no live state to tint from). A spawned agent's dot tints with its
/// fear fraction (SIM-079, through \c SimSession::agentPsychology — never
/// re-derived); the selected dot stays white, the selection cue outranking
/// the tint. Labels draw above the dot in the UI text colour. Agents draw
/// at \c agentLivePosition: turns move the dots through doors and rooms.
void drawMapAgents(ImDrawList *dl, const ViewportCamera &camera,
                   const ImVec2 &origin, const ImVec2 &size,
                   const MapDrawParams &params);

} // namespace editor
} // namespace barricade