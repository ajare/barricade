#pragma once

/// \file
/// \brief Turn and time resolution: the canonical simulation update
/// sequence (SIM-016).
///
/// \par What this is
/// The turn model's public surface: one function, \c
/// installSimulationSystems, which registers the simulation's systems in
/// their canonical order. A **turn** is one fixed simulation step (one
/// successful \c Scheduler::step()): the unit in which time advances
/// uniformly and every agent acts against the same consistent snapshot
/// (CONTEXT.md, *Turn*). The module is a registration seam, not a state
/// holder and not a new system: it changes nothing about how movement,
/// perception or knowledge behave — it defines, in one documented and
/// executable place, *in what order they run each turn* and *why that
/// order is fair*.
///
/// \par The canonical order
/// Phase 4 of the step lifecycle (system update) runs, in this order:
/// 1. \c updateMovement (SIM-012) — every moving agent consumes its
///    movement budget for the turn; positions, door crossings and
///    arrivals are final for the turn when it returns. SIM-048: each
///    agent whose position changed emits one footstep sound at its
///    post-consumption position (stealth-modulated range; a still agent
///    is silent — D9's recorded sub-ruling).
/// 2. \c updateActions (SIM-027) — the executor starts, progresses and
///    clears actions against the **finalized** movement facts: every
///    arrival and interruption of the turn is already published, so the
///    movement-outcome stamps the executor consumes are this turn's. Its
///    own world writes (\c startMovement, door transitions,
///    \c cancelMovement) and its decision-chain calls (\c advanceStep /
///    \c failPlan / progress) are not observations, so nothing it does can
///    leak into the perception sampling that follows. SIM-048: successful
///    door transitions and resolved attacks (hit or miss) also emit sound
///    records (kDoor/kImpact at the actor's/attacker's position) —
///    published directly by the sound module and resolved by \c
///    resolveObservations below, like the share pass's records.
/// 3. \c updatePerception (SIM-013) — every observer samples the
///    post-movement world and publishes \c ObservationMade events.
/// 4. \c resolveObservations (SIM-014) — this turn's \c ObservationMade
///    events are resolved (event_bus.hpp's \c resolveType — observations
///    only), so \c installKnowledge's handler installs them as belief
///    before generation and the decision loop read them. The former
///    one-turn belief lag is gone: generation acts on the turn's own
///    perceptions. The action executor's stamps and the decision loop's
///    discards are **not** resolved here — they stay in phase 5.
/// 5. \c updateKnowledge (SIM-014) — fully-stale belief entries are
///    pruned. Runs after installation, so a just-installed (fresh) entry
///    is never pruned in the turn it arrived.
/// 6. \c updateFear (SIM-033) — the recovery tick: every live character's
///    fear decays one turn's recovery (the pure rule modulated by bravery
///    and emotional stability), routed through the psychology module's
///    single write path. It reads and writes the processed agent's own
///    state only, in ascending token order — the fairness argument extends
///    unchanged — and runs after the belief prune so psychology is
///    refreshed on the turn's finalised facts, current before every
///    consumer later in the turn (the group system follows at 7; the
///    decision loop reads the fear fraction at selection).
/// 7. \c updateGroupFear (SIM-034) — the group system: nearby characters'
///    fear propagates and bravery reassures, in one frozen-snapshot pass
///    that writes one aggregated delta per agent through the single write
///    path. It runs right after recovery, so the social layer acts on the
///    turn's finalised positions and post-recovery fear. The snapshot makes
///    the result token-order-invariant and cascade-free — influence is
///    computed from start-of-pass values, so no agent's write leaks into the
///    same turn's reads and processing order grants no advantage. It writes
///    only each agent's own psychology.
/// 8. \c updateCommunication (SIM-047) — the information share pass and
///    the request publication: a frozen-snapshot pass in SIM-034's shape.
///    It reads this turn's installed beliefs, evaluates the per-recipient
///    share gate over each nearby pair, publishes the admitted contents as
///    message-derived observation records (resolving them mid-phase — the
///    D2 cascade bound, one pass per turn), records every gate evaluation
///    in decision diagnostics, nudges receivers' fear on admitted danger
///    warnings, and publishes justified help requests into the world's
///    pending store. SIM-048: each sender whose gate admitted content also
///    emits one voice sound at its position (kVoice — volume is the dial;
///    the voice records resolve through the same mid-phase self-resolve). It
///    runs after the belief installation and the fear
///    passes and before generation, so message-derived beliefs feed
///    generation and the decision loop in the same turn; ascending token
///    order, no randomness consumed, the fairness argument extends
///    unchanged.
/// 9. \c generatePersonalObjectives (SIM-020) — the first producer: every
///    live character proposes, dedups and commits (or pools) its
///    self-generated objectives. Fairness follows the same rules — each
///    agent's generation reads its own state, own fresh beliefs and own
///    holdings only, writes only to that agent's set and the world's
///    candidate pool, and agents are processed in ascending token order;
///    no agent's generation can observe or influence another's. It runs
///    after the belief prune and after \c resolveObservations, so it acts
///    on **this turn's** resolution (the one-turn belief lag is gone).
/// 10. \c generateThreatObjectives (SIM-042) — the threat half of the
///    producer: every live threat proposes, dedups and commits (or pools)
///    its self-generated objectives through the shared commit step.
///    Fairness follows the same rules — each threat's generation reads its
///    own definition, own state, own fresh beliefs and own holdings only,
///    writes only to that threat's set and its own pool entry, and threats
///    are processed in ascending token order; no agent's generation can
///    observe or influence another's. It runs after \c
///    generatePersonalObjectives (the world-wide run's whole-pool clear
///    belongs to it; the threat run uses only the scoped reset) and after
///    the belief prune and \c resolveObservations, so it acts on **this
///    turn's** resolution. The threat decision chain is not shipped yet
///    (SIM-043): committed threat objectives are inert until then.
/// 11. \c runDecisionLoop (SIM-028) — the integration: every live
///    character's unit of work (selection + reconciliation), ascending
///    token order. It runs last in phase 4 so it reads the turn's
///    **finalized** facts (positions, door states and movement outcomes
///    after \c updateMovement and \c updateActions) and feeds on the
///    current turn's generation output; it writes only decision state
///    (objectives, plans, enqueued events), never world state that
///    perception samples, so the fairness argument extends unchanged. A
///    plan engaged here starts its first step **next turn** — the
///    one-turn engage→execute lag.
/// Belief *installation* is \c resolveObservations (system 4): it resolves
/// only \c ObservationMade, after every perception run of the turn has
/// finished, through \c installKnowledge's bus handler — the same handler
/// phase 5 would have run, just one phase earlier and scoped to
/// observations. The action executor's three stamping handlers (SIM-027
/// D8) and the decision loop's two discard handlers (SIM-028 D8) are still
/// delivered in phase 5 (event resolution), untouched. Phase 1 (snapshot
/// preparation) stays the no-op extension point SIM-004 reserved for
/// SIM-065 (replay); this ticket adds no snapshot machinery.
///
/// \par Why this order is the fairness mechanism
/// The ticket requires that one character's update order grant no other
/// character unfair access to newly generated information. The guarantee
/// is structural, in five points:
/// 1. **Movement completes before any observation is sampled** — every
///    observer of a turn samples the same final world state; nobody
///    observes a half-updated turn.
/// 2. **Perception is read-only** — it never mutates world or agent
///    state, so observers cannot influence each other's detections
///    within a turn, and the ascending-token processing order is a
///    determinism rule, not a fairness lever.
/// 3. **Belief installation follows all perception** — \c
///    resolveObservations (system 4) makes an agent's knowledge of an
///    observation exist only after every perception run finished; no
///    agent's beliefs can feed another agent's perception in the same turn
///    (and perception never reads \c KnowledgeBase anyway — the
///    non-omniscience boundary enforces it twice over).
/// 4. **Token order everywhere** — systems process entities in ascending
///    token order (the SIM-012 rule), so "processing order" is canonical
///    and reproducible, never create/destroy-dependent.
/// 5. **No cross-agent state reads in movement** — a character's movement
///    reads its own plan, its leg's geometry and door state, never
///    another character; and a crossing always restores the door to the
///    state it found it, so no mid-turn door state leaks an advantage.
///
/// \par Orders across turns
/// An order is **not** decomposed into turns. At issue time it becomes a
/// distance-budget plan (SIM-012's legs and crossings, committed once by
/// \c startMovement) consumed against a per-turn movement budget (\c
/// kDefaultMovementSpeed × step size) over successive turns: a doorway
/// crossing costs a fixed 2 × \c kDoorwayClearance metres, legs cost what
/// their geometry costs, and door count sets the floor while path length
/// sets the duration. Per-turn work for a moving agent is O(1) regardless
/// of route length — the lone exception being a reactive re-plan,
/// triggered only by that agent's own infeasible leg or blocked crossing.
/// The worked example lives in docs/systems/turn-resolution.md.
///
/// \par The setup recipe
/// The installer is scheduler-only by design: the world-level bus
/// subscriptions (\c installKnowledge, \c installActionExecutor and \c
/// installDecisionLoop) have their own precondition (once per world, before
/// the first resolve), so the documented recipe is:
/// \code
/// WorldState world(seed);              // seeded world
/// installKnowledge(world);             // once per world, before first resolve
/// installActionExecutor(world);        // once per world, before first resolve
/// installDecisionLoop(world);          // once per world, before first resolve
/// Scheduler scheduler;                 // fixed step, default 1 s
/// installSimulationSystems(scheduler); // the canonical order
/// // ... author rooms, spawn characters, issue orders ...
/// scheduler.step(world);               // the canonical turn
/// \endcode
///
/// \par Determinism
/// Nothing new is introduced: the canonical order is fixed, all eleven
/// systems are already deterministic (ascending token order, fixed-order
/// float arithmetic, no randomness), and the phase semantics are
/// SIM-004's. The same setup and the same input sequence yield
/// bit-identical positions, beliefs, holdings and event streams.
///
/// \par Scope boundaries
/// Install once per scheduler: double-installing duplicates systems (the
/// \c addSystem posture — the list is not a set), and \c updatePerception
/// run twice per turn would publish twice. No variable time slices, no
/// agent initiative, no per-turn action scripting (the M1 turn model is
/// fixed-step and uniform). As of SIM-043 the decision loop and the other
/// acting systems walk **every agent kind** (characters and threats merge
/// into the one token-ordered walk); the canonical order is unchanged — no
/// new system. See docs/systems/turn-resolution.md and
/// docs/systems/decision-loop.md.

