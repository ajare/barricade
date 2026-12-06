// SIM-008/SIM-009: Environment implementation — structural connectivity
// (SIM-008) and the compile pipeline that builds the runtime forms
// (SIM-009). See environment.hpp for the ownership model, the edit/runtime
// split and the guarantees.

#include "barricade/world/environment.hpp"

#include "barricade/core/geometry.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace barricade {

namespace {

/// \brief A wall segment emitted while cutting one room edge, before
/// cross-room deduplication. Carries the provenance needed to map walls
/// back to room rings and doors.
struct CandidateWall {
  Vec2 start;         ///< Canonical-oriented endpoint.
  Vec2 end;           ///< Canonical-oriented endpoint.
  RoomId room;        ///< Provenance: the room whose edge produced it.
  std::size_t edgeIndex; ///< Provenance: the edge index within that ring.
  float t0;           ///< Parameter range along the source edge [0, 1].
  float t1;
  std::size_t id;     ///< Emission index: stable identity across the sort.
};

/// \brief Canonical segment orientation: flip so the segment runs east, or
/// north when vertical.
///
/// Walls authored in opposite directions by the two rooms sharing a
/// boundary must compare equal for deduplication. Only the endpoints are
/// touched; the source-edge parameters (t0/t1) are orientation-independent.
void canonicalize(CandidateWall &c) {
  if (c.end.x < c.start.x || (c.end.x == c.start.x && c.end.y < c.start.y)) {
    std::swap(c.start, c.end);
  }
}

} // namespace

