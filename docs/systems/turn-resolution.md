# Turn and time resolution

SIM-016 (M1 — Core simulation, the last M1 ticket) integrates movement,
perception and instruction execution under consistent simulation timing.
SIM-028 grows the list to the full decision pipeline. It answers the
question every system header defers here: *in what order do the systems
run each turn, and why is that order fair?* The answer is one function —
`installSimulationSystems` — and the model below.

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

Phase 4 of the step lifecycle (the system update) runs the ten installed
systems in the canonical order:

| Phase | What runs | Fairness role |
|---|---|---|
| 1. Snapshot preparation | no-op (reserved for SIM-065 — untouched) | — |
| 2. Time advancement | `WorldState::advance(stepSize())` | — |
| 3. Scheduled work | due one-shot tasks — e.g. an order issued here | the committed intention is selected and planned by *this* turn's decision loop |
| 4. System update | **`updateMovement` → `updateActions` → `updatePerception` → `resolveObservations` → `updateKnowledge` → `updateFear` → `updateGroupFear` → `generatePersonalObjectives` → `generateThreatObjectives` → `runDecisionLoop`** | see below |
| 5. Event resolution | `EventBus::resolve()` — the action executor's stamps and the decision loop's discards deliver here | the turn's remaining events resolve after every phase-4 system |

Two timeline properties:

- **Phase-3 visibility.** A scheduled task that issues an order in phase
  3 commits the intention before phase 4 runs, so this turn's decision
  loop selects and plans it — the intention is live the same turn. Its
  first action step starts the *next* turn: the decision phase writes
  decision state, never world state, so engage and execution do not
  share a turn (the one-turn engage→execute lag, SIM-028 D1 — the
  documented rhythm of the model).
- **Install-before-prune.** `resolveObservations` installs the turn's
  fresh observations as belief — stamped with the current step's time —
  before `updateKnowledge` prunes fully-stale entries, so a just-installed
  fresh entry is never pruned in the turn it arrived.

## Why this order is the fairness mechanism

The ticket requires that one character's update order grant no other
character unfair access to newly generated information. The guarantee is
structural, in nine points:

1. **Movement completes before any observation is sampled.** Every
   position write, door crossing and arrival of the turn is final before
   `updatePerception` reads anything: every observer samples the *same*
   final world state; nobody observes a half-updated turn.
2. **Perception is read-only, so observer order is unobservable.**
   Perception never mutates world or agent state — it only publishes.
   Observers cannot influence each other's detections within a turn, and
   the ascending-token processing order is a determinism rule, not a
   fairness lever.
3. **Belief installation follows all perception.** `resolveObservations`
   (system 4) installs an agent's knowledge of an observation only after
   every perception run (system 3) finished. No agent's *beliefs* can
   feed another agent's *perception* in the same turn (and perception
   never reads `KnowledgeBase` anyway — the non-omniscience boundary
   enforces it twice over).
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
7. **The decision phase reads finalized facts and writes decision state
   only.** `runDecisionLoop` (SIM-028) runs last in phase 4, after
   movement, execution, perception, knowledge and generation — so its
   selection and planning read the turn's *finalized* positions, door
   states and movement outcomes, and its output feeds selection the same
   turn (generate → decide needs no extra beat). It writes objectives,
   plans and enqueued events — never world state that perception samples,
   and never an observation or a belief — so SIM-016's fairness argument
   extends unchanged. Agents walk in ascending token order (the SIM-012
   rule, explicit sort) and every agent's plan sees the same physical
   snapshot.
8. **Psychological recovery is self-contained per agent.** `updateFear`
   (SIM-033) runs after knowledge and before the group system, reading only
   the processed agent's own psychology state and its own authored layers —
   no cross-agent reads, and it writes nothing perception samples (fear is
   decision-side state, read back only by the *same* agent's evaluation).
   Recovery is unconditional and constant per turn, so the order agents
   recover in is unobservable to any other agent within a turn: the
   ascending-token walk is a determinism rule, not a fairness lever.
9. **Group influence is computed from a frozen snapshot.** `updateGroupFear`
   (SIM-034) is the one cross-agent system in phase 4: it reads nearby
   characters' fear, bravery and position to propagate and reassure. But it
   collects every character's state into a frozen snapshot before computing
   any influence, so a turn's writes never feed the same turn's reads — fear
   diffuses one hop per turn, and the outcome is invariant to processing
   order. Processing order is therefore a determinism rule for the writes,
   not a fairness lever: no agent gains an advantage by being processed
   earlier, and no cascade runs through a chain within a turn.

Candidates considered and dismissed: an earlier-processed observer sees
more (no — point 2); an observer sees a mover's stale position (no —
point 1); a door left open mid-update helps another character (no —
point 5); fresh knowledge biases another's detection (no — point 3);
re-plans change others' routes (no — re-plans are per-character,
triggered only by that character's own leg/crossing infeasibility);
execution biases perception (no — it publishes no observations, point 6);
the decision loop biases perception (no — it writes decision state only,
point 7); fear recovery leaks an advantage to an earlier-processed agent
(no — self-contained per agent, point 8); group influence cascades through
a chain within a turn (no — frozen snapshot, point 9).

## Orders across turns

An order is **not** decomposed into turns. At issue time it commits an
intention — a `kMoveToLocation` objective toward the target room
([orders.md](orders.md)); the decision pipeline then plans it and the
move action carries it out. The movement itself is still consumed
against a per-turn distance budget (`kDefaultMovementSpeed × stepSize` =
1.0 m per turn at defaults) — but the budget belongs to the movement
layer, not the order channel:

