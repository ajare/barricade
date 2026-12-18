// SIM-005: EventBus tests.
//
// Covers the ticket's acceptance criteria: systems publish and subscribe
// without direct references to each other, event ordering is deterministic,
// handlers cannot cause unbounded recursive dispatch, and event processing
// is covered by tests — including the scheduler phase-5 integration. See
// docs/proposals/sim-005-event-system.md §9.

#include "barricade/world/event_bus.hpp"
#include "barricade/world/scheduler.hpp"

#include <catch.hpp>

#include <string>
#include <type_traits>
#include <vector>

using namespace barricade;

// Copy semantics are part of the documented contract (copying duplicates
// queues and subscriptions — pinned by the test below).
static_assert(std::is_copy_constructible_v<EventBus>,
              "EventBus must remain copy-constructible");

namespace {

/// Builds an EventHandler for T that records a label into a shared trace.
template <typename T>
EventHandler<T> eventRecorder(std::vector<std::string> &trace,
                              std::string label) {
  return [&trace, label](const T &, WorldState &) { trace.push_back(label); };
}

} // namespace

// ---------------------------------------------------------------------------
// Pub/sub basics
// ---------------------------------------------------------------------------

TEST_CASE("EventBus: resolve delivers the exact payload to a matching subscriber",
          "[events]") {
  WorldState world;
  EventBus bus;

  WorldState *seen = nullptr;
  std::vector<CharacterMoved> received;
  bus.subscribe<CharacterMoved>([&](const CharacterMoved &e, WorldState &w) {
    seen = &w; // contract check: the handler gets the real world
    received.push_back(e);
  });

  const CharacterMoved sent{CharacterId{7}, Vec2{1.0f, 2.0f},
                            Vec2{3.0f, 4.0f}};
  REQUIRE(bus.pending() == 0);
  bus.publish(sent);
  REQUIRE(bus.pending() == 1);

  bus.resolve(world);
  REQUIRE(bus.pending() == 0);
  REQUIRE(seen == &world);
  REQUIRE(received.size() == 1);
  REQUIRE(received[0].character == CharacterId{7});
  REQUIRE(received[0].from == Vec2{1.0f, 2.0f});
  REQUIRE(received[0].to == Vec2{3.0f, 4.0f});
}

TEST_CASE("EventBus: handlers of other types never fire", "[events]") {
  WorldState world;
  EventBus bus;
  std::vector<std::string> trace;
  bus.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "created"));

  bus.publish(EntityDestroyed{EntityId{1}});
  bus.publish(CharacterMoved{CharacterId{1}, Vec2{}, Vec2{}});
  bus.resolve(world);

  REQUIRE(trace.empty());
  REQUIRE(bus.pending() == 0);
}

TEST_CASE("EventBus: publishing with no subscribers evaporates after resolve",
          "[events]") {
  WorldState world;
  EventBus bus;
  bus.publish(EntityCreated{EntityId{1}});
  REQUIRE(bus.pending() == 1);
  bus.resolve(world); // no subscribers: no error, event is gone
  REQUIRE(bus.pending() == 0);
}

TEST_CASE("EventBus: resolving an empty queue is a no-op", "[events]") {
  WorldState world;
  EventBus bus;
  std::vector<std::string> trace;
  bus.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "never"));
  bus.resolve(world);
  REQUIRE(bus.pending() == 0);
  REQUIRE(trace.empty());
}

TEST_CASE("EventBus: same-type handlers run in subscription order",
          "[events]") {
  WorldState world;
  EventBus bus;
  std::vector<std::string> trace;
  bus.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "one"));
  bus.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "two"));
  bus.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "three"));

  bus.publish(EntityCreated{EntityId{1}});
  bus.resolve(world);

  REQUIRE(trace == std::vector<std::string>({"one", "two", "three"}));
}

TEST_CASE("EventBus: duplicate subscription runs twice (list, not set)",
          "[events]") {
  WorldState world;
  EventBus bus;
  std::vector<std::string> trace;
  const auto handler = eventRecorder<EntityCreated>(trace, "dup");
  bus.subscribe<EntityCreated>(handler);
  bus.subscribe<EntityCreated>(handler);

  bus.publish(EntityCreated{EntityId{1}});
  bus.resolve(world);

  REQUIRE(trace == std::vector<std::string>({"dup", "dup"}));
}

