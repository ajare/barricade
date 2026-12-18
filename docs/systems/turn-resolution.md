# Turn and time resolution

SIM-016 (M1 — Core simulation, the last M1 ticket) integrates movement,
perception and instruction execution under consistent simulation timing.
It answers the question every system header defers here: *in what order
do the systems run each turn, and why is that order fair?* The answer is
one function — `installSimulationSystems` — and the model below.

## The turn model

**One step = one turn.** A turn is one successful `Scheduler::step()`
call: simulation time advances by exactly the fixed step size (default
one second), and every agent acts within that turn against the same
consistent snapshot. There is no initiative order, no action-point
economy, no variable time slice and no per-turn action scripting — a
fixed cadence at which the whole world samples, moves and learns
together. A **turn** is the observation and consistency boundary, not
the action boundary (CONTEXT.md, *Turn*).

## The canonical step lifecycle

Phase 4 of the step lifecycle (the system update) runs the five
installed systems in the canonical order:

| Phase | What runs | Fairness role |
|---|---|---|
| 1. Snapshot preparation | no-op (reserved for SIM-065 — untouched) | — |
| 2. Time advancement | `WorldState::advance(stepSize())` | — |
| 3. Scheduled work | due one-shot tasks — e.g. an order issued here | the committed plan is visible to this turn's movement |
| 4. System update | **`updateMovement` → `updateActions` → `updatePerception` → `updateKnowledge` → `generatePersonalObjectives`** | see below |
| 5. Event resolution | `EventBus::resolve()` — `ObservationMade` reaches the `installKnowledge` handler | beliefs update *after* every perception run finished |

Two timeline properties:

- **Phase-3 visibility.** A scheduled task that issues an order in phase
  3 leaves the plan committed and visible to *this* turn's
  `updateMovement`. The plan's elapsed-time budget counts from its
  commit instant (`MovementState::lastUpdateAt`, set by `startMovement`),
  so consumption begins with the next time advancement — zero time has
  elapsed at the commit instant.
- **Prune-before-resolve.** `updateKnowledge` prunes fully-stale entries
  in phase 4; the turn's fresh observations install afterwards (phase 5)
  stamped with the current step's time, so a belief can never be
  installed and pruned in the same turn.

## Why this order is the fairness mechanism

The ticket requires that one character's update order grant no other
character unfair access to newly generated information. The guarantee is
structural, in six points:

1. **Movement completes before any observation is sampled.** Every
   position write, door crossing and arrival of the turn is final before
   `updatePerception` reads anything: every observer samples the *same*
   final world state; nobody observes a half-updated turn.
2. **Perception is read-only, so observer order is unobservable.**
   Perception never mutates world or agent state — it only publishes.
   Observers cannot influence each other's detections within a turn, and
   the ascending-token processing order is a determinism rule, not a
   fairness lever.
3. **Belief installation is deferred to phase 5.** An agent's knowledge
   of an observation exists only after every perception run finished —
   the bus has no in-step dispatch. No agent's *beliefs* can feed another
   agent's *perception* in the same turn (and perception never reads
   `KnowledgeBase` anyway — the non-omniscience boundary enforces it
   twice over).
4. **Token order everywhere.** Systems process entities in ascending
   token order (the SIM-012 rule), so "processing order" is canonical
   and reproducible, never create/destroy-dependent.
5. **No cross-agent state reads in movement.** A character's movement
   reads its own plan, its leg's geometry and door state — never another
   character. And a crossing always restores the door to the state it
   found it, so no mid-turn door state leaks an advantage.
6. **Execution produces no observations, and consumes finalized movement.**
   `updateActions` (SIM-027) runs directly after `updateMovement`, so every
   arrival and interruption of the turn is already published — the
   executor's movement-outcome stamps are this turn's, and it never acts on
   a half-updated turn. It writes the decision chain's ledger (progress,
   plan-bridge calls) and an action's intended world effects (a door
   transition, a started or cancelled movement) — never an observation or a
   belief. The fairness concern is *newly generated information* reaching
   another character's perception early, and the executor generates none:
   that domain is perception's (point 2) and knowledge's (point 3).

Candidates considered and dismissed: an earlier-processed observer sees
more (no — point 2); an observer sees a mover's stale position (no —
point 1); a door left open mid-update helps another character (no —
point 5); fresh knowledge biases another's detection (no — point 3);
re-plans change others' routes (no — re-plans are per-character,
triggered only by that character's own leg/crossing infeasibility);
execution biases perception (no — it publishes no observations, point 6).

## Orders across turns

