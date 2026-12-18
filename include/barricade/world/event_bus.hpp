#pragma once

/// \file
/// \brief Typed event publication and subscription (SIM-005).
///
/// \par What this is
/// \c EventBus lets systems communicate important state changes **without
/// direct dependencies on one another**: a publisher enqueues a typed event
/// (\c EntityCreated, \c ThreatDetected, …) and every subscriber of that
/// type is notified at the next resolution point. The publisher never
/// references a subscriber and vice versa; both only know \c WorldState,
/// which owns the bus.
///
/// \par Events vs scheduled tasks (the conceptual difference)
/// These are orthogonal mechanisms and must not be conflated:
/// - A **SIM-004 scheduled task** answers *"when"*: deferred work with a
///   due time. It is a payload-less callback owned by the code that
///   scheduled it, and it always runs — the scheduler is the interested
///   party. It lives in the scheduler's due queue and executes in phase 3.
/// - An **event** answers *"what happened"*: a notification carrying data.
///   It is published by one system and delivered **by type** to any number
///   of subscribers the publisher does not know about; if nobody
///   subscribes, the event evaporates after resolution. It lives in the
///   bus queue and is delivered in phase 5.
///
/// Decision rule: *"at time T, do this"* → scheduled task; *"X happened and
/// several systems might care"* → event. The two compose freely — a task
/// may publish events, systems may schedule tasks and subscribe to events.
///
/// \par Queued resolution (the ticket's decision point)
/// Resolution is **queued only**; there is no immediate-dispatch mode.
/// \c publish() never runs a handler — it enqueues. Delivery happens at a
/// resolution point that drains the queue: \c resolve() runs in **phase 5**
/// of a simulation step (the resolution point SIM-004 reserved), and
/// \c resolveType<T> delivers just the \c T subset and may run mid-phase
/// (the simulation's belief installation does — \c resolveObservations,
/// between perception and generation; knowledge.hpp). Consequences:
/// - Events published during phases 1–4 of a step (by tasks or systems)
///   are resolved in **phase 5 of the same step** — queued until the phase
///   boundary, then delivered with \c world.now() already advanced — unless
///   a mid-phase \c resolveType<T> claims their type first.
/// - Events published **during** resolution (by handlers) wait for the
///   **next** resolution point.
///
/// \par Ordering rules (explicit and deterministic)
/// - Events are delivered in **publication order**: the queue is a single
///   append-only vector, so delivery order *is* append order and ties are
///   impossible by construction.
/// - For each event, handlers run in **subscription-registration order**.
///   Re-subscribing the same callable runs it twice (list, not set — the
///   \c Scheduler::addSystem philosophy).
/// - There are no per-type queues and no priorities: a \c ThreatDetected
///   published after an \c EntityCreated is always delivered after it.
///
/// \par Lifetime
/// An event exists in the queue from \c publish() until the \c resolve()
/// that delivers it; after delivery it is destroyed. There is no event
/// history and no replay (SIM-065 owns replay, via state snapshots).
///
/// \par The recursion guard (structural, not policed)
/// Unbounded recursive dispatch is impossible by construction:
/// 1. \c publish() never dispatches — a handler publishing re-enters the
///    queue only; handler call depth within one \c resolve() is one.
/// 2. \c resolve() drains once per step — events published during the
///    drain land in the fresh queue and are delivered next step, so a
///    self-republishing handler produces exactly one delivery per step:
///    a steady drip, never a cascade. \c resolveType<T> follows the same
///    discipline for its subset (a \c T published mid-drain waits for the
///    next resolution point). This extends SIM-004's anti-cascade rule to
///    events.
///
/// \par Drain-time mutation
/// Both the queue and the subscriber list are **snapshotted** at the start
/// of \c resolve(): a handler that publishes (or subscribes) affects the
/// *next* resolution, never the drain in hand. There is no unsubscribe API
/// yet (deliberate: no ticket needs it; add it when a subscriber's lifetime
/// demands it).
///
/// \par Exceptions and threading
/// Handlers follow the repo-wide status-code convention and are expected
/// not to throw; the bus does not catch. A throwing handler propagates out
/// of \c resolve(); the remainder of the in-flight (already detached)
/// batch is lost — the same at-most-once posture as the scheduler's task
/// batch — while events published before the throw survive (delivered or
/// still queued for the next resolve). The bus remains usable afterwards.
/// Everything is single-threaded, like the rest of the library.
/// \c resolve() is not reentrant (same posture as \c Scheduler::step()).