// ---------------------------------------------------------------------------
// Deterministic ordering (criterion 2)
// ---------------------------------------------------------------------------

TEST_CASE("EventBus: delivery follows global publication order across types",
          "[events]") {
  WorldState world;
  EventBus bus;
  std::vector<std::string> trace;
  bus.subscribe<ThreatDetected>(eventRecorder<ThreatDetected>(trace, "threat"));
  bus.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "created"));
  bus.subscribe<EntityDestroyed>(eventRecorder<EntityDestroyed>(trace, "destroyed"));

  // Publication order differs from subscription order and from type order.
  bus.publish(ThreatDetected{ThreatId{1}, CharacterId{2}});
  bus.publish(EntityCreated{EntityId{3}});
  bus.publish(EntityDestroyed{EntityId{4}});
  bus.resolve(world);

  REQUIRE(trace ==
          std::vector<std::string>({"threat", "created", "destroyed"}));
}

TEST_CASE("EventBus: identical scripts produce identical handler traces",
          "[events]") {
  // The SIM-004 "repeatable update sequences" pattern, applied to events.
  auto runScript = []() {
    WorldState world;
    EventBus bus;
    std::vector<std::string> trace;
    bus.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "c"));
    bus.subscribe<CharacterMoved>(eventRecorder<CharacterMoved>(trace, "m"));
    bus.subscribe<ThreatDetected>(eventRecorder<ThreatDetected>(trace, "t"));
    bus.publish(EntityCreated{EntityId{1}});
    bus.publish(ThreatDetected{ThreatId{2}, CharacterId{3}});
    bus.publish(EntityCreated{EntityId{4}});
    bus.publish(CharacterMoved{CharacterId{5}, Vec2{}, Vec2{1.0f, 0.0f}});
    bus.resolve(world);
    return trace;
  };
  const std::vector<std::string> first = runScript();
  const std::vector<std::string> second = runScript();
  REQUIRE(first == std::vector<std::string>({"c", "t", "c", "m"}));
  REQUIRE(first == second);
}

// ---------------------------------------------------------------------------
// The recursion guard (criterion 3)
// ---------------------------------------------------------------------------

TEST_CASE("EventBus: self-republishing handler delivers exactly once per resolve",
          "[events]") {
  WorldState world;
  EventBus &bus = world.events(); // the world's bus, as in production:
                                  // handlers mutate via w.events()
  int calls = 0;
  bus.subscribe<ActionStarted>([&](const ActionStarted &, WorldState &w) {
    ++calls;
    w.events().publish(ActionStarted{}); // republish into the fresh queue
  });

  bus.publish(ActionStarted{});
  bus.resolve(world);
  REQUIRE(calls == 1);
  REQUIRE(bus.pending() == 1); // the republished event waits

  bus.resolve(world);
  REQUIRE(calls == 2);
  REQUIRE(bus.pending() == 1); // steady drip: one pending forever, one
                               // delivery per resolve, never a cascade

  bus.resolve(world);
  REQUIRE(calls == 3);
}

TEST_CASE("EventBus: events published during resolve deliver next resolve",
          "[events]") {
  WorldState world;
  EventBus &bus = world.events(); // handlers publish via w.events()
  std::vector<std::string> trace;
  bus.subscribe<EntityCreated>([&](const EntityCreated &, WorldState &w) {
    trace.push_back("created");
    w.events().publish(EntityDestroyed{EntityId{1}});
  });
  bus.subscribe<EntityDestroyed>(eventRecorder<EntityDestroyed>(trace, "destroyed"));

  bus.publish(EntityCreated{EntityId{1}});
  bus.resolve(world);
  REQUIRE(trace == std::vector<std::string>({"created"}));
  REQUIRE(bus.pending() == 1);

  bus.resolve(world);
  REQUIRE(trace == std::vector<std::string>({"created", "destroyed"}));
  REQUIRE(bus.pending() == 0);
}