void Environment::compile(const Blueprint &blueprint) {
  // -----------------------------------------------------------------------
  // 1. Collect every distinct vertex position across all rooms. These are
  //    the cut points: every wall ends only where a vertex position lies.
  // -----------------------------------------------------------------------
  std::vector<Vec2> vertices;
  for (const auto &[roomId, def] : blueprint.rooms()) {
    for (const Vec2 &v : def.vertices()) {
      bool seen = false;
      for (const Vec2 &u : vertices) {
        if (approxEqual(v, u, kGeometryEpsilon)) {
          seen = true;
          break;
        }
      }
      if (!seen) {
        vertices.push_back(v);
      }
    }
  }

  // -----------------------------------------------------------------------
  // 2. Cut every room edge at the vertex positions lying on it.
  //
  //    Cut points are the projections of on-edge vertex positions onto the
  //    edge line, so each emitted wall lies exactly on its source edge and
  //    door resolution stays exact. Candidates are emitted in ring order
  //    (rooms in RoomId order, edges in ring order, subsegments along the
  //    edge), which is what makes the whole pass deterministic.
  // -----------------------------------------------------------------------
  std::vector<CandidateWall> candidates;
  struct RoomSpan {
    RoomId room;
    std::size_t firstId; ///< First candidate emission id (zero candidates:
                         ///< count 0, the range is simply empty).
    std::size_t count;   ///< How many candidates the room emitted.
  };
  std::vector<RoomSpan> roomSpans;
  roomSpans.reserve(blueprint.rooms().size());

  for (const auto &[roomId, def] : blueprint.rooms()) {
    const std::vector<Vec2> &ring = def.vertices();
    const std::size_t n = ring.size();
    const std::size_t firstId = candidates.size();

    for (std::size_t k = 0; k < n; ++k) {
      const Vec2 a = ring[k];
      const Vec2 b = ring[(k + 1) % n];
      const Vec2 dir = b - a;
      const float lenSq = dot(dir, dir); // > 0: rings have no zero-length edges

      // Cut parameters along this edge: the endpoints, plus every vertex
      // position within kGeometryEpsilon of the edge line and inside the
      // edge's parameter range.
      std::vector<float> cuts{0.0f, 1.0f};
      for (const Vec2 &p : vertices) {
        if (std::fabs(lineSide(a, b, p)) > kGeometryEpsilon) {
          continue;
        }
        const float t = dot(p - a, dir) / lenSq;
        if (t >= 0.0f && t <= 1.0f) {
          cuts.push_back(t);
        }
      }
      std::sort(cuts.begin(), cuts.end());

      // Merge cuts closer together than the tolerance expressed in metres
      // (they would emit degenerate slivers); the final cut (the edge
      // endpoint) is always kept so walls reach the corners exactly.
      const float len = std::sqrt(lenSq);
      std::vector<float> kept;
      kept.reserve(cuts.size());
      for (std::size_t i = 0; i < cuts.size(); ++i) {
        const bool last = (i + 1 == cuts.size());
        if (!kept.empty() && !last &&
            (cuts[i] - kept.back()) * len <= kGeometryEpsilon) {
          continue;
        }
        kept.push_back(cuts[i]);
      }

      for (std::size_t i = 0; i + 1 < kept.size(); ++i) {
        const float t0 = kept[i];
        const float t1 = kept[i + 1];
        if ((t1 - t0) * len <= kGeometryEpsilon) {
          continue; // Degenerate sliver.
        }
        candidates.push_back(CandidateWall{a + dir * t0, a + dir * t1, roomId,
                                           k, t0, t1, candidates.size()});
      }
    }
    roomSpans.push_back(
        RoomSpan{roomId, firstId, candidates.size() - firstId});
  }

  // -----------------------------------------------------------------------
  // 3. Canonicalize orientation, then deduplicate: walls emitted by
  //    different rooms on the same boundary must collapse to one wall.
  //
  //    Sorting by exact endpoint coordinates (stable, so equal keys keep
  //    emission order) gives a deterministic order; near-identical walls
  //    within kGeometryEpsilon merge into the first representative.
  // -----------------------------------------------------------------------
  for (CandidateWall &c : candidates) {
    canonicalize(c);
  }
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const CandidateWall &lhs, const CandidateWall &rhs) {
                     if (lhs.start.x != rhs.start.x) {
                       return lhs.start.x < rhs.start.x;
                     }
                     if (lhs.start.y != rhs.start.y) {
                       return lhs.start.y < rhs.start.y;
                     }
                     if (lhs.end.x != rhs.end.x) {
                       return lhs.end.x < rhs.end.x;
                     }
                     return lhs.end.y < rhs.end.y;
                   });

  std::vector<WallRuntime> walls;
  // Indexed by candidate *emission id* (stable across the sort): the final
  // wall index for every emitted candidate.
  std::vector<std::size_t> wallOfCandidate(candidates.size());
  for (const CandidateWall &c : candidates) {
    std::size_t wallIdx = walls.size();
    for (std::size_t w = 0; w < walls.size(); ++w) {
      // Compare endpoint *sets*, not ordered pairs: canonical orientation
      // can still flip a near-vertical wall one way or the other when the
      // two rooms' corners differ at float precision, and the endpoint set
      // is what "same wall" means.
      const bool sameWall =
          (approxEqual(c.start, walls[w].start) &&
           approxEqual(c.end, walls[w].end)) ||
          (approxEqual(c.start, walls[w].end) &&
           approxEqual(c.end, walls[w].start));
      if (sameWall) {
        wallIdx = w;
        break;
      }
    }
    if (wallIdx == walls.size()) {
      walls.push_back(WallRuntime{c.start, c.end});
    }
    wallOfCandidate[c.id] = wallIdx;
  }

  // -----------------------------------------------------------------------
  // 4. Room runtimes: each room's boundary as its wall indices, in ring
  //    order (the emission order recorded per room span).
  // -----------------------------------------------------------------------
  std::map<RoomId, RoomRuntime> roomsRuntime;
  for (const RoomSpan &span : roomSpans) {
    RoomRuntime runtime;
    runtime.wallIndices.reserve(span.count);
    for (std::size_t i = 0; i < span.count; ++i) {
      runtime.wallIndices.push_back(wallOfCandidate[span.firstId + i]);
    }
    roomsRuntime.emplace(span.room, std::move(runtime));
  }

  // -----------------------------------------------------------------------
  // 5. Door runtimes: resolve each definition's authored point to the wall
  //    subsegment containing it.
  //
  //    Matching happens in the source edge's parameter space: the door's
  //    t and the candidate t-ranges are both parameters of the same edge,
  //    so no geometric round-trip is needed (re-projecting the point would
  //    reintroduce float error proportional to the coordinate magnitude).
  //    The edge's subsegments partition [0, 1] up to gaps of at most one
  //    tolerance width (slivers), and the slack below covers those gaps,
  //    so a containing candidate always exists for an accepted definition —
  //    the skip below is a safety net, not a live path.
  // -----------------------------------------------------------------------
  std::vector<DoorRuntime> doors;
  doors.reserve(blueprint.doors().size());
  for (const DoorDefinition &def : blueprint.doors()) {
    const RoomDefinition *roomDef = blueprint.room(def.room);
    if (roomDef == nullptr || def.edgeIndex >= roomDef->vertices().size()) {
      continue; // Unreachable: Blueprint::addDoor validated this.
    }
    const std::vector<Vec2> &ring = roomDef->vertices();
    const Vec2 a = ring[def.edgeIndex];
    const Vec2 b = ring[(def.edgeIndex + 1) % ring.size()];
    const Vec2 dir = b - a;
    const float lenSq = dot(dir, dir); // > 0: rings have no zero-length edges
    // Tolerance expressed in parameter units of this edge.
    const float slack = kGeometryEpsilon / std::sqrt(lenSq);

    std::size_t hitWall = 0;
    bool resolved = false;
    // Pass 1: prefer the subsegment the door is strictly inside. A door
    // exactly at a cut point is inside neither; pass 2 settles it.
    for (const CandidateWall &c : candidates) {
      if (c.room != def.room || c.edgeIndex != def.edgeIndex) {
        continue;
      }
      if (def.t > c.t0 && def.t < c.t1) {
        hitWall = wallOfCandidate[c.id];
        resolved = true;
        break;
      }
    }
    // Pass 2: boundary matches within slack (covers exact cut points and
    // the sliver gaps described above).
    if (!resolved) {
      for (const CandidateWall &c : candidates) {
        if (c.room != def.room || c.edgeIndex != def.edgeIndex) {
          continue;
        }
        if (def.t >= c.t0 - slack && def.t <= c.t1 + slack) {
          hitWall = wallOfCandidate[c.id];
          resolved = true;
          break;
        }
      }
    }
    if (!resolved) {
      continue; // Safety net; never emit a phantom door.
    }

    // wallT is geometric: the authored point on the resolved wall.
    const Vec2 p = a + dir * def.t;
    const WallRuntime &wall = walls[hitWall];
    const Vec2 wallDir = wall.end - wall.start;
    const float wallLenSq = dot(wallDir, wallDir);
    float wallT =
        wallLenSq > 0.0f ? dot(p - wall.start, wallDir) / wallLenSq : 0.0f;
    wallT = std::clamp(wallT, 0.0f, 1.0f);

    doors.push_back(DoorRuntime{def.room,
                                def.edgeIndex,
                                def.t,
                                def.width,
                                hitWall,
                                wallT,
                                DoorStatus::kClosed});
  }

  // -----------------------------------------------------------------------
  // 6. Commit. All heavy work happened in locals; the move-assignments
  //    below are no-throw, so an exception anywhere above leaves the
  //    previous runtime state fully intact (strong guarantee).
  // -----------------------------------------------------------------------
  walls_ = std::move(walls);
  roomsRuntime_ = std::move(roomsRuntime);
  doorsRuntime_ = std::move(doors);

  // Prune connectivity to the compiled rooms: exits_ must never reference a
  // room the environment does not know. Compiling the same blueprint (the
  // normal grow-only flow) keeps every edge; compiling a blueprint that
  // dropped a connected room removes that edge. No-throw: erase/remove_if
  // do not allocate.
  for (auto row = exits_.begin(); row != exits_.end();) {
    if (roomsRuntime_.find(row->first) == roomsRuntime_.end()) {
      row = exits_.erase(row);
      continue;
    }
    std::vector<RoomId> &list = row->second;
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](RoomId id) {
                                return roomsRuntime_.find(id) ==
                                       roomsRuntime_.end();
                              }),
               list.end());
    if (list.empty()) {
      row = exits_.erase(row);
    } else {
      ++row;
    }
  }
}

