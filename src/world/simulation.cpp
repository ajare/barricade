// SIM-016: Turn and time resolution — the canonical simulation update
// sequence. See simulation.hpp for the turn model and the fairness
// argument; the design decisions (R1-R2, D1-D6) live in
// docs/proposals/sim-016-turn-and-time-resolution.md, and the
// high-level concept doc in docs/systems/turn-resolution.md.

#include "barricade/world/simulation.hpp"

#include "barricade/world/action_executor.hpp"
#include "barricade/world/decision_loop.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/objective_generation.hpp"
#include "barricade/world/perception.hpp"
#include "barricade/world/scheduler.hpp"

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
  // 4. Knowledge prune fourth: time-driven housekeeping over beliefs
  //    installed by previous turns' resolutions. Belief *installation*
  //    is not registered here — it is installKnowledge's bus handler,
  //    delivered in phase 5 (event resolution), after every perception
  //    run of the turn has finished: no agent's beliefs can feed
  //    another agent's perception within a turn (fairness point 3).
  scheduler.addSystem(updateKnowledge);
  // 5. Generation fifth (SIM-020): the first producer — self-generated
  //    objectives. Reads each agent's own state, own fresh beliefs and own
  //    holdings only; writes only to the generating agent's set and the
  //    world's candidate pool; ascending token order. Runs after the belief
  //    prune, so it acts on last turn's resolution (the documented
  //    one-turn belief lag); its commits' ObjectiveStarted events deliver
  //    in phase 5, like every other event.
  // The per-agent entry point (the editor's Generate button) shares the
  // name as an overload; a bare function name is ambiguous between the
  // two, so the registration names the world-wide form explicitly.
  scheduler.addSystem(
      [](WorldState &world) { generatePersonalObjectives(world); });
  // 6. Decision loop sixth (SIM-028): the integration — the per-agent unit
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