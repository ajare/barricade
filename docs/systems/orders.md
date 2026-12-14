# Orders

SIM-015 (M1 — Core simulation) adds the order layer: the first
high-level instruction path from player intent to character movement (see
[CONTEXT.md](../../CONTEXT.md) for the Order term). Navigation answers
*which rooms can be reached and at what cost*
([navigation.md](navigation.md)); movement answers *how an agent gets
there* ([movement.md](movement.md)); orders answer *what the player
wants the character to do* — and translate that want into exactly the
inputs movement consumes.

## The idea

Orders are **not a class, not a component and not a system** — they are a
value model plus one free function over `WorldState&` (the SIM-003 access
contract). An order is applied **at issue time, outside the scheduler's
update cycle**: `interpretOrder` validates, selects the route and commits
it in one call. From that moment the character is an ordinary moving
agent; `updateMovement` executes the committed plan and nothing order-
aware happens in the loop.

The order model is a closed `std::variant`:

| Kind | Payload | Semantics |
|---|---|---|
| `MoveToRoom` | `RoomId room` | reach the room via the shortest navigation route at issue time |
| `StayPut` | — | hold position: cancel any in-flight movement; idempotent |

Both are pure value data — a room id, nothing else — which is what maps
each kind 1:1 onto a future objective target type (SIM-017) and makes the
model extensible: a new order kind (follow — deferred to the objective
layer; investigate; avoid-area) is one new alternative plus one
translation case, enforced at compile time by the fail-closed visit.

## The interpreter

```cpp
OrderResult interpretOrder(WorldState &world, CharacterId id,
                           const PlayerOrder &order);
```

The whole M1 order interpreter. For `MoveToRoom`, the chain is
validate-first, and every step before the commit changes nothing on
failure:

1. **Existence** — `findCharacter` resolves the token; invalid, stale,
   foreign or non-character tokens answer `kInvalidCharacter` (no event,
   no state change).
2. **Target** — the room must be in the blueprint, else `kInvalidTarget`
   (reported).
3. **Already true** — the character's current room equal to the target
   answers `kAlreadyTrue`: a successful no-op that touches nothing,
   including any in-flight movement. Movement's "already there is not a
   movement request" rejection is never reached — the interpreter simply
   does not forward the case.
4. **Route** — `Environment::findPath`'s edge overload selects the route;
   no finite-weight route answers `kUnreachable` (reported). The
   interpreter chooses *which* route (navigation's door choices travel
   with it) and never produces legs, waypoints or path steps — movement
   owns *how* it is walked.
5. **Commit** — `startMovement` validates the route freshly and commits
   it; a character already moving is superseded
   (`MovementInterrupted{kSuperseded}`, published by movement itself). A
   geometry rejection answers `kRouteRejected` (reported) — distinct from
   "no route exists": topology and geometry failures are different facts.

For `StayPut`: `cancelMovement` — `MovementInterrupted{kCancelled}` for a
moving character, a silent successful no-op for an idle one.

## The outcome vocabulary

`OrderResult` is a closed enum (the `PathResult` precedent — `Status` is
deliberately two-valued, and the ticket requires invalid and unreachable
destinations handled *explicitly*):

| Result | Class | Reported? |
|---|---|---|
| `kOk` | success — movement started, or stay applied | no |
| `kAlreadyTrue` | success no-op — the ordered condition already holds | no |
| `kInvalidCharacter` | failure — bad token | no (the caller holds the token) |
| `kInvalidTarget` | failure — room not in the blueprint | `OrderRejected` |
| `kUnreachable` | failure — no finite-weight route | `OrderRejected` |
| `kRouteRejected` | failure — route found, geometry rejected it | `OrderRejected` |

## Where orders land in the step lifecycle

Orders sit **outside** the scheduler's five phases: issue time is the
moment `interpretOrder` is called — typically between steps, by the
driving code. An accepted order's plan is visible to the next
`updateMovement` run; a rejected order leaves the loop unable to observe
anything (nothing was committed). In-step issuance is legal and follows
the caller's registration order; the canonical system ordering is
SIM-016's — see [turn-resolution.md](turn-resolution.md). Completion is
observed through the existing movement events — there is no
`OrderCompleted` in M1.

## Events

One catalogue addition:

| Event | When |
|---|---|
| `OrderRejected{character, reason}` | `kInvalidTarget` / `kUnreachable` / `kRouteRejected` |

The payload carries the same `OrderResult` value the interpreter returned,
so report and return value can never disagree. The event is the report
channel for subscribers that never call `interpretOrder` (diagnostics
today, player UI later); the return value serves the issuing caller.

## Determinism

One character per call, one route per call: no iteration over candidate
sets, no randomness; the route is findPath's deterministic Dijkstra
result. Identical issue sequences on identically seeded worlds produce
bit-identical `MovementState`, positions and event logs — pinned by
`tests/test_orders.cpp`.

## Boundaries

- **No follow orders in M1** — follow re-enters as an objective type
  (SIM-017) and an action (SIM-024), where continuous tracking has a
  lifecycle to live in.
- **No persistent order state** — orders are stateless commands;
  instances, statuses and a manager arrive with SIM-018/019, which replace
  the translation's body (movement commit → objective creation) without
  changing the entry point's shape.
- **No order queues, cancellation or re-issue APIs** beyond `StayPut`.
- **No player-knowledge modelling** — the M1 player issues orders
  directly; no knowledge gate exists on the order path. With follow
  deferred, no order reads another entity's authoritative state.
- **Extension points**: the closed variant (new kinds), the result enum
  (appended outcomes), and `interpretOrder`'s signature — stable across
  the SIM-028 integration.

## References

- Ticket: [#15 — SIM-015](https://github.com/ajare/barricade/issues/15)
- Proposal: `docs/proposals/sim-015-player-movement-orders.md`
- Tests: `tests/test_orders.cpp` (tag `[orders]`)
- Related: [movement.md](movement.md) (the executor orders commit plans
  to), [navigation.md](navigation.md) (the route selection orders
  consume), [characters.md](characters.md) (the tokens orders address),
  [event-system.md](event-system.md) (the `OrderRejected` delivery),
  `CONTEXT.md` (Order glossary)