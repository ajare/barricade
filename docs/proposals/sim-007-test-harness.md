# Implementation Proposal — SIM-007: Automated simulation test harness

**Ticket:** [#7 — SIM-007](https://github.com/ajare/barricade/issues/7) · **Milestone:** M0 — Architecture and foundations
**Status:** Implemented. The open questions in §10 were resolved with the
proposed defaults (the user directed implementation of this plan).
**Depends on:** SIM-003 (done), SIM-004 (done), SIM-005 (done), SIM-006 (done)

---

## 1. Scope

From the ticket:

> Make all subsequent development testable without a renderer or external I/O.

**Acceptance criteria (verbatim):**

1. Tests can create and advance a simulation without rendering or external services.
2. A test can inspect relevant world and agent state.
3. A failing test provides enough information to reproduce the failure.
4. At least one smoke test constructs and advances an empty world.

Ticket requirements mapped: helpers to construct a test world, spawn entities,
advance simulation time and inspect state → §4.2 (`SimHarness`); deterministic
seed selection → §4.2 + §5 (explicit seed parameter, fixed default, named-seed
policy); capture events, and as later systems are added, decisions and plans →
§4.3 (`EventRecorder` + the `AppendLog` pattern; decision/plan capture is a
documented extension, not speculative classes); fixtures for small worlds and
repeatable simulation runs → §4.2 + §5 (the harness *is* the repeatable-run
fixture; per-domain small-world fixtures are added by the domain tickets on
top of it); conventions for unit/system/integrated tests → §5.

**Out of scope (deliberately):** any change to `barricade_core` — the harness
is strictly test-side and the production library gains no test surface (§4.1);
a second test binary (the scenario tier of §5 links the same support library
when SIM-058/064 need one); decision/plan capture itself (§4.5 — the model
tickets SIM-023+/SIM-026+/SIM-027+ add it on the documented pattern); migrating the
existing 87 tests onto the harness (they stay as the unit-level worked
examples); replay/snapshot machinery (SIM-065 — the recorder captures
*delivery*, it is not a replay store); threads (single-threaded like
everything else).

## 2. Ground rules inherited

- **SIM-003 access contract:** systems receive `WorldState&`, never own it.
  The harness owns *containers* (a world and a scheduler) and hands the world
  out; it owns no state category and introduces no second owner.
- **Determinism by construction** (SIM-004/006): no wall clock, no uncontrolled
  randomness anywhere; the harness adds nothing nondeterministic — its seed
  goes straight into `WorldState`'s `RandomService`.
- **Status-code convention:** fallible harness operations return `Status`,
  they do not throw.
- **The library stays test-free:** no Catch2, no test helpers in
  `barricade_core`; `world_state.hpp`'s note that "SIM-007 builds harness
  fixtures on top of" default construction is honoured — the fixture sits in
  `tests/`, not in `include/`.
- **Payloads are snapshots** (SIM-005 `events.hpp`): the recorder stores event
  payloads by value, exactly as the bus does.

## 3. The one design property everything follows from

**The harness is a lens, not a second world.** It bundles the existing
primitives (seeded `WorldState`, `Scheduler`) and *records* what happens
through them — it never mirrors, caches, or second-guesses state. Consequences:

- No state duplication: inspection always goes through `world()`; there is no
  harness-local copy that could drift from the world.
- Recording is a subscriber like any other: it sees deliveries, never
  intercepts them; the bus's ordering and lifetime rules are untouched.
- Reproduction is a *property*, not a feature: harness + seed + test code is
  deterministic, so "enough information to reproduce" reduces to "the seed and
  the operation journal are visible on failure" (§4.4).

## 4. Architecture

### 4.1 Placement: `tests/support/` → `barricade_test_support`

A static library defined in `tests/CMakeLists.txt`, linking `barricade_core`
only (no Catch2 — see §4.4 for why the glue is separate). Headers are included
as `support/<name>.hpp`. Rationale over the alternatives:

- *Not in `barricade_core`*: production stays test-free (ground rules).
- *Static library rather than a bare header in the test target*: the scenario
  tier of §5 will want its own binary later (SIM-058/064); a library is the
  reuse unit, and it keeps harness compilation errors out of test-file
  compiles.
- *Catch2-free core of the support library*: `SimHarness`/`EventRecorder` are
  plain C++ — usable from any test harness, and the Catch2 dependency stays
  confined to the one-line glue header (§4.4) and the test target.

### 4.2 `SimHarness`: the repeatable-run fixture

Owns, **by value**, one `WorldState` (seeded) and one `Scheduler` (fixed step,
default 1 s) — containers only, per §3. Surface:

| Member | Behaviour |
|---|---|
| `SimHarness(seed = kTestHarnessSeed, step = 1s)` | explicit seed selection; fixed default keeps casual tests reproducible |
| `world()`, `scheduler()` | pass-throughs — inspection always through the world (§3) |
| `spawn()`, `destroy(id)` | registry convenience; journaled; `EntityCreated`/`EntityDestroyed` queue automatically via SIM-003's lifecycle bridge |
| `addSystem(fn)`, `schedule(when, fn)` | scheduler pass-throughs; journaled |
| `step()` | one `Scheduler::step(world)`; journaled; `stepCount_` counts *attempts* (failures included, so diagnostics can say "step 3 failed") |
| `runSteps(n)` | steps until `n` or the first non-`kOk` result (which is returned); negative `n` is `kFailure`, consistent with the repo's defensive-validation style |
| `advanceBy(delta)` | direct `WorldState::advance` — unit-level time movement with no systems/tasks; the harness supports both levels of test |
| `recorder()` | the `EventRecorder` auto-subscribed to this world's bus at construction (§4.3) |
| `seed()`, `stepSize()`, `stepCount()`, `diagnostics()` | reproduction surface (§4.4) |

Non-copyable, non-movable (the world is). The harness never calls
`EventBus::resolve()` itself except through `Scheduler::step` phase 5 —
direct `resolve()` stays available for unit-level tests, as SIM-005 allows.

### 4.3 `EventRecorder` + `AppendLog<T>`: capture without history

The bus deliberately keeps no history (SIM-005: SIM-065 owns replay), so
capture is a **test-side subscriber**. `EventRecorder` subscribes to the
world's bus and appends one `Entry { SimTimePoint when; AnyEvent event; }` per
*delivery* — `when` is `world.now()` at delivery (post-advance of the step),
the payload is a value snapshot.

**Catalog auto-sync (the extension seam):** `subscribe()` folds over
`std::variant_alternative_t<I, AnyEvent>` for every
`I < std::variant_size_v<AnyEvent>`, subscribing a typed handler per
alternative. A new event type is recorded the moment it joins `AnyEvent` — no
recorder edit, and drift is impossible (the recorder cannot fall behind the
catalog because it does not know the catalog by name). This is fail-closed in
the SIM-005 sense: `EventBus::subscribe`'s `kIsAnyEventAlternative`
`static_assert` still guards every instantiation.

**`AppendLog<T>`** is the storage and the documented pattern: append-only,
read-back-in-order, `clear()`. `EventRecorder` is its first user; decision and
plan recorders (SIM-023+/SIM-026+/SIM-027+) instantiate it the same way (§4.5).

**Queries:** `entries()` (the log, ordered), `ofType<T>()` (pointers to the
recorded `T` payloads, in order), `clear()`.

**Lifetime rule:** the bus holds handlers that capture the recorder by
pointer, so a recorder must not be destroyed while its bus may still
`resolve()`. Within `SimHarness` both share the harness's lifetime and nothing
resolves during destruction, so the rule is satisfied by construction;
standalone users get the rule documented in the header. Re-subscribing the
same recorder to the same bus records twice (list, not set — the SIM-004/005
philosophy).

### 4.4 Reproduction on failure (criterion 3): the spike result

A **spike against the vendored Catch2 v2.13.10** settled the mechanism (this
is recorded because the behaviour is subtle and the design depends on it):

- `INFO(msg)` expands to a `ScopedMessage` that is *pushed onto the result
  capture's stack at the statement* (the message expression is evaluated
  eagerly) and *popped at scope exit*.
