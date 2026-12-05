# Implementation Proposal — SIM-005: Event system

**Ticket:** [#5 — SIM-005](https://github.com/ajare/barricade/issues/5) · **Milestone:** M0 — Architecture and foundations
**Status:** Implemented. The open questions in §10 were resolved with the
proposed defaults (sign-off by approval to implement).
**Depends on:** SIM-001 (done), SIM-004 (done) · **Blocks:** SIM-007 (#7)

---

## 1. Scope

From the ticket:

> Allow systems to communicate important state changes without direct
> dependencies on one another.

**Acceptance criteria (verbatim):**

1. Systems can publish and subscribe to events without direct references to
   each other.
2. Event ordering is deterministic.
3. Event handlers cannot accidentally cause unbounded recursive event dispatch.
4. Event processing is covered by tests.

Ticket requirements mapped: typed publication/subscription → §4.2/§4.3;
event-processing point in the lifecycle → §4.6 (fills SIM-004's phase 5);
initial event types → §4.4; immediate vs queued decision → §3 (queued, per
the ticket's stated preference); lifetime and ordering rules → §4.5.

**Out of scope (deliberately):** gameplay systems that publish/subscribe the
new types (movement, AI, combat — later tickets; SIM-005 delivers the
mechanism plus the seven initial event *types*, not the producers); event
filtering/priorities (ordering is publication order, full stop); event
history/log (events are consumed and discarded); cancellation of queued
events; threads (the whole library is single-threaded, like everything
before it); SIM-006 RNG interaction (events are deterministic by
construction — no randomness anywhere in this ticket).

## 2. Ground rules inherited

- **Types (SIM-001):** `EntityId`/`CharacterId`/`ThreatId`/`RoomId`/
  `ActionId` already exist, including the Character/Threat → Entity upcast;
  `Vec2` exists for movement payloads. Reused unchanged.
- **Access contract (SIM-003):** state is passed in, never owned; no globals
  or singletons. Event handlers follow the same shape as `SimTask`: they
  receive `WorldState&` as a parameter.
- **Lifecycle (SIM-004):** the step already defines phase 5, *event
  resolution*, as a documented no-op extension point — "SIM-005 fills this
  with queued typed-event resolution". This ticket fills that slot. The
  anti-cascade philosophy of SIM-004 (work created during a phase runs no
  earlier than the next step) extends naturally to events — see §4.5.
- **Registry seam (SIM-002):** `EntityRegistry` already exposes
  `EntityLifecycleObserver`; its documentation explicitly anticipates
  "SIM-005's event system may implement an observer that enqueues". This
  ticket realises that option (§10 Q2 decides whether the wiring is
  automatic).
- **Status:** `kOk`/`kFailure` only; nothing in this ticket can fail —
  resolution is `void` (see §4.3).

## 3. Queued vs immediate (the ticket's decision point)

The ticket asks us to decide and prefers queued resolution "for gameplay
interactions requiring consistent snapshots".

**Decision: queued only.** `publish()` never dispatches; it enqueues.
Delivery happens exclusively in phase 5 of a step, draining the queue.
Immediate dispatch is explicitly *not* provided (not "both"): a publish
that runs handlers inline would re-introduce exactly the coupling and
mid-phase snapshot tearing events exist to prevent, and would make the
"no unbounded recursive dispatch" criterion a policing problem instead of
a structural guarantee. With queued-only resolution, recursion is
impossible by construction (§4.5).

## 4. Architecture

### 4.1 The event bus: owner and layering

`EventBus` is a new ownership category inside `WorldState`, held by value
alongside `EntityRegistry` and time — a **state** category (it owns the
queued events and the subscription table), which is why — in deliberate
contrast with SIM-004 §10 Q1, where the *behaviour* object `Scheduler`
stayed standalone — it goes into the world:

```cpp
class WorldState {
  // ... existing API untouched ...
  EventBus &events() noexcept;          // new accessor
  const EventBus &events() const noexcept;
private:
  // ... existing members ...
  EventBus events_;
};
```

Why the world owns it:

- Phase 5 lives inside `Scheduler::step(WorldState&)`, and the scheduler
  takes no other parameters — the bus must be reachable from `WorldState&`
  alone for phase 5 to work with zero scheduler API change.
- Systems and handlers already receive `WorldState&`; a bus member adds no
  new access path, so `world.events().publish(...)` /
  `world.events().subscribe(...)` is the whole integration story.
- One bus per world matches simulation semantics: two buses would mean two
  inconsistent event histories for one world.

Layering stays acyclic: `event_bus.hpp` **forward-declares** `WorldState`
(handlers only need the name in signatures) and includes only `core`
headers; `world_state.hpp` includes `event_bus.hpp`. Direction is still
strictly `world → core`, and nothing in `core` knows events exist.

### 4.2 The event catalog (closed variant)

The seven initial types from the ticket, as plain payload structs in
`events.hpp` (pure data; depends only on `core`):

```cpp
struct EntityCreated      { EntityId entity; };
struct EntityDestroyed    { EntityId entity; };
struct CharacterMoved     { CharacterId character; Vec2 from; Vec2 to; };
struct CharacterEnteredRoom { CharacterId character; RoomId room; };
struct ActionStarted      { ActionId action; CharacterId actor; };
struct ActionCompleted    { ActionId action; CharacterId actor; };
struct ThreatDetected     { ThreatId threat; CharacterId observer; };

using AnyEvent = std::variant<EntityCreated, EntityDestroyed,
                              CharacterMoved, CharacterEnteredRoom,
                              ActionStarted, ActionCompleted,
                              ThreatDetected>;
```

Design notes:

- **Closed catalog** (`std::variant`), not an open template registry:
  adding an event type is a deliberate two-line change (struct + variant
  arm), which keeps the event surface auditable — the whole set of things
  that can happen in the simulation is one `using` declaration. The queue
  is then a homogeneous `std::vector<Queued>` with no type-erasure acrobatics
  beyond the variant itself.
- Payloads are **by value**, minimal, and use only existing SIM-001 types.
  `RoomId` is fine before SIM-008: it is an identity type, and rooms are
  data, not entities (scope rule unaffected). `ActionId`/`ActionStarted`/
  `ActionCompleted` are declared now because the ticket lists them; nothing
  publishes them until M2 (declared, unused — same posture as SIM-004's
  reserved phases).
- Payload shapes for `CharacterMoved` (from/to), `ThreatDetected`
  (who spotted) and the action events are proposals — §10 Q5.
- Handlers receive `const T&`; the entity ids inside are **data, not live
  tokens** — notably `EntityDestroyed`'s id no longer resolves
  (`EntityRegistry::valid()` is false for it). Documented, not enforced.

### 4.3 Publication and subscription API

```cpp
namespace barricade {

/// Handler for one event type. Receives the event and the world, per the
/// SIM-003 access contract.
template <typename T>
using EventHandler = std::function<void(const T &, WorldState &)>;

class EventBus {
public:
  /// Subscribe to one event type. Handlers run in subscription-registration
  /// order; re-subscribing the same callable runs it twice (list, not set —
  /// same philosophy as Scheduler::addSystem).
  template <typename T>
  void subscribe(EventHandler<T> handler);

  /// Enqueue an event for resolution in the current step's phase 5.
  /// Never dispatches inline. Callable from anywhere, any time — including
  /// from inside another event's handler (delivery is then next step).
  template <typename T>
  void publish(T event);

  /// Drain the queue: deliver every queued event to the subscribers of its
  /// type, in publication order. Called by the scheduler's phase 5; also
  /// callable directly (tests). Infallible — void.
  void resolve(WorldState &world);

  /// Number of events currently queued (not yet resolved). Test/inspection
  /// aid; also how phase 5's "was anything pending" is observable.
  std::size_t pending() const noexcept;

private:
  struct Queued    { std::uint64_t seq; AnyEvent event; };
  struct Subscriber {
    std::type_index type;   ///< which variant arm this handler wants
    std::function<void(const AnyEvent &, WorldState &)> call; // type-checked wrapper
    std::uint64_t seq;      ///< subscription order
  };
  std::vector<Queued> queue_;        ///< append order == seq order
  std::vector<Subscriber> subscribers_;
  std::uint64_t nextSeq_ = 0;        ///< monotonic; wrap documented like Scheduler
};

} // namespace barricade
```

Mechanics:

- `subscribe<T>` stores a wrapper that `std::get_if<T>`-checks the variant
  arm and forwards; dispatch is a linear scan of `subscribers_` filtered by
  `type_index` — O(subscribers) per event, matching the scheduler's
  "linear is fine, determinism first" posture.
- `publish<T>` appends `{nextSeq_++, move(event)}` — append-only, so queue
  order *is* seq order; no sorting, no comparator (unlike the scheduler's
  due queue).
- `resolve(WorldState&)` **detaches the queue first** (swap with an empty
  vector) and then runs handlers, exactly like the scheduler's phase-3
  batch detach: a handler that publishes re-enters the fresh queue and is
  delivered next step, never invalidating the iteration in hand.
- The subscriber list is **snapshotted** (copied) at the start of `resolve`
  too: subscribing/unsubscribing from inside a handler takes effect on the
  next `resolve`, never mid-drain. (Unsubscribe is a future convenience —
  not built here, §10 Q6 — so today the snapshot only guards the
  subscribe-during-drain case, which is the one handlers can actually do.)

### 4.4 Event lifetime and ordering rules (the ticket's "define" requirement)

- **Lifetime:** an event exists in the queue from `publish()` until the
  `resolve()` that delivers it; after delivery it is gone (no history, no
  replay of past events — SIM-065 owns replay, via state snapshots, not
  event logs).
- **Ordering, event-major:** events are delivered in **publication order**
  (global, monotonic `seq` — ties impossible by construction). For each
  event, handlers run in **subscription-registration order**. That is the
  complete ordering rule: two deterministic inputs (publish script,
  subscribe script) produce one deterministic handler-call sequence.
- **Cross-type:** there is no per-type queue and no priority; a
  `ThreatDetected` published after an `EntityCreated` is always delivered
  after it, regardless of types or handler identity.
- **Single-threaded:** like everything else; no synchronisation anywhere.

### 4.5 The recursion guard (criterion 3) — structural, not policed

Unbounded recursive dispatch is impossible by construction, from two
independent guarantees:

1. **`publish()` never dispatches.** A handler calling `publish()` mutates
   the queue only; no handler ever runs inside another handler's call
   stack. The call depth of one `resolve()` is exactly one.
2. **Phase 5 runs once per step.** Events published *during* the drain sit
   in the fresh queue and are delivered in the **next** step's phase 5. A
   handler that republishes its own event therefore produces exactly one
   delivery per step — a steady drip, never a cascade, regardless of what
   the handler does. This is SIM-004's anti-cascade rule extended to
   events, and it is tested (§9).

No iteration caps, generation counters or debug guards are needed: there
is no recursion to bound. (`step()` reentrancy remains unsupported, per
SIM-004 — a handler calling `step()` is caller-defined, unchanged.)

### 4.6 Integration with the scheduler (filling phase 5)

Phase 5 of `Scheduler::step()` becomes:

```cpp
// Phase 5: event resolution — deliver everything queued during phases 1–4.
world.events().resolve(world);
```

Semantics this creates (all deterministic, all tested):

- Events published by **tasks (phase 3) or systems (phase 4)** are resolved
  in **phase 5 of the same step** — queued until the phase boundary, then
  delivered at the step's event point. This is the ticket's "queued until a
  phase boundary" option, and it means handlers observe the state changes
  that triggered them, with `world.now()` already advanced.
- Events published **during phase 5** (by handlers) resolve in the **next**
  step (§4.5).
- Phase 5 runs unconditionally, even with an empty queue (no-op), and after
  systems — so a system's handler-visible view of its own step is final by
  the time handlers run.
- Failure propagation is unchanged: if phase 2 fails, nothing runs, and the
  queue simply retains its events for a later step (publishing is
  side-effect-free w.r.t. failure).

Changes to SIM-004 files are small and additive: `scheduler.cpp` gains the
one call; `scheduler.hpp`'s file doc and `docs/systems/scheduler.md` update
the "phases 1 and 5 are deliberately empty" wording (phase 1 stays empty —
SIM-065 still owns it); `WorldState`'s ownership docs gain the events row.
No scheduler API changes.

### 4.7 EntityCreated / EntityDestroyed wiring

The registry's lifecycle-observer seam exists for exactly this. Proposal:
`WorldState` privately owns a small internal bridge observer
(`EntityLifecycleObserver` subclass holding `EventBus*`) and registers it
in its constructor, so `entities().create()/destroy()` automatically
enqueue `EntityCreated`/`EntityDestroyed` into the same world's bus.
Destruction order is safe (the bridge and bus are destroyed before the
registry's observer list is ever used again — no callbacks during
destruction).

This makes criterion 1 real for the lifecycle types without any system
holding a reference to another system. The alternative — leaving lifecycle
events unpublished until a harness (SIM-007) wires them — keeps `WorldState`
byte-identical but ships two of the seven event types inert. §10 Q2.

## 5. Access-pattern compliance

- Handlers receive `WorldState&` per call — identical to the SIM-003
  contract and `SimTask`; the bus adds no new access path to state (it is
  reached *through* the world).
- No globals, singletons, or stored world references: `EventBus` stores
  events, subscribers and counters only; `resolve()` takes the world as a
  parameter like every other entry point.
- Systems stay decoupled: a movement system publishes `CharacterMoved`;
  an AI system subscribes to it; neither names the other — they both only
  know `world.events()`. This is criterion 1, stated as a test (§9).

## 6. Module layout

```
include/barricade/world/events.hpp        # the seven payload structs + AnyEvent (pure data)
include/barricade/world/event_bus.hpp     # EventBus + EventHandler + Doxygen
src/world/event_bus.cpp                   # subscribe/publish/resolve implementation
tests/test_event_bus.cpp                  # unit + scheduler-integration tests (§9)
```

- Stays in `barricade_core` (same rationale as SIM-003 §8 / SIM-004 §6).
  `CMakeLists.txt` gains `src/world/event_bus.cpp`; `tests/CMakeLists.txt`
  gains the test file.
- Include direction: `events.hpp` → `core` only; `event_bus.hpp` →
  `events.hpp` + forward-declared `WorldState`; `world_state.hpp` →
  `event_bus.hpp`. Acyclic, and mechanically checkable as before.

## 7. Deliverables

```
include/barricade/world/events.hpp        # event catalog + Doxygen
include/barricade/world/event_bus.hpp     # API + Doxygen (ordering, lifetime, recursion guard)
src/world/event_bus.cpp                   # implementation
tests/test_event_bus.cpp                  # unit tests (§9)
include/barricade/world/world_state.hpp   # + events() accessor, + events_ member, + lifecycle bridge (§4.7)
src/world/world_state.cpp                 # constructor wiring
src/world/scheduler.cpp                   # phase 5: world.events().resolve(world)
include/barricade/world/scheduler.hpp     # doc-only: phase 5 no longer a no-op
CMakeLists.txt / tests/CMakeLists.txt     # add source + test
docs/systems/event-system.md              # high-level conceptual doc
docs/systems/scheduler.md                 # phase 5 wording update
docs/proposals/sim-005-event-system.md    # this document
```

## 8. Acceptance-criteria mapping

| Criterion | How met |
|---|---|
| 1. Publish/subscribe without direct references | §4.3 bus API reached via `world.events()`; §4.7 lifecycle types auto-published; §9 "two systems, zero direct references" test |
| 2. Deterministic ordering | §4.4: global publication `seq` + per-event subscription order; §9 exact-trace tests, incl. identical-script-equals-identical-sequence |
| 3. No unbounded recursive dispatch | §4.5: publish-never-dispatches + one-drain-per-step, both structural; §9 self-republishing handler test (one delivery per step, terminates) |
| 4. Event processing covered by tests | §9: full unit suite plus scheduler phase-5 integration cases |

## 9. Test plan (`tests/test_event_bus.cpp`, tag `[events]`)

| Area | Cases |
|---|---|
| Pub/sub basics | subscribe → publish → `resolve` delivers once with correct payload; unsubscribe-free (not built); two handlers on one type run in subscription order; duplicate subscription runs twice; handler for a different type never fires |
| Deterministic ordering (criterion 2) | interleaved publishes of mixed types delivered in exact publication order; identical publish+subscribe scripts on two fresh worlds produce byte-identical handler traces (SIM-004 criterion-4 pattern) |
| Recursion guard (criterion 3) | handler republishes its own event: exactly one delivery per `resolve`, queue drains to exactly one pending, loop across N steps is N deliveries and terminates; handler publishes a *different* type: next-step delivery |
| Queue semantics | publish before any `resolve` leaves `pending()` counting; `resolve` on empty queue is a no-op; events published during resolve are not delivered in that resolve (detach semantics) |
| Scheduler integration | event published by a phase-3 task resolves in phase 5 of the *same* step; event published by a phase-4 system resolves same step, handler observes post-advance `world.now()`; handler-published event resolves next step; phase-2 failure leaves queue intact and unresolved |
| Decoupling (criterion 1) | "publisher" and "subscriber" are independent lambdas/systems sharing only `WorldState`; no capture of each other — compiles and passes |
| Lifecycle wiring (§4.7, if Q2 = auto) | `entities().create()` → `EntityCreated` queued with the right id; `destroy()` → `EntityDestroyed`; failed destroy queues nothing; event ids resolve via `registry.valid()` exactly as expected (destroyed id: false) |
| Payload fidelity | each of the seven types round-trips its payload fields through publish→resolve (compile-time coverage of the variant arms) |

Existing suites (`test_scheduler.cpp` etc.) must stay green unchanged —
phase 5's addition is observably a no-op when nothing is published.

## 10. Open questions for sign-off

1. **Bus ownership** — proposal: `EventBus` is a `WorldState` member
   (§4.1), new ownership-category row. Alternative: standalone bus wired
   into the scheduler by reference — keeps `WorldState` untouched but adds
   scheduler construction parameters and awkward system-side access
   (handlers would capture the bus instead of reaching it via the world).
2. **EntityCreated/Destroyed wiring** — proposal: `WorldState` auto-wires
   an internal lifecycle-bridge observer (§4.7), so all seven types are
   live. Alternative: ship the types but leave lifecycle publishing to a
   later harness ticket; `WorldState` stays byte-identical.
3. **Handler world access** — proposal: handlers take `WorldState&`
   (mutable), consistent with `SimTask`; reactions that change state do so
   directly. Alternative: `const WorldState&` (handlers may only publish or
   schedule) — stricter decoupling, but likely too restrictive for real
   reactions (e.g. damage application).
4. **Closed variant catalog** — proposal: `std::variant` + explicit
   `AnyEvent` (§4.2). Alternative: open template-based bus (any struct
   works, no central list) — more flexible, but loses the auditable event
   surface and complicates the single ordered queue.
5. **Payload shapes** — proposal as listed in §4.2, notably
   `CharacterMoved{from, to}`, `ThreatDetected{threat, observer}`,
   `ActionStarted/Completed{action, actor}`. Adjustments welcome; these are
   the only payload decisions in the ticket.
6. **Unsubscribe** — proposal: not built (no ticket needs it yet; the
   snapshot rule already makes subscribe-during-drain safe). Add it when a
   subscriber's lifetime demands it. Alternative: add
   `removeSubscription`-style API now for symmetry.

## 11. Verification

Same bar as SIM-001–SIM-004: GCC Debug `-Wall -Wextra` zero warnings; ctest
green (existing suites unchanged); ASan+UBSan clean; clang++ clean;
independent read-only review sub-agent(s) — code + spec, as with SIM-004.

## 12. Implementation notes (recorded post-implementation)

Deviations from / additions to the plan above, all within the approved
scope:

1. **Dispatch mechanism (§4.3):** instead of scanning subscribers filtered
   by `std::type_index`, each subscriber stores a *self-filtering* wrapper
   that type-checks the variant arm internally (`std::get_if`). Same
   observable behaviour (O(subscribers) per event, registration order),
   but no variant-index→`type_info` mapping exists to drift out of sync
   with the catalog.
2. **`Subscriber` has no seq:** subscription order *is* the vector order
   (registration appends), so no counter is needed. `nextSeq_` is used by
   publishes only.
3. **Catalog trait (new):** `kIsAnyEventAlternative<T>` (explicit
   specialisations per event type in `events.hpp`) backs a `static_assert`
   in `subscribe`/`publish`, so a non-catalog type fails at the call site
   with a clear message instead of a deep template error. Forgetting to
   extend the trait when adding an event type fails to compile
   (fail-closed).
4. **Q1–Q6 resolved with the proposed defaults:** bus owned by
   `WorldState` (`events()` accessor); lifecycle auto-wired via a private
   `WorldState::LifecycleBridge` registered on the registry in the
   constructor; handlers take mutable `WorldState&`; closed variant
   catalog; payload shapes as listed in §4.2; no unsubscribe API.
5. **Test-harness lesson (recorded for SIM-007):** tests that mutate the
   bus from inside handlers (republish, late-subscribe) must use
   `world.events()` — a standalone `EventBus` object and the world's bus
   are two distinct buses, and handler-side mutations via `w.events()`
   would silently target the other one. The integration tests follow this.
6. **`Queued::seq` dropped post-review (code-review NIT):** the §4.3
   sketch carried a per-event sequence counter, but nothing ever read it —
   delivery order is the queue's append order, and with a single
   append-only vector ties are impossible by construction. The counter
   (and `nextSeq_`) were removed as dead state; docs now state the
   ordering rule as append order. Same simplification applies to
   `Subscriber` (see note 2).