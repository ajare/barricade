// SIM-021: Objective candidate generation — the evaluation set. See
// objective_candidates.hpp for the public surface and the design decisions
// (D1-D6), docs/proposals/sim-021-objective-candidate-generation.md for the
// rationale, and docs/systems/objectives.md for the high-level concept doc.

#include "barricade/world/objective_candidates.hpp"

#include "barricade/world/character.hpp"
#include "barricade/world/communication.hpp"
#include "barricade/world/objective_instance.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/world_state.hpp"

#include <optional>
#include <vector>

namespace barricade {

namespace {

/// One slot's entry, filtered (and its exclusion recorded) and copied into
/// \c out's held vector — the collection's per-slot step.
///
/// The two filters, in the documented order (proposal §3.3): eligibility is
/// the one comparison SIM-019 D9 named ("a named predicate would hide it"),
/// then world validity (SIM-018's query — invalid entries are excluded here
/// and ended by the sweep, D3). Terminal instances cannot be held at all
/// (the holding invariant), so the status check is exactly the eligibility
/// rule; it is written as the positive test rather than a negative one for
/// the same reason.
///
/// SIM-029: an exclusion is recorded alongside the filter — the holding by
/// value, the filter reason, and the validity verdict when the filter was
/// validity. The filter predicates and their order are unchanged; the plain
/// entry delegates to the detailed walk and takes the set, so the recorded
/// exclusions cannot drift from the filters (one walk, two outputs).
void considerHeldSlotDetailed(const WorldState &world,
                              const std::optional<ObjectiveEntry> &slotEntry,
                              ObjectiveCandidateSet &out,
                              std::vector<ExcludedHeld> &excluded) {
  if (!slotEntry.has_value()) {
    return;
  }
  const ObjectiveEntry &entry = *slotEntry;
  if (entry.instance.status != ObjectiveStatus::kActive) {
    // Not eligible (SIM-019 D9): suspended is set aside, not a candidate.
    excluded.push_back(
        ExcludedHeld{entry, CollectionFilterReason::kSuspended, std::nullopt});
    return;
  }
  const ObjectiveValidity validity = checkObjectiveValidity(world, entry.instance);
  if (validity != ObjectiveValidity::kValid) {
    // Invalid target: excluded here, ended by the sweep (D3). The verdict
    // rides the exclusion (SIM-029 — AC2's constraint class).
    excluded.push_back(
        ExcludedHeld{entry, CollectionFilterReason::kTargetInvalid, validity});
    return;
  }
  out.held.push_back(entry); // A copy — the set is a snapshot (§3.2).
}

/// One slot's entry, validity-checked and its id collected if invalid — the
/// sweep's pass-1 step.
///
/// Scope (D2): every non-terminal status. The holding invariant means
/// terminal instances are never held, so the status test is belt-and-braces
/// — it documents the scope and fails closed if the invariant ever changes.
void considerSweepSlot(const WorldState &world,
                       const std::optional<ObjectiveEntry> &slotEntry,
                       std::vector<ObjectiveId> &invalid) {
  if (!slotEntry.has_value()) {
    return;
  }
  const ObjectiveEntry &entry = *slotEntry;
  if (entry.instance.status != ObjectiveStatus::kActive &&
      entry.instance.status != ObjectiveStatus::kSuspended) {
    return; // Unreachable under the holding invariant — fail closed anyway.
  }
  if (checkObjectiveValidity(world, entry.instance) !=
      ObjectiveValidity::kValid) {
    invalid.push_back(entry.instance.id);
  }
}

} // namespace

ObjectiveCandidateSet collectObjectiveCandidates(const WorldState &world,
                                                 AgentId agent) {
  // SIM-029: the plain entry delegates — one filter walk, two outputs. The
  // set half is bit-identical to the pre-delegation implementation (the
  // shipped collection tests pin it untouched).
  return collectObjectiveCandidatesDetailed(world, agent).set;
}

CollectionResult collectObjectiveCandidatesDetailed(const WorldState &world,
                                                    AgentId agent) {
  CollectionResult result;
  ObjectiveCandidateSet &set = result.set;

  // The held half: eligible ∧ world-valid, slot order (primary, then the
  // secondaries in insertion order — the manager's documented determinism
  // facts). findSet is owner-liveness filtered (SIM-019 D12): null for
  // invalid, dead or unknown agents, and for a live agent holding nothing —
  // all three answer with the empty set, never an error. Exclusions are
  // recorded in the same walk (SIM-029).
  const ObjectiveSet *heldSet = world.objectives().findSet(world, agent);
  if (heldSet != nullptr) {
    considerHeldSlotDetailed(world, heldSet->primary, set,
                             result.excludedHeld);
    for (const std::optional<ObjectiveEntry> &secondary :
         heldSet->secondaries) {
      considerHeldSlotDetailed(world, secondary, set, result.excludedHeld);
    }
  }

  // The generated half: premise holds, pool production order. The pool
  // query is liveness filtered too (SIM-020 D8); the entries are copies
  // taken inside the documented read window — the set never aliases pool
  // storage and outlives the next generation run unchanged (§3.2).
  // No re-dedup: same-type suppression is generation's contract (SIM-020
  // D2), not this layer's (proposal §5). SIM-029: a failed premise is
  // recorded (the candidate by value) — the filter's behaviour is unchanged.
  const std::vector<ObjectiveCandidate> *pool =
      findGeneratedCandidates(world, agent);
  if (pool != nullptr) {
    for (const ObjectiveCandidate &candidate : *pool) {
      if (rulePremiseHolds(world, agent, candidate)) {
        set.generated.push_back(candidate);
      } else {
        result.excludedGenerated.push_back(
            ExcludedGenerated{candidate, CollectionFilterReason::kPremiseFails});
      }
    }
  }

  // The requested half (SIM-047): pending external proposals — live
  // proposals whose premises still hold (D8), broadcast to the nearby
  // (owner ruling Q2). The source is the world's pending-request store;
  // the candidates land in the same live-proposals vector (CONTEXT.md's
  // collection contract: "active holdings plus live proposals whose
  // premises still hold" — generated candidates and external proposals
  // are both live proposals), in store append order. The filters: the
  // requester is another live character, in the agent's room (D9's
  // same-room reach), whose request premise still holds (the v1
  // kRequestHelp premise: the requester's condition still fails the
  // shipped action-feasibility rule). A failed premise is recorded
  // exactly as the pool's (kPremiseFails — the proposal's premise no
  // longer holds); the provenance is the kCount sentinel — an external
  // proposal is not a generation-rule candidate (owner ruling Q1: the
  // request surface is not a rule-table row), and rulePremiseHolds is
  // never called on it (its premise is checked here, against the
  // requester's current state).
  const AgentState *selfState = findAgent(world, agent);
  if (selfState != nullptr) {
    for (const RequestProposal &proposal : world.pendingRequests().all()) {
      if (proposal.requester == EntityId(agent)) {
        continue; // Self: a help request is never its own candidate.
      }
      // The candidate's shape, built once per proposal (the definition
      // and priority ride the request kind's table row — requestRuleFor
      // is the bounds-safe read: a corrupted store answers the first
      // row, never an out-of-range index).
      const RequestRule &rule = requestRuleFor(proposal.kind);
      ObjectiveCandidate candidate;
      candidate.definition = rule.definition;
      candidate.target = EntityTarget{proposal.requester};
      candidate.priority = rule.priority;
      candidate.rule = GenerationRuleId::kCount; // external provenance

      bool admitted = true;
      if (findCharacter(world, CharacterId(proposal.requester.raw())) ==
          nullptr) {
        admitted = false; // Requester destroyed or invalid: dead proposal.
      } else {
        const AgentState *requesterState = findAgent(world, proposal.requester);
        if (requesterState == nullptr ||
            requesterState->room != selfState->room) {
          admitted = false; // Not live or not nearby (D9).
        } else {
          if (!conditionIndicatesNeed(
                  findPhysicalCondition(world, proposal.requester))) {
            admitted = false; // The premise resolved: the request no
                              // longer holds.
          }
        }
      }
      if (admitted) {
        set.generated.push_back(candidate);
      } else {
        result.excludedGenerated.push_back(
            ExcludedGenerated{candidate,
                              CollectionFilterReason::kPremiseFails});
      }
    }
  }

  return result;
}

void sweepInvalidObjectives(WorldState &world, AgentId agent) {
  // Pass 1: collect the invalid ids, slot order (deterministic). findSet is
  // owner-liveness filtered: null for invalid, dead or foreign agents, and
  // for a live agent holding nothing — all no-ops here.
  std::vector<ObjectiveId> invalid;
  const ObjectiveSet *heldSet = world.objectives().findSet(world, agent);
  if (heldSet == nullptr) {
    return;
  }
  considerSweepSlot(world, heldSet->primary, invalid);
  for (const std::optional<ObjectiveEntry> &secondary :
       heldSet->secondaries) {
    considerSweepSlot(world, secondary, invalid);
  }

  // Pass 2: end each through the manager's wrappers — the instance
  // transition, the ObjectiveAbandoned event, the erase-on-empty and the
  // auto-promotion cascade all come from the manager (SIM-019 §5.1's
  // composition). Collect-then-end (proposal §3.6): the cascade re-slots
  // entries when a primary empties, so a live mutating walk could skip or
  // re-process; the id list makes the pass cascade-immune. Wrapper
  // rejections here are unreachable — the ids were read from this set
  // moments ago, nothing mutated in between (single-threaded), and the
  // fail-safe posture leaves them unhandled by design.
  for (const ObjectiveId id : invalid) {
    world.objectives().abandonObjective(
        world, id, ObjectiveAbandonReason::kTargetInvalid);
  }
}

} // namespace barricade