- A failure report includes the messages **still on the stack at the failing
  assertion**. Empirically: `INFO` at test-case scope → shown on failure;
  `INFO` inside a helper function or a fixture constructor/method (scopes
  already exited) → **not** shown.

Consequence: the harness cannot attach its own context from inside its
methods — the context must be emitted **from the test-case scope**. Design:

- `tests/support/harness_catch.hpp` provides one macro,
  `SIM_HARNESS_CONTEXT(harness)`, expanding to a single
  `INFO(harness.diagnostics())`. Placed as the first statement after
  construction, its scope *is* the test case, so **every** failure in the test
  prints the harness diagnostics — seed first.
- `diagnostics()` returns seed, step size, step count, pending-event count,
  recorded-event count, and the full operation journal (every
  spawn/destroy/step/advance/schedule/addSystem with its result). Because
  Catch2 evaluates `INFO` eagerly, the macro captures the journal *up to that
  point*; for a mid-run dump at the point of a risky assertion, issue a second
  `INFO(harness.diagnostics())` immediately before it — same mechanism, same
  scope rules.
- Reproduction is then: **same test + printed seed = exact replay**, because
  the harness is deterministic by construction (§3). No RNG state needs to be
  serialized — the seed regenerates it (SIM-006 §4.5 already fixed the master
  seed at construction for exactly this reason).