namespace barricade {

class Scheduler; ///< The installer below takes it by reference only.

/// \brief Register the canonical simulation systems, in canonical order.
///
/// Calls \c Scheduler::addSystem for \c updateMovement, \c updateActions, \c
/// updatePerception, \c resolveObservations, \c updateKnowledge, \c updateFear,
/// \c updateGroupFear, \c generatePersonalObjectives, \c
/// generateThreatObjectives and \c runDecisionLoop, in that order — which, by
/// SIM-004's registration-order semantics, *is* the canonical order: movement
/// completes before any observation is sampled, the action executor runs
/// against the finalized movement facts, perception samples the final world,
/// \c resolveObservations installs this turn's observations as belief, the
/// knowledge prune runs, fear recovers, group influence propagates, generation
/// reads this turn's resolution and commits, the decision loop selects, plans
/// and reconciles against the finalized facts, and the turn's remaining events
/// resolve (phase 5), where the action executor's handlers stamp the in-flight
/// records and the decision loop's handlers discard orphaned plans. See the
/// file-level documentation for the fairness argument.
///
/// The function registers systems and nothing else: it does not call \c
/// installKnowledge, \c installActionExecutor or \c installDecisionLoop
/// (world-level concerns with their own precondition), does not schedule
/// tasks, does not touch time and registers no other work. Call it **once
/// per scheduler**; double-installing duplicates the systems (the \c
/// addSystem posture — caller discipline, documented, not policed).
///
/// Does not throw and has no failure mode: registration cannot fail.
void installSimulationSystems(Scheduler &scheduler);

} // namespace barricade