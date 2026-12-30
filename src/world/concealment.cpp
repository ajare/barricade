// SIM-045: concealment implementation — the fail-safe resolver for the
// binary hidden state. See concealment.hpp for the module's contract (the
// binary rule, the three reveal paths, the perception gate and the
// recorded seams); the design rationale lives in the SIM-045 ticket.

#include "barricade/world/concealment.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

namespace barricade {

const ConcealmentState *findConcealment(const WorldState &world,
                                        EntityId id) noexcept {
  // The findSenses chain, verbatim: token validity, the entt conversion,
  // then the component lookup. Null at every fail-safe step — invalid,
  // stale, foreign or garbage tokens, dead entities, and live entities
  // without the component (unreachable for agents: both spawn paths attach
  // it; the entt seam can still inject one, and the answer stays null).
  if (!world.entities().valid(id)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(id, entity)) {
    return nullptr;
  }
  return world.entities().enttRegistry().try_get<ConcealmentState>(entity);
}

} // namespace barricade