The alternative considered — a `SIM_TEST_CASE` macro that wraps `TEST_CASE`
and declares the harness — was rejected: it hides the fixture declaration and
fights the macro that already opens the test body. One explicit line per test
is cheaper than macro magic, and consistent with this repo's
convention-over-enforcement posture (SIM-006 §4.6).

### 4.5 Decision and plan capture: the pattern, not the classes

The ticket asks to "capture events and, as later systems are added, decisions
and plans". No decision or plan model exists yet (SIM-023 decision
selection, SIM-026 plan management, SIM-027 action execution), so building empty recorder classes now would be
speculative. What SIM-007 delivers is the **pattern**: a system's narrative
goes into an `AppendLog<T>` via a subscriber or direct hook; tests assert on
the log; the log is a value-snapshot collection like `EventRecorder::Entry`.
The extension is a one-page job for the ticket that introduces the model.

## 5. Conventions (the ticket's "establish conventions")

Recorded in full in `docs/systems/test-harness.md`; the shape:

- **Tiers.** *Unit* — one component, no simulation stepping (the existing
  `[world]`/`[registry]`/`[rng]` style tests). *System* — one system plus
  world+scheduler, a few steps (the existing `[scheduler]`/`[events]` style).
  *Integrated scenario* — multiple systems over a seeded run, assertions on
  world state **and** the recorded event log. SIM-058/064 add the scenario
  binary when there are scenarios to integrate.
- **Files and tags.** `tests/test_<domain>.cpp`, Catch2 tag `[<domain>]`; the
  harness's own tests use `[harness]`. One binary for now (`barricade_tests`).
- **Seeds.** Every committed harness test passes an explicit named seed
  (`constexpr std::uint64_t kXxxSeed = …` in the test file);
  `kTestHarnessSeed` exists only so casual/exploratory runs stay valid.
  Scenario tickets name their seeds and record them in the scenario doc.
- **Repro line.** Every test that constructs a `SimHarness` starts with
  `SIM_HARNESS_CONTEXT(harness);`. Harnesses constructed inside helper
  functions cannot carry it (Catch2 scope rule, §4.4); such tests rely on
  named seeds and comparing the run's data directly.
- **Existing tests stay.** The harness is additive; the eight existing test
  files remain the unit-level worked examples and are not rewritten.

## 6. Module layout

