// SIM-008: RoomDefinition implementation. See room.hpp for the
// validate-once invariant and the identity split (Environment issues ids).

#include "barricade/world/room.hpp"

#include "barricade/core/geometry.hpp"

#include <utility>

namespace barricade {

std::optional<RoomDefinition> RoomDefinition::tryCreate(std::string name,
                                                        std::vector<Vec2> vertices) {
  // Validate first: an invalid ring produces no definition — invalid rooms
  // are unconstructable, not merely discouraged.
  if (!isSimplePolygon(vertices)) {
    return std::nullopt;
  }
  RoomDefinition def;
  def.name_ = std::move(name);
  def.vertices_ = std::move(vertices);
  return def;
}

} // namespace barricade