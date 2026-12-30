# Orders

SIM-015 (M1 — Core simulation) adds the order layer: the first
high-level instruction path from player intent to character action (see
[CONTEXT.md](../../CONTEXT.md) for the Order term). SIM-028 rewires its
body: an order is committed as an **intention** — an objective, the
agent's durable *why* — and the decision pipeline
([decision-loop.md](decision-loop.md)) plans and executes it. Navigation
answers *which rooms can be reached and at what cost*
([navigation.md](navigation.md)); movement answers *how an agent gets
there* ([movement.md](movement.md)); orders answer *what the player wants
the character to do* and commit exactly that want — nothing lower.

## The idea

Orders are **not a class, not a component and not a system** — they are a
value model plus one free function over `WorldState&` (the SIM-003 access
contract). An order is applied **at issue time, outside the scheduler's
update cycle**: `interpretOrder` validates the character and the target
and commits an **objective** — never a route (SIM-028's rewire: the M1
direct-translation fast path is subsumed by the decision pipeline). From
that moment the character is an ordinary objective-holder; the decision
loop selects, plans and executes through the M2 chain, and nothing
order-aware happens in the loop.

The order model is a closed `std::variant`:

| Kind | Payload | Semantics |
|---|---|---|
| `MoveToRoom` | `RoomId room` | reach the room: commit a `kMoveToLocation` intention toward it (replace-or-insert, `kPlayer` source, `kPlayerOrderPriority`) |
| `StayPut` | — | hold position: cancel any in-flight movement; suspend the active primary with its plan; idempotent |
| `Hide` *(SIM-045)* | — | conceal yourself: commit a `kHide` intention (the character hides **itself** — no target, the `Hide{}` payload is empty); idempotent `kAlreadyTrue` when already hidden; no `cancelMovement` (below) |