```
tests/support/append_log.hpp      # AppendLog<T> — append-only inspection log
tests/support/event_recorder.hpp  # EventRecorder — catalog-auto-synced capture
tests/support/sim_harness.hpp     # SimHarness — seeded world+scheduler fixture
tests/support/sim_harness.cpp     # SimHarness implementation
tests/support/harness_catch.hpp   # SIM_HARNESS_CONTEXT — the one-line Catch2 glue
tests/test_harness.cpp            # the harness's own tests (tag [harness])
tests/CMakeLists.txt              # + barricade_test_support static library
docs/systems/test-harness.md      # conventions (new)
README.md                         # layout + test-section touch-up
```

## 7. Deliverables

1. `barricade_test_support` static library (five headers + one source).
2. `tests/test_harness.cpp` — smoke, inspection, determinism, divergence,
   diagnostics, failure paths, recorder ordering/timestamps, lifecycle
   integration (§9).
3. `docs/systems/test-harness.md` + README updates.
4. This proposal.

## 8. Acceptance-criteria mapping

1. **Create and advance without rendering or external services** →
   `SimHarness` (seeded world + scheduler, §4.2); the library has no I/O
   anywhere, and the harness adds none — nothing in the test path touches a
   renderer, filesystem, network or wall clock.
2. **Inspect relevant world and agent state** → `world()` pass-through plus
   `spawn()`/`destroy()`; agent state at M0 is component state, inspected
   through the `enttRegistry()` seam exactly as `test_world_state.cpp`
   demonstrates; recorded events are inspectable via `recorder()`.
3. **A failing test provides enough information to reproduce the failure** →
   §4.4: seed + journal on every failure via `SIM_HARNESS_CONTEXT`; same test
   + seed = exact replay (determinism is the mechanism that makes this true).
4. **A smoke test constructs and advances an empty world** → the first test in
   `test_harness.cpp` (five steps, time advanced, zero entities, zero events).

## 9. Test plan (`tests/test_harness.cpp`, tag `[harness]`)

1. **Smoke** — empty world, `runSteps(5)`: time advanced by exactly 5 s, zero
   entities, zero recorded events, zero pending; `stepCount() == 5`.
2. **Spawn/inspect** — spawn/destroy through the harness; registry validity
   and `aliveCount`; probe component through the entt seam.
3. **Determinism** — two harnesses, same seed, same operations (draw system +
   spawns): identical draw sequences, identical entity ids, identical final
   time, identical recorded `EntityCreated` ids.
4. **Divergence** — same operations, different seeds: draw sequences differ
   (collision probability negligible at 10 draws from 10⁶; noted in the test).
5. **Diagnostics** — `diagnostics()` carries the seed and the journal in
   order; `SIM_HARNESS_CONTEXT` compiles and emits (its failure-report
   behaviour is the §4.4 spike, re-demonstrated manually during verification).
6. **Failure paths** — non-positive step size: `step()` → `kFailure`, time
   unchanged, `stepCount` counts the attempt; `runSteps(n)` returns the first
   failure; negative `runSteps` → `kFailure`; `advanceBy(negative)` →
   `kFailure`; zero delta → `kOk`, no change.
7. **Recorder ordering/timestamps** — spawns queue `EntityCreated`; one step
   delivers both in publication order at `epoch + 1 s`; `ofType<T>()`
   filters; events published without a resolve are *pending*, not recorded;
   direct `resolve()` records at the current time; `clear()` empties.
8. **Lifecycle integration** — a scheduled task at t=2 s and a counting
   system run through three harness steps: task fires exactly once at the
   right time, system runs every step, both effects visible in state and
   log. This is the worked example later tickets copy.

## 10. Open questions (resolved)

- **Q1 — placement:** static support library vs plain header in the test
  target. **Resolved: static library** (§4.1) — reuse unit for the future
  scenario binary, compile isolation.
- **Q2 — repro mechanism:** what Catch2 v2 actually shows on failure.
  **Resolved by spike** (§4.4): test-case-scope `INFO` only; one glue macro,
  harness stays Catch2-free.
