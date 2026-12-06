// Issue #69: the rebuild step — buffer → fresh Blueprint. See rebuild.hpp.

#include "barricade_editor/rebuild.hpp"

#include "barricade/world/room.hpp"

#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace barricade {
namespace editor {

RebuildReport rebuildBlueprint(const EditBuffer &buffer) {
  RebuildReport report;

  // Rooms in buffer order; ids are issued 1..n in that order and are
  // never persisted. An entry whose ring no longer validates (it was
  // valid when last mutated, but geometry could have changed under it —
  // or the buffer came from a hand-edited file) is skipped and flagged.
  report.roomIds.assign(buffer.roomCount(), invalidId<RoomId>());
  std::vector<bool> roomMadeIt(buffer.roomCount(), false);
  for (std::size_t i = 0; i < buffer.roomCount(); ++i) {
    const RoomEntry &entry = buffer.rooms()[i];
    const auto definition =
        RoomDefinition::tryCreate(entry.name, entry.vertices);
    if (!definition.has_value()) {
      report.skippedRooms += 1;
      report.messages.push_back("room " + std::to_string(i) + " (\"" +
                                entry.name +
                                "\") skipped: invalid ring: " + entry.error);
      continue;
    }
    RoomId id;
    if (!ok(report.blueprint.addRoom(*definition, id))) {
      // Practically unreachable (id-space exhaustion); kept for symmetry
      // with the core's overflow guard.
      report.skippedRooms += 1;
      report.messages.push_back(
          "room " + std::to_string(i) + " skipped: id space exhausted");
      continue;
    }
    report.roomIds[i] = id;
    roomMadeIt[i] = true;
  }

  // Doors in buffer order, mapped through the index table. The specific
  // reasons are pre-checked so the report names the offending entry;
  // Blueprint::addDoor remains the final authority (shared-edge rule and
  // all), so a door that passes the pre-checks can still be refused —
  // that refusal is reported too.
  report.doorRuntimeIndices.assign(buffer.doorCount(), kNoRuntimeIndex);
  std::size_t runtimeDoorCounter = 0; // doorsRuntime follows definition order
  for (std::size_t d = 0; d < buffer.doorCount(); ++d) {
    const DoorEntry &door = buffer.doors()[d];
    const std::string where = "door " + std::to_string(d) + " (room " +
                              std::to_string(door.roomIndex) + ", edge " +
                              std::to_string(door.edgeIndex) + ")";

    if (door.roomIndex >= buffer.roomCount()) {
      report.skippedDoors += 1;
      report.messages.push_back(where +
                                " skipped: room index out of range");
      continue;
    }
    if (!roomMadeIt[door.roomIndex]) {
      report.skippedDoors += 1;
      report.messages.push_back(where +
                                " skipped: references a skipped room");
      continue;
    }
    const RoomEntry &room = buffer.rooms()[door.roomIndex];
    if (door.edgeIndex >= room.vertices.size()) {
      report.skippedDoors += 1;
      report.messages.push_back(
          where + " skipped: edge index out of range");
      continue;
    }
    if (!(door.t >= 0.0f && door.t <= 1.0f)) {
      report.skippedDoors += 1;
      report.messages.push_back(where + " skipped: t must lie in [0, 1]");
      continue;
    }
    if (!std::isfinite(door.width) || !(door.width > 0.0f)) {
      report.skippedDoors += 1;
      report.messages.push_back(
          where + " skipped: width must be positive and finite");
      continue;
    }

    if (!ok(report.blueprint.addDoor(report.roomIds[door.roomIndex],
                                     door.edgeIndex, door.t, door.width))) {
      report.skippedDoors += 1;
      report.messages.push_back(where +
                                " skipped: rejected by the blueprint "
                                "(edge not shared, or duplicate position)");
      continue;
    }
    report.doorRuntimeIndices[d] = runtimeDoorCounter++;
  }

  return report;
}

} // namespace editor
} // namespace barricade