TEST_CASE("EventBus: subscribing during resolve takes effect next resolve",
          "[events]") {
  WorldState world;
  EventBus &bus = world.events(); // handlers subscribe via w.events()
  std::vector<std::string> trace;
  bool subscribedLate = false;
  bus.subscribe<EntityCreated>([&](const EntityCreated &, WorldState &w) {
    trace.push_back("first");
    if (!subscribedLate) {
      subscribedLate = true;
      w.events().subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "late"));
    }
  });

  bus.publish(EntityCreated{EntityId{1}});
  bus.resolve(world);
  // The subscriber list was snapshotted at drain start: "late" missed it.
  REQUIRE(trace == std::vector<std::string>({"first"}));

  bus.publish(EntityCreated{EntityId{2}});
  bus.resolve(world);
  REQUIRE(trace == std::vector<std::string>({"first", "first", "late"}));
}

// ---------------------------------------------------------------------------
// Queue semantics
// ---------------------------------------------------------------------------

TEST_CASE("EventBus: pending counts queued events until resolved",
          "[events]") {
  WorldState world;
  EventBus bus;
  bus.publish(EntityCreated{EntityId{1}});
  bus.publish(EntityCreated{EntityId{2}});
  bus.publish(ThreatDetected{ThreatId{3}, CharacterId{4}});
  REQUIRE(bus.pending() == 3);
  bus.resolve(world);
  REQUIRE(bus.pending() == 0);
}

// ---------------------------------------------------------------------------
// Subset resolution: resolveType<T> — the mid-phase resolution seam that
// resolveObservations (phase 4, system 4) uses to install this turn's
// observations without touching the rest of the queue.
// ---------------------------------------------------------------------------

TEST_CASE("EventBus: resolveType delivers only the requested type, in "
          "publication order, and keeps the rest queued",
          "[events]") {
  WorldState world;
  EventBus bus;
  std::vector<std::string> trace;
  bus.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "created"));
  bus.subscribe<ThreatDetected>(eventRecorder<ThreatDetected>(trace, "threat"));
  bus.subscribe<EntityDestroyed>(eventRecorder<EntityDestroyed>(trace, "destroyed"));

  // Interleaved publication: resolveType<EntityCreated> must deliver just
  // the two EntityCreated, in order, and leave the rest queued untouched.
  bus.publish(ThreatDetected{ThreatId{1}, CharacterId{2}});
  bus.publish(EntityCreated{EntityId{3}});
  bus.publish(EntityDestroyed{EntityId{4}});
  bus.publish(EntityCreated{EntityId{5}});
  REQUIRE(bus.pending() == 4);

  bus.resolveType<EntityCreated>(world);
  REQUIRE(trace == std::vector<std::string>({"created", "created"}));
  REQUIRE(bus.pending() == 2); // threat + destroyed, still queued

  // A full resolve then delivers the survivors, in their original order.
  bus.resolve(world);
  REQUIRE(trace == std::vector<std::string>({"created", "created", "threat",
                                             "destroyed"}));
  REQUIRE(bus.pending() == 0);
}

TEST_CASE("EventBus: resolveType on an empty queue is a no-op", "[events]") {
  WorldState world;
  EventBus bus;
  int calls = 0;
  bus.subscribe<EntityCreated>(
      [&](const EntityCreated &, WorldState &) { ++calls; });
  bus.resolveType<EntityCreated>(world);
  REQUIRE(calls == 0);
  REQUIRE(bus.pending() == 0);
}

TEST_CASE("EventBus: resolveType defers mid-drain publications to the next "
          "resolution",
          "[events]") {
  WorldState world;
  EventBus &bus = world.events(); // handlers publish via w.events()
  std::vector<std::string> trace;
  bus.subscribe<EntityCreated>([&](const EntityCreated &, WorldState &w) {
    trace.push_back("created");
    w.events().publish(EntityDestroyed{EntityId{7}}); // mid-drain
  });
  bus.subscribe<EntityDestroyed>(
      eventRecorder<EntityDestroyed>(trace, "destroyed"));

  bus.publish(EntityCreated{EntityId{1}});
  bus.resolveType<EntityCreated>(world);
  // The EntityCreated delivered; its mid-drain EntityDestroyed waits.
  REQUIRE(trace == std::vector<std::string>({"created"}));
  REQUIRE(bus.pending() == 1);

  bus.resolve(world);
  REQUIRE(trace == std::vector<std::string>({"created", "destroyed"}));
  REQUIRE(bus.pending() == 0);
}