#include "barricade/world/events.hpp"

#include <cstddef>
#include <functional>
#include <utility>
#include <vector>

namespace barricade {

class WorldState; ///< Handlers receive the world per the SIM-003 contract.

/// \brief Handler for one event type.
///
/// Receives the event payload (const) and the world, per the SIM-003
/// access contract: state is passed in, never owned. A handler may mutate
/// the world, schedule tasks or publish further events (the latter is
/// delivered next step — see the file-level recursion guard).
template <typename T>
using EventHandler = std::function<void(const T &, WorldState &)>;

/// \brief Typed event queue: publish, subscribe, resolve.
///
/// Owned by value inside \c WorldState (a state category: it owns the
/// queued events and the subscription table) and reached through
/// \c WorldState::events(). One bus per world; the scheduler's phase 5
/// calls \c resolve() once per step. Copyable by default, but copying
/// duplicates queues and subscriptions — treat a bus as belonging to one
/// simulation run (same posture as \c Scheduler).
class EventBus {
public:
  /// \brief Default constructor: empty queue, no subscribers.
  EventBus() = default;

  /// \brief Subscribe a handler to one event type.
  ///
  /// The handler runs (in subscription-registration order among same-type
  /// subscribers) at the resolution of every event of that type published
  /// from now on. Subscribing during a \c resolve() takes effect on the
  /// next resolution (the subscriber list is snapshotted at drain start).
  ///
  /// \tparam T Must be one of the \c AnyEvent alternatives
  /// (\c kIsAnyEventAlternative); anything else is a compile-time error.
  template <typename T>
  void subscribe(EventHandler<T> handler);

  /// \brief Publish an event: enqueue it for the next resolution.
  ///
  /// Never dispatches inline — safe to call from anywhere at any time,
  /// including from inside a handler (delivery is then next step) or from
  /// a failed step's aftermath (the queue survives a failed step).
  ///
  /// \tparam T Must be one of the \c AnyEvent alternatives
  /// (\c kIsAnyEventAlternative); anything else is a compile-time error.
  template <typename T>
  void publish(T event);

  /// \brief Resolve the queue: deliver every queued event to its type's
  /// subscribers, in publication order.
  ///
  /// Called by the scheduler's phase 5; also callable directly (tests).
  /// Detaches the queue and snapshots the subscriber list first, so
  /// publishing or subscribing during the drain affects the next
  /// resolution only. Infallible — \c void; an empty queue is a no-op.
  /// Not reentrant.
  void resolve(WorldState &world);

  /// \brief Resolve **only** the queued events of type \c T, in publication
  /// order; every other queued event stays queued for the next resolution.
  ///
  /// The subset half of \c resolve(): it delivers exactly the \c T events
  /// published so far and leaves the rest of the queue untouched. Same
  /// detachment, subscriber snapshot and recursion-guard discipline as
  /// \c resolve — anything a handler publishes during this drain lands in
  /// the fresh queue for the next resolution point, never this one. Used to
  /// deliver one event class mid-phase (the simulation's belief
  /// installation resolves \c ObservationMade between perception and
  /// generation, knowledge.hpp's \c resolveObservations) without moving the
  /// other classes' delivery off phase 5.
  ///
  /// \tparam T Must be one of the \c AnyEvent alternatives
  /// (\c kIsAnyEventAlternative).
  template <typename T>
  void resolveType(WorldState &world);

