# Implementation Proposal — SIM-015: Implement basic player movement orders

| | |
|---|---|
| **Ticket** | [#15 — SIM-015](https://github.com/ajare/barricade/issues/15) |
| **Milestone** | M1 — Core simulation |
| **Status** | Proposed (decisions R1–R4 on record from design discussion; D1–D6 flagged for review) |
| **Depends on** | SIM-012 (#12, movement system) ✅, SIM-014 (#14, character knowledge base) ✅ |
| **Blocks** | #16 (SIM-016, turn and time resolution), #28 (SIM-028, objective/planning/action integration), and every downstream ticket that consumes player orders |

## 1. Scope

Ticket purpose, verbatim:

> Provide the first high-level instruction path from player intent to character movement.

Ticket implementation details, verbatim:

> - Define `PlayerOrder` and a basic `OrderInterpreter`.
> - Support move-to-room, follow-character and stay-in-current-room instructions.
> - Translate orders into movement intentions without prescribing low-level path steps.
> - Validate targets and report unreachable destinations.
> - Keep the order model extensible for later objective-based interpretation.

Acceptance criteria, verbatim:

> - Orders can be assigned to individual characters.
> - A move order results in route selection and movement.
> - Follow and stay orders have clear basic semantics.
> - Invalid or unreachable destinations are handled explicitly.

**Scope note on follow:** the follow-character instruction is removed from
SIM-015 by scoping decision R2. The ticket text and its third acceptance
criterion must be amended before the ticket closes; follow re-enters the
plan as an objective type (SIM-017 lists `follow`) and an action (SIM-024),
where it gets the lifecycle machinery it needs. Everything else in this
proposal tracks the ticket verbatim.

### 1.1 Terminology used in this proposal

- **Order** (new `CONTEXT.md` term, §4.1): a player-intent instruction
  issued to a character — a request for a state of affairs (reaching a
  room, holding position). The domain term; the ticket's "instruction" is
  its ordinary-language synonym.
- **Order interpreter** (ticket term, implementation form `interpretOrder`):
  the function that validates an order, selects the route for it, and hands
  the route to the movement system. Not a class, not a per-step system.
- **Movement intention** (ticket term, this proposal's reading): the
  explicit `std::vector<NavigationEdge>` route an order is translated into
  — exactly what `startMovement` consumes. The interpreter's entire output
  toward the world is such a route (or a cancellation); it never produces
  legs, waypoints or path steps.
- **Issue time**: the moment `interpretOrder` is called — arbitrary
  simulation time, typically between scheduler steps (§3.4). Orders are
  applied at issue time, not at any phase of the update cycle (R1).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Define `PlayerOrder` and a basic `OrderInterpreter` | `PlayerOrder` closed variant + `interpretOrder` — §3.1, §3.3 |
| Support move-to-room, follow-character and stay-in-current-room | `MoveToRoom` + `StayPut`; follow removed by R2 (issue amendment required) — §3.3 |
| Translate orders into movement intentions without prescribing path steps | `findPath` edge overload → `startMovement`; the interpreter never touches legs/crossings — §3.3, §3.7 |
| Validate targets and report unreachable destinations | `OrderResult` outcomes + `OrderRejected` event — §3.2, §3.5 |
| Keep the order model extensible for objective-based interpretation | Closed variant; alternatives map 1:1 onto SIM-017 objective types — §3.1, §5.1 |
| AC: orders assigned to individual characters | `interpretOrder` is per-character, validated per character — §3.3 |
| AC: a move order results in route selection and movement | Route via `findPath`; execution via the existing `updateMovement` — §3.3–§3.4 |
| AC: follow and stay orders have clear basic semantics | `StayPut`: §3.3; follow: R2 |
| AC: invalid/unreachable destinations handled explicitly | `kInvalidTarget` / `kUnreachable` / `kRouteRejected` + `OrderRejected` — §3.2, §3.5, §6 |

### 1.3 Decisions on record (design discussion)

- **R1 — Orders are stateless, issue-time commands.** `interpretOrder`
  validates, selects a route and commits it to the movement system in one
  call; no order component is attached to characters, no `OrderState`
  exists, and there is no `updateOrders` system. Completion is observed
  through the existing movement events (`MovementCompleted`,
  `MovementInterrupted`). Rationale: SIM-018/019 introduce
  `ObjectiveInstance` and `ObjectiveManager` with a real lifecycle
  (active/suspended/completed/abandoned); an M1 order-lifecycle component
  would be rework at that point, and the ticket's "orders can be assigned
  to individual characters" is satisfied by per-character issue and
  validation. The alternative (a thin always-present `OrderState`
  component, `MovementState` precedent) was considered and rejected for M1.
- **R2 — `FollowCharacter` is out of SIM-015's scope.** Scoping decision
  by the requester: follow is deferred to the objective layer (SIM-017
  lists `follow` as an objective type; SIM-024 lists it as an action),
  where continuous tracking has a lifecycle to live in. Consequences,
  recorded here so they are not lost: (a) issue #15's text and its third
  acceptance criterion need amendment before close; (b) the
  `PlayerOrder` variant extends by adding a `FollowCharacter` alternative
  with no change to existing code — the deferral costs nothing
  structurally; (c) with follow gone, no M1 order reads *another*
  entity's authoritative state — the knowledge-boundary question
  (player intent vs. agent belief) does not arise in M1.
- **R3 — Naming.** The success no-op outcome is `kAlreadyTrue` (generic:
  the ordered condition already holds — it must stay meaningful as order
  kinds beyond room moves arrive); the stay order struct is `StayPut`.
- **R4 — Outcomes are a closed `OrderResult` enum, not `Status`.** The
  ticket requires invalid and unreachable destinations to be handled
  *explicitly*; the repo's `Status` is deliberately two-valued, and the
  precedent for a richer, still-minimal outcome vocabulary is
  `PathResult` (navigation.hpp). A fail-closed enum keeps every outcome
  compile-checkable at the dispatch sites.

### 1.4 Decisions proposed (flagged for review)

- **D1 — Move-to-current-room is a successful no-op (`kAlreadyTrue`),
  never forwarded to `startMovement`.** Movement deliberately rejects
  same-destination requests ("already there" is not a movement request,
  movement.hpp); the order layer's semantics are different — the ordered
  state of affairs *holds* — so the interpreter answers `kAlreadyTrue`
  without touching anything, including any in-flight movement. Rejected
  alternative: fail the order (hides a satisfied intent behind an error).
- **D2 — `StayPut` is idempotent and cancels via `cancelMovement`.**
  Moving character → movement stops with `MovementInterrupted{kCancelled}`,
  character stays at its last validated position. Idle character →
  successful no-op (the `cancelMovement`-on-idle precedent). A second
  `StayPut` is again `kOk`.
- **D3 — One new event, `OrderRejected`; nothing else.** The ticket's
  "report unreachable destinations" needs a channel beyond the return
  value (the future UI/diagnostics subscriber). `OrderRejected` fires for
  `kInvalidTarget`, `kUnreachable` and `kRouteRejected` only: no event
  for `kInvalidCharacter` (the issuing caller holds the invalid token
  anyway) and none for `kAlreadyTrue` (a satisfied intent is not an
  incident). No `OrderCompleted` in M1 — arrival is already reported by
  `MovementCompleted`, and a stay order's completion is its `kOk` return.
- **D4 — `PlayerOrder` is a closed `std::variant`**, not an enum + payload
  struct. Precedents: `AgentCatalog`'s definition variant (type-safe sum,
  `get<Def>` rejects mismatched types) and `AnyEvent`. Adding an order
  kind is one new alternative plus one `std::visit` case; the visit is
  fail-closed. Rejected alternative: the `KnowledgeFact`-style enum +
  parallel arrays, which would let a kind ship without its translation.
- **D5 — `kRouteRejected` is distinct from `kUnreachable`.** A route that
  navigation found but `startMovement` rejected (doorway waypoint geometry
  cannot be placed — movement's own failure) is *not* "no route exists";
  conflating them would make the outcome lie. The distinct value keeps
  the report honest and the tests sharp.
- **D6 — In-step issuance is legal and unordered.** Orders are issued by
  the driving code between scheduler steps (the repo's convention — tests
  and the harness drive operations directly). If a phase-3/4/5 system
  issues an order mid-step, the effect follows the caller's registration
  order (an order issued before `updateMovement` runs can be consumed the
  same step; after it, not until the next). The interpreter does not
  police this; SIM-016 owns the canonical system ordering.

### 1.5 Out of scope

- Follow-character orders — R2; SIM-017 (objective type) and SIM-024
  (action).
- Persistent order state, order lifecycles, order cancellation/re-issue
  APIs beyond `StayPut`, order queues — SIM-018/019.
- Objectives, planning, action execution — SIM-017→027 (this ticket is
  the first link of that chain; SIM-028 integrates it).
- Threat orders, threat movement — SIM-039/043 (the legs/crossings
  machinery orders ride on carries no character-specific data).
- Player-knowledge modelling (what the player "knows" about the world) —
  the M1 player issues orders directly; no knowledge gate exists on the
  order path, and none should be invented here.
- Order persistence and replay — SIM-065 (the movement event stream the
  orders produce is already by-value).

## 2. Ground rules inherited

- **SIM-003 access contract**: entry points are free functions taking
  `WorldState&`; no globals, no state ownership.
- **SIM-005 event posture**: publish enqueues, never dispatches; catalog
  extension is the documented three-place change (payload + `AnyEvent` +
  `kIsAnyEventAlternative`).
- **SIM-012 division of labour**: movement is the executor, never the
  chooser; initial route selection is the caller's job — movement.hpp
  names "SIM-015's order interpreter" as one of its two documented
  callers (the other: SIM-024's move action). This ticket *is* that seam.
- **Validate-first convention**: failed operations change nothing — the
  one deliberate exception here is the `OrderRejected` event, which is
  the ticket's reporting requirement, not state (§3.5).
- **Fail-safe token posture**: invalid, stale, foreign or garbage tokens
  answer a failure result, never throw, never UB (`findCharacter`'s
  posture).
- **SIM-010 identity rule**: the character is the entity token; orders
  carry no identity fields of their own.

## 3. Design

### 3.1 `PlayerOrder`: the order model

```cpp
struct MoveToRoom { RoomId room; };   // reach the room
struct StayPut    {};                 // hold position (cancel movement)
using PlayerOrder = std::variant<MoveToRoom, StayPut>;
```

A closed sum, D4. Both alternatives are pure value data — a room id, no
payload — which is what makes each alternative map 1:1 onto a future
SIM-017 objective target type (`move-to-location`, `stay`) and makes the
model extensible exactly as the ticket asks: `FollowCharacter {
CharacterId target; }` (R2) and the later `investigate` / `avoid-area`
kinds are new alternatives plus one `std::visit` case, with no change to
existing code and no schema migration. The order carries no time, no
issuer, no identity (SIM-010 rule) and no movement artifacts — it is the
*intent*, nothing more.

### 3.2 `OrderResult`: the outcome vocabulary

```cpp
enum class OrderResult {
  kOk,               // applied: movement started, or stay applied
  kAlreadyTrue,      // success no-op: the ordered condition already holds
                     //   (move order to the character's current room) — R3
  kInvalidCharacter, // token invalid / stale / foreign / live non-character
  kInvalidTarget,    // order payload invalid: room not in the blueprint
  kUnreachable,      // valid target, no finite-weight route (PathResult::kNoRoute)
  kRouteRejected,    // route existed; startMovement rejected it (geometry) — D5
};
```

Six values, each a distinct, testable outcome (R4). The first two are
successes — `kAlreadyTrue` deliberately so (D1, R3): an order whose
condition holds is satisfied, not rejected. The last four are failures
with *reported reasons*, which is the ticket's explicit-handling
requirement made structural: no caller can mistake "unreachable" for
"invalid".

### 3.3 The interpreter: `interpretOrder`

```cpp
OrderResult interpretOrder(WorldState &world, CharacterId id,
                           const PlayerOrder &order);
```

The whole interpreter, in one function (the ticket asks for a *basic*
one). Control flow:

```
character = findCharacter(world, id)            // fail-safe; never throws
if character == nullptr:
    return kInvalidCharacter                    // no event (D3)

visit order:
  MoveToRoom{room}:
    if world.blueprint().room(room) == nullptr:
        publish OrderRejected{id, kInvalidTarget}
        return kInvalidTarget
    if character->agent.room == room:
        return kAlreadyTrue                     // D1: no-op, nothing touched
    result = world.environment().findPath(current, room, path, edges)
        // the edge-returning overload — the door choices navigation made
    if result != PathResult::kOk:               // kNoRoute (or defensive
        publish OrderRejected{id, kUnreachable} //   kInvalidEndpoints)
        return kUnreachable
    status = startMovement(world, id, edges)    // commits the plan; supersedes
    if status != Status::kOk:                   //   any in-flight movement (kSuperseded)
        publish OrderRejected{id, kRouteRejected}
        return kRouteRejected                   // D5
    return kOk

  StayPut:
    cancelMovement(world, id)                   // idempotent (D2); publishes
    return kOk                                  //   kCancelled if it stopped something
```

Properties worth pinning:

- **Validate-first, with one exception.** Every failure path mutates no
  simulation state — no component change, no position write, existing
  movement untouched. The only side effect of a failure is the queued
  `OrderRejected` event (D3), which is the ticket's reporting channel.
- **The interpreter chooses the route, never the path.** Its entire
  contribution toward the world is the `NavigationEdge` chain from
  `findPath` — navigation's door decisions handed over verbatim, exactly
  the contract `startMovement` documents. Legs, waypoints, door
  crossings and timing all belong to movement; the ticket's "without
  prescribing low-level path steps" holds structurally, not by
  convention.
- **Supersede falls out of the existing system.** A move order issued
  over an in-flight movement produces `MovementInterrupted{kSuperseded}`
  (published by `startMovement` itself) and the new plan — the order
  layer adds no replacement policy of its own.
- **No cross-entity reads in M1.** The only authoritative state read is
  the ordered character's own current room (to answer `kAlreadyTrue` and
  to seed `findPath`). With follow deferred (R2), no order reads another
  entity's location, and the knowledge-vs-truth boundary is untouched.
- **Deterministic and total.** No randomness, no iteration over sets of
  candidates (one character, one route per call); the route is the
  deterministic Dijkstra result; the outcome is a function of (world
  state, token, order) alone.

### 3.4 Where orders land in the step lifecycle

Orders are applied **at issue time, outside the update cycle** (R1).
Against the scheduler's five phases (scheduler.hpp):

1. **Snapshot preparation** — untouched.
2. **Time advancement** — untouched.
3. **Scheduled work** — untouched; `interpretOrder` is not a scheduled task.
4. **System update** — orders are *not* a registered `SimTask`; there is
   no `updateOrders`. What runs here is `updateMovement`, which consumes
   whatever plans `MovementState` holds — including plans committed by
   orders issued since the last step.
5. **Event resolution** — `OrderRejected` (and any `MovementInterrupted`
   the order's effect triggered) queues here and delivers like any event.

```
caller (player driver / test harness)
   │  interpretOrder(world, id, MoveToRoom{r})   ← between steps, by convention (D6)
   │     validates → findPath → startMovement    ← MovementState committed now
   ▼
next scheduler step: phase 4 runs updateMovement → the movement executes
```

Character execution in the loop is therefore *ordinary movement
execution*: the character has no order-aware behaviour, no order queue
and no per-step obedience code — `updateMovement` finds its
`MovementState` non-idle and consumes it (legs, crossings, doors,
arrivals, all as SIM-012 defines). Termination is reported through the
existing events: arrival → `MovementCompleted`; give-up →
`MovementInterrupted{kNoRoute}` (the character stays where it is — the
order's destination turned out unreachable *after* acceptance, which is
movement's documented recovery, not an interpreter failure);
supersede/cancel → the corresponding `MovementInterrupted` reason.

Two consequences recorded for downstream tickets:

- **In-step issuance** follows the caller's registration order (D6); the
  driving code issues between steps, which is both the repo convention
  and the only order-independent choice.
- **If orders ever become stateful** (persistent orders, follow
  tracking, SIM-017+ objectives), the interpreter becomes a phase-4
  `SimTask` registered *before* `updateMovement`, so freshly interpreted
  intentions are consumed the same step. That sequencing is SIM-016's
  territory; M1 needs none of it.

### 3.5 Events: `OrderRejected`

The catalog's documented three-place change: payload struct + `AnyEvent`
alternative + `kIsAnyEventAlternative` specialisation.

```cpp
struct OrderRejected {
  CharacterId character; ///< Who was ordered.
  OrderResult reason;    ///< Which failure (orders.hpp) — the same value
                         ///< interpretOrder returned.
};
```

One event, three reasons (D3). `OrderResult` travels in the payload, so
the report and the return value can never disagree — there is one
vocabulary, not two. The event is the *report* channel the ticket asks
for ("report unreachable destinations"): the return value serves the
issuing caller, the event serves any current or future subscriber
(diagnostic log, later UI). Lifecycle: published in `interpretOrder` →
enqueued → delivered by type in the next phase-5 resolution → consumed →
discarded (the bus keeps no history, SIM-005). No completion event ships
in M1: `MovementCompleted` already reports arrival for every order that
produces movement, and `StayPut`'s completion is its synchronous `kOk`.

### 3.6 Determinism

- One character per call; one route per call — no iteration over
  candidate sets, so no token-order concerns inside the interpreter.
- The route is `findPath`'s deterministic Dijkstra result (ties by
  (distance, RoomId)); no randomness is consumed from the `RandomService`.
- Issue sequence = effect sequence: the same setup and the same order
  sequence yield bit-identical `MovementState`, positions and event
  streams — pinned by a two-run comparison test (§6).

### 3.7 Guarantees

- An accepted move order commits **exactly one** movement plan (or
  supersedes the previous one with a published `kSuperseded`); it never
  commits a plan navigation did not produce.
- A rejected order changes **no simulation state** — the only side
  effect is the queued `OrderRejected` (D3); existing movement, if any,
  is untouched.
- `kAlreadyTrue` and `StayPut` never touch `MovementState` except
  `StayPut`'s documented `cancelMovement` effect.
- The interpreter never writes positions, never touches doors, never
  reads or writes knowledge, and never throws.
- Every outcome is one of the six `OrderResult` values — the function is
  total over every token/order combination, invalid ones included
  (fail-safe).

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/orders.hpp` | **new** — `MoveToRoom`, `StayPut`, `PlayerOrder`, `OrderResult`, `interpretOrder` |
| `src/world/orders.cpp` | **new** — implementation |
| `include/barricade/world/events.hpp` | add `OrderRejected` (three places: payload, variant, trait); includes `orders.hpp` for the payload's `OrderResult` |
| `src/world/character.cpp` | **none** — no component attach (R1); `spawnCharacter` is untouched |
| `CMakeLists.txt` | add `src/world/orders.cpp` to `barricade_core` (explicit source list) |
| `tests/test_orders.cpp` | **new** — the §6 suite; registered in `tests/CMakeLists.txt` |
| `docs/systems/orders.md` | **new** — system doc (convention: movement.md, perception.md) |
| `CONTEXT.md` | add the **Order** term (§4.1) |

Dependency note: `orders.hpp` includes only `core/ids.hpp` and `<variant>`
— it must not pull in movement or navigation headers (the interpreter's
implementation includes them in the .cpp); `events.hpp` gains one
include. The layering stays acyclic.

### 4.1 `CONTEXT.md` addition (draft)

> **Order**:
> A player-intent instruction issued to a character: a request for a
> state of affairs — reaching a room, holding position. An order is
> translated into movement intentions (an explicit route for the movement
> system to execute) and never prescribes low-level path steps.
> _Avoid_: command, directive

Placement: a new **Orders** section after *Movement*, or appended to the
*Movement* section — either reads consistently; the term sits between
player intent and the movement machinery.

### 4.2 New API surface at a glance

```cpp
namespace barricade {

// orders.hpp
struct MoveToRoom { RoomId room; };
struct StayPut {};
using PlayerOrder = std::variant<MoveToRoom, StayPut>;

enum class OrderResult {
  kOk, kAlreadyTrue, kInvalidCharacter, kInvalidTarget,
  kUnreachable, kRouteRejected,
};

OrderResult interpretOrder(WorldState &world, CharacterId id,
                           const PlayerOrder &order);

// events.hpp (addition)
struct OrderRejected {
  CharacterId character;
  OrderResult reason;
};

} // namespace barricade
```

## 5. Resolved questions

- **Why stateless orders and not an `OrderState` component?** R1: SIM-018/019
  give orders a real lifecycle (instances, statuses, a manager); an M1
  component would be discarded rework. The ticket's "assigned to
  individual characters" is satisfied by per-character issue and
  validation, and the movement events already report every outcome the
  orders can produce.
- **Why issue-time and not a per-step system?** There is nothing to
  re-evaluate per step: M1 orders translate to a committed movement plan
  immediately, and movement owns execution from there. A per-step
  interpreter would be a no-op loop today (D6 records the seam for when
  orders do become stateful).
- **Why a variant and not an enum + payload struct?** D4: type-safe sum
  with the `AgentCatalog`/`AnyEvent` precedent; a new kind cannot ship
  without its translation (the visit is fail-closed), whereas an enum +
  payload struct relies on parallel-array discipline.
- **Why does move-to-current-room succeed instead of failing?** D1: the
  ordered state of affairs holds — failing it would conflate the order
  layer ("what the player wants") with the movement layer's narrower
  request validity ("a movement request must change rooms"). `startMovement`'s
  rejection of same-room requests is untouched; the interpreter simply
  never forwards the case.
- **Why publish `OrderRejected` when the return value already carries the
  reason?** D3: the return value serves the issuing caller; the event is
  the report channel the ticket asks for, observable by subscribers that
  never call `interpretOrder` (diagnostics today, player UI later). One
  vocabulary (`OrderResult` in the payload) keeps the two in agreement.
- **Why is `kRouteRejected` not folded into `kUnreachable`?** D5: they
  are different facts — navigation found no route vs. navigation found
  one that movement's geometry could not execute. An honest report keeps
  both testable and keeps SIM-028's integration from mis-classifying
  geometry failures as topology failures.

### 5.1 Notes for downstream tickets

- **Issue #15 (action item):** amend the ticket text before close — the
  follow-character bullet and the "Follow and stay orders" acceptance
  criterion no longer match the shipped scope (R2).
- **SIM-016 (update ordering):** orders contribute no system to order;
  the only sequencing rule is D6 (issue between steps). If orders become
  stateful, the interpreter task registers before `updateMovement`.
- **SIM-017/018 (objectives):** `PlayerOrder`'s alternatives map 1:1 onto
  the objective types the plan lists (`move-to-location`, `stay`, then
  `follow`, `investigate`, `avoid-area`). When orders start producing
  `ObjectiveInstance`s instead of movement plans, `interpretOrder`'s
  *signature* can survive the transition unchanged; only its body
  changes. Keep the order payloads pure data for that reason.
- **SIM-028 (integration):** open question for that ticket, recorded
  here so it is on file: does the M1 direct-translation fast path stay
  (move/stay orders skip the objective pipeline) or get subsumed by it?
  The plan's SIM-028 wording ("the order interpreter creates or modifies
  intentions rather than prescribing a sequence of low-level actions")
  does not decide it.
- **SIM-024 (actions):** the move action is the second documented
  initial-route-selection caller of `startMovement` (movement.hpp names
  both); it will reuse the same `findPath` edge overload — worth
  extracting a shared helper at that point if the translation duplicates.

## 6. Verification

`tests/test_orders.cpp`, on the `SimHarness` + `EventRecorder` pattern
(named seed, explicit seeds per suite), reusing the movement suite's
fixture shape (programmatic rooms; `two_rooms_door.json` for the
happy path). One suite, command-level: every test drives `interpretOrder`
directly and asserts on `Status`/`OrderResult`, `findMovement` state and
recorded events.

1. **Invalid character tokens** — invalid, stale, destroyed and foreign
   (plain-entity) tokens → `kInvalidCharacter`; no `OrderRejected`
   event, no state change, existing movement untouched.
2. **Move happy path** — two rooms joined by a door, characters spawned
   apart: order `MoveToRoom{other}` → `kOk`; `findMovement` is `kMoving`
   with the correct destination; harness steps → `MovementCompleted`
   recorded, character's `AgentState` in the destination room,
   `MovementState` back to `kIdle`.
3. **Move to current room** → `kAlreadyTrue`; no movement started (no
   new events); a character already moving toward *another* room is
   unaffected (D1).
4. **Unreachable destination** — two isolated rooms (blueprint with no
   door between) → `kUnreachable` + `OrderRejected{character,
   kUnreachable}` recorded; no state change.
5. **Unknown room id** (garbage `RoomId`) → `kInvalidTarget` +
   `OrderRejected`; no state change.
6. **Route geometry rejection** — the movement suite's "doorway
   waypoints cannot be placed" configuration driven through an order →
   `kRouteRejected` + `OrderRejected` (D5); distinguishes topology from
   geometry in the report.
7. **StayPut cancels** — a moving character ordered to stay →
   `MovementInterrupted{kCancelled}` recorded, `MovementState` `kIdle`,
   position preserved at its last validated location.
8. **StayPut idempotence** — idle character → `kOk`, no events; a second
   `StayPut` → `kOk` again (D2).
9. **Supersede through orders** — a move order issued over an in-flight
   movement → `MovementInterrupted{kSuperseded}` recorded, then the new
   plan executes to arrival (the existing movement behaviour, pinned at
   the order level).
10. **Per-character assignment** — two characters, different orders
    (move to different rooms; one stays): each moves per its own order;
    the unordered character does not move; events name the right
    characters.
11. **Determinism** — two identical runs (same seed, same issue
    sequence) produce bit-identical recorder output.

**Existing-suite regression**: the full `barricade_tests` target must
stay green — the event catalog gains one alternative (the `EventRecorder`
auto-syncs by construction), `spawnCharacter` is untouched (R1), and no
existing header changes behaviour.