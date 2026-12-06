# Test harness

SIM-007 (M0 — Architecture and foundations) establishes the simulation test
harness: fixtures that make every later system testable **without a renderer
or external I/O**, and the conventions the test tiers follow.

## The idea

The simulation primitives (seeded `WorldState`, fixed-step `Scheduler`,
`EventBus`, `RandomService`) are already deterministic and free of I/O —
what was missing was the reusable layer on top: one object that bundles a
seeded world with its driver, conveniences for the things every test does
(spawn, step, inspect), event capture, and a failure report that carries
everything needed to reproduce the run. That layer is `SimHarness`, and it
lives **test-side only** (`tests/support/`, library `barricade_test_support`)
— the production library gains no test surface and no Catch2 dependency.

The harness is a **lens, not a second world**: it owns containers (a world
and a scheduler), never state, and records events as an ordinary bus
subscriber. Inspection always goes through `world()`; there is no
harness-local state that could drift from the world.

## The fixture

```cpp
#include "support/harness_catch.hpp"
#include "support/sim_harness.hpp"

TEST_CASE("...", "[mydomain]") {
  SimHarness harness(kMySeed);          // seeded world + 1s-step scheduler
  SIM_HARNESS_CONTEXT(harness);         // repro context on any failure

  EntityId e = harness.spawn();         // registry convenience (journaled)
  harness.addSystem(mySystem);          // runs every step
  REQUIRE(harness.runSteps(10) == Status::kOk);

  REQUIRE(harness.world().now() == ...);           // inspect via the world
  REQUIRE(harness.recorder().ofType<MyEvent>()...); // inspect recorded events
}
```

| Piece | What it gives a test |
|---|---|
| `SimHarness(seed, step)` | a seeded `WorldState` + fixed-step `Scheduler`, one object |
| `spawn()` / `destroy(id)` | entity lifecycle through the world (lifecycle events queue automatically) |
| `addSystem` / `schedule` | pass-throughs to the scheduler, journaled |
| `step()` / `runSteps(n)` | full step lifecycle (advance → tasks → systems → event resolve); `runSteps` stops at the first failure |
| `advanceBy(delta)` | direct time movement for unit-level tests — no systems, no tasks, no event resolution |
| `recorder()` | the world's `EventRecorder`, subscribed at construction |
| `seed()` / `stepCount()` / `diagnostics()` | the reproduction surface |

`SimHarness` is non-copyable and non-movable, like the world inside it.

## Event capture

The bus keeps no history (SIM-005 — replay is SIM-065's), so capture is a
test-side subscriber: `EventRecorder` appends one `(sim time, payload
snapshot)` entry per **delivery**. It subscribes to every type in the event
catalog automatically (a fold over the `AnyEvent` variant's alternatives),
so a new event type is recorded the moment it joins the catalog — the
recorder cannot fall behind the union.

```cpp
harness.recorder().entries();          // all deliveries, in order
harness.recorder().ofType<EntityCreated>(); // typed view, in order
harness.recorder().clear();
```

Pending is not recorded: an event published but never resolved is visible
via `EventBus::pending()` only.

The recorder's storage is `AppendLog<T>` — the documented pattern for the
**decision and plan recorders** later tickets add (SIM-023+, SIM-026+,
SIM-027+):
a system's narrative is appended to a log; tests assert on the log. No
decision/plan classes exist yet, deliberately.

## Reproducing a failure

The run is deterministic by construction, so reproduction reduces to *the
seed plus the operation journal*. `SIM_HARNESS_CONTEXT(harness)` attaches
the harness diagnostics to the test case's failure context — the seed is
printed on **every** failure in the test. Because Catch2 v2 evaluates `INFO`
eagerly and shows only messages whose scope is alive at the failing
assertion (verified by spike; proposal §4.4), the context must be emitted
from the test-case scope — which is exactly where the macro goes. For a
mid-run dump at a risky assertion, issue a second
`INFO(harness.diagnostics())` immediately before it; that copy carries the
journal up to that point. Note the macro's copy is a snapshot **as of the
macro's placement** (Catch2 evaluates `INFO` eagerly): the seed is always
current, but the step count and journal reflect that point, not the failure
moment — a `steps=0` line after a test that ran several steps is not a bug,
it is the snapshot; use the mid-run `INFO` when you need state at failure
time.

Reproduction is then: **same test + printed seed = exact replay**. Nothing
needs to be serialized — the seed regenerates the RNG state (SIM-006).

## Test tiers and conventions

- **Unit** — one component, no simulation stepping: registry mechanics, bus
  mechanics, RNG streams, time arithmetic. The existing `[world]`,
  `[registry]`, `[rng]`-style tests are the pattern; they construct
  primitives directly, no harness needed.
- **System** — one system plus world+scheduler over a few steps. The
  existing `[scheduler]`/`[events]`-style tests are the pattern; new system
  tickets typically use the harness for the setup.
- **Integrated scenario** — multiple systems over a seeded run, asserting on
  world state **and** the recorded event log. `test_harness.cpp`'s lifecycle
  test is the worked example. SIM-058/064 add the scenario test binary when
  there are scenarios to integrate; it links the same support library.

House rules:

- Files: `tests/test_<domain>.cpp`, Catch2 tag `[<domain>]`; the harness's
  own tests use `[harness]`. One binary for now (`barricade_tests`).
- **Seeds:** every committed harness test passes an explicit named seed
  (`constexpr std::uint64_t kXxxSeed = …` in the test file).
  `kTestHarnessSeed` exists only so exploratory runs stay valid; scenario
  tickets name their seeds and record them in the scenario doc.
- **Repro line:** every test that constructs a `SimHarness` starts with
  `SIM_HARNESS_CONTEXT(harness);`. Harnesses built inside helper functions
  cannot carry it (Catch2 scope rule, proposal §4.4) — such tests rely on
  named seeds and compare the run's data directly.
- **The library stays test-free:** nothing in `include/` or `src/` includes
  the support headers or Catch2.
- Existing tests are **not** migrated onto the harness; they remain the
  unit-level worked examples.

## References

- Ticket: [#7 — SIM-007](https://github.com/ajare/barricade/issues/7)
- Proposal: `docs/proposals/sim-007-test-harness.md` (§4.4 records the
  Catch2 v2 spike the repro mechanism rests on)
- Tests: `tests/test_harness.cpp`
- Support: `tests/support/` (`sim_harness`, `event_recorder`, `append_log`,
  `harness_catch`)
- Related: [world-state.md](world-state.md) (SIM-003),
  [scheduler.md](scheduler.md) (SIM-004),
  [event-system.md](event-system.md) (SIM-005),
  [randomness.md](randomness.md) (SIM-006)