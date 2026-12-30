# Event system

SIM-005 (M0 — Architecture and foundations) establishes the `EventBus`:
typed event publication and subscription, so systems can communicate
important state changes **without direct dependencies on one another**. It
fills the event-resolution phase (phase 5) that SIM-004 reserved in the
step lifecycle.

## The idea

A system that wants to tell the rest of the simulation "something
important happened" publishes a typed event into the world's bus:

```cpp
world.events().publish(ThreatDetected{threatId, characterId});
```

Every system that subscribed to that event type is notified when the bus
resolves — and neither side references the other. The publisher doesn't
know (and doesn't care) who is listening; a subscriber doesn't know who
published. They only both know `WorldState`, which owns the bus.

Resolution is **queued only** (the ticket's decision point, resolved in
favour of queued delivery): `publish()` never runs a handler, it enqueues.
The ordinary resolution point is **phase 5 of a simulation step** — the
whole queue drains at the phase boundary, after every system of the step
has run, so a handler there never observes a half-finished phase.
(Handlers *may* observe each other's changes within one drain, in delivery
order — the guarantee is consistency at the boundary, not a frozen
snapshot.) This is the property gameplay interactions require.

A second, narrower seam is `resolveType<T>()`: it drains **only** the
queued events of one type (in publication order) and leaves the rest
queued, so a phase-4 system can resolve that type mid-phase. The canonical
user is `resolveObservations` (system 4, right after `updatePerception`),
which resolves this turn's `ObservationMade` into belief before generation
and the decision loop read them — the one-turn belief lag is gone. A type
resolved this way runs its handlers mid-phase, so its subscribers must be
payload-only — read the event and their own component, never half-finished
world state; `installKnowledge` is exactly that.

## Events vs scheduled tasks (the conceptual difference)

The simulation has two deferred-work mechanisms, and they answer different
questions. Mixing them up is the most common design mistake here, so the
distinction is stated explicitly:

- A **scheduled task** (SIM-004, `scheduler.schedule(when, task)`) answers
  ***"when"***: something must happen at a known simulation time. It is a
  payload-less callback owned by the code that scheduled it; the scheduler
  runs it whether or not anyone else is interested, because the scheduler
  *is* the interested party. It always runs — there is no cancellation.
- An **event** (SIM-005, `world.events().publish(...)`) answers
  ***"what happened"***: a notification carrying data. It is delivered
  **by type** to any number of subscribers the publisher does not know
  about. If nobody subscribes, the event evaporates after resolution.

| | Scheduled task | Event |
|---|---|---|
| Question | "at time T, do this" | "X happened — who cares?" |
| Payload | none (a bare callback) | typed data struct |
| Timing | runs when the clock reaches its due time (phase 3) | resolved at the bus's resolution point — the step's phase-5 boundary, or mid-phase via `resolveType<T>`; carries no time of its own |
| Who invokes it | the scheduler, directly | the bus, dispatched by type to subscribers |
| Audience | exactly one: the scheduler | any number of subscribers, unknown to the publisher |
| Ownership | the scheduler's due queue | the world's bus |
| If nobody wants it | it still runs | it evaporates |

**The decision rule in practice:** if you can phrase the work as *"at time
T, do this"* → scheduled task. If you can phrase it as *"X happened, and
several systems might care"* → event.

### In the game

*Scheduled tasks* — delayed, time-owned consequences:

- "The improvised explosive device fires at t=45s" — the placement system
  schedules it; nothing else needs to know.
- "The horde wave arrives at dawn (day 3)" — scenario code schedules the
  spawn.
- "The barricade gives way 5 seconds after the threat starts gnawing" —
  a fuse. Anything with a *countdown* or an *appointment* is naturally a
  task, because its defining property is its due time.

*Events* — cross-cutting reactions, where one change should inform many
independent systems:

- `ThreatDetected` — the threat's perception system publishes "threat X
  spotted character Y". The character AI (flee/fight), the base alarm, the
  mission log and maybe a sanity system all subscribe. Add a fifth reactor
  later without touching the publisher.
- `CharacterEnteredRoom` — the movement system publishes it; AI
  room-awareness, scenario objectives ("reach the safehouse") and a
  location HUD all react independently.
- `EntityDestroyed` — when a character dies, squad morale, the objective
  tracker ("survivor lost") and the audio/log systems all hear it.
- `ActionStarted` / `ActionCompleted` — the action executor (SIM-027)
  publishes these (declared-but-unpublished until then); animation,
  progress UI and stamina systems all track the same action without
  knowing each other.
- `EntityCreated` / `EntityDestroyed` — published automatically by the
  entity registry's lifecycle seam, so every entity creation/destruction
  is observable without any system polling.

### They compose

The mechanisms are orthogonal, not rivals. A task may publish events; a
system may schedule tasks and subscribe to events:

| Trigger (phase) | Can schedule tasks? | Can publish events? |
|---|---|---|
| Scheduled task (3) | yes → next step | yes → same step's phase 5 |
| System (4) | yes → next step | yes → same step's phase 5 |
| Event handler (5) | yes → next step | yes → **next step's** phase 5 |

Example: the gnawing system **publishes** `ThreatDetected` *and*
**schedules** the barricade-collapse task — same step, two mechanisms,
different jobs.

## The event catalog

A closed `std::variant` (`AnyEvent`) of payload structs, so the whole set
of things that can "happen" is one auditable declaration. Adding an event
type is a deliberate three-place change (struct + variant arm + trait
specialisation; forgetting the trait fails to compile):

`EntityCreated`, `EntityDestroyed`, `CharacterMoved` (from/to positions),
`CharacterEnteredRoom`, `ActionStarted`, `ActionCompleted` (M2 payloads,
declared from now on), `ThreatDetected`. The plan lifecycle payloads
(SIM-026) join the catalog: `PlanEngaged`, `PlanInterrupted` (with its
`PlanInterruptReason`), `PlanResumed`, `PlanCompleted`, `PlanFailed`
(with its `PlanFailureReason` and the planner's structured sub-reasons)
and `PlanReplanned` — each carrying `{objective, agent}`, the record
channel for plan management ([planning.md](planning.md)). The action
lifecycle payloads (SIM-027) complete the record channel: `ActionStarted`
and `ActionCompleted` (declared here from SIM-005) are **published by the
executor**, and `ActionInterrupted` (with its `ActionInterruptReason`)
and `ActionFailed` (with its `ActionFailureReason`) join the catalog —
the reason rides the event and is stored nowhere else
([action-execution.md](action-execution.md)). The physical-condition
payload (SIM-032) extends the catalog: `PhysicalConditionChanged` carries
`{agent, dimension, before, after}` — published by the condition module's
mutation path on each delta that actually moved a value (a boundary-clamped
no-op publishes nothing), cause-agnostic: an action's exertion, an attack's
damage (SIM-044) and a scenario author's adjustment are indistinguishable
here ([physical-condition.md](physical-condition.md)). The psychology
payload (SIM-033) extends it further: `PsychologyChanged` carries the same
shape — published by the psychology module's mutation path on each delta
that actually moved a value, cause-agnostic: a danger signal's accumulation,
the recovery rule's decay and a scenario author's adjustment are
indistinguishable here
([psychology.md](psychology.md)). The relationship payload (SIM-035)
extends it again: `RelationshipChanged` carries `{holder, target,
dimension, before, after}` — published by the relationship module's single
write path on each delta that actually moved a value (a clamped no-op
publishes nothing), cause-agnostic: a scenario author's adjustment,
attack-driven hostility (SIM-044 — wired at the attack resolution and
firing since SIM-103 widened the write path's target guard; see
[relationships.md](relationships.md)) and cooperation-driven trust (SIM-049)
are indistinguishable here
([relationships.md](relationships.md)). The attack payload (SIM-044)
extends it once more — the **thirtieth** event, the variant grown 29 → 30
through the same three-place change: `AttackResolved` carries
`{attacker, target, hit, damage}` — the attack's **own** record beside the
generic channels (`Action*` carries the actor, not the target;
`PhysicalConditionChanged` carries the target, not the cause — its
cause-agnosticism is doctrine; the SIM-040 `ThreatDetected` precedent: a
domain occurrence gets its own record). Published by the executor's
resolution block at a `kAttack` completion, after the resolution's writes
(damage, the producers, the retreat record) and before `ActionCompleted`
(the door precedent: the world change precedes the lifecycle event).
**Misses publish too** (`hit` = false, damage 0 — the attack resolved);
failures ride `ActionFailed`'s closed key and never reach this event. The
payload is `AgentId`-domain (the executor's domain — a threat attacks and
a character is attacked by generation; the concrete kinds are recoverable
through `findThreat`/`findCharacter`, the upcast doctrine)
([action-execution.md](action-execution.md)).

Payload ids are **data, not live tokens**: an `EntityDestroyed` payload's
id no longer resolves in the registry. Handlers treat every field as a
snapshot of the moment of publication.

## Ordering, lifetime, recursion

- **Ordering:** events are delivered in global **publication order** (the
  queue's append order; ties impossible by construction); for each event,
  handlers run in **subscription-registration order**. No priorities, no
  per-type queues. Two deterministic scripts produce one deterministic
  handler trace.
- **Lifetime:** publish → queue → delivered once at resolution →
  destroyed. No history, no replay (SIM-065 owns replay, via state
  snapshots).
- **Recursion guard (structural):** `publish()` never dispatches, and
  each resolution point drains once — phase 5's full resolve or a
  mid-phase `resolveType<T>` — so a handler that republishes produces
  exactly one delivery per resolution point: a steady drip, never a
  cascade. This is
  SIM-004's anti-cascade rule extended to events; no iteration caps are
  needed because there is no recursion to bound.
- **Drain-time mutation:** the queue and the subscriber list are
  snapshotted at drain start; publishing or subscribing from inside a
  handler affects the *next* resolution only.

## Boundaries

- **Layering:** `event_bus.hpp` forward-declares `WorldState` and includes
  only `events.hpp` (core-only data) and standard headers;
  `world_state.hpp` includes the bus. The graph stays acyclic
  (`world → core`), and nothing in `core` knows events exist.
- **Ownership:** the bus is a `WorldState` state category (it owns the
  queued events and subscription table) — one bus per world, reached via
  `world.events()`. The scheduler holds no bus reference; its only
  interaction is the phase-5 `resolve()` call.
- **The why-log beside the stream (SIM-029):** the stream stays the
  decision log — the events are what happened, now and gone after
  delivery. Decision diagnostics
  ([decision-diagnostics.md](decision-diagnostics.md)) sit beside it: a
  `WorldState`-owned, bounded per-agent record timeline that is
  write-only with respect to the simulation. The store's outcome records
  are event-derived (thin subscriptions on `PlanFailed`,
  `ActionInterrupted` and `ActionFailed` inside `installDecisionLoop`),
  so recording them adds no new event types to the catalog.
- **No unsubscribe yet:** deliberate — no ticket needs it. Add it when a
  subscriber's lifetime demands it.
- **Single-threaded:** like everything else; no synchronisation anywhere.

## References

- Ticket: [#5 — SIM-005](https://github.com/ajare/barricade/issues/5)
- Proposal: `docs/proposals/sim-005-event-system.md`
- API: `include/barricade/world/event_bus.hpp`,
  `include/barricade/world/events.hpp`
- Tests: `tests/test_event_bus.cpp`
- Related: [scheduler.md](scheduler.md) (SIM-004 — tasks and the step
  lifecycle), [world-state.md](world-state.md) (SIM-003),
  [entity-system.md](entity-system.md) (SIM-002 — the lifecycle seam)