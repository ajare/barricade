// The path tool: generate a room-to-room path against the compiled
// environment and report its waypoints. See path_tool.hpp. Test-only
// tooling: nothing here is executed, serialised, or validated beyond the
// core query's own contract.

#include "barricade_editor/path_tool.hpp"

#include "barricade/world/door.hpp"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace barricade {
namespace editor {

EditorPathResult queryEditorPath(const RebuildReport &report,
                                 const Environment &env,
                                 std::size_t fromBufferRoom,
                                 std::size_t toBufferRoom) {
  EditorPathResult result;

  // Map the buffer indices through the ids issued by the last rebuild. An
  // index out of range, or one pointing at a room the rebuild skipped
  // (invalid ring), has no compiled vertex to query: the environment was
  // built without it.
  if (fromBufferRoom >= report.roomIds.size() ||
      toBufferRoom >= report.roomIds.size()) {
    result.message = "room index out of range";
    return result;
  }
  const RoomId from = report.roomIds[fromBufferRoom];
  const RoomId to = report.roomIds[toBufferRoom];
  if (!from.valid()) {
    result.message = "room " + std::to_string(fromBufferRoom) +
                     " was skipped by the rebuild (invalid ring)";
    return result;
  }
  if (!to.valid()) {
    result.message = "room " + std::to_string(toBufferRoom) +
                     " was skipped by the rebuild (invalid ring)";
    return result;
  }
  if (from == to) {
    result.message = "start and end are the same room";
    return result;
  }

  std::vector<RoomId> rooms;
  std::vector<NavigationEdge> edges;
  result.status = env.findPath(from, to, rooms, edges);

  if (result.status == PathResult::kNoRoute) {
    result.message =
        "no route: the goal is not reachable at finite cost (locked doors "
        "count as absent)";
    return result;
  }
  if (result.status != PathResult::kOk) {
    // Unreachable after the pre-checks above unless report and env disagree
    // (a stale pairing); the core's fail-safe answer passes through.
    result.message = "invalid endpoints";
    return result;
  }

  // Reverse-map the buffer index per chain room: the chain carries compiled
  // ids, but the display reads names (and the viewport reads geometry) from
  // the buffer. A clean chain always maps — every room was issued its id by
  // this same rebuild — so kNoBufferRoom stays the defensive default.
  result.rooms = std::move(rooms);
  result.bufferRooms.assign(result.rooms.size(), kNoBufferRoom);
  for (std::size_t i = 0; i < result.rooms.size(); ++i) {
    for (std::size_t b = 0; b < report.roomIds.size(); ++b) {
      if (report.roomIds[b] == result.rooms[i]) {
        result.bufferRooms[i] = b;
        break;
      }
    }
  }

  // One hop per consecutive room pair: the weight resolved live through the
  // edgeWeight seam, the door's status through the edge's compile-time
  // index. The edges are exactly the ones the relaxation used, so the
  // reported door decisions are the route's own, not re-resolved guesses.
  result.hops.reserve(edges.size());
  for (std::size_t i = 0; i < edges.size(); ++i) {
    PathHop hop;
    hop.from = result.rooms[i];
    hop.to = result.rooms[i + 1];
    hop.edge = edges[i];
    hop.weight = edgeWeight(env, hop.from, hop.edge);
    if (const DoorRuntime *door = env.doorByIndex(hop.edge.doorIndex)) {
      hop.doorStatus = door->status;
    }
    result.totalWeight += hop.weight;
    result.hops.push_back(std::move(hop));
  }

  char buf[128];
  std::snprintf(buf, sizeof(buf),
                "route found: %zu room(s), %zu door(s), total cost %.2f",
                result.rooms.size(), result.hops.size(), result.totalWeight);
  result.message = buf;
  return result;
}

} // namespace editor
} // namespace barricade