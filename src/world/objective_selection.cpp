// SIM-023: Objective decision selection implementation. See
// objective_selection.hpp for the decision space, the switching policy
// and the commit contract.
//
// The selector is pure (no world in its signature); the commit and chain
// compositions take WorldState& and execute through the manager's rules —
// the manager holds no selection reference (the one-directional include,
// proposal §3.1).

#include "barricade/world/objective_selection.hpp"

#include "barricade/world/objective_candidates.hpp"
#include "barricade/world/world_state.hpp"

namespace barricade {

namespace {

/// Sentinel: "no incumbent found" — the incumbent is located by the
/// entry's slot field (never by position: the suspended-primary case
/// makes held[0] unreliable), so a scan miss is the no-incumbent state.
constexpr std::size_t kNoIncumbent = static_cast<std::size_t>(-1);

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

SelectionDecision runDecisionSelection(WorldState &world, CharacterId agent,
                                       const EvaluationTerms &evalTerms,
                                       const SelectionTerms &selTerms) {
  // The chain, in fixed order (proposal §3.7): the sweep runs FIRST so
  // collection snapshots what remains (SIM-021's collect-then-end
  // discipline, one step earlier in the chain); then collect → score →
  // select → commit. Per agent only — the world-wide sweep walk and the
  // reconsider cadence stay SIM-028's.
  sweepInvalidObjectives(world, agent);
  const ObjectiveCandidateSet set = collectObjectiveCandidates(world, agent);
  const ObjectiveScoreSet scored = scoreObjectiveSet(set, evalTerms);
  const SelectionDecision decision = selectObjective(set, scored, selTerms);
  commitSelection(world, agent, decision);
  return decision;
}

} // namespace barricade