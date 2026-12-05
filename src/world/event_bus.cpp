// SIM-005: EventBus implementation. See event_bus.hpp for the ordering,
// lifetime and recursion-guard rules this implementation upholds.

#include "barricade/world/event_bus.hpp"

#include "barricade/world/world_state.hpp"

namespace barricade {

std::size_t EventBus::pending() const noexcept { return queue_.size(); }

void EventBus::resolve(WorldState &world) {
  if (queue_.empty()) {
    return; // No-op: nothing was published since the last resolution.
  }

  // Detach the queue first (same discipline as the scheduler's phase-3
  // batch): events published by handlers during the drain land in the
  // fresh queue_ and are delivered on the next resolve(), never
  // invalidating the iteration in hand.
  std::vector<Queued> batch;
  batch.swap(queue_);

  // Snapshot the subscriber list: subscribing from inside a handler takes
  // effect on the next resolve(), not mid-drain. (No unsubscribe API
  // exists yet, so the subscribe-during-drain case is the only mutation
  // handlers can perform.)
  const std::vector<Subscriber> handlers = subscribers_;

  // Event-major delivery: for each queued event (publication order),
  // every subscriber runs (registration order); each wrapper is a no-op
  // for events that are not its type. The batch dies here — events are
  // delivered exactly once and then destroyed (no history).
  for (const Queued &entry : batch) {
    for (const Subscriber &sub : handlers) {
      sub.call(entry.event, world);
    }
  }
}

} // namespace barricade