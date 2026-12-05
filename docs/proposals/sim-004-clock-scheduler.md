# Implementation Proposal — SIM-004: Simulation clock and scheduler

**Ticket:** [#4 — SIM-004](https://github.com/ajare/barricade/issues/4) · **Milestone:** M0 — Architecture and foundations
**Status:** Implemented. The open questions in §10 were resolved with the
proposed defaults (sign-off by approval to implement).
**Depends on:** SIM-001 (done), SIM-003 (done) · **Blocks:** SIM-005 (#5), SIM-007 (#7)

---

## 1. Scope

From the ticket:

> Provide predictable time advancement and a defined system update lifecycle.

**Acceptance criteria (verbatim):**

1. Simulation time advances predictably.
2. System update ordering is explicit and testable.
3. Scheduled events execute at the intended simulation time.
4. Tests demonstrate repeatable update sequences.

Ticket requirements mapped: simulation time/duration types → §2 (already
delivered by SIM-001, reused as-is); scheduler invoking registered systems in
explicit order → §4.2/§4.3; scheduled events at future simulation times →
§4.4; update phases (snapshot preparation, system updates, event resolution)
→ §4.1; fixed-step / explicitly advanced clock → §4.5.

**Out of scope (deliberately):** typed event publication/subscription and the
event queue itself (SIM-005 — this ticket only defines the *phase* it will
resolve in); RNG (SIM-006); harness fixtures (SIM-007 — builds on the
scheduler, does not define it); snapshots/replay (SIM-065 — this ticket only
defines the *phase* a snapshot would be prepared in); real-time pacing (the
ticket explicitly defers it).

## 2. Ground rules inherited

- **Time types (SIM-001):** `SimDuration` (whole seconds), `SimClock`,
  `SimTimePoint` already exist and are used unchanged. The ticket's "implement
  simulation time and duration types" is satisfied by SIM-001; SIM-004 adds
  the *clock behaviour* (fixed step, advancement) on top, not new types.
- **Ownership (SIM-003):** `WorldState` owns simulation time and advances it
  only via `advance()` (positive delta, overflow-guarded). SIM-003 §5.2
  records that "in production the sole advancer will be SIM-004's
  scheduler" — this ticket fulfils that, by convention (as SIM-003 already
  documents), not by new enforcement machinery.
- **Access contract (SIM-003 §5.1):** state is passed as a parameter; no
  globals, no singletons, no state-owning handles. The scheduler follows the
  same contract: it owns *behaviour* (systems, scheduled tasks), never state.
- **Status:** `kOk`/`kFailure` only.

## 3. What "scheduled events" means here (vs SIM-005)

The ticket's "scheduled events for work that should occur at a future
simulation time" is **time-based one-shot work** (a task with a due time),
not typed pub/sub events. SIM-005 owns typed events, subscription, and the
decision on queued resolution; SIM-004 only defines the lifecycle phase
where event resolution will happen, and provides the timer mechanism. The two
must not be conflated: no event types, no subscription API in this ticket.

## 4. Architecture

### 4.1 The step lifecycle (criterion: defined update phases)

One `Scheduler::step(WorldState&)` call is one fixed simulation step, running
these phases in this order:

| # | Phase | SIM-004 behaviour |
|---|---|---|
| 1 | **Snapshot preparation** | No-op extension point. The phase exists so SIM-065 (replay) has a defined place to capture pre-step state; systems always see a consistent state at the step boundary. |
| 2 | **Time advancement** | `world.advance(stepSize())`. Failure propagates: `kFailure`, nothing after this point runs. |
| 3 | **Scheduled work** | Run every task whose due time is `<= now()`, in `(dueTime, insertionOrder)` order. |
| 4 | **System update** | Run every registered system, in registration order, each with `WorldState&`. |
| 5 | **Event resolution** | No-op extension point. SIM-005 fills this with queued typed-event resolution. |

Rationale for task-before-systems (phase 3 before 4): a scheduled task
represents state change that due systems should observe *in the same step*;
systems that want to defer work to a later step schedule it for a future
time. See §10 Q2 for the alternative.

Phases 1 and 5 are deliberately empty in SIM-004: the ticket says "define the
update phases", and defining them as ordered, documented slots — with tests
that pin the observable order of what *does* run — is the deliverable. Adding
snapshot or event machinery now would be speculative (SIM-065/SIM-005 own
it).

### 4.2 System registration (criterion: explicit, testable ordering)

- `addSystem(SimTask)` appends to an ordered list; execution order is
  registration order, per step, every step. "Explicit" means: no
  priorities, no dependency resolution, no magic — the order is whatever the
  caller registered, and tests record and assert it.
- A system is `std::function<void(WorldState&)>`: free functions or lambdas
  per the SIM-003 access contract. No `System` base class, no lifecycle
  methods, no per-system identity — the scheduler does not need to know
  *what* a system is, only the order to call it.
- Re-registering the same function runs it twice (list, not set). Documented,
  not policed.

### 4.3 The scheduler owns no state

`Scheduler` is a **driver**, not a state holder: it stores systems and
scheduled tasks, and every entry point takes `WorldState&` as a parameter.
It never stores a `WorldState`, never spawns entities, never touches the
registry. Two schedulers can drive the same world (unusual, legal); one
scheduler can be reused across worlds (legal). This keeps the SIM-003
ownership table untouched — no new owner appears, because behaviour is not
state. See §10 Q1 for the ownership alternative considered.

### 4.4 Scheduled tasks (criterion: events at intended times)

```cpp
void schedule(SimTimePoint when, SimTask task);
```

- **Due semantics:** a task runs on the *first step whose advancement brings
  `now()` to `>= when`*, then is discarded (one-shot). With 1-second steps
  from epoch, a task due at `epoch + 2s` runs in step 2 and only step 2.
- **Determinism:** tasks due at the same time run in insertion order
  (`(dueTime, seq)` ordering). No ties are left to container iteration order.
- **Past/at-now times:** scheduling with `when <= now()` is legal; the task
  runs on the *next* step (tasks never run retroactively inside the step that
  scheduled them — the scheduling system would otherwise observe effects
  before its own phase finished).
- No cancellation, no handles, no ids in SIM-004 (§10 Q3).

### 4.5 The clock: fixed step (criterion: predictable advancement)

- The scheduler carries one fixed `SimDuration stepSize()`, defaulting to
  **1 second** (matches the SIM-001 seconds-resolution decision), settable at
  construction. "Explicitly advanced": nothing ever moves time except an
  explicit `step()` call — there is no `run()`, no thread, no wall-clock
  coupling anywhere.
- Predictability is structural: every successful `step()` advances
  `world.now()` by exactly `stepSize()`, and `WorldState::advance()`'s
  overflow guard already makes pathological steps fail safely (`kFailure`,
  time unchanged) — `step()` propagates that status and skips phases 3–5.
- No `runFor(total)` / `advanceTo(t)` convenience: callers loop `step()`.
  Keeping one verb keeps the phase contract unambiguous (§10 Q4).

### 4.6 API sketch

```cpp
namespace barricade {

/// Work the scheduler performs: a function of the world, per the SIM-003
/// access contract (state passed in, never owned).
using SimTask = std::function<void(WorldState&)>;

/// Fixed-step simulation clock and system scheduler (SIM-004). Owns
/// behaviour (ordered systems, one-shot scheduled tasks), never state.
class Scheduler {
public:
  explicit Scheduler(SimDuration step = SimDuration{1});

  void addSystem(SimTask system);          ///< runs every step, in this order
  void schedule(SimTimePoint when, SimTask task); ///< one-shot at due time

  /// Run one fixed step. Phases: snapshot preparation (no-op), time
  /// advancement, due scheduled tasks, system updates, event resolution
  /// (no-op). Returns kFailure — with no phase side effects — when the
  /// step size is non-positive or world time advancement fails.
  Status step(WorldState& world);

  SimDuration stepSize() const noexcept;

private:
  SimDuration step_;
  std::vector<SimTask> systems_;           ///< registration order
  // due tasks: sorted by (when, seq); impl detail, not API
};

} // namespace barricade
```

Layering: `scheduler.hpp` includes `world_state.hpp` (same `world` layer,
dependency still strictly downward: `world → core`). No include cycle: the
world does not know the scheduler exists.

## 5. Access-pattern compliance

- Systems and tasks receive `WorldState&` as a parameter — identical to the
  SIM-003 contract; the scheduler adds no new access path to state.
- No globals, singletons, or stored world references anywhere in the
  scheduler (§4.3).
- Read-only phases: a system that only reads takes `const WorldState&` in
  its own signature and wraps it in the `SimTask` lambda — the scheduler
  stays agnostic. (A dedicated const-phase API is speculative until SIM-005
  defines real phases; noted, not built.)

## 6. Module layout

```
include/barricade/world/scheduler.hpp    # API + Doxygen (lifecycle, ordering, due semantics)
src/world/scheduler.cpp                  # implementation
tests/test_scheduler.cpp                 # unit tests (§9)
```

- Stays in the `barricade_core` static library (same rationale as SIM-003
  §8: one more `.cpp`, no new target). `CMakeLists.txt` gains
  `src/world/scheduler.cpp`; `tests/CMakeLists.txt` gains the test file.
- Acyclicity stays mechanically checkable: nothing in `core` or in
  `world_state`/`entity_registry` references the scheduler.

## 7. Deliverables

```
include/barricade/world/scheduler.hpp    # API + Doxygen docs
src/world/scheduler.cpp                  # implementation
tests/test_scheduler.cpp                 # unit tests (§9 test plan)
CMakeLists.txt                           # add source to barricade_core
tests/CMakeLists.txt                     # add test file
docs/systems/scheduler.md                # brief high-level doc: lifecycle, ordering, timers
docs/proposals/sim-004-clock-scheduler.md # this document
```

No changes to `WorldState`, the registry, or any existing header: SIM-004 is
purely additive. (If §10 Q1 is answered "WorldState owns the scheduler",
that changes — see the question.)

## 8. Acceptance-criteria mapping

| Criterion | How met |
|---|---|
| 1. Time advances predictably | §4.5: fixed step, exactly `stepSize()` per successful `step()`, overflow-safe via `WorldState::advance()` |
| 2. Explicit, testable system ordering | §4.2: registration-order list, no priorities; §9 traces and asserts order |
| 3. Scheduled events at intended times | §4.4: `(dueTime, seq)` ordering, first-step-reaching-due-time semantics; §9 pins exact-step execution |
| 4. Repeatable update sequences | §9: same script on two fresh worlds produces byte-identical recorded traces |

## 9. Test plan (`tests/test_scheduler.cpp`, tag `[scheduler]`)

| Area | Cases |
|---|---|
| Predictable time | `step()` moves `world.now()` by exactly `stepSize()`; N steps accumulate; custom step size honoured; non-positive step size → `kFailure`, time and phases untouched |
| Overflow safety | scheduler with a huge step on a world near the duration limit → `kFailure` propagated from `advance()`, no systems/tasks ran |
| Explicit ordering | register A, B, C recording into a vector; assert exact sequence each step; re-registration runs twice; two schedulers on one world interleave only as driven |
| Scheduled tasks | task due at `epoch + 2s` does not run in step 1, runs exactly once in step 2; same-time tasks run in insertion order; past-time task runs on next step; task effect visible to systems in the same step (phase 3 before 4) |
| Repeatable sequences (criterion 4) | identical registration + schedule script run on two fresh `(WorldState, Scheduler)` pairs; recorded traces (time + task/system call log) compared for equality |
| Phase lifecycle | observable order within a step: scheduled task runs before systems; systems run after time advancement (assert `world.now()` seen by first system is post-advance) |

## 10. Open questions for sign-off

1. **Scheduler ownership** — proposal: standalone driver object constructed
   alongside the world (`WorldState w; Scheduler s; s.step(w);`), leaving the
   committed `WorldState` API untouched and layering trivially acyclic.
   Alternative: `WorldState` owns a `Scheduler` member (SIM-003 §4.3
   anticipated attachment) — structurally one-scheduler-per-world, but
   requires changing the committed world API and a forward-declaration dance
   to avoid an include cycle.
2. **Task-vs-system order within a step** — proposal: scheduled tasks before
   systems (§4.1 phase 3 before 4). Alternative: systems first, tasks after
   (systems would then always see pre-task state within their own step).
3. **Task cancellation / ids** — proposal: none; `schedule()` returns void.
   No current ticket needs to cancel a scheduled task; add ids/cancel when
   one does. Alternative: return a typed `Id<ScheduledTag>` now for symmetry
   with the core id types.
4. **Convenience runners** — proposal: no `runFor`/`advanceTo` (§4.5);
   callers loop `step()`. Alternative: add `runFor(WorldState&, SimDuration)`
   as a thin loop.
5. **Step-size validation** — proposal: non-positive step size rejected with
   `kFailure` from `step()` (defensive, consistent with `advance()`);
   alternative: reject at construction via a status-returning setter.

## 11. Verification

Same bar as SIM-001–SIM-003: GCC Debug `-Wall -Wextra` zero warnings; ctest
green; ASan+UBSan clean; clang++ clean; independent read-only review
sub-agent(s).