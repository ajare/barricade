# Scheduler

SIM-004 (M0 — Architecture and foundations) establishes the `Scheduler`:
predictable time advancement and a defined system update lifecycle. It is
the first piece of the simulation *loop* — everything before it (SIM-001 to
SIM-003) defined state; from here on, something has to run.

## The idea

The scheduler is a **driver, not a state holder**. It owns behaviour — the
ordered list of systems and the queue of one-shot scheduled tasks — and
never owns simulation state. Every entry point takes `WorldState&` as a
parameter, exactly like a system does: the SIM-003 access contract applies
to the scheduler itself.

Time moves only when someone explicitly calls `step()`. There is no run
loop, no thread, no wall-clock coupling anywhere. Each *successful* call
advances the world by exactly one fixed step size (default: one second,
matching the SIM-001 seconds-resolution decision), so simulation time
advances predictably by construction.

## The step lifecycle

One `step()` call runs five phases, in this order:

| Phase | What happens |
|---|---|
| 1. Snapshot preparation | Empty in SIM-004. Defined so SIM-065 (replay) has a documented place to capture pre-step state. |
| 2. Time advancement | `WorldState::advance(stepSize())`. Failure propagates; no later phase runs. |
| 3. Scheduled work | Tasks whose due time has been reached, in (due time, insertion order). One-shot: each runs once, then is discarded. |
| 4. System update | Every registered system, in registration order. |
| 5. Event resolution | Empty in SIM-004. SIM-005 (event system) fills this with queued typed-event resolution. |

Phases 1 and 5 are deliberately empty: the ticket required the phases to be
*defined*, and defining them as ordered, documented slots is the deliverable.
Snapshot and event machinery would be speculative until their tickets land.

## Ordering rules

All of these are explicit and pinned by tests:

- **Systems run in registration order**, every step. No priorities, no
  dependency resolution — the order is whatever the caller registered.
- **Scheduled work runs before systems** in the same step, so a task's
  effect is visible to that step's systems. A system that wants to defer
  work schedules it for a future time.
- **Same-instant tasks run in insertion order** — ties are never left to
  container iteration order.
- **Work scheduled during a step runs on the next step**, even if its due
  time has already been reached. This applies to tasks and systems alike,
  and rules out unbounded dispatch cascades inside one step.

## Scheduled work vs SIM-005 events

"Scheduled events" in SIM-004 means **time-based one-shot work**: a callback
with a due time (`schedule(when, task)`). It is not the typed pub/sub event
system — `EntityCreated`, `ThreatDetected` and friends are SIM-005, which
owns publication, subscription and queue resolution. SIM-004 only provides
the timer mechanism and reserves the lifecycle phase where queued events
will be resolved. The two must not be conflated.

Deliberate limits: no cancellation (a scheduled task always runs), no
recurring tasks (per-step work belongs to `addSystem`), and the queue
belongs to one scheduler and dies with it.

## Boundaries

- **Layering:** `world` depends only on `core`; the scheduler depends on
  `WorldState` within the same layer, and nothing depends on the scheduler —
  the graph stays acyclic.
- **No state ownership:** the ownership table from SIM-003 is untouched.
  Behaviour is not state, so no new owner appears.
- **No UI:** nothing in the scheduler relates to rendering, input or assets.

## References

- Ticket: [#4 — SIM-004](https://github.com/ajare/barricade/issues/4)
- Proposal: `docs/proposals/sim-004-clock-scheduler.md`
- Tests: `tests/test_scheduler.cpp`
- Related: [world-state.md](world-state.md) (SIM-003),
  [entity-system.md](entity-system.md) (SIM-002),
  [core-types.md](../types/core-types.md) (SIM-001)