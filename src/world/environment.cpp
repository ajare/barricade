// SIM-008: Environment room store. See environment.hpp for the ownership
// model, the SIM-002 scope rule and the determinism guarantees.

#include "barricade/world/environment.hpp"

#include <algorithm>
#include <utility>

namespace barricade {

Status Environment::addRoom(const RoomDefinition &definition, RoomId &out) {
  // Id-space guard: never issue the invalid sentinel (and nothing above
  // it). Practically unreachable, but the guarantee holds for every input,
  // mirroring WorldState::advance's overflow guard.
  if (nextRoomId_ >= RoomId::kInvalidRaw) {
    return Status::kFailure;
  }
  const RoomId id(nextRoomId_);
  rooms_.emplace(id, definition);
  // Every registered room gets an adjacency entry (empty when unconnected)
  // so exits()/isConnected() lookups are uniform.
  exits_.emplace(id, std::vector<RoomId>{});
  out = id;
  ++nextRoomId_;
  return Status::kOk;
}

bool Environment::hasRoom(RoomId id) const noexcept {
  return rooms_.find(id) != rooms_.end();
}

const RoomDefinition *Environment::room(RoomId id) const noexcept {
  const auto it = rooms_.find(id);
  return it != rooms_.end() ? &it->second : nullptr;
}

Status Environment::connectRooms(RoomId a, RoomId b) {
  if (!hasRoom(a) || !hasRoom(b)) {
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
  std::vector<RoomId> &row = exits_.at(owner);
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

} // namespace barricade
