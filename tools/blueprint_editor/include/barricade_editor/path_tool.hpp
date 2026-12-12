#pragma once

/// \file
/// \brief The path tool: generate a room-to-room path against the compiled
/// environment and report its waypoints.
///
/// Test-only tooling for the blueprint editor: the editor can author rooms
/// and doors and compile them into an Environment, and the navigation graph
/// (SIM-011) answers "which rooms can be reached, and at what cost?". This
/// module is the editor's window onto that layer: it asks
/// \c Environment::findPath for the shortest route between two **buffer
/// rooms** and reports the route's waypoints — the rooms, the door each hop
/// uses, that door's live status, and the hop's live weight — for display
/// and visual inspection.
///
/// What it deliberately does **not** do: paths are never executed (no
/// movement integration), never serialised (the file format is untouched),
/// and nothing here is a validation layer — the waypoint report *is* the
/// inspection surface, and the human eyeballs the route.
///
/// Buffer room indices are mapped to compiled \c RoomIds through
/// \c RebuildReport::roomIds — the ids issued by the last rebuild. The
/// report and the environment must come from the same Apply & compile; the
/// caller tracks staleness (an edit after the compile) and offers a re-run.
///
/// No imgui, no GL: pure logic over \c editor_lib and the core API, so the
/// `[editor]` suite covers it without a display (the thin-shell rule).

#include "barricade_editor/rebuild.hpp"
#include "barricade/world/door.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/navigation.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace barricade {
namespace editor {

/// \brief Sentinel: no buffer room corresponds to this chain entry.
///
/// Unreachable for a clean query (every chain room was issued an id by the
/// same rebuild that produced the chain), kept as the defensive default so
/// a display loop never indexes the buffer with a garbage value.
inline constexpr std::size_t kNoBufferRoom = static_cast<std::size_t>(-1);

/// \brief One hop of a generated path: a door crossing between two rooms of
/// the route.
struct PathHop {
  RoomId from{};                   ///< The room the hop departs (chain[i]).
  RoomId to{};                     ///< The room the hop arrives at (chain[i + 1]).
  NavigationEdge edge{};           ///< The edge traversed — the door decision Dijkstra made travels with the route; \c edge.doorIndex is the compiled door's exact runtime instance.
  std::optional<DoorStatus> doorStatus; ///< The door's live status, resolved through \c edge.doorIndex; \c nullopt only when the index does not resolve (defensive — impossible for compiled edges).
  double weight = 0.0;             ///< The edge's live weight at query time (the \c edgeWeight seam: open/broken/destroyed 1.0, closed 2.0).
};

/// \brief The outcome of a path query: the route's waypoints, for display.
struct EditorPathResult {
  /// The core query outcome, copied verbatim from \c Environment::findPath.
  PathResult status = PathResult::kInvalidEndpoints;

  /// The room chain, inclusive of both endpoints (\c [from, …, to]). Empty
  /// unless \c status is \c PathResult::kOk.
  std::vector<RoomId> rooms;

  /// The buffer room index per chain entry — the display key back into the
  /// buffer (room names come from the buffer; the chain carries compiled
  /// ids). \c kNoBufferRoom when a chain entry maps to no buffer room
  /// (defensive; unreachable for a clean query).
  std::vector<std::size_t> bufferRooms;

  /// One entry per consecutive room pair, in travel order. Empty unless
  /// \c status is \c PathResult::kOk.
  std::vector<PathHop> hops;

  /// Sum of the hop weights, resolved live at query time. 0 unless
  /// \c status is \c PathResult::kOk.
  double totalWeight = 0.0;

  /// Human-readable outcome for the status bar.
  std::string message;
};

/// \brief Query the shortest path between two buffer rooms against the
/// compiled environment.
///
/// Maps the buffer room indices through \c report.roomIds, runs
/// \c Environment::findPath's edges-used overload, and reports the chain,
/// the per-hop door/status/weight, and the total. Weights are resolved
/// live, so a re-query after opening or closing a door reflects the new
/// cost without any recompile.
///
/// Fail-safe, never throws on bad input: an out-of-range index, an index
/// pointing at a room the rebuild skipped (invalid ring), and
/// \c from == \c to all answer \c PathResult::kInvalidEndpoints with an
/// explanatory \c message and no chain. \c report and \c env must come from
/// the same Apply & compile; the caller owns staleness.
EditorPathResult queryEditorPath(const RebuildReport &report,
                                 const Environment &env,
                                 std::size_t fromBufferRoom,
                                 std::size_t toBufferRoom);

} // namespace editor
} // namespace barricade