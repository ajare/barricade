# Implementation Proposal — SIM-016: Implement basic turn and time resolution

| | |
|---|---|
| **Ticket** | [#16 — SIM-016](https://github.com/ajare/barricade/issues/16) |
| **Milestone** | M1 — Core simulation (the last M1 ticket) |
| **Status** | Proposed (decisions R1–R2 on record from design discussion; D1–D6 flagged for review) |
| **Depends on** | SIM-004 (#4, clock and scheduler) ✅, SIM-012 (#12, movement) ✅, SIM-013 (#13, perception) ✅, SIM-014 (#14, knowledge) ✅, SIM-015 (#15, player orders) ✅ |
| **Blocks** | SIM-065 (#65, replay) and SIM-067 (#67, profiling) by plan dependency; every M2 ticket through the milestone graph; the M1 exit criteria ("Time advances consistently") |

## 1. Scope

Ticket purpose, verbatim:

> Integrate movement, perception and instruction execution under consistent simulation timing.

Ticket implementation details, verbatim:

> - Define the update sequence for movement, observation generation, knowledge updates and event resolution.
> - Prepare a consistent decision/observation snapshot before processing agents where applicable.
> - Ensure one character's update order does not grant another character unfair access to newly generated information.
> - Keep the initial update model simple and documented.
> - Add integrated tests for several characters moving simultaneously.

Acceptance criteria, verbatim:

> - Multiple characters can move and perceive in one simulation.
> - Characters are evaluated against a consistent snapshot.
> - Processing order does not create unintended information advantages.
> - The same setup and inputs produce reproducible outcomes.

**The gap this fills.** Every system header defers its sequencing here:
*"the update sequence across systems is SIM-016's"* appears in
movement.hpp, perception.hpp, knowledge.hpp and orders.hpp;
docs/systems/perception.md and docs/systems/knowledge.md both defer
*"the snapshot-fairness guarantees around it"* here; docs/systems/orders.md
deferred the *canonical* system ordering here (§5.1 of the SIM-015
proposal). Today, callers register systems by hand — the perception
integration test comments on why *its* registration order matters — and
nothing defines, enforces or documents the answer to "in what order do
these run, and why is that fair?" This ticket is that answer.

Unlike SIM-015, **no ticket amendment is needed**: the shipped scope
tracks the ticket text exactly (no requirement is dropped or reinterpreted).

### 1.1 Terminology used in this proposal

- **Turn** (new `CONTEXT.md` term, §4.1): one fixed simulation step —
  the unit in which time advances uniformly and all agents act against
  the same consistent snapshot. The ticket's subject noun; the domain
  term for "one `step()`".
- **Canonical order**: the documented, installer-enforced system
  registration order — `updateMovement` → `updatePerception` →
  `updateKnowledge` (D1) — as opposed to arbitrary caller registration
  order.
- **Snapshot** (ticket term, this proposal's reading): the guarantee
  that every observer within a turn samples the *same* world state. In
  M1 it is delivered by ordering plus phase-5 deferral (R2), not by a
  copying mechanism.
- **Distance-budget plan** (this proposal's term for the SIM-012
  movement model): what an accepted order becomes at issue time — a
  committed leg/crossing sequence consumed against a per-turn movement
  budget (§3.4). Orders are never decomposed *into* turns.

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Define the update sequence (movement, observation, knowledge, event resolution) | The canonical step timeline — §3.2; installer — §3.5 |
| Consistent decision/observation snapshot before processing agents, where applicable | Ordering + phase-5 deferral *is* the snapshot; no new machinery (R2, D5) — §3.3 |
| No unfair access to newly generated information via update order | The fairness argument and candidate analysis — §3.3; pinned by tests — §6 |
| Simple, documented update model | The turn model — §3.1; `docs/systems/turn-resolution.md` — §4 |
| Integrated tests, several characters moving simultaneously | `tests/test_simulation.cpp` — §6 |
| AC: multiple characters move and perceive in one simulation | Test 1 — §6 |
| AC: consistent snapshot | Tests 2, 4 — §6 |
| AC: processing order creates no information advantage | Tests 3, 4 — §6 |
| AC: reproducible outcomes | Test 7 — §6 |

### 1.3 Decisions on record (design discussion)

- **R1 — A turn is a sampling and consistency boundary, not an action
  boundary.** An order is *not* decomposed into turns. At issue time it
  becomes a distance-budget plan (SIM-012's legs and crossings, committed
  once by `startMovement`) that is consumed against a per-turn movement
  budget (`kDefaultMovementSpeed × stepSize`) over successive turns.
  Per-turn work for a moving agent is O(1) regardless of route length;
  route length determines *how many* turns an order occupies, not the
  work per turn. Consequence for this ticket: the turn model defines
  *when everyone observes and what consistency means* — it deliberately
  does not introduce per-turn action slots, initiative, or action points.
- **R2 — The fairness mechanism is ordering plus phase-5 deferral, not a
  new snapshot mechanism.** "Where applicable" resolves to:
  applicable-by-construction in M1. Scheduler phase 1 (snapshot
  preparation) stays the no-op extension point it is — scheduler.hpp and
  docs/systems/scheduler.md reserve it for SIM-065 (replay), and
  SIM-016 does not touch it. The consistency guarantee is structural:
  movement completes before any observation is sampled (§3.3, points
  1–2), and belief installation happens after every perception run
  finished (§3.3, point 3).

### 1.4 Decisions proposed (flagged for review)

- **D1 — Canonical order: `updateMovement` → `updatePerception` →
  `updateKnowledge`, with belief installation staying in phase 5
  (event resolution).** Movement first so every observation of the step
  sees final positions; perception is read-only so observer order is
  unobservable; knowledge *installation* cannot be a system anyway (it
  is a bus handler resolved in phase 5), and the prune task running in
  phase 4 means freshly installed beliefs (stamped with the current
  step's time) are never pruned in the same step. Rejected alternative:
  perception before movement (uniformly *stale* observations — same
  fairness, worse semantics: agents would never see the step's actual
  movement; the existing perception integration test already pins
  movement-first).
- **D2 — An executable installer, not just documentation:
  `installSimulationSystems(Scheduler&)`** in a new `simulation.hpp` /
  `src/world/simulation.cpp`, registering the three systems in canonical
  order (naming flagged as an open question — see §5). Rationale: the
  `installKnowledge` one-call-installer precedent; an order that exists
  only in prose is a convention callers can get wrong (the editor and
  every test currently hand-register); and a single registration site is
  the hook SIM-065 (replay) and SIM-067 (per-system profiling) want.
- **D3 — The installer is scheduler-only; `installKnowledge(world)`
  stays a separate world-level call.** The two installs live at
  different layers (system registration vs. bus subscription), have
  different lifetimes (scheduler vs. world) and different preconditions
  (installKnowledge: once per world, before the first resolve). The
  setup recipe is documented instead of wrapped (§3.5). Rejected
  alternative: a combined `setupSimulation(world, scheduler)`
  convenience — one call, but it conflates the layers and forces a
  scheduler to exist before the world's bus is wired.
- **D4 — Zero changes to existing systems and to the scheduler.**
  `updateMovement`, `updatePerception`, `updateKnowledge`,
  `interpretOrder`, `Scheduler` and the event catalog are untouched.
  The canonical order is a *registration* concern; SIM-004's machinery
  already hosts it. The ticket integrates existing systems — it does not
  modify them.
- **D5 — No phase-1 snapshot machinery.** (Consequence of R2.) The
  proposal records *why no snapshot is needed* rather than building
  one; SIM-065 keeps its reserved hook.
- **D6 — Documentation shape: one new system doc
  (`docs/systems/turn-resolution.md`) carrying the canonical timeline,
  the fairness argument and the worked order→turns example (R1); one new
  glossary term (**Turn**, §4.1); cross-reference touch-ups in
  scheduler.md and the four system docs whose headers say "SIM-016's".**

### 1.5 Out of scope

- **M2 decision systems** (SIM-021→028). When decisions arrive they will
  read `KnowledgeBase` and write objectives/plans; the natural insertion
  point beside perception is recorded as an open question for SIM-028
  (§5.1), including the one-step belief lag that phase-5 installation
  implies. SIM-016 neither solves nor pre-empts it.
- **Snapshot/replay machinery** — SIM-065 (R2, D5).
- **Variable time slices, agent initiative, action points, per-turn
  action slots** — R1: the M1 turn model is fixed-step and uniform; any
  of these is a deliberate future change to the turn model, not an
  accident of it.
- **Editor integration** — `SimSession` keeps its perception-only
  stepping; adopting the installer is the deferred editor-observation
  issue, not this ticket.
- **Threat systems** (SIM-039+) — the canonical order is system-level,
  not agent-kind-level; threats will join the same lists when they
  exist, with no ordering change.
- **New events** — none. The ticket adds no reporting channel; the
  existing movement/perception/knowledge events carry everything.

## 2. Ground rules inherited

- **SIM-004 step lifecycle**: five phases (snapshot prep → time advance →
  scheduled work → system update → event resolution); systems run in
  registration order; scheduled work precedes systems in the same step;
  work scheduled during a step runs next step. This ticket *fills in*
  the phase-4 content, never reorders the phases.
- **SIM-003 access contract**: entry points are free functions taking
  `WorldState&` (the installer takes `Scheduler&` — behaviour, not
  state; the scheduler is the SIM-004 driver and owns no state either).
- **SIM-012 determinism rule**: entities are processed in ascending
  token order (explicit sort), never entt iteration order. All three
  systems already obey it; "processing order" in this ticket's fairness
  sense therefore has exactly one canonical meaning.
- **SIM-005 event posture**: publish enqueues, never dispatches; queued
  events resolve in phase 5. The fairness argument *depends* on this:
  belief installation is phase-5 work (§3.3).
- **SIM-013/014 boundaries**: perception reads authoritative state and
  publishes; it never reads or writes belief. Knowledge is belief, never
  truth; `installKnowledge` runs once per world before the first
  resolve. Neither boundary moves in this ticket.
- **SIM-015 issue-time orders**: orders land outside the five phases at
  issue time; orders.md records that "the canonical system ordering is
  SIM-016's" — §3.2/§3.5 close that reference.

## 3. Design

### 3.1 The turn model

**One step = one turn.** A turn is one successful `Scheduler::step()`
call: simulation time advances by exactly the fixed step size (default
one second), and every agent acts within that turn against the same
consistent snapshot. There is no initiative order, no action-point
economy, no variable time slice, and no per-turn action scripting: the
model is a fixed cadence at which the whole world samples, moves and
learns together. "Basic" in the ticket means exactly this — the simplest
model that still makes the fairness properties structural rather than
incidental.

### 3.2 The canonical step timeline

One turn, with the canonical order installed (D1, D2):

| Phase | What runs | Fairness role |
|---|---|---|
| 1. Snapshot preparation | no-op (reserved for SIM-065 — untouched, D5) | — |
| 2. Time advancement | `WorldState::advance(stepSize())` | — |
| 3. Scheduled work | due one-shot tasks — e.g. an order issued here | a committed plan is visible to *this* turn's movement |
| 4. System update | **`updateMovement` → `updatePerception` → `updateKnowledge`**, in that order | see §3.3 |
| 5. Event resolution | `EventBus::resolve()` — `ObservationMade` reaches the `installKnowledge` handler; movement events reach their subscribers | beliefs update *after* every perception run finished |

Two timeline properties worth stating explicitly:

- **Phase-3 visibility**: a scheduled task that issues an order (or
  otherwise commits movement) in phase 3 leaves the plan committed and
  visible to *this* turn's `updateMovement` — consistent with orders.md
  ("in-step issuance is legal and follows the caller's registration
  order"). The plan's elapsed-time budget counts from its commit instant
  (`MovementState::lastUpdateAt`, set by `startMovement`), so consumption
  begins with the next time advancement — zero time has elapsed at the
  commit instant. The canonical installation registers no order-issuing
  system, so canonical runs contain no in-step issuance; the property
  exists for callers that add one (and is pinned by test 5, §6).
- **Prune-before-resolve**: `updateKnowledge` (phase 4) prunes entries
  whose every fact is stale against `world.now()`; the step's fresh
  observations install afterwards (phase 5) stamped with the current
  step's time, so a belief can never be installed and pruned in the same
  turn. Staleness windows (`kKnowledgeStaleDuration`, 30 s) make this
  moot in practice — it is recorded because it is the kind of ordering
  accident the timeline exists to prevent.

### 3.3 Why this order: the fairness argument

The ticket requires that "one character's update order does not grant
another character unfair access to newly generated information". The
answer is structural, in five points:

1. **Movement completes before any observation is sampled.** Phase 4
   runs movement to completion — every position write, door crossing and
   arrival of the turn — before `updatePerception` reads anything.
   Every observer samples the *same* final world state; nobody observes
   a half-updated turn.
2. **Perception is read-only, so observer order is unobservable.**
   `updatePerception` never mutates world or agent state (perception.hpp:
   "it mutates no agent state"); it only publishes. Observers therefore
   cannot influence each other's detections *within* a turn, and the
   ascending-token processing order is a determinism rule, not a
   fairness lever.
3. **Belief installation is deferred to phase 5.** An agent's knowledge
   of an observation exists only after every perception run finished —
   the bus has no in-step dispatch. No agent's *beliefs* can therefore
   feed another agent's *perception* in the same turn (and perception
   never reads `KnowledgeBase` anyway — the non-omniscience boundary is
   what enforces it, twice over).
4. **Token order everywhere.** Systems process entities in ascending
   token order (SIM-012 rule), so "processing order" is canonical and
   reproducible, never create/destroy-dependent.
5. **No cross-agent state reads in movement.** A character's movement
   reads its own plan, its leg's geometry, and door state — never
   another character. Mid-turn door states cannot leak an advantage: a
   crossing finds the door as authored, opens it if closed, passes, and
   closes it again (movement.hpp: "a door always ends a crossing in the
   state the crossing found it").

Candidate unfairness analysis (each considered, each dismissed by the
model above):

| Candidate | Verdict |
|---|---|
| Observer processed earlier sees more | No — perception is read-only; all observers sample identical state (point 2) |
| Agent moves, then an earlier-processed observer sees the stale position | No — all movement completes before perception (point 1) |
| A door left open mid-update by one character helps another | No — crossings restore doors; no persistence (point 5) |
| Fresh knowledge biases another agent's detection | No — beliefs install in phase 5, after all perception (point 3); perception never reads beliefs |
| In-step order issuance privileges one character | Canonical runs contain none (§3.2); a caller adding an issuing system inherits SIM-004's documented registration-order semantics |
| Re-plans triggered mid-update change others' routes | No — re-plans are per-character and triggered only by that character's own leg/crossing infeasibility |

### 3.4 Orders across turns: the distance-budget model

*(This section is the worked example the design discussion asked to
have on file — R1. It becomes §"Worked example" of
`docs/systems/turn-resolution.md`.)*

An order is **not** decomposed into turns. The full breakdown happens
once, at issue time (`interpretOrder` → `findPath` → `startMovement`):

```
Order MoveToRoom{D}, character in room A, route A→B→C→D (3 edges = 3 doors)
  └─ committed plan: leg(A) → crossing(d1) → leg(B) → crossing(d2)
                     → leg(C) → crossing(d3)
        3 legs (straight polylines inside each room)
        3 crossings (one per door, fixed cost each)
```

One leg per room traversed, one crossing per door. No per-turn
scripting, no action queue — just a distance budget.

**Consumption.** Each turn, `updateMovement` gives every moving agent a
budget of `kDefaultMovementSpeed × stepSize` = **1.0 m per turn** (1 m/s
× 1 s default), consumed against the plan — flowing across leg/crossing
boundaries within the same turn until the budget runs out or the plan
completes.

| Element | Cost | Notes |
|---|---|---|
| Doorway crossing | **0.5 m fixed** (2 × `kDoorwayClearance`) | Position parked at the exit waypoint while paid; the room/position flip is atomic the instant it is fully paid |
| Leg | **geometry-dependent** | ~1–10 m in the 10×10 m fixture rooms |

**Worked example — three doors.** The doors themselves cost 1.5 m total:
a fixed floor of half a turn *per door*. The legs dominate: starting
near room centres, each leg is several metres, so a realistic A→B→C→D
trip takes roughly **15–25 turns** (illustrative figures for the fixture
rooms). Turn count ≈ ⌈total metres ÷ 1.0⌉, with the caveat that a
crossing paid mid-turn leaves the character parked at the waypoint until
the next turn finishes it. **Door count sets the floor; path length sets
the duration** — two routes through the same three doors can take very
different turn counts.

**Per-agent work per turn** (the ticket's "how much work takes place in
a turn, per agent"):

| Agent state | Work in a turn |
|---|---|
| Idle | **zero** — movement skips non-moving agents (perception still samples them) |
| Moving | **O(1)** — countdown against the current leg/crossing, waypoint flips. Route length does not change per-turn work; it changes how many turns the order occupies |
| Moving, blocked crossing or infeasible leg | the one non-O(1) case: a reactive re-plan (`findPath`, deterministic Dijkstra) — only on failure, never routine |
| Perceiving | O(observables) per observer per turn — range + line-of-sight per candidate |
| Knowledge | handler work only when observations resolve (phase 5); prune is O(entries) |

Two consequences: **supersession is cheap and total** (a new order
replaces the whole committed plan — `kSuperseded` — re-expanding from
the character's current position; no residual per-turn work survives);
and **the fairness story of §3.3 holds precisely because per-turn work
is tiny and order-independent** — the interesting consistency question
is not "who acts first within a turn" but "when does everyone observe",
which the timeline answers.

### 3.5 The installer: `installSimulationSystems`

```cpp
// simulation.hpp — includes nothing but a forward declaration,
// like orders.hpp's minimal-include precedent.
namespace barricade {

class Scheduler; ///< Free function below takes it by reference only.

/// \brief Register the canonical systems, in canonical order:
/// updateMovement → updatePerception → updateKnowledge.
void installSimulationSystems(Scheduler &scheduler);

} // namespace barricade
```

Semantics:

- **Registration order is execution order** (SIM-004): the three
  `addSystem` calls in the documented sequence *are* the canonical
  order — no scheduler change, no priority mechanism (D4).
- **Install once.** Double-installing duplicates systems (the
  `addSystem` posture: the list is not a set); `updatePerception` run
  twice per turn would publish twice. Caller discipline, documented —
  the same posture as `installKnowledge`'s double-install note.
- **What it does not do**: does not call `installKnowledge` (D3 — that
  is a world-level bus subscription with its own precondition: once per
  world, before the first resolve); does not schedule tasks; does not
  touch time; registers nothing else.

**The documented setup recipe** (goes into
`docs/systems/turn-resolution.md`):

```
WorldState world(seed)            // seeded world
installKnowledge(world)           // once per world, before first resolve
Scheduler scheduler               // fixed step, default 1 s
installSimulationSystems(scheduler)
// ... spawn rooms/characters, issue orders ...
scheduler.step(world)             // the canonical turn
```

Why an installer and not prose-only (D2): the order currently exists in
four headers as a deferral and in tests as hand-registration; an
installer makes it executable, testable, and single-sited for SIM-065
(replay records the system list) and SIM-067 (profiling wraps the list).

### 3.6 Determinism

Nothing new is introduced: the canonical order is fixed; all three
systems are already deterministic (ascending token order, fixed-order
float arithmetic, no randomness); phase semantics are SIM-004's. The
ticket's reproducibility criterion is pinned, not engineered — test 7
(§6) runs the integrated scenario twice and compares bit-for-bit.

### 3.7 Guarantees

After this ticket:

- Multiple characters can move and perceive in one simulation (AC1).
- Characters are evaluated against a consistent snapshot: every
  observation of a turn samples post-movement state, and beliefs install
  after all sampling (AC2).
- Processing order creates no unintended information advantage: the
  structural argument of §3.3, pinned by tests 3 and 4 (AC3).
- The same setup and inputs produce reproducible outcomes (AC4).
- An idle character costs zero movement work per turn; a moving
  character's per-turn work is O(1) regardless of route length (§3.4).
- The update model is one page of documentation and one function call
  (ticket: "simple and documented").

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/simulation.hpp` | **new** — `installSimulationSystems` declaration, forward-declared `Scheduler`, file-level doc carrying the timeline summary |
| `src/world/simulation.cpp` | **new** — the three `addSystem` calls, in canonical order |
| `CMakeLists.txt` | add `src/world/simulation.cpp` to `barricade_core` (explicit source list) |
| `tests/test_simulation.cpp` | **new** — the §6 suite; registered in `tests/CMakeLists.txt` |
| `docs/systems/turn-resolution.md` | **new** — system doc: turn model, canonical timeline, fairness argument, worked example (§3.4), setup recipe, per-turn work table |
| `docs/systems/scheduler.md` | cross-reference to turn-resolution.md (phase 4 content is now defined; phase 1 note unchanged) |
| `docs/systems/movement.md`, `perception.md`, `knowledge.md`, `orders.md` | touch-up: the "is SIM-016's" deferral sentences gain a pointer to the resolved doc (wording kept, reference closed) |
| `CONTEXT.md` | add the **Turn** term (§4.1) |
| `include/barricade/world/{movement,perception,knowledge,orders,scheduler}.hpp`, `src/world/*`, `include/barricade/world/events.hpp` | **none** (D4) — header doc comments naming SIM-016 stay as historical references; no behaviour change anywhere |

Dependency note: `simulation.hpp` includes nothing (forward declaration
only); `simulation.cpp` includes `scheduler.hpp`, `movement.hpp`,
`perception.hpp`, `knowledge.hpp`. The layering stays acyclic — nothing
depends on `simulation.hpp` inside core (the installer is a leaf).

### 4.1 `CONTEXT.md` addition (draft)

> **Turn**:
> One fixed simulation step: the unit in which time advances uniformly
> and all agents act against the same consistent snapshot. A turn is
> the observation and consistency boundary, not the action boundary —
> orders are consumed over turns as distance budgets, never executed
> turn by turn.
> _Avoid_: tick, frame, round

Placement: a new **Time** section, after *Beliefs* (the glossary
currently ends at the belief layer; the turn is the layer everything
runs in).

### 4.2 New API surface at a glance

```cpp
namespace barricade {

// simulation.hpp (the entire addition)
class Scheduler;
void installSimulationSystems(Scheduler &scheduler);

} // namespace barricade
```

No new types, no new events, no new constants. The ticket's surface is
a function and a documented order.

## 5. Resolved questions

- **Why an installer instead of just documenting the order?** D2: an
  order that exists only in prose is a convention callers get wrong —
  every current caller hand-registers, and the perception integration
  test has to comment on why its order matters. The `installKnowledge`
  precedent makes one-call installs the repo's established shape, and
  SIM-065/067 get a single site to record/profile.
- **Why movement before perception, and not the reverse?** D1: both
  orders are *fair* (either way, every observer samples a consistent
  state — movement-first sees this turn's movement, perception-first
  sees last turn's). Movement-first is chosen because agents should
  observe what actually happened this turn, and the existing perception
  integration test already pins movement-first as the meaningful
  arrangement.
- **Why does the knowledge prune run as a system rather than at
  resolution?** It cannot be a handler: pruning has no triggering event
  type — it is time-driven housekeeping, and the `SimTask` shape is the
  mechanism for that. Running in phase 4 (before resolution) is the safe
  side: entries installed this turn are stamped with the current time
  and cannot be pruned until 30 s of simulation time have passed (§3.2).
- **Why is no snapshot mechanism built?** R2/D5: the guarantee is
  structural (ordering + phase-5 deferral, §3.3), phase 1 is
  scheduler.hpp's reserved SIM-065 hook, and a copying snapshot would be
  speculative machinery with no M1 consumer. The ticket's "where
  applicable" is answered on the record rather than waved away.
- **Why zero scheduler changes?** D4: the canonical order is a
  registration concern; SIM-004's five phases, registration-order
  semantics and next-step rules already host it. Touching the scheduler
  would expand the ticket's blast radius into M0's most-tested machinery
  for no requirement.
- **Why scheduler-only installer and not `setupSimulation(world,
  scheduler)`?** D3: different layers (system registration vs. bus
  subscription), different lifetimes (scheduler vs. world), different
  preconditions (installKnowledge: once per world before first resolve).
  A combined convenience hides a precondition instead of documenting
  it; the setup recipe (§3.5) documents it in one place.

### 5.1 Notes for downstream tickets

- **M2 — SIM-021/023/028 (decisions): the belief-lag question, on
  file.** A decision system reads `KnowledgeBase`, which updates in
  phase 5 — so decisions taken in phase 4 of turn T see beliefs
  installed through turn T−1's resolution: a one-turn belief lag.
  Options for SIM-028: accept the lag (decisions act on knowledge at
  most one turn old — arguably realistic), or extend the scheduler with
  a deliberate mid-step resolution point. SIM-016 neither decides nor
  pre-empts; the canonical timeline is written so either option is a
  local change. Natural insertion point when decisions arrive: after
  perception, before movement, in phase 4 — a committed plan then
  executes the same turn, which is the M2 analogue of §3.2's phase-3
  visibility.
- **SIM-065 (replay):** phase 1 stays the reserved capture hook; the
  installer gives replay a single, documented system list to record and
  rebuild. The order-input recording SIM-065 needs is unaffected —
  orders are issued at issue time regardless of installation.
- **SIM-067 (profiling):** per-system timing wraps the canonical list
  at one site; no per-caller instrumentation needed.
- **Editor (#69, #71, and the deferred observation issue):**
  `SimSession` may adopt `installSimulationSystems` when movement
  observation lands; nothing here blocks or requires it.
- **Issue #16:** no amendment needed — scope matches the ticket text
  (contrast SIM-015, whose follow-removal required an amendment note).

## 6. Verification

`tests/test_simulation.cpp`, tag `[simulation]`, on the `SimHarness` +
`EventRecorder` pattern with a named seed per suite, reusing the
movement/orders fixture shapes (programmatic rooms; two-room chain for
movement, three-room chain where the worked example needs doors). Every
test drives the **canonical setup** — `installKnowledge(world)` +
`installSimulationSystems(scheduler)` — so the suite tests the
installed order, not hand-registration.

1. **Canonical multi-character integration** (AC1) — three characters
   in a multi-room environment; `interpretOrder` issues a move order to
   each (different destinations, one `StayPut`); run steps to arrival.
   Assert: each character moves per its own order and arrives
   (`MovementCompleted` recorded, `MovementState` idle, positions in the
   right rooms); observations were made en route (`ObservationMade`
   recorded); the observers' `KnowledgeBase` slots for the movers exist
   and carry the observation's time.
2. **Same-step freshness** (AC2) — a stationary observer and a mover in
   the observer's room; the mover walks its in-room leg (visible steps
   1–3) before crossing. Assert for each visible step: the observer's
   record of the mover carries the mover's **end-of-step** position,
   stamped with the step's time, and is exactly one record — if
   perception had run before movement, the record would carry the
   previous step's position instead. Pins movement-before-perception.
   (The crossing step itself produces no record: detection is
   same-room-only.)
3. **Observer order independence** (AC3) — the same scenario run twice
   with the two characters' spawn order swapped (roles exchanged).
   Assert: symmetric outcomes — each observer records the other's
   post-move position; token order changes *who*, never *what is
   seen*.
4. **No belief feedback within a turn** (AC3) — a probe system
   registered after `updatePerception` (via the installer's list, then
   appended — registration order is execution order) reads
   `findKnownEntity` mid-turn: this turn's observations are **not yet**
   installed (phase 5 has not run); after `step()` returns, the same
   query sees them. Pins the phase-5 deferral directly.
5. **Phase-3 visibility** — `scheduler.schedule(now, task)` where the
   task issues a `MoveToRoom` order. Assert: the order is a committed
   plan *within the same* turn (`kMoving`, destination set, seen by that
   turn's `updateMovement`). Budget consumption starts the next turn: a
   plan's elapsed-time budget counts from its commit instant
   (`MovementState::lastUpdateAt`, set by `startMovement`), so zero time
   has elapsed at the commit instant (§3.2).
6. **Knowledge ageing under the canonical order** — an observation
   installs a belief; run past `kKnowledgeStaleDuration` (30 s) of
   steps; the fully-stale entry is pruned by `updateKnowledge` while a
   freshly re-observed entity's entry survives. End-to-end staleness
   through the installed pipeline.
7. **Reproducibility** (AC4) — two harnesses, same seed, same setup,
   same issue sequence, same steps: bit-identical recorder output and
   identical knowledge state (entries, timestamps, rooms).
8. **Installer semantics** — a fresh harness with only
   `installSimulationSystems` (no hand-registration) runs a moving
   character to arrival; and probes interleaved around `updateMovement`
   in a hand-registered sequence confirm that registration order is
   execution order — the pre-movement probe sees the mover's spawn
   position, the post-movement probe its post-budget position, within
   the same turn.

**Existing-suite regression**: the full `barricade_tests` target must
stay green. No existing header, source or test changes behaviour (D4);
the only edits outside the new files are documentation cross-references
and the `CONTEXT.md` term.