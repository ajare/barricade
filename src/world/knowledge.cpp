// SIM-014: Character knowledge base implementation. See knowledge.hpp for
// the belief/truth split, the update path and the staleness policy;
// docs/proposals/sim-014-character-knowledge.md for the design rationale
// and docs/systems/knowledge.md for the system view.

#include "barricade/world/knowledge.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <vector>

namespace barricade {
namespace {

/// \brief Mutable fail-safe resolver for an entity's \c KnowledgeBase.
///
/// The write-side twin of \c findKnowledge: null for invalid, stale,
/// foreign or garbage tokens and for live entities without the component
/// (same posture — never throws, never UB). The handler and the prune task
/// both mutate components, so neither can go through the const query.
KnowledgeBase *findKnowledgeMutable(WorldState &world,
                                    EntityId observer) noexcept {
  if (!world.entities().valid(observer)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(observer, entity)) {
    return nullptr;
  }
  return world.entities().enttRegistry().try_get<KnowledgeBase>(entity);
}

/// \brief The entities holding a \c KnowledgeBase, ascending token order.
///
/// The SIM-012 determinism rule: entt's iteration order depends on the
/// create/destroy history, so every walk that could ever become observable
/// sorts explicitly. Both subscribers below and \c updateKnowledge use
/// this; the destroy-invalidation result is order-independent today (each
/// component is erased by key), and the sorted walk keeps that a property
/// of the code, not of the entt version.
std::vector<EntityId> knowledgeHolders(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<EntityId> out;
  auto view = registry.view<KnowledgeBase>();
  for (const entt::entity entity : view) {
    out.push_back(EntityRegistry::tokenFromEntt(entity));
  }
  std::sort(out.begin(), out.end());
  return out;
}

} // namespace

void installKnowledge(WorldState &world) {
  // The ObservationMade handler: the one code path that turns an event
  // into belief, and only into the component the record names. Payload
  // only — it reads no world state beyond resolving the observer's own
  // component, so knowledge cannot leak from omniscient inspection (the
  // ticket's "from observations, not direct world-state inspection").
  world.events().subscribe<ObservationMade>(
      [](const ObservationMade &event, WorldState &world) {
        const Observation &obs = event.observation;
        KnowledgeBase *kb = findKnowledgeMutable(world, obs.observer);
        if (kb == nullptr) {
          return; // Observer destroyed or component-less: silent drop.
        }
        // Records are data, never content-filtered (R4): a self-record
        // (observer == observed, which the perception rules never
        // produce) creates a self-belief slot, and the observed token is
        // a map key, never validated against the registry — a record
        // naming a dead or never-existed entity keys a slot that
        // staleness later prunes. See knowledge.hpp's update-path docs.

        // The log records what the channel delivered — history outlives
        // belief, so it is exempt from the monotonicity guard below.
        kb->observations.push_back(obs);

        // Guard (R4): the real pipeline cannot deliver out-of-order
        // records (the bus is publication-order, simulation time never
        // runs backwards), but a seam-injected older record must not roll
        // back a newer belief. Equal timestamps (re-emitted duplicates)
        // are admitted: the upsert rewrites the same values.
        const auto it = kb->known.find(obs.observed);
        if (it != kb->known.end() && obs.time < it->second.lastObserved) {
          return;
        }

        // Whole-record atomic upsert (R3): the belief slot is one snapshot,
        // written in one pass — position, room, time and confidence always
        // agree on the instant the observation froze.
        KnownEntity &known = kb->known[obs.observed];
        known.lastKnownPosition = obs.position;
        known.lastKnownRoom = obs.room;
        known.lastObserved = obs.time;
        known.confidence = obs.confidence;
        known.source = obs.source; // SIM-047: provenance rides the record.
        kb->knownRooms.insert(obs.room);
      });

  // The EntityDestroyed handler (proposal D1): drop the destroyed token's
  // entry from every knowledge base. A registry-integrity measure rather
  // than perception — agents would otherwise hold current-looking beliefs
  // about entities that no longer exist, and the common case of the
  // SIM-013 §5.1 token-recycling hazard (a reused slot mints a different
  // version, so the stale entry never matches again) is covered. The log
  // keeps the raw records: history outlives belief.
  world.events().subscribe<EntityDestroyed>(
      [](const EntityDestroyed &event, WorldState &world) {
        for (const EntityId holder : knowledgeHolders(world)) {
          if (KnowledgeBase *kb = findKnowledgeMutable(world, holder)) {
            kb->known.erase(event.entity);
          }
        }
      });
}

void resolveObservations(WorldState &world) {
  // Deliver this turn's ObservationMade events now — not in phase 5 — so
  // installKnowledge's handler installs them as belief before generation
  // and the decision loop read them (the one-turn belief lag is gone).
  // Only observations resolve here: the action executor's stamps and the
  // decision loop's discards stay queued for phase 5, so their delivery
  // timing is unchanged. Perception has already run this turn, so every
  // observation of the turn is in the queue; resolving after all perception
  // runs keeps belief from feeding perception within a turn (fairness
  // point 3, simulation.hpp).
  world.events().resolveType<ObservationMade>(world);
}

void updateKnowledge(WorldState &world) {
  const SimTimePoint now = world.now();
  for (const EntityId holder : knowledgeHolders(world)) {
    KnowledgeBase *kb = findKnowledgeMutable(world, holder);
    if (kb == nullptr) {
      continue; // Fail-safe; unreachable via the sorted view.
    }
    // Prune the fully-stale entries; std::map iteration is in id order, so
    // the erase walk is deterministic. Partial staleness stays: an entry
    // with one fresh fact is still useful knowledge. The log and
    // knownRooms are never touched.
    for (auto it = kb->known.begin(); it != kb->known.end();) {
      if (entryIsStale(it->second, now)) {
        it = kb->known.erase(it);
      } else {
        ++it;
      }
    }
  }
}

const KnowledgeBase *findKnowledge(const WorldState &world,
                                   EntityId observer) noexcept {
  if (!world.entities().valid(observer)) {
    return nullptr;
  }
  entt::entity entity{};
  if (!EntityRegistry::tokenToEntt(observer, entity)) {
    return nullptr;
  }
  return world.entities().enttRegistry().try_get<KnowledgeBase>(entity);
}

const KnownEntity *findKnownEntity(const WorldState &world, EntityId observer,
                                   EntityId target) noexcept {
  const KnowledgeBase *kb = findKnowledge(world, observer);
  if (kb == nullptr) {
    return nullptr;
  }
  const auto it = kb->known.find(target);
  if (it == kb->known.end()) {
    return nullptr;
  }
  return &it->second;
}

bool knowsRoom(const WorldState &world, EntityId observer, RoomId room) noexcept {
  const KnowledgeBase *kb = findKnowledge(world, observer);
  if (kb == nullptr) {
    return false;
  }
  return kb->knownRooms.count(room) > 0;
}

// ---------------------------------------------------------------------------
// Heard disturbances (SIM-041 D2: a read-side query over the log — the
// log already tracks every delivery; this surfaces the hearing half)
// ---------------------------------------------------------------------------

std::vector<Observation> recentHearings(const WorldState &world,
                                        EntityId observer,
                                        SimTimePoint now) noexcept {
  // The production window rides the default policy (SIM-041 D3): a
  // disturbance's retention coincides with every entity fact's staleness
  // window until a ruling (SIM-048's acoustic model) splits them.
  return recentHearings(world, observer, now, kKnowledgeStaleDuration);
}

std::vector<Observation> recentHearings(const WorldState &world,
                                        EntityId observer,
                                        SimTimePoint now,
                                        SimDuration window) noexcept {
  std::vector<Observation> out;
  const KnowledgeBase *kb = findKnowledge(world, observer);
  if (kb == nullptr) {
    return out; // Fail-safe: the findKnowledge posture, empty never null.
  }
  // Delivery order is the log's order (publication order — deterministic).
  // Copies, never references: the log is append-only, but push_back can
  // reallocate its storage, so pointers into it would dangle after the
  // next delivery (SIM-041 D2's contract).
  for (const Observation &obs : kb->observations) {
    if (obs.reason != ObservationKind::kHearing) {
      continue;
    }
    // Freshness is the complement of the staleness rule: stale is strictly
    // past the window, so an equal age is still recent; a future-dated
    // record (negative age) passes — the fail-safe direction staleness
    // takes (belief held longer, never dropped early).
    if ((now - obs.time) <= window) {
      out.push_back(obs);
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Staleness (pure functions of the record and now; never write)
// ---------------------------------------------------------------------------

bool factIsStale(const KnownEntity &entry, KnowledgeFact fact,
                 SimTimePoint now) noexcept {
  return (now - entry.lastObserved) > staleDurationFor(fact);
}

bool factIsStale(const KnownEntity &entry, KnowledgeFact fact,
                 SimTimePoint now, SimDuration window) noexcept {
  (void)fact; // The explicit window takes precedence; kept for shape.
  return (now - entry.lastObserved) > window;
}

bool entryIsStale(const KnownEntity &entry, SimTimePoint now) noexcept {
  for (const KnowledgeFact fact : kAllKnowledgeFacts) {
    if (!factIsStale(entry, fact, now)) {
      return false; // One fresh fact: the entry is still useful knowledge.
    }
  }
  return true; // Every fact stale: the prune candidate.
}

} // namespace barricade