TEST_CASE("EventBus: copying duplicates queues and subscriptions independently",
          "[events]") {
  WorldState world;
  EventBus original;
  std::vector<std::string> trace;
  original.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "orig"));
  original.publish(EntityCreated{EntityId{1}}); // original queue: [e1]

  EventBus copy = original; // queues AND subscriptions duplicated
  copy.subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "copy"));
  copy.publish(EntityCreated{EntityId{2}}); // copy queue: [e1, e2]

  copy.resolve(world);
  // Event-major: for e1 then e2, the copy's subscribers in order.
  REQUIRE(trace == std::vector<std::string>({"orig", "copy", "orig", "copy"}));
  REQUIRE(original.pending() == 1); // e2 never touched the original

  original.resolve(world);
  REQUIRE(trace == std::vector<std::string>({"orig", "copy", "orig", "copy",
                                             "orig"}));
  REQUIRE(original.pending() == 0);
}

// ---------------------------------------------------------------------------
// Payload fidelity: every variant arm round-trips
// ---------------------------------------------------------------------------

TEST_CASE("EventBus: all seven event types round-trip their payloads",
          "[events]") {
  WorldState world;
  EventBus bus;
  std::vector<std::string> trace;

  bus.subscribe<EntityCreated>([&](const EntityCreated &e, WorldState &) {
    trace.push_back("created:" + std::to_string(e.entity.raw()));
  });
  bus.subscribe<EntityDestroyed>([&](const EntityDestroyed &e, WorldState &) {
    trace.push_back("destroyed:" + std::to_string(e.entity.raw()));
  });
  bus.subscribe<CharacterMoved>([&](const CharacterMoved &e, WorldState &) {
    trace.push_back("moved:" + std::to_string(e.character.raw()) + ":" +
                    std::to_string(static_cast<int>(e.to.x)));
  });
  bus.subscribe<CharacterEnteredRoom>(
      [&](const CharacterEnteredRoom &e, WorldState &) {
        trace.push_back("entered:" + std::to_string(e.character.raw()) +
                        ":" + std::to_string(e.room.raw()));
      });
  bus.subscribe<ActionStarted>([&](const ActionStarted &e, WorldState &) {
    trace.push_back("started:" + std::to_string(e.action.raw()) + ":" +
                    std::to_string(e.actor.raw()));
  });
  bus.subscribe<ActionCompleted>([&](const ActionCompleted &e, WorldState &) {
    trace.push_back("completed:" + std::to_string(e.action.raw()) + ":" +
                    std::to_string(e.actor.raw()));
  });
  bus.subscribe<ThreatDetected>([&](const ThreatDetected &e, WorldState &) {
    trace.push_back("detected:" + std::to_string(e.threat.raw()) + ":" +
                    std::to_string(e.observer.raw()));
  });

  bus.publish(EntityCreated{EntityId{10}});
  bus.publish(EntityDestroyed{EntityId{11}});
  bus.publish(CharacterMoved{CharacterId{12}, Vec2{0.0f, 0.0f},
                             Vec2{5.0f, 0.0f}});
  bus.publish(CharacterEnteredRoom{CharacterId{13}, RoomId{14}});
  bus.publish(ActionStarted{ActionId{15}, CharacterId{16}});
  bus.publish(ActionCompleted{ActionId{17}, CharacterId{18}});
  bus.publish(ThreatDetected{ThreatId{19}, CharacterId{20}});
  bus.resolve(world);

  REQUIRE(trace == std::vector<std::string>(
                       {"created:10", "destroyed:11", "moved:12:5",
                        "entered:13:14", "started:15:16", "completed:17:18",
                        "detected:19:20"}));
}

// ---------------------------------------------------------------------------
// Decoupling (criterion 1): publisher and subscriber share only the world
// ---------------------------------------------------------------------------