An order is **not** decomposed into turns. At issue time it becomes a
distance-budget plan (SIM-012's legs and crossings, committed once by
`startMovement`) consumed against a per-turn movement budget
(`kDefaultMovementSpeed × stepSize` = 1.0 m per turn at defaults):

```
Order MoveToRoom{D}, character in room A, route A→B→C→D (3 edges = 3 doors)
  └─ committed plan: leg(A) → crossing(d1) → leg(B) → crossing(d2)
                     → leg(C) → crossing(d3)
```

One leg per room traversed, one crossing per door. A doorway crossing
costs a fixed 2 × `kDoorwayClearance` = 0.5 m; legs cost what their
geometry costs (~1–10 m in the 10×10 m fixture rooms). So the three-door
trip costs 1.5 m of doors plus its legs — roughly **15–25 turns**:
*door count sets the floor, path length sets the duration*. Turn count
≈ ⌈total metres ÷ budget per turn⌉, with the caveat that a crossing paid
mid-turn leaves the character parked at the waypoint until the next turn
finishes it.

**Per-agent work per turn:**

| Agent state | Work in a turn |
|---|---|
| Idle | **zero** — movement skips non-moving agents (perception still samples them) |
| Moving | **O(1)** — countdown against the current leg/crossing, waypoint flips. Route length does not change per-turn work; it changes how many turns the order occupies |
| Moving, blocked crossing or infeasible leg | the one non-O(1) case: a reactive re-plan (`findPath`, deterministic Dijkstra) — only on failure, never routine |
| Perceiving | O(observables) per observer per turn — range + line-of-sight per candidate |
| Knowledge | handler work only when observations resolve (phase 5); prune is O(entries) |

Supersession is cheap and total: a new order replaces the whole
committed plan (`MovementInterrupted{kSuperseded}`), re-expanding from
the character's current position — no residual per-turn work survives.

## The installer and the setup recipe

`installSimulationSystems(Scheduler&)` makes the canonical order
executable rather than conventional: four `addSystem` calls in the
documented sequence — which, by SIM-004's registration-order semantics,
*are* the order. It registers systems and nothing else: no
`installKnowledge` (a world-level bus subscription with its own
precondition), no tasks, no time. Call it **once per scheduler**;
double-installing duplicates systems (the `addSystem` posture — caller
discipline, not policed).

```
WorldState world(seed);              // seeded world
installKnowledge(world);             // once per world, before first resolve
Scheduler scheduler;                 // fixed step, default 1 s
installSimulationSystems(scheduler); // the canonical order
// ... author rooms, spawn characters, issue orders ...
scheduler.step(world);               // the canonical turn
```

## Boundaries

- **No scheduler changes.** The canonical order is a registration
  concern; SIM-004's five phases, registration-order semantics and
  next-step rules already host it. Phase 1 stays the no-op extension
  point SIM-065 reserved — no snapshot machinery is added: the ordering
  plus the phase-5 deferral *is* the consistency guarantee in M1.
- **M2 decision systems** will join the list as their tickets land:
  generation (`generatePersonalObjectives`, SIM-020) joined after the
  belief prune — it reads each agent's own state, own *fresh* beliefs and
  own holdings only, writes only to that agent's set and the world's
  candidate pool, and walks agents in ascending token order. Because
  belief installation lives in phase 5, generation sees beliefs one turn
  old — the one-turn belief lag it inherits is an open question for
  SIM-028 (accept it, or extend the scheduler with a deliberate
  mid-step resolution point). Scoring, selection and the rest of the
  decision pipeline (SIM-021 onward) join in the same way. Execution
  (`updateActions`, SIM-027) has joined the list — second, directly after
  movement, so it consumes finalized movement facts and publishes no
  observations ([action-execution.md](action-execution.md)). Recorded in
  the proposals §5.1, not decided here.
- **No new events, types or constants.** The ticket's surface is a
  function and a documented order.
- **Editor:** `SimSession` keeps its perception-only stepping; adopting
  the installer is the deferred editor-observation issue.

## References

- Ticket: [#16 — SIM-016](https://github.com/ajare/barricade/issues/16)
- Proposal and decisions: `docs/proposals/sim-016-turn-and-time-resolution.md`
- Tests: `tests/test_simulation.cpp` (tag `[simulation]`)
- Related: [scheduler.md](scheduler.md) (the step lifecycle this fills),
  [movement.md](movement.md) (the first canonical system),
  [perception.md](perception.md) (the second),
  [knowledge.md](knowledge.md) (the third, plus the phase-5 installer),
  [orders.md](orders.md) (issue-time orders the turns consume),
  `CONTEXT.md` (Turn glossary)