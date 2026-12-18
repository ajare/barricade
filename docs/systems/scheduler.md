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
| 5. Event resolution | Deliver every queued typed event to its subscribers via `EventBus::resolve()` (SIM-005) — including anything a previously failed step left queued. Events published during phases 1–4 resolve here; events published during this phase resolve next step (the recursion guard). |

Phase 1 is deliberately empty: the ticket required the phases to be
*defined*, and defining them as ordered, documented slots is the
deliverable. Snapshot machinery would be speculative until SIM-065 lands.
Phase 5 was filled by SIM-005 (event system). Phase 4's simulation
content — the canonical system order — was defined by SIM-016 and has
grown since: see [turn-resolution.md](turn-resolution.md).

## Stepping a turn phase by phase (`StepCursor`)

`step()` runs all five phases in one call. For a caller that needs to
*observe* — or *drive* — the lifecycle one phase at a time, the scheduler
also exposes `beginStep()`, which returns a `StepCursor`: a forward-only
handle on the same five phases. `step()` is itself `beginStep()` plus
`runNext` until the cursor is done, so the two can never drift.

- `StepPhase` names the phases (the five above, plus a `kCount` sentinel).
- `cursor.runNext(world)` advances exactly one **substep**: phases 1, 2 and
  3 are one substep each; phase 4 is one substep **per registered system**;
  phase 5 is one substep. A fully driven cursor is bit-identical to `step()`.
- `cursor.nextPhase()` and `cursor.nextSystemIndex()` report what the next
  substep will run; `cursor.systemCount()` is the phase-4 width, captured at
  `beginStep()` — a system added mid-step starts on the *next* step, the
  same anti-cascade rule `step()` follows. (`Scheduler::systemCount()`
  reports the current registration count.)
- The cursor **never rewinds**: a substep that has run cannot be re-run, and
  a spent cursor (every substep done, or a phase-2 failure) answers
  `kFailure` from `runNext`.
- A phase-2 failure (time advancement) spends the cursor — no later phase
  runs, mirroring `step()`'s abort rule.

The cursor borrows the scheduler it came from (draining phase 3 mutates the
due-task queue), so it must not outlive it. The blueprint editor's Turn
panel drives a turn through a cursor — see
[blueprint-editor.md](blueprint-editor.md).

## Inspecting the due batch (`dueTasks`)

`Scheduler::dueTasks(now)` is a read-only peek at what the next phase 3
would run: the scheduled tasks whose due time is `<= now`, in run order
(due time, then insertion order), as `ScheduledTaskInfo{when, index}`. It
mirrors `runScheduledWork`'s due condition and order exactly, but never
drains the queue — the tasks still run at the next phase 3. The scheduler
owns no clock, so the caller supplies `now` (typically the world's `now()`).
The shipped simulation never schedules tasks (the queue is an extension
point, like phase 1), so the batch is empty in practice; the blueprint
editor's Turn panel uses it to show phase 3's contents — see
[blueprint-editor.md](blueprint-editor.md).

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

## Scheduled work vs events

"Scheduled events" in SIM-004 means **time-based one-shot work**: a callback
with a due time (`schedule(when, task)`). It is not the typed pub/sub event
system — `EntityCreated`, `ThreatDetected` and friends are SIM-005's
`EventBus` (see [event-system.md](event-system.md)), which owns publication,
subscription and queue resolution. SIM-004 provides the timer mechanism and
hosts the lifecycle phase where queued events are resolved. The practical
test: *"at time T, do this"* → scheduled task; *"X happened and several
systems might care"* → event. The two must not be conflated.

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
- Related: [turn-resolution.md](turn-resolution.md) (SIM-016, the
  canonical phase-4 system order),
  [event-system.md](event-system.md) (SIM-005),
  [world-state.md](world-state.md) (SIM-003),
  [entity-system.md](entity-system.md) (SIM-002),
  [core-types.md](../types/core-types.md) (SIM-001)