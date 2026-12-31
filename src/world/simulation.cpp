// SIM-016: Turn and time resolution — the canonical simulation update
// sequence. See simulation.hpp for the turn model and the fairness
// argument; the design decisions (R1-R2, D1-D6) live in
// docs/proposals/sim-016-turn-and-time-resolution.md, and the
// high-level concept doc in docs/systems/turn-resolution.md.

#include "barricade/world/simulation.hpp"

#include "barricade/world/action_executor.hpp"
#include "barricade/world/communication.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective_generation.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/scheduler.hpp"
#include "barricade/world/threat_objectives.hpp"

namespace barricade {

void installSimulationSystems(Scheduler &scheduler) {
  // The canonical order, in one place (D1). Registration order is
  // execution order (SIM-004): these addSystem calls *are* the canonical
  // turn sequence — no priority mechanism, no scheduler change (D4).
  //
  // 1. Movement first: every position write, door crossing and arrival
  //    of the turn is final before any observation is sampled, so every
  //    observer of the turn samples the same consistent state.
  scheduler.addSystem(updateMovement);
  // 2. Action execution second (SIM-027): the executor starts, progresses
  //    and clears actions against the **finalized** movement facts — every
  //    arrival and interruption of the turn is already published (phase 4's
  //    first system), so the movement-outcome stamps the executor consumes
  //    are this turn's, and the executor's own world writes (startMovement,
  //    door transitions, cancelMovement) cannot leak into the perception
  //    sampling that follows. It writes no state any later system reads as
  //    an observation (its progress writes and plan-ledger calls are the
  //    decision chain's, not the world's), so the fairness argument extends
  //    unchanged (simulation.hpp).
  scheduler.addSystem(updateActions);
  // 3. Perception third: read-only over the final world state;
  //    publishes ObservationMade events (enqueues only — SIM-005).
  scheduler.addSystem(updatePerception);
  // 4. Belief installation fourth: resolve this turn's ObservationMade
  //    events now (event_bus.hpp's resolveType — observations only), so
  //    installKnowledge's handler installs them as belief before generation
  //    and the decision loop read them. The one-turn belief lag is gone:
  //    generation acts on the turn's own perceptions. Belief still exists
  //    only after every perception run of the turn finished (perception
  //    publishes, this resolves), so beliefs still cannot feed another
  //    agent's perception within a turn (fairness point 3). The other event
  //    classes stay queued for phase 5 — the action stamps and plan
  //    discards keep their delivery timing.
  scheduler.addSystem(resolveObservations);
  // 5. Knowledge prune fifth: time-driven housekeeping over beliefs — the
  //    ones resolveObservations installed earlier this turn plus previous
  //    turns'. Pruning fully-stale entries is independent of installation;
  //    it runs after it so a just-installed (fresh) entry is never pruned
  //    in the same turn it arrived.
  scheduler.addSystem(updateKnowledge);
  // 6. Fear recovery sixth (SIM-033): the psychology module's system —
  //    every live character's fear decays one turn's recovery (modulated
  //    by bravery and emotional stability), routed through the module's
  //    single write path. Own-state-only reads and writes, ascending
  //    token order: the fairness argument extends unchanged. It runs
  //    after the belief prune so psychology is refreshed on the turn's
  //    finalised facts, current before every consumer later in the turn
  //    (the decision loop reads the fear fraction at selection).
  scheduler.addSystem(updateFear);
  // 7. Group influence seventh (SIM-034): the psychology module's group
  //    system — nearby characters' fear propagates and bravery reassures, in
  //    one frozen-snapshot pass that writes one aggregated delta per agent.
  //    It runs right after recovery, so the social layer acts on the turn's
  //    finalised positions and post-recovery fear, and every consumer later
  //    in the turn reads fear that is both recovered and socially updated.
  //    The snapshot makes the result token-order-invariant and cascade-free:
  //    influence is computed from start-of-pass values, so no agent's write
  //    leaks into the same turn's reads and processing order grants no
  //    advantage (the fairness argument extends — simulation.hpp).
  scheduler.addSystem(updateGroupFear);
  // 8. Communication eighth (SIM-047): the information share pass and
  //    the request publication — a snapshot system in SIM-034's shape.
  //    Runs after this turn's belief installation (resolveObservations)
  //    and the fear passes, and before generation: it reads the finalized
  //    beliefs, and the message-derived beliefs it installs (the pass
  //    resolves its own ObservationMade deliveries — the D2 cascade bound,
  //    one pass per turn) feed generation and the decision loop later in
  //    the same turn. Ascending token order; no randomness consumed; the
  //    fairness argument extends unchanged.
  scheduler.addSystem(updateCommunication);
  // 9. Generation ninth (SIM-020): the first producer — self-generated
  //    objectives. Reads each agent's own state, own fresh beliefs and own
  //    holdings only; writes only to the generating agent's set and the
  //    world's candidate pool; ascending token order. Runs after the belief
  //    prune and after resolveObservations, so it acts on **this turn's**
  //    resolution (the one-turn belief lag is gone); its commits'
  //    ObjectiveStarted events deliver in phase 5, like every other event.
  // The per-agent entry point (the editor's Generate button) shares the
  // name as an overload; a bare function name is ambiguous between the
  // two, so the registration names the world-wide form explicitly.
  scheduler.addSystem(
      [](WorldState &world) { generatePersonalObjectives(world); });
  // 10. Threat generation tenth (SIM-042): the threat half of the producer
  //    — every live threat proposes, dedups and commits (or pools) its
  //    self-generated objectives, ascending token order, after the
  //    world-wide personal run. Reads each threat's own definition, own
  //    state, own fresh beliefs and own holdings only; writes only to that
  //    threat's set and its own pool entry (the scoped reset — never the
  //    whole pool). SIM-043 ships the threat decision chain, so committed
  //    threat objectives are no longer inert: the decision loop (system
  //    11) selects, plans and reconciles them through the same
  //    agent-scoped chain as characters.
  scheduler.addSystem(generateThreatObjectives);
  // 11. Decision loop eleventh (SIM-028): the integration — the per-agent unit
  //    of work (selection + reconciliation) that connects the whole M2
  //    decision pipeline. It runs last in phase 4 so it reads the turn's
  //    finalized facts (positions, door states and movement outcomes after
  //    updateMovement and updateActions) and feeds on the current turn's
  //    generation output; it writes only decision state (objectives, plans,
  //    enqueued events), never world state that perception samples, so the
  //    fairness argument extends unchanged. Ascending token order; one
  //    agent at a time (principle 9's snapshot fairness). A plan engaged
  //    here starts its first step next turn (the one-turn engage→execute
  //    lag — simulation.hpp).
  scheduler.addSystem(runDecisionLoop);
}

} // namespace barricade