// ---------------------------------------------------------------------------
// Structural connectivity (SIM-008)
// ---------------------------------------------------------------------------

Status Environment::connectRooms(RoomId a, RoomId b) {
  if (!hasCompiledRoom(a) || !hasCompiledRoom(b)) {
    // The environment only knows rooms from the most recent compile.
    return Status::kFailure;
  }
  if (a == b) {
    // A room is not connected to itself; the navigation graph (SIM-011)
    // never needs a self-loop.
    return Status::kFailure;
  }
  if (isConnected(a, b)) {
    // Explicit rejection rather than silent idempotence: callers cannot
    // assume connectRooms is a no-op when already connected.
    return Status::kFailure;
  }
  // Record the edge in both adjacency lists with a strong guarantee. The two
  // inserts are not jointly no-throw (each may allocate), so if the second one
  // throws we undo the first: otherwise the graph would carry a one-sided edge
  // that isConnected(a, b) sees but isConnected(b, a) does not, breaking the
  // symmetry invariant this class documents.
  addExitSorted(a, b);
  try {
    addExitSorted(b, a);
  } catch (...) {
    removeExit(a, b);
    throw;
  }
  return Status::kOk;
}

bool Environment::isConnected(RoomId a, RoomId b) const noexcept {
  const auto row = exits_.find(a);
  if (row == exits_.end() || a == b) {
    return false;
  }
  return std::binary_search(row->second.begin(), row->second.end(), b);
}