TEST_CASE("EventBus: publisher and subscriber are fully decoupled",
          "[events]") {
  // The "publisher" system below cannot reference the subscriber and vice
  // versa — both lambdas only know WorldState. That the test compiles at
  // all is part of the criterion; the assertion proves the wiring works.
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;

  scheduler.addSystem([](WorldState &w) {
    w.events().publish(CharacterMoved{CharacterId{1}, Vec2{},
                                      Vec2{1.0f, 0.0f}});
  });
  world.events().subscribe<CharacterMoved>(
      [&](const CharacterMoved &, WorldState &) { trace.push_back("reacted"); });

  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"reacted"}));
}

// ---------------------------------------------------------------------------
// Lifecycle wiring: the registry seam publishes EntityCreated/Destroyed
// ---------------------------------------------------------------------------

TEST_CASE("EventBus: entity create/destroy enqueue lifecycle events",
          "[events]") {
  WorldState world;
  std::vector<EntityId> created;
  std::vector<EntityId> destroyed;
  world.events().subscribe<EntityCreated>(
      [&](const EntityCreated &e, WorldState &) { created.push_back(e.entity); });
  world.events().subscribe<EntityDestroyed>(
      [&](const EntityDestroyed &e, WorldState &) {
        destroyed.push_back(e.entity);
      });

  const EntityId a = world.entities().create();
  REQUIRE(world.events().pending() == 1); // create enqueued, not dispatched

  REQUIRE(world.entities().destroy(a) == Status::kOk);
  REQUIRE(world.events().pending() == 2);

  world.events().resolve(world);
  REQUIRE(created == std::vector<EntityId>({a}));
  REQUIRE(destroyed == std::vector<EntityId>({a}));
  REQUIRE(world.events().pending() == 0);

  // The destroyed payload id is a snapshot: it no longer resolves.
  REQUIRE_FALSE(world.entities().valid(a));

  // A failed destroy queues nothing.
  REQUIRE(world.entities().destroy(EntityId{12345}) == Status::kFailure);
  REQUIRE(world.events().pending() == 0);
}

TEST_CASE("EventBus: entity mutations from a handler during resolve deliver next resolve",
          "[events]") {
  // The most adversarial use of the handler contract: a handler that
  // mutates entity identity while the drain is running. The lifecycle
  // events it triggers must wait for the next resolve, and the drain in
  // hand must stay consistent.
  WorldState world;
  EventBus &bus = world.events();

  const EntityId a = world.entities().create(); // EntityCreated(a) queued
  std::vector<EntityId> createdSeen;
  std::vector<EntityId> destroyedSeen;
  bool mutated = false;
  EntityId fresh{};
  Status destroyStatus = Status::kFailure;
  bus.subscribe<EntityCreated>([&](const EntityCreated &e, WorldState &w) {
    createdSeen.push_back(e.entity);
    if (!mutated) {
      mutated = true;
      destroyStatus = w.entities().destroy(e.entity); // queues EntityDestroyed
      fresh = w.entities().create();                  // queues EntityCreated
    }
  });
  bus.subscribe<EntityDestroyed>(
      [&](const EntityDestroyed &e, WorldState &) {
        destroyedSeen.push_back(e.entity);
      });

  bus.resolve(world); // delivers EntityCreated(a); handler mutates identity
  REQUIRE(destroyStatus == Status::kOk);
  REQUIRE(createdSeen == std::vector<EntityId>({a}));
  REQUIRE(destroyedSeen.empty());        // both new events wait
  REQUIRE(world.events().pending() == 2);

  bus.resolve(world); // delivers EntityDestroyed(a), then EntityCreated(fresh)
  REQUIRE(destroyedSeen == std::vector<EntityId>({a}));
  REQUIRE(createdSeen == std::vector<EntityId>({a, fresh}));
  REQUIRE(world.events().pending() == 0);
}

