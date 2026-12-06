#pragma once

/// \file
/// \brief Event capture for tests (SIM-007).
///
/// \par What this is
/// \c EventRecorder subscribes to a world's \c EventBus and appends one
/// entry per *delivered* event: the simulation time at delivery and a value
/// snapshot of the payload. The bus itself keeps no history (SIM-005 —
/// replay is SIM-065's), so capture lives test-side: the recorder is an
/// ordinary subscriber that happens to remember.
///
/// \par Catalog auto-sync (the extension seam)
/// \c subscribe() folds over \c std::variant_alternative_t<I, AnyEvent> for
/// every alternative of \c AnyEvent, so a new event type is recorded the
/// moment it joins the catalog — the recorder cannot fall behind the union
/// because it never names event types. Every instantiation is still guarded
/// by \c EventBus::subscribe's \c kIsAnyEventAlternative static_assert.
///
/// \par Lifetime
/// The bus's handlers capture the recorder by pointer: do not destroy a
/// recorder while its bus may still \c resolve(). Inside \c SimHarness both
/// share the harness's lifetime and nothing resolves during destruction, so
/// the rule holds by construction. Re-subscribing the same recorder to the
/// same bus records twice (list, not set — the SIM-004/005 philosophy).
///
/// \par What is recorded
/// Deliveries only, in delivery order (which is publication order per type,
/// per SIM-005). Events that are published but never resolved stay pending
/// on the bus and are *not* recorded — \c EventBus::pending() is how
/// "was anything queued" stays observable.
///
/// Test-only infrastructure: not part of \c barricade_core.

#include "barricade/core/time.hpp"
#include "barricade/world/event_bus.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/world_state.hpp"

#include "append_log.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace barricade::test {

/// \brief Records every event delivered to a world's bus, in delivery order.
class EventRecorder {
 public:
  /// One delivered event: when it was delivered and what it was.
  struct Entry {
    SimTimePoint when; ///< \c world.now() at delivery (post-advance of the step).
    AnyEvent event;    ///< Payload snapshot (by value, as the bus stores it).
  };

  EventRecorder() = default;

  // The bus's handlers capture `this`: copies would double-record and moves
  // would dangle the bus's handlers. A recorder belongs to one bus for one
  // simulation run. All four special members are deleted explicitly (same
  // posture as WorldState) so the intent survives future edits.
  EventRecorder(const EventRecorder &) = delete;
  EventRecorder &operator=(const EventRecorder &) = delete;
  EventRecorder(EventRecorder &&) = delete;
  EventRecorder &operator=(EventRecorder &&) = delete;

  /// \brief Subscribe to every event type in the catalog on \c bus.
  ///
  /// From this moment on, every delivery of every catalog event type is
  /// appended to \c entries() — including deliveries of events published
  /// before the subscription only if they have not resolved yet.
  void subscribe(EventBus &bus) {
    subscribeAll(std::make_index_sequence<std::variant_size_v<AnyEvent>>{},
                 bus);
  }

  /// The recorded entries, in delivery order.
  const AppendLog<Entry> &entries() const noexcept { return entries_; }

  /// Drop all recorded entries (the subscriptions stay).
  void clear() { entries_.clear(); }

  /// \brief Recorded payloads of type \c T, in delivery order.
  ///
  /// Returns copies, not pointers: catalog payloads are small value
  /// snapshots (SIM-005), and a by-value return cannot dangle when the log
  /// later appends (which may reallocate its storage).
  template <typename T>
  std::vector<T> ofType() const {
    static_assert(std::is_copy_constructible_v<T>,
                  "EventRecorder::ofType: T must be copy-constructible "
                  "(catalog payloads are)");
    std::vector<T> out;
    for (const Entry &entry : entries_) {
      if (const T *payload = std::get_if<T>(&entry.event)) {
        out.push_back(*payload);
      }
    }
    return out;
  }

 private:
  /// One typed subscriber: appends the delivery with its timestamp.
  template <typename T>
  void subscribeTo(EventBus &bus) {
    // Explicit T: EventBus::subscribe's parameter is a std::function, so a
    // bare lambda gives nothing to deduce (same call shape the bus tests use).
    bus.subscribe<T>([this](const T &event, WorldState &world) {
      entries_.append(Entry{world.now(), AnyEvent{event}});
    });
  }

  /// Fold over the catalog: one \c subscribeTo per variant alternative.
  template <std::size_t... I>
  void subscribeAll(std::index_sequence<I...>, EventBus &bus) {
    (subscribeTo<std::variant_alternative_t<I, AnyEvent>>(bus), ...);
  }

  AppendLog<Entry> entries_; ///< Delivery log, in delivery order.
};

} // namespace barricade::test