std::span<const RoomId> Environment::exits(RoomId id) const noexcept {
  const auto row = exits_.find(id);
  if (row == exits_.end()) {
    return {};
  }
  return {row->second.data(), row->second.size()};
}

void Environment::addExitSorted(RoomId owner, RoomId exitId) {
  // operator[] creates the row on first use: adjacency entries are no
  // longer pre-created at addRoom time (the room store moved to Blueprint).
  std::vector<RoomId> &row = exits_[owner];
  row.insert(std::lower_bound(row.begin(), row.end(), exitId), exitId);
}

void Environment::removeExit(RoomId owner, RoomId exitId) {
  const auto row = exits_.find(owner);
  if (row == exits_.end()) {
    return;
  }
  std::vector<RoomId> &list = row->second;
  const auto it = std::lower_bound(list.begin(), list.end(), exitId);
  if (it != list.end() && *it == exitId) {
    list.erase(it);
  }
}

bool Environment::hasCompiledRoom(RoomId id) const noexcept {
  return roomsRuntime_.find(id) != roomsRuntime_.end();
}

// ---------------------------------------------------------------------------
// Doors (SIM-009)
// ---------------------------------------------------------------------------

Status Environment::openDoor(RoomId room, std::size_t edgeIndex, float t) {
  DoorRuntime *door = findDoor(room, edgeIndex, t);
  if (door == nullptr) {
    return Status::kFailure;
  }
  switch (door->status) {
  case DoorStatus::kClosed:
    door->status = DoorStatus::kOpen;
    return Status::kOk;
  case DoorStatus::kOpen:
    return Status::kOk; // Successful no-op.
  case DoorStatus::kLocked:
  case DoorStatus::kBroken:
  case DoorStatus::kDestroyed:
    return Status::kFailure;
  }
  return Status::kFailure; // Unreachable; keeps the switch exhaustive-safe.
}

Status Environment::closeDoor(RoomId room, std::size_t edgeIndex, float t) {
  DoorRuntime *door = findDoor(room, edgeIndex, t);
  if (door == nullptr) {
    return Status::kFailure;
  }
  switch (door->status) {
  case DoorStatus::kOpen:
    door->status = DoorStatus::kClosed;
    return Status::kOk;
  case DoorStatus::kClosed:
    return Status::kOk; // Successful no-op.
  case DoorStatus::kLocked:
  case DoorStatus::kBroken:
  case DoorStatus::kDestroyed:
    return Status::kFailure;
  }
  return Status::kFailure; // Unreachable; keeps the switch exhaustive-safe.
}

bool Environment::isPassable(RoomId room, std::size_t edgeIndex,
                             float t) const {
  const DoorRuntime *door = findDoor(room, edgeIndex, t);
  // Fail-safe: no door at these coordinates means no passage.
  return door != nullptr && statusAllowsPassage(door->status);
}

std::optional<DoorStatus> Environment::doorStatus(RoomId room,
                                                  std::size_t edgeIndex,
                                                  float t) const {
  const DoorRuntime *door = findDoor(room, edgeIndex, t);
  if (door == nullptr) {
    return std::nullopt;
  }
  return door->status;
}

const DoorRuntime *Environment::findDoor(RoomId room, std::size_t edgeIndex,
                                         float t) const noexcept {
  for (const DoorRuntime &door : doorsRuntime_) {
    if (door.room == room && door.edgeIndex == edgeIndex &&
        std::fabs(door.t - t) <= kGeometryEpsilon) {
      return &door;
    }
  }
  return nullptr;
}

DoorRuntime *Environment::findDoor(RoomId room, std::size_t edgeIndex,
                                   float t) noexcept {
  for (DoorRuntime &door : doorsRuntime_) {
    if (door.room == room && door.edgeIndex == edgeIndex &&
        std::fabs(door.t - t) <= kGeometryEpsilon) {
      return &door;
    }
  }
  return nullptr;
}

const std::vector<WallRuntime> &Environment::walls() const noexcept {
  return walls_;
}

const std::map<RoomId, RoomRuntime> &Environment::roomsRuntime() const noexcept {
  return roomsRuntime_;
}

const std::vector<DoorRuntime> &Environment::doorsRuntime() const noexcept {
  return doorsRuntime_;
}

} // namespace barricade