TEST_CASE("EventBus: world destruction with pending events and live subscribers is safe",
          "[events]") {
  // Smoke test for the destruction clause: queue, subscribers and the
  // lifecycle bridge must all die with the world, with no callbacks fired
  // and no dangling access. A member-order regression would only surface
  // under sanitizers — this case runs in the ASan/UBSan ctest lane.
  std::vector<std::string> trace;
  {
    WorldState world;
    world.events().subscribe<EntityCreated>(
        eventRecorder<EntityCreated>(trace, "s"));
    const EntityId a = world.entities().create(); // bridge fires, queues
    REQUIRE(world.entities().destroy(a) == Status::kOk);
    world.events().publish(ThreatDetected{ThreatId{1}, CharacterId{2}});
    REQUIRE(world.events().pending() == 3); // non-empty queue at death
    // No resolve: everything is destroyed here, at scope exit.
  }
  SUCCEED("scope exit destroyed a world with a non-empty queue, live "
          "subscribers and a registered bridge");
}

// ---------------------------------------------------------------------------
// Scheduler phase-5 integration
// ---------------------------------------------------------------------------

TEST_CASE("Scheduler+EventBus: task-published event resolves same step",
          "[events]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<long long> handlerTimes;
  world.events().subscribe<CharacterMoved>(
      [&](const CharacterMoved &, WorldState &w) {
        handlerTimes.push_back(w.now().time_since_epoch().count());
      });

  scheduler.schedule(SimTimePoint{} + SimDuration{2}, [](WorldState &w) {
    w.events().publish(CharacterMoved{CharacterId{1}, Vec2{}, Vec2{}});
  });

  REQUIRE(scheduler.step(world) == Status::kOk); // t=1: task not due
  REQUIRE(handlerTimes.empty());
  REQUIRE(world.events().pending() == 0);

  REQUIRE(scheduler.step(world) == Status::kOk); // t=2: task + phase 5
  REQUIRE(handlerTimes == std::vector<long long>({2})); // post-advance time
  REQUIRE(world.events().pending() == 0);
}

TEST_CASE("Scheduler+EventBus: system-published event resolves same step",
          "[events]") {
  WorldState world;
  Scheduler scheduler;
  std::vector<std::string> trace;

  scheduler.addSystem([&](WorldState &w) {
    trace.push_back("system");
    w.events().publish(EntityCreated{EntityId{9}});
  });
  world.events().subscribe<EntityCreated>(
      eventRecorder<EntityCreated>(trace, "handler"));

  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"system", "handler"}));

  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(trace == std::vector<std::string>({"system", "handler", "system",
                                             "handler"}));
}

TEST_CASE("Scheduler+EventBus: handler-published events resolve next step",
          "[events]") {
  // End-to-end recursion guard: a self-republishing handler through the
  // real step lifecycle delivers exactly once per step, forever.
  WorldState world;
  Scheduler scheduler;
  int deliveries = 0;
  world.events().subscribe<ThreatDetected>(
      [&](const ThreatDetected &, WorldState &w) {
        ++deliveries;
        w.events().publish(ThreatDetected{});
      });

  world.events().publish(ThreatDetected{}); // queued before any step
  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(deliveries == 1);
  REQUIRE(world.events().pending() == 1);

  REQUIRE(scheduler.step(world) == Status::kOk);
  REQUIRE(deliveries == 2);

  for (int i = 0; i < 5; ++i) {
    REQUIRE(scheduler.step(world) == Status::kOk);
  }
  REQUIRE(deliveries == 7); // steady drip: one delivery per step, no cascade
  REQUIRE(world.events().pending() == 1);
}

TEST_CASE("Scheduler+EventBus: failed step leaves the queue intact",
          "[events]") {
  WorldState world;
  REQUIRE(world.advance(SimDuration::max()) == Status::kOk); // near limit
  Scheduler scheduler; // one-second step now overflows

  std::vector<std::string> trace;
  world.events().subscribe<EntityCreated>(eventRecorder<EntityCreated>(trace, "handler"));
  world.events().publish(EntityCreated{EntityId{1}});

  REQUIRE(scheduler.step(world) == Status::kFailure); // phase 2 fails
  REQUIRE(world.events().pending() == 1);             // queue untouched
  REQUIRE(trace.empty());                             // nothing delivered

  // Resolution is independent of the scheduler: a direct resolve delivers.
  world.events().resolve(world);
  REQUIRE(trace == std::vector<std::string>({"handler"}));
  REQUIRE(world.events().pending() == 0);
}