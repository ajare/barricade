// SIM-023: Objective decision selection implementation. See
// objective_selection.hpp for the decision space, the switching policy
// and the commit contract.
//
// The selector is pure (no world in its signature); the commit and chain
// compositions take WorldState& and execute through the manager's rules —
// the manager holds no selection reference (the one-directional include,
// proposal §3.1).

#include "barricade/world/objective_selection.hpp"

#include "barricade/world/character.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/world_state.hpp"

#include <algorithm>
#include <variant>

namespace barricade {

namespace {

/// Sentinel: "no incumbent found" — the incumbent is located by the
/// entry's slot field (never by position: the suspended-primary case
/// makes held[0] unreliable), so a scan miss is the no-incumbent state.
constexpr std::size_t kNoIncumbent = static_cast<std::size_t>(-1);

// ---------------------------------------------------------------------------
// SIM-029: the traced chain's record assembly helpers (D3/D4)
// ---------------------------------------------------------------------------

/// The agent's current holding ids, slot order (primary, then secondaries
/// in insertion order — the manager's documented determinism facts) — the
/// sweep-diff snapshot. Deterministic and cascade-immune by construction
/// (the diff is over id sets, not entries).
std::vector<ObjectiveId> heldIds(const WorldState &world, CharacterId agent) {
  std::vector<ObjectiveId> ids;
  const ObjectiveSet *set = world.objectives().findSet(world, agent);
  if (set == nullptr) {
    return ids;
  }
  if (set->primary.has_value()) {
    ids.push_back(set->primary->instance.id);
  }
  for (const std::optional<ObjectiveEntry> &secondary : set->secondaries) {
    if (secondary.has_value()) {
      ids.push_back(secondary->instance.id);
    }
  }
  return ids;
}

/// The agent's relationship toward a candidate's target (SIM-036 D5).
///
/// Relationships are directed pairs (SIM-035 D3/D4), so the decision
/// context's \c towardTarget input is resolved per candidate: an
/// \c EntityTarget's agent reads through \c findRelationship (SIM-035's
/// fail-safe pair query — absent pair, dead target, garbage token all
/// answer null, and absence *is* neutral); every other target payload is
/// neutral unconditionally (there is no social state toward a room, a
/// point or an area). Fail-closed to \c Relationship::neutral() at every
/// miss — the value is passed into the choosing path by owner ruling;
/// SIM-037's affinity arithmetic reads it (a neutral value pulls 0, so
/// every miss stays bit-identical).
Relationship relationshipTowardTarget(const WorldState &world, CharacterId agent,
                                      const ObjectiveTarget &target) {
  if (const EntityTarget *entity = std::get_if<EntityTarget>(&target)) {
    if (const Relationship *rel = findRelationship(world, agent,
                                                    entity->entity)) {
      return *rel;
    }
  }
  return Relationship::neutral();
}

/// The set's evaluated entries — the identity half of the pipeline record's
/// mirror: held first in slot order, then generated in production order
/// (set order verbatim, the SIM-022 mirror contract).
std::vector<EvaluatedEntry>
evaluatedEntries(const ObjectiveCandidateSet &set) {
  std::vector<EvaluatedEntry> entries;
  entries.reserve(set.held.size() + set.generated.size());
  for (const ObjectiveEntry &entry : set.held) {
    entries.push_back(
        EvaluatedEntry{false, entry.instance.id, entry.slot, std::nullopt});
  }
  for (const ObjectiveCandidate &candidate : set.generated) {
    entries.push_back(
        EvaluatedEntry{true, std::nullopt, std::nullopt, candidate});
  }
  return entries;
}

/// The scored set flattened to the evaluated order (held, then generated) —
/// index-aligned by construction (SIM-022's mirror contract, set order
/// preserved verbatim on both halves).
std::vector<UtilityScore> flattenedScores(const ObjectiveScoreSet &scored) {
  std::vector<UtilityScore> scores;
  scores.reserve(scored.held.size() + scored.generated.size());
  scores.insert(scores.end(), scored.held.begin(), scored.held.end());
  scores.insert(scores.end(), scored.generated.begin(),
                scored.generated.end());
  return scores;
}

/// The same-type suppression list — SIM-023 §3.6's policy predicate (a
/// generated candidate whose \c definition.type matches an eligible held
/// entry's type is excluded from the challenger pool), re-applied at this
/// composition tier: the set's held entries are eligible by construction
/// (collection is the gate), so the derivation is exact, and the pure
/// selector is not instrumented. Order: generated production order, first
/// matching held entry.
std::vector<SuppressedCandidate>
deriveSuppressions(const ObjectiveCandidateSet &set) {
  std::vector<SuppressedCandidate> out;
  for (const ObjectiveCandidate &candidate : set.generated) {
    for (const ObjectiveEntry &entry : set.held) {
      if (candidate.definition.type == entry.instance.definition.type) {
        out.push_back(SuppressedCandidate{candidate, entry.instance.id});
        break;
      }
    }
  }
  return out;
}

} // namespace

SelectionDecision selectObjective(const ObjectiveCandidateSet &set,
                                  const ObjectiveScoreSet &scored,
                                  const SelectionTerms &terms) noexcept {
  SelectionDecision decision{};
  decision.reason = SelectionReason::kNoCandidates;
  decision.margin = terms.switchMargin;

  // Fail-closed mirror guard (SIM-022's contract, defensively enforced —
  // selection is the first zipping consumer): a misaligned pair has no
  // decision context, and decides nothing. The safe direction: an empty
  // decision is kNoCandidates, which commits to nothing and publishes
  // nothing.
  if (scored.held.size() != set.held.size() ||
      scored.generated.size() != set.generated.size()) {
    return decision;
  }

  // The incumbent: the held entry with slot == kPrimary, located by its
  // slot field (§3.3 — never by position). Fail-closed: no kPrimary-slot
  // entry (empty held, or a suspended occupant filtered out by
  // collection) → no incumbent. Two kPrimary entries are structurally
  // impossible through the manager; the scan takes the first if one ever
  // appeared — unreachable, stated.
  std::size_t incumbentIndex = kNoIncumbent;
  for (std::size_t i = 0; i < set.held.size(); ++i) {
    if (set.held[i].slot == ObjectiveSlot::kPrimary) {
      incumbentIndex = i;
      break;
    }
  }
  const bool hasIncumbent = incumbentIndex != kNoIncumbent;
  if (hasIncumbent) {
    decision.incumbent = set.held[incumbentIndex].instance.id;
    decision.incumbentTotal = scored.held[incumbentIndex].total;
  }

  // The best challenger: one pass in scan order — held (slot order,
  // minus the incumbent) then generated (production order), after
  // same-type suppression — keeping the FIRST strict maximum. Strict >
  // makes ties fall to the earliest entry (equivalent to total desc,
  // index asc: a total order with no sort, D3), and since the incumbent
  // is held and scanned first among held, a tie with it falls to the
  // incumbent — stickiness structural, not a special case.
  bool haveChallenger = false;
  bool challengerIsHeld = false;
  std::size_t challengerHeldIndex = 0;
  std::size_t challengerGeneratedIndex = 0;
  float challengerTotal = 0.0f;

  for (std::size_t i = 0; i < set.held.size(); ++i) {
    if (i == incumbentIndex) {
      continue; // the incumbent competes via the margin, not as a challenger
    }
    if (!haveChallenger || scored.held[i].total > challengerTotal) {
      haveChallenger = true;
      challengerIsHeld = true;
      challengerHeldIndex = i;
      challengerTotal = scored.held[i].total;
    }
  }

  for (std::size_t i = 0; i < set.generated.size(); ++i) {
    // Same-type suppression (SIM-021's deferred policy, D4): a generated
    // candidate whose type matches an eligible held entry is declined
    // before ranking — it never wins, however high it scores. Suppression
    // reads the set only (the decision context); the suspended-holding
    // gap is recorded (proposal §3.6).
    const ObjectiveType type = set.generated[i].definition.type;
    bool suppressed = false;
    for (const ObjectiveEntry &held : set.held) {
      if (held.instance.definition.type == type) {
        suppressed = true;
        break;
      }
    }
    if (suppressed) {
      continue;
    }
    if (!haveChallenger || scored.generated[i].total > challengerTotal) {
      haveChallenger = true;
      challengerIsHeld = false;
      challengerGeneratedIndex = i;
      challengerTotal = scored.generated[i].total;
    }
  }

  if (!haveChallenger) {
    // No challenger: the incumbent retains (its id and total ride the
    // record — the retain is a decision with a reason), or — with no
    // incumbent either (empty set, or every generated candidate
    // suppressed) — the decision is kNoCandidates (already set).
    if (hasIncumbent) {
      decision.reason = SelectionReason::kRetainPrimary;
      decision.winner = decision.incumbent;
    }
    return decision;
  }

  decision.challengerTotal = challengerTotal;

  if (!hasIncumbent) {
    // No eligible incumbent: nothing to be sticky about — the best
    // challenger wins unconditionally (the suspended-primary occupant is
    // the live path that reaches this; SIM-019's auto-promotion makes
    // the empty-primary-slot case rare in practice).
    if (challengerIsHeld) {
      decision.reason = SelectionReason::kPromoteHeld;
      decision.winner = set.held[challengerHeldIndex].instance.id;
    } else {
      decision.reason = SelectionReason::kCommitNew;
      decision.challenger = set.generated[challengerGeneratedIndex];
    }
    return decision;
  }

  // The comparison (D2): strict > over incumbent + margin. A single
  // float addition per decision — deterministic. A non-finite margin
  // makes the comparison false (fail-closed toward commitment, §3.11);
  // ties and within-margin flips retain.
  if (challengerTotal > decision.incumbentTotal + terms.switchMargin) {
    if (challengerIsHeld) {
      decision.reason = SelectionReason::kPromoteHeld;
      decision.winner = set.held[challengerHeldIndex].instance.id;
    } else {
      decision.reason = SelectionReason::kReplacePrimary;
      decision.challenger = set.generated[challengerGeneratedIndex];
    }
  } else {
    decision.reason = SelectionReason::kRetainPrimary;
    decision.winner = decision.incumbent;
  }
  return decision;
}

SelectionCommitResult commitSelection(WorldState &world, CharacterId agent,
                                      const SelectionDecision &decision) {
  // The paths, fixed by reason (§3.7). Every failure mode — a manager
  // rejection or a malformed record — maps to kFailed with NO event
  // published: the manager's rejections publish nothing, and a decision
  // that did not happen is not recorded as having happened. Agent
  // liveness is the manager's check, not re-run here (insert validates
  // the owner; replace/promote inherit the dead-owner filtering — one
  // check, in the place that owns it).
  switch (decision.reason) {
  case SelectionReason::kNoCandidates:
    return SelectionCommitResult::kNoCandidates;

  case SelectionReason::kRetainPrimary: {
    if (!decision.winner.has_value()) {
      return SelectionCommitResult::kFailed; // malformed record — fail closed
    }
    // The retain is the decision the ticket asks to record ("the reason
    // for switching or remaining committed"): published, no state change.
    world.events().publish(
        ObjectiveSelected{*decision.winner, decision.reason});
    return SelectionCommitResult::kRetained;
  }

  case SelectionReason::kCommitNew: {
    if (!decision.challenger.has_value()) {
      return SelectionCommitResult::kFailed; // malformed record — fail closed
    }
    // The conversion (SIM-019 D3, SIM-020 §5.1): the committed generated
    // candidate carries ITS OWN explicit (rule-table) priority; no score
    // touches it and no new number is authored. Source stays kInternal.
    ObjectiveId out;
    const ObjectiveInsertResult inserted = world.objectives().insertObjective(
        world, agent, decision.challenger->definition,
        decision.challenger->target, ObjectiveSource::kInternal,
        decision.challenger->priority, out);
    if (inserted != ObjectiveInsertResult::kInserted) {
      return SelectionCommitResult::kFailed; // e.g. kSlotsFull (a full set
                                             // with a suspended primary
                                             // occupant), bad target/priority
    }
    // The payload id is the NEWLY ISSUED one: issuance happened inside
    // insertObjective, before this publishes.
    world.events().publish(ObjectiveSelected{out, decision.reason});
    return SelectionCommitResult::kCommitted;
  }

  case SelectionReason::kReplacePrimary: {
    if (!decision.challenger.has_value() || !decision.incumbent.has_value()) {
      return SelectionCommitResult::kFailed; // malformed record — fail closed
    }
    // Make-before-break (SIM-019 D6): the new instance is created,
    // validated and published BEFORE the displaced is ended; a failed
    // replacement changes nothing. Event order on success:
    // ObjectiveStarted (new) → ObjectiveAbandoned{displaced,
    // kSuperseded} (old) → ObjectiveSelected (this).
    ObjectiveId out;
    const ObjectiveReplaceResult replaced = world.objectives().replaceObjective(
        world, *decision.incumbent, decision.challenger->definition,
        decision.challenger->target, ObjectiveSource::kInternal,
        decision.challenger->priority, out);
    if (replaced != ObjectiveReplaceResult::kReplaced) {
      return SelectionCommitResult::kFailed; // stale id, bad target/priority
    }
    world.events().publish(ObjectiveSelected{out, decision.reason});
    return SelectionCommitResult::kCommitted;
  }

  case SelectionReason::kPromoteHeld: {
    if (!decision.winner.has_value()) {
      return SelectionCommitResult::kFailed; // malformed record — fail closed
    }
    // The slot movement (SIM-023 D5): fill or swap, no lifecycle event
    // of its own (the slot-movement policy); the decision event is the
    // record. A stale id or a left-kActive entry rejects here
    // (kUnknownObjective / kWrongStatus) → kFailed, nothing published.
    const ObjectiveHoldResult promoted =
        world.objectives().promoteObjective(world, *decision.winner);
    if (promoted != ObjectiveHoldResult::kApplied) {
      return SelectionCommitResult::kFailed;
    }
    world.events().publish(ObjectiveSelected{*decision.winner, decision.reason});
    return SelectionCommitResult::kCommitted;
  }
  }
  // Garbage reason: fail closed (the closed enum makes this unreachable
  // from selectObjective; the guard costs one branch).
  return SelectionCommitResult::kFailed;
}

SelectionDiagnostics runDecisionSelectionTraced(
    WorldState &world, CharacterId agent, const EvaluationTerms &evalTerms,
    const SelectionTerms &selTerms) {
  // The chain, in fixed order (proposal §3.7): the sweep runs FIRST so
  // collection snapshots what remains (SIM-021's collect-then-end
  // discipline, one step earlier in the chain); then collect → score →
  // select → commit. Per agent only — the world-wide sweep walk and the
  // reconsider cadence stay SIM-028's. SIM-029: the record is assembled
  // from the intermediates the chain already holds — nothing is recomputed,
  // nothing is re-derived, and the pure layers are not instrumented.
  //
  // The sweep diff (SIM-029 D4): ids present before the sweep minus ids
  // present after it — the holdings the pre-collection step ended. The
  // *reason* rides the existing record channel (each ending publishes
  // ObjectiveAbandoned::kTargetInvalid — SIM-026's differential); the
  // record correlates by objective id.
  const std::vector<ObjectiveId> beforeSweep = heldIds(world, agent);
  sweepInvalidObjectives(world, agent);
  const std::vector<ObjectiveId> afterSweep = heldIds(world, agent);
  std::vector<ObjectiveId> sweptInvalid;
  for (const ObjectiveId id : beforeSweep) {
    if (std::find(afterSweep.begin(), afterSweep.end(), id) ==
        afterSweep.end()) {
      sweptInvalid.push_back(id);
    }
  }

  const CollectionResult collected =
      collectObjectiveCandidatesDetailed(world, agent);
  // SIM-033's seam + SIM-036's extension + SIM-037's completion: the
  // chain tier resolves the agent-state half of the decision context from
  // the world — fear (fail-closed 0.0f where the component cannot be
  // resolved), the authored attribute set (neutral where it cannot be
  // resolved, the attributeFractionsOf/findAttributeSet doctrine), the
  // authored personality (SIM-037: neutral on a miss — the
  // findPersonalityDefinition posture) and the physical condition (SIM-037:
  // healthy on a miss — scoring is preference, not permission, so an
  // unresolvable condition modulates nothing while the executor's
  // permission gate stays fail-closed independently) — and supplies it as
  // the scorer's agent context: the scorer still sees values only (SIM-022's
  // boundary untouched). The neutral context reproduces the pre-SIM-033
  // chain bit-identically (fear 0, neutral attribute set, neutral
  // personality, healthy condition).
  EvaluationContext context{fearFraction(world, agent)};
  if (const AttributeSet *attributes = findAttributeSet(world, agent)) {
    context.attributes = *attributes;
  }
  if (const PersonalityDefinition *personality =
          findPersonalityDefinition(world, agent)) {
    context.personality = *personality;
  }
  if (const PhysicalCondition *condition =
          findPhysicalCondition(world, agent)) {
    context.condition = *condition;
  }
  // SIM-036 D5 (owner ruling): the relationship field is **per-candidate**
  // — relationships are directed pairs (SIM-035 D3/D4), so the honest
  // input is "the agent's relationship toward this candidate's target",
  // not a per-agent aggregate. The chain therefore scores through the
  // existing per-candidate entry point in a mirror-preserving loop (held
  // slots first, then generated production order — exactly the shape
  // scoreObjectiveSet produces; the determinism facts survive). SIM-037:
  // the affinity arithmetic reads the field, and the resolved values are
  // captured into the pipeline record's towardTargets vector (index-aligned
  // with the evaluated entries and the scores — the mirror contract once
  // more).
  ObjectiveScoreSet scored;
  std::vector<Relationship> towardTargets;
  scored.held.reserve(collected.set.held.size());
  scored.generated.reserve(collected.set.generated.size());
  towardTargets.reserve(collected.set.held.size() +
                        collected.set.generated.size());
  for (const ObjectiveEntry &entry : collected.set.held) {
    EvaluationContext candidate = context;
    candidate.towardTarget =
        relationshipTowardTarget(world, agent, entry.instance.target);
    towardTargets.push_back(candidate.towardTarget);
    scored.held.push_back(scoreObjective(entry, evalTerms, candidate));
  }
  for (const ObjectiveCandidate &candidate : collected.set.generated) {
    EvaluationContext perCandidate = context;
    perCandidate.towardTarget =
        relationshipTowardTarget(world, agent, candidate.target);
    towardTargets.push_back(perCandidate.towardTarget);
    scored.generated.push_back(scoreObjective(candidate, evalTerms, perCandidate));
  }
  const std::vector<SuppressedCandidate> suppressed =
      deriveSuppressions(collected.set);
  const SelectionDecision decision =
      selectObjective(collected.set, scored, selTerms);
  // The commit's outcome rides the record: a rejected commit (the direct
  // tier's full set — kSlotsFull) must not be claimed as kCommitNew with
  // no trace (bug hunt round 2, F1).
  const SelectionCommitResult commit = commitSelection(world, agent, decision);

  SelectionDiagnostics diagnostics;
  diagnostics.collection.sweptInvalid = std::move(sweptInvalid);
  diagnostics.collection.evaluated = evaluatedEntries(collected.set);
  diagnostics.collection.excludedHeld = std::move(collected.excludedHeld);
  diagnostics.collection.excludedGenerated =
      std::move(collected.excludedGenerated);
  diagnostics.scores = flattenedScores(scored);
  diagnostics.context = context;
  diagnostics.towardTargets = std::move(towardTargets);
  diagnostics.suppressed = std::move(suppressed);
  diagnostics.decision = decision;
  diagnostics.commit = commit;
  return diagnostics;
}

SelectionDecision runDecisionSelection(WorldState &world, CharacterId agent,
                                       const EvaluationTerms &evalTerms,
                                       const SelectionTerms &selTerms) {
  // SIM-029: delegation — the chain lives in the traced form; this entry
  // takes the decision. Bit-identical behaviour (the shipped selection
  // tests pin it untouched).
  return runDecisionSelectionTraced(world, agent, evalTerms, selTerms).decision;
}

} // namespace barricade