  /// \brief Number of events currently queued (published, not yet
  /// resolved). Inspection/test aid; also how "was anything pending" is
  /// observable.
  std::size_t pending() const noexcept;

private:
  /// One queued event. Publication order *is* the vector's append order
  /// (a single append-only queue), so no separate sequence counter is
  /// needed — ties are impossible by construction.
  struct Queued {
    AnyEvent event; ///< The payload (by value).
  };

  /// One subscription: a self-filtering dispatch wrapper.
  ///
  /// Subscription order *is* the vector order (registration appends), so
  /// no separate counter is needed. The wrapper type-checks the variant
  /// arm internally (\c std::get_if), so dispatch never needs to map
  /// variant indices to \c std::type_info — a non-matching subscriber is a
  /// cheap no-op, and the wrapper can never drift out of sync with the
  /// catalog.
  struct Subscriber {
    std::function<void(const AnyEvent &, WorldState &)> call;
  };

  std::vector<Queued> queue_;        ///< Append order == publication order.
  std::vector<Subscriber> subscribers_;
};

// ---------------------------------------------------------------------------
// Template definitions (must be visible at the call site).
// ---------------------------------------------------------------------------

template <typename T>
void EventBus::subscribe(EventHandler<T> handler) {
  static_assert(kIsAnyEventAlternative<T>,
                "EventBus::subscribe: T is not an AnyEvent alternative — "
                "add the type to events.hpp first");
  Subscriber sub;
  // Self-filtering wrapper: no-op for any event that is not a T.
  sub.call = [handler = std::move(handler)](const AnyEvent &event,
                                            WorldState &world) {
    if (const T *concrete = std::get_if<T>(&event)) {
      handler(*concrete, world);
    }
  };
  subscribers_.push_back(std::move(sub));
}

template <typename T>
void EventBus::publish(T event) {
  static_assert(kIsAnyEventAlternative<T>,
                "EventBus::publish: T is not an AnyEvent alternative — "
                "add the type to events.hpp first");
  // The AnyEvent is constructed here — the single construction site for
  // queued events. Append-only keeps queue order == publication order.
  queue_.push_back(Queued{AnyEvent{std::move(event)}});
}

template <typename T>
void EventBus::resolveType(WorldState &world) {
  static_assert(kIsAnyEventAlternative<T>,
                "EventBus::resolveType: T is not an AnyEvent alternative — "
                "add the type to events.hpp first");
  if (queue_.empty()) {
    return; // No-op: nothing was published since the last resolution.
  }

  // Detach the queue (same discipline as resolve()): events published by
  // handlers during the drain land in the fresh queue_ and are delivered at
  // the next resolution point, never invalidating the iteration in hand.
  std::vector<Queued> batch;
  batch.swap(queue_);

  // Snapshot the subscriber list (same as resolve()): subscribing from
  // inside a handler takes effect on the next resolution, not mid-drain.
  const std::vector<Subscriber> handlers = subscribers_;

  // Deliver the T events in publication order; keep everything else. The
  // self-filtering wrappers would no-op for a non-T subscriber anyway, but
  // only T events are offered, so the drain is exactly the T subset.
  std::vector<Queued> keep;
  for (Queued &entry : batch) {
    if (std::holds_alternative<T>(entry.event)) {
      for (const Subscriber &sub : handlers) {
        sub.call(entry.event, world); // May publish -> lands in fresh queue_.
      }
    } else {
      keep.push_back(std::move(entry));
    }
  }

  // Rebuild the live queue: the kept events (published before this drain)
  // first, then anything published during it — publication order overall.
  std::vector<Queued> published;
  published.swap(queue_);
  queue_.reserve(keep.size() + published.size());
  for (Queued &entry : keep) {
    queue_.push_back(std::move(entry));
  }
  for (Queued &entry : published) {
    queue_.push_back(std::move(entry));
  }
}

} // namespace barricade