- **Q3 — recorder sync:** fold over variant alternatives vs a manual per-type
  list. **Resolved: fold** (§4.3) — drift impossible; the manual list would
  rot exactly the way SIM-005's `kIsAnyEventAlternative` specialisations do,
  but silently.
- **Q4 — decision/plan capture now?** **Resolved: deferred** (§4.5) — pattern
  documented, no speculative classes.
- **Q5 — default seed:** **Resolved:** `kTestHarnessSeed` for exploratory
  use; committed tests use explicit named seeds (§5).
- **Q6 — does `stepCount()` count failed steps?** **Resolved: yes** (§4.2) —
  diagnostics must be able to say "step 3 failed".

## 11. Verification

- Configure + build + full suite on the GCC lane (`build/`); the new test
  file and support library are test-only code, so one lane is proportionate —
  clang and sanitizer lanes are refreshed as a follow-up.
- Manual reproduction demo: a deliberately failing assertion in a harness
  test prints seed + journal (the §4.4 mechanism end-to-end).
- Spec review against this proposal and the ticket; code review / bug hunt.

## 12. Implementation notes (recorded post-implementation)

**Review round 1 — spec review: APPROVE** (2 MINOR, 3 NIT, all fixed):

- The failure-report path was verified manually, as §11 promised: a
  deliberately failing harness assertion compiled against the built support
  libraries printed `seed=…` plus the journal (acceptance criterion 3
  end-to-end). The demo also confirmed the eager-evaluation caveat in §4.4:
  the macro's copy is a snapshot as of macro placement, and the mid-run
  `INFO(harness.diagnostics())` pattern carries the journal up to the
  failing assertion. Both facts are now stated in
  `docs/systems/test-harness.md`, and the lifecycle test uses the mid-run
  pattern as its worked example.
- Ticket citations for the decision/plan model corrected: SIM-023 (decision
  selection), SIM-026 (plan management), SIM-027 (action execution) —
  SIM-014 is the character knowledge base (§1, §4.5, `append_log.hpp`,
  `test-harness.md`).
- §5 gained the helper-function exception to the repro line (Catch2 scope
  rule); the `advanceBy` row gained "no event resolution".

**Review round 1 — code review / bug hunt: REQUEST CHANGES → fixed.**
One real bug and coverage gaps; no MAJOR logic bugs — the risky-looking
lifetime pattern was proven safe empirically (ASan+UBSan across four
destruction scenarios: no handler fires post-mortem; the standalone
dangling hazard is real but documented and unreachable through
`SimHarness`).

- **Fixed (required):** `event_recorder.hpp` did not compile standalone —
  it used `SimTimePoint` and `WorldState::now()` while including only
  headers that forward-declare them; it built only by accident of include
  order. Now includes `barricade/world/world_state.hpp`,
  `barricade/core/time.hpp` and `<variant>` explicitly; standalone
  compilation is verified.
- **Coverage gaps closed** (behaviours the review verified by probe but no
  committed test pinned): `runSteps(0)` no-op semantics (now also
  documented in the header); `EntityDestroyed` recording (the catalog fold
  is exercised for a second type); late-subscribe records pre-existing
  pending events and double-subscribe records twice (standalone
  `EventRecorder` test); `AppendLog::at` out-of-range throws. §9's plan
  grew from 8 to 11 test cases accordingly.
- **Hardening:** `ofType<T>()` returns values instead of pointers into the
  log (removes a use-after-reallocate footgun by construction rather than
  by documentation); `EventRecorder` deletes its move members explicitly
  (same posture as `WorldState`); `stepCount()`'s `int` documented as
  sufficient by construction.
- Not changed (judged acceptable): the macro's top-level-comma limitation
  and no `#undef` (test glue, in-tree only); the explicit-but-redundant
  `barricade_core` link on `barricade_tests` (explicit is good).

**Verification:** GCC lane 98/98 test cases (246,852 assertions) clean;
clang and sanitizer lanes refreshed to the same result.