```
Order MoveToRoom{D}, character in room A, route A→B→C→D (3 edges = 3 doors)
  └─ committed intention: objective kMoveToLocation{RoomTarget{D}}
       └─ decision pipeline: plan → move action → route committed to movement
            legs/crossings: leg(A) → crossing(d1) → leg(B) → crossing(d2)
                            → leg(C) → crossing(d3)
```

One leg per room traversed, one crossing per door. A doorway crossing
costs a fixed 2 × `kDoorwayClearance` = 0.5 m; legs cost what their
geometry costs (~1–10 m in the 10×10 m fixture rooms). So the three-door
trip costs 1.5 m of doors plus its legs — roughly **15–25 turns** once
movement starts: *door count sets the floor, path length sets the
duration*. Turn count ≈ ⌈total metres ÷ budget per turn⌉, plus the
decision pipeline's cadence (intention committed one turn, plan next,
first action the turn after — SIM-028 D1), with the caveat that a
crossing paid mid-turn leaves the character parked at the waypoint until
the next turn finishes it.

**Per-agent work per turn:**

| Agent state | Work in a turn |
|---|---|
| Idle | **zero** — movement skips non-moving agents (perception still samples them) |
| Moving | **O(1)** — countdown against the current leg/crossing, waypoint flips. Route length does not change per-turn work; it changes how many turns the order occupies |
| Moving, blocked crossing or infeasible leg | the one non-O(1) case: a reactive re-plan (`findPath`, deterministic Dijkstra) — only on failure, never routine |
| Perceiving | O(observables) per observer per turn — range + line-of-sight per candidate |
| Knowledge | handler work only when observations resolve (`resolveObservations`, system 4); prune is O(entries) |

Supersession is cheap and total: a new move order replaces the in-flight
intention (the displaced objective abandons `kSuperseded`;
`MovementInterrupted{kSuperseded}` stops the old walk), and the pipeline
re-plans from the character's current position — no residual per-turn
work survives.

## The installer and the setup recipe

`installSimulationSystems(Scheduler&)` makes the canonical order
executable rather than conventional: nine `addSystem` calls in the
documented sequence — which, by SIM-004's registration-order semantics,
*are* the order. It registers systems and nothing else: no world-level
bus subscriptions, no tasks, no time. Call it **once per scheduler**;
double-installing duplicates systems (the `addSystem` posture — caller
discipline, not policed).

The world-level installs have their own once-per-world, before-first-
resolve preconditions and are **not** part of the scheduler recipe —
the full setup is:

```
WorldState world(seed);              // seeded world
installKnowledge(world);             // once per world, before first resolve
installActionExecutor(world);        // movement-outcome stamps (SIM-027)
installDecisionLoop(world);          // objective-end -> discardPlan (SIM-028)
Scheduler scheduler;                 // fixed step, default 1 s
installSimulationSystems(scheduler); // the canonical order (ten systems)
// ... author rooms, spawn characters, issue orders ...
scheduler.step(world);               // the canonical turn
```

Without the executor's stamps a delegated action's movement outcome is
never stamped and its record waits forever — and the decision loop's
reconciliation defers an objective's completion while a record is in
flight, so a missing stamp install silently freezes objective
completion. The three installs are one recipe, not three options.

## Boundaries

- **No scheduler changes.** The canonical order is a registration
  concern; SIM-004's five phases, registration-order semantics and
  next-step rules already host it. Phase 1 stays the no-op extension
  point SIM-065 reserved — no snapshot machinery is added: the ordering
  (belief installation after every perception run) *is* the consistency
  guarantee.
- **The M2 decision pipeline has joined the list** (SIM-028): generation
  (`generatePersonalObjectives`, SIM-020, and its threat half
  `generateThreatObjectives`, SIM-042) runs after `resolveObservations`
  and the belief prune — each reads its own agents' state, own *fresh*
  beliefs and own holdings only, writes only to those agents' sets and the
  world's candidate pool, and walks agents in ascending token order — and
  the decision loop (`runDecisionLoop`, SIM-028) runs last, tenth. The
  former one-turn belief lag is **gone**: `resolveObservations` (system 4)
  installs this turn's observations as belief before generation runs, so
  both act on the turn's own resolution. (The one-turn engage→execute lag
  remains — SIM-028 D1.) Execution (`updateActions`, SIM-027) sits second,
  directly after movement, so it consumes finalized movement facts and
  publishes no observations
  ([action-execution.md](action-execution.md)); the decision loop's
  composition is [decision-loop.md](decision-loop.md).
- **No new events, types or constants.** The ticket's surface is a
  function and a documented order.
- **Editor:** `SimSession` runs the canonical pipeline — its apply
  installs the world-level subscribers and `installSimulationSystems`,
  so its Step turns adopt the decision loop automatically (SIM-028 D12);
  see [blueprint-editor.md](blueprint-editor.md).

## References

- Ticket: [#16 — SIM-016](https://github.com/ajare/barricade/issues/16);
  SIM-028 (the six-system expansion)
- Proposals: `docs/proposals/sim-016-turn-and-time-resolution.md`;
  `docs/proposals/sim-028-integration.md`
- Tests: `tests/test_simulation.cpp` (tag `[simulation]`)
- Related: [scheduler.md](scheduler.md) (the step lifecycle this fills),
  [movement.md](movement.md) (the first canonical system),
  [action-execution.md](action-execution.md) (the second),
  [perception.md](perception.md) (the third),
  [knowledge.md](knowledge.md) (the belief installer `resolveObservations` and the prune),
  [orders.md](orders.md) (issue-time intentions the turns execute),
  [decision-loop.md](decision-loop.md) (the seventh — the composition),
  `CONTEXT.md` (Turn glossary)