All three are pure value data — a room id, or nothing else — which is what
maps the first two kinds 1:1 onto objective target types (`RoomTarget`;
follow — deferred to the objective layer, SIM-017/024 — carries an
`EntityTarget`) and makes the model extensible: a new order kind
(investigate; avoid-area) is one new alternative plus one translation
case, enforced at compile time by the fail-closed visit. SIM-045 exercised
the recipe: `Hide` is the third alternative, its translation the
`kHide` commit (objective.hpp's payload half shipped with SIM-045).

## The interpreter

```cpp
OrderResult interpretOrder(WorldState &world, CharacterId id,
                           const PlayerOrder &order);
```

The whole order interpreter. For `MoveToRoom`, the chain is
validate-first, and every step before the commit changes nothing on
failure:

1. **Existence** — `findCharacter` resolves the token; invalid, stale,
   foreign or non-character tokens answer `kInvalidCharacter` (no event,
   no state change).
2. **Target** — the room must be in the blueprint, else `kInvalidTarget`
   (reported).
3. **Already true** — the character's current room equal to the target
   answers `kAlreadyTrue`: a successful no-op that touches nothing,
   including any in-flight movement.
4. **Reachability** — `Environment::findPath`'s edge overload is a
   **validation-only** query (SIM-028): no finite-weight route answers
   `kUnreachable` (reported). The route itself is *not* committed — the
   move action's initial route selection (SIM-024) belongs to execution,
   not to the order channel.
5. **Commit** — the intention is committed to the agent's holdings
   (SIM-028 D4): a same-type (`kMoveToLocation`) primary is replaced
   (`replaceObjective`, make-before-break; the displaced abandons
   `kSuperseded`; `cancelMovement` stops the old walk — M1's immediate
   supersession preserved); otherwise `insertObjective` adds it at
   `kPlayerOrderPriority` (1.0 — the player's order outranks generated
   wants decisively, SIM-028 D6); a full set answers `kSlotsFull`
   (reported).

For `StayPut` (SIM-028 D9): `cancelMovement` — `MovementInterrupted`
`{kCancelled}` for a moving character, a silent successful no-op for an
idle one — then, if the agent holds an active primary objective, it is
suspended (slot-retaining, no cascade) and its engaged plan is set aside
(`PlanInterruptReason::kObjectiveSuspended`). No `kStay` objective is
created; a second `StayPut` is again `kOk`.

For `Hide` (SIM-045 D11): idempotent no-op first — a character whose
`ConcealmentState` already says hidden answers `kAlreadyTrue`, touching
nothing (no objective churn, no event; the `MoveToRoom` same-room
precedent; `findConcealment`'s fail-safe posture keeps the check honest
for the entt seam's component-less injections). Otherwise the commit
mirrors `MoveToRoom`'s replace-or-insert treatment exactly: a same-type
(`kHide`) primary is replaced (`replaceObjective`, make-before-break; the
displaced abandons `kSuperseded`), anything else inserts at
`kPlayerOrderPriority` (1.0 — the player's order, SIM-028 D6); a full set
answers `kSlotsFull` (reported). The committed definition is authored
ad-hoc like `MoveToRoom`'s (no catalog): `kPersistent` — the player's
intention survives plan failure and interruption (the generation rule's
`kTransient` is the *self-generated* lurk beat's policy, SIM-045 D7 —
the order's commitment is the player's); zero seeds (scoring reads the
explicit channel, never the seed). **No `cancelMovement`**: `MoveToRoom`'s
replace path cancels because the superseded order's *walk* is obsolete; a
`kHide` primary never walks, and an insert leaves any in-flight movement
to the pipeline's selection and validity. The plan the pipeline lays is
`[kHide]` — or empty when the agent is already hidden by the time the
plan runs (the goal mapping reads the real concealment state).

The hold is *kept* by the decision loop's hold check
([decision-loop.md](decision-loop.md)'s unit of work, step 0): while the
primary is suspended the loop skips the agent's selection, so the
selector's promote-over-suspended path (SIM-023's pinned behaviour,
unchanged at the API) never inverts the hold by promoting a held or
generated challenger. Exits from the hold all work through the order
path: a same-type order replaces the suspended occupant cleanly (the
replace branch checks the primary's type, not its status), and a
different-type order inserts into the free slots.

## The outcome vocabulary

`OrderResult` is a closed enum (the `PathResult` precedent — `Status` is
deliberately two-valued, and the ticket requires invalid and unreachable
destinations handled *explicitly*):

| Result | Class | Reported? |
|---|---|---|
| `kOk` | success — the intention was committed (inserted or replaced), or the hold was applied | no |
| `kAlreadyTrue` | success no-op — the ordered condition already holds | no |
| `kInvalidCharacter` | failure — bad token | no (the caller holds the token) |
| `kInvalidTarget` | failure — room not in the blueprint | `OrderRejected` |
| `kUnreachable` | failure — no finite-weight route (validation-only query) | `OrderRejected` |
| `kRouteRejected` | **[Retired from the order path by SIM-028]** no route is committed at issue time, so no geometry rejection can occur there; the value stays (append-only vocabulary) and geometry failures now surface at execution as `ActionFailed` → `PlanFailed` | — |
| `kSlotsFull` | failure — the objective set is full (SIM-028 D5; `kIdExhausted` collapses into it) | `OrderRejected` |

## Where orders land in the step lifecycle

Orders sit **outside** the scheduler's six phases: issue time is the
moment `interpretOrder` is called — typically between steps, by the
driving code. An order issued in phase 3 (a scheduled task) is committed
before phase 4's decision loop runs, so the intention is selected and
planned **the same turn**; its first action step starts the next turn —
the one-turn engage→execute lag (SIM-028 D1). A rejected order leaves the
loop unable to observe anything (nothing was committed). In-step issuance
is legal and follows the caller's registration order; the canonical
system ordering is SIM-016's — see [turn-resolution.md](turn-resolution.md).
Completion is observed through the objective lifecycle events
(`ObjectiveCompleted`/`ObjectiveAbandoned`) — there is no
`OrderCompleted`.

## Events

One catalogue addition:

| Event | When |
|---|---|
| `OrderRejected{character, reason}` | `kInvalidTarget` / `kUnreachable` / `kSlotsFull` |

The payload carries the same `OrderResult` value the interpreter returned,
so report and return value can never disagree. The event is the report
channel for subscribers that never call `interpretOrder` (diagnostics
today, player UI later); the return value serves the issuing caller.

## Determinism

One character per call: no iteration over candidate sets, no randomness;
the reachability query is findPath's deterministic Dijkstra result and
the commit is the manager's fixed check order. Identical issue sequences
on identically seeded worlds produce bit-identical holdings, positions and
event logs — pinned by `tests/test_orders.cpp`.

## Boundaries

- **No follow orders yet** — follow re-enters as an objective type
  (SIM-017) and an action (SIM-024), where continuous tracking has a
  lifecycle to live in.
- **No persistent order state of its own** — orders are stateless
  commands; what they commit (objectives) lives in the objective manager
  ([objectives.md](objectives.md)) with its own lifecycle.
- **No order queues, cancellation or re-issue APIs** beyond `StayPut`.
- **No player-knowledge modelling** — the player issues orders directly;
  no knowledge gate exists on the order path.
- **The translation boundary** — the interpreter commits *what* the agent
  wants; the decision pipeline owns *how* it is pursued. It never
  produces routes, legs, waypoints or path steps, never writes positions
  and never starts movement; its two movement operations are both
  `cancelMovement` (StayPut's hold, and the replace path's supersession),
  and `startMovement`'s initial route selection belongs to the move
  action.
- **Extension points**: the closed variant (new kinds), the result enum
  (appended outcomes), and `interpretOrder`'s signature — stable across
  the SIM-028 integration.

## References

- Ticket: [#15 — SIM-015](https://github.com/ajare/barricade/issues/15);
  SIM-028 (the rewire); SIM-045 (the `Hide` order)
- Proposals: `docs/proposals/sim-015-player-movement-orders.md`;
  `docs/proposals/sim-028-integration.md`;
  `docs/proposals/sim-045-hiding-and-detection.md` (D11 — the order and
  its idempotent no-op)
- Tests: `tests/test_orders.cpp` (tag `[orders]`)
- Related: [decision-loop.md](decision-loop.md) (the pipeline that
  executes committed intentions), [objectives.md](objectives.md) (what
  orders commit), [planning.md](planning.md) (the plans the pipeline
  lays), [movement.md](movement.md) (the operations the order channel
  still performs: cancellation), [navigation.md](navigation.md) (the
  validation-only reachability query),
  [characters.md](characters.md) (the tokens orders address),
  [event-system.md](event-system.md) (the `OrderRejected` delivery),
  `CONTEXT.md` (Order glossary)