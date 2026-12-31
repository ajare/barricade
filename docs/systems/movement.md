# Movement

SIM-012 (M1 — Core simulation) adds the movement system: the execution of
requested routes over simulation time (see [CONTEXT.md](../../CONTEXT.md)
for the Movement term). Navigation answers *which rooms can be reached and
at what cost*; movement answers *how an agent actually gets there* — legs
inside rooms, doorway crossings, arrival, interruption. It sits on top of
the navigation graph ([navigation.md](navigation.md)) and the door layer
([doors.md](doors.md)), and it writes agent positions through the kind-
dispatched location setter — the obligation [characters.md](characters.md)
records is discharged here.

> **Agent scope (SIM-043).** This document is written from the SIM-012
> character baseline. SIM-043 generalised the system to **every agent kind**:
> `updateMovement`'s walk collects the `CharacterState` **and** `ThreatState`
> views into one token-ordered `AgentId` list, and `startMovement` /
> `cancelMovement` / `findMovement` take `AgentId` (a `CharacterId` or
> `ThreatId` upcasts implicitly — SIM-001). The position write dispatches by
> kind (`writeAgentPosition`: `setThreatLocation` for a threat, `setLocation`
> otherwise). Everything below reads as "character" unless it says otherwise;
> the same text holds for a threat. See
> [threats.md](threats.md) *(Planning and movement)*.

## The idea

Movement is **not a class** — it is a struct plus free functions over
`WorldState&` (the SIM-003 access contract; the `character.hpp` pattern).
A character's movement is a `MovementState` entt component:

- `status` — `kIdle` / `kMoving`. The component is attached at spawn and
  **never detached** (R1); status carries idleness, so `findMovement`
  returns non-null for every live agent (character or threat — SIM-043).
- `path` / `destination` — the room chain being executed and its goal.
  Movement never selects or changes the goal (R5): routes arrive fully
  chosen, door choices included.
- `legs` — one `MovementLeg` per room visit: a `room` and a polyline of
  `waypoints` (R4). Legs live entirely inside one room.
- `crossings` — one `DoorCrossing` per doorway transition: the door's
  **compile-time index** (R6) and the room it leads to. Crossings consume
  time but store no intermediate position; the position parks at the exit
  waypoint while the crossing is paid, then flips atomically to the entry
  waypoint together with the room change.
- `legIndex` / `phase` / `distanceRemaining` — where the countdown is:
  along the current leg (`kLeg`) or through the current doorway
  (`kCrossing`).
- `arrivalPoint` — the destination room's **entry waypoint at the last
  door**: the position the final crossing flip writes on arrival.
- `lastUpdateAt` — the per-agent time-delta anchor.

The request surface:

| Operation | Behaviour |
|---|---|
| `startMovement(world, id, route)` | Validated request. `route` is a chain of `NavigationEdge`s — the exact edge chain `findPath`'s edge overload returned (R5). Validate-once: every room exists, every hop is a real graph edge, the chain starts at the character's room, the destination differs from it, and every waypoint lands strictly inside its room. On success any current movement is superseded (`MovementInterrupted{kSuperseded}`) and the new plan is committed. On failure: nothing changes, no event fires. |
| `cancelMovement(world, id)` | Explicit stop: `MovementInterrupted{kCancelled}`, plan cleared, status `kIdle`. Idempotent — a second cancel is a no-op returning `kOk`. |
| `findMovement(world, id)` | Fail-safe query: non-null for every valid **agent** token (character or threat — SIM-043); `nullptr` for invalid/stale/foreign tokens and non-agents. Never throws. |
| `updateMovement(world)` | The per-step system (the ticket's "MovementSystem"), registered as a `SimTask` beside the other systems. |

## Plan geometry

A door's wall point `P` is resolved from its compile-time wall reference;
the wall's unit normal `n` points from the door's home room outward. The
two candidate waypoints are `P ± n·δ` with `δ = kDoorwayClearance`
(0.25 m). The **exit waypoint** is the candidate strictly inside the
leaving room; the **entry waypoint** the candidate strictly inside the
arriving room. A doorway crossing therefore costs exactly `2δ = 0.5 m` of
travel. If no candidate lands strictly inside either room (a door authored
at a corner, say), the request fails rather than produce geometry the
strict-interior invariant would reject — the same posture as every other
write path.

Legs are straight segments between consecutive waypoints. A leg's length
is the polyline length; `distanceRemaining` counts it down.

## The update loop

Each step, `updateMovement` computes the elapsed time since the world's
clock and, per moving agent, `budget = kDefaultMovementSpeed × elapsed`
(the seam SIM-030/032 replace with per-character properties). Per-agent
`lastUpdateAt` accounting means a character only pays for time since its
own last update — a zero-delta run (a system step without a clock
advance) is a no-op: no movement, no events.

Each agent then runs a **pre-check** once: its current position must
still be strictly inside the plan's current leg's room. If the agent was
moved elsewhere (relocation, a future teleport), the plan is re-evaluated
(R3 below) — a re-plan commits and the agent walks with the new plan in
the same step; arriving at the destination room ends the movement as
completed.

After the pre-check, the budget is consumed through a loop that
alternates phases:

1. **Leg** — write `pointAtDistance(waypoints, walked)` through
   `setLocation`; `CharacterMoved` publishes per write. Finishing a leg
   advances to its crossing.
2. **Crossing** — the doorway is resolved **live** (see below): a closed
   door is opened, the crossing is paid, the position flips atomically to
   the entry waypoint with the room change (`CharacterEnteredRoom`), and
   a door the movement opened is restored to the state it was found in.

Finishing the last crossing **arrives**: status `kIdle`, plan cleared,
`MovementCompleted` publishes. The character stays exactly where the
arrival point put it.

## Footsteps: the acoustic consequence (SIM-048)

Movement is the simulation's largest noise producer, and SIM-048 hangs an
emission off the step's finalisation: each agent whose position changed
during the step emits **one `kFootstep`** through the sound module's
single write site (`emitSound`), at its **post-consumption position**,
with range `kFootstepSoundRange` × the stealth term (`footstepSoundRange`
— the centred multiplier: neutral ×1.0 at stealth 50, ×0.7 at 100, ×1.3
at 0; [sound.md](sound.md)). One emission per agent per step even across
multiple legs or a doorway crossing — the emission hangs off the step's
finalisation, not the per-leg `CharacterMoved`. A zero-distance step emits
nothing: **still = silent** (D9's recorded sub-ruling). Emission order
follows the movement walk's ascending token order.

The movement-forced door opening at a crossing emits **no** `kDoor` — the
door creak belongs to the action-driven transition (the executor's
completion block, [doors.md](doors.md)); a movement crossing that forces
a door open is routine and silent (v1 — recorded in SIM-048 §1.3).

## Door policy (R2)

Crossings resolve the door **at the resolution instant**, never from a
cached decision — a door closed mid-route is seen as closed when the
crossing is paid:

| Door status at the crossing | Behaviour |
|---|---|
| `kClosed` | opened, passed, **restored to closed** |
| `kOpen` | passed untouched — an open door is never closed |
| `kBroken` / `kDestroyed` | passed untouched — the opening no longer seals |
| `kLocked` / missing | impassable: the movement interrupts (R3) |

Movement fires **no door events** — doors remain the Environment's
silent layer (the doors.md boundary stands). Restoration is the movement's
own bookkeeping: it remembers only whether it opened the door.

**Crossings blow cover (SIM-045).** Each crossing flip that changes rooms
clears the mover's `ConcealmentState.hidden` (movement.cpp:551-562 — the
write precedes the `CharacterMoved`/`CharacterEnteredRoom` publications,
the house order): a room change reveals a hidden agent — concealment is
**same-room concealment**. Same-room motion never touches it (the
leg-phase position write stays inside the current leg's room, which is
the agent's room by construction), and the reveal is silent — a state
write publishes nothing of its own (the `ConcealmentState` family's
precedent). A missing component skips the write fail-safe (entt-seam
injection only — both spawn paths attach it).

## Interruption and re-planning (R3)

A blocked agent re-plans **to the same destination** or gives up in
place — movement never changes a goal:

- **Blocked crossing** (locked door, or a door that vanished from under
  the plan): re-plan via `findPath` from the character's current room to
  the same destination. A new route commits and
  `MovementReplanned` publishes; no route exists ⇒ give up:
  `MovementInterrupted{kNoRoute}`, status `kIdle`, position unchanged.
- **Invalidated geometry** — a leg write that `setLocation` rejects
  (only possible when authored geometry changes mid-move, e.g. a
  concave-clip case): `MovementInterrupted{kPathInvalid}`. Terminal: no
  re-plan follows, because unchanged geometry would reproduce the
  identical rejected leg.
- **Cancellation** — `kCancelled`, as above.
- **Supersession** — a newer `startMovement` for the same character ends
  the old movement with `kSuperseded` before the new plan commits.

The pre-check (relocation trigger) and blocked crossings drive the
identical re-plan/give-up code path; the tests pin both.

## Events

Movement publishes three new catalogue types — and finally gives the
SIM-005 `CharacterMoved` / `CharacterEnteredRoom` entries their long-
awaited consumer:

| Event | When |
|---|---|
| `CharacterMoved{character, from, to}` | every position write (leg step or crossing flip) |
| `CharacterEnteredRoom{character, room}` | every crossing flip |
| `MovementCompleted{character, destination}` | the last crossing resolves |
| `MovementInterrupted{character, reason}` | give-up / invalid geometry / cancel / supersede |
| `MovementReplanned{character, destination}` | a re-plan commits a new route |

All publish through the event bus (queued, resolved at the phase-5
boundary like every other event). Within one step, agents are processed
in **token order** (D8) — the lower token's events precede the higher
token's, so two characters crossing one door serialise deterministically
(open → pass → close, then open → pass → close).

## Determinism

Ordered stores everywhere (rooms, doors, edges follow definition order);
agents processed in explicit token order, not entt iteration order; float
arithmetic in a fixed operation order; no randomness anywhere in the
system. Identical operation sequences on identically seeded worlds produce
bit-identical position histories and event logs — pinned by
`tests/test_movement.cpp`.

## Speed: the agility-scaled budget (SIM-036)

The budget is `movementSpeed(agilityFraction) × elapsed`, where
`movementSpeed` is `kDefaultMovementSpeed × (1 + (f − 0.5) × 2 ×
kAgilitySpeedWeight)` — 0.5–1.5 m/s over the authored range, neutral
(agility 50) exactly `1.0` m/s. The agent's own definition resolves
through `attributeFractionsOf` (fail-closed to the neutral set — exactly
the pre-SIM-036 baseline); the multiply happens per agent inside the
existing token-ordered loop, so movement reads no cross-agent state and
determinism holds by construction. `kDefaultMovementSpeed` survives as the
neutral anchor, not as the read. The doorway clearance `kDoorwayClearance`
is geometry, not speed, and stays a constant. See
[attribute-modifiers.md](attribute-modifiers.md) (D9).

## Boundaries

- **No goal selection**: routes arrive chosen; initial route selection is
  SIM-015/SIM-024's job. Re-plans preserve the destination.
- **No steering or avoidance**: legs are straight segments validated
  against room interiors; door-aware routing is navigation's, not
  movement's.
- **No evasion mechanic — but evasion-shaped behaviour now exists**
  (SIM-045 spent SIM-036's recorded hook): concealment is real state
  (`ConcealmentState`), and **moving blows cover** — a room-changing
  crossing clears the mover's hidden flag (movement.cpp:551-562, the
  crossing-flip reveal; same-room movement does not). Agility's second
  ticket domain landed as the search contest's defender term (centred
  multiplier, neutral at 50, SIM-063 tunes —
  [attribute-modifiers.md](attribute-modifiers.md),
  [action-execution.md](action-execution.md)); there is still no dodge
  roll (Q4-A ruled it out). The "no evasion mechanic exists" claim this
  boundary once carried is obsolete.
- **No door events**: the doors.md boundary stands; restoration is
  silent bookkeeping — and a movement-forced crossing emits no `kDoor`
  sound either (SIM-048's recorded v1 quirk, above). Movement's acoustic
  output is the footstep only (SIM-048).
- **No multi-floor or elevation**: one shared coordinate plane
  (characters.md).
- **Extension points**: the per-agent time anchor (a future stamina system
  could gate `budget` without touching the loop); the speed read is now
  attribute-driven (SIM-036), so further speed shaping lands in
  `movementSpeed`, not at the budget site.

## References

- Ticket: [#12 — SIM-012](https://github.com/ajare/barricade/issues/12)
- Proposal: `docs/proposals/sim-012-movement-system.md`,
  `docs/proposals/sim-036-attribute-modifiers.md` (the agility-scaled
  budget, D9), `docs/proposals/sim-043-threat-planning-and-movement.md`
  (the agent-scope generalisation),
  `docs/proposals/sim-045-hiding-and-detection.md` (the crossing-flip
  reveal, D2), `docs/proposals/sim-048-sound-propagation.md` (the
  footstep emission site, D6.1)
- Tests: `tests/test_movement.cpp` (tag `[movement]`),
  `tests/test_attribute_modifiers.cpp` (the speed arithmetic and arrival
  timing),
  `tests/test_navigation.cpp` (tag `[navigation]` — the edge-overload and
  door-index amendments)
- Related: [turn-resolution.md](turn-resolution.md) (the canonical turn
  order this system runs first in — SIM-016),
  [navigation.md](navigation.md) (the routes movement consumes),
  [doors.md](doors.md) (the door layer crossings resolve against),
  [sound.md](sound.md) (the footstep emission and the acoustic model),
  [characters.md](characters.md) (the position invariant movement writes
  through), [rooms.md](rooms.md) (the interiors legs are validated
  against), [world-state.md](world-state.md) (SIM-003 ownership),
  `CONTEXT.md` (Movement glossary)