#pragma once

/// \file
/// \brief Threat objective generation: where a threat's self-generated
/// wants come from (SIM-042).
///
/// \par What this is
/// The threat half of the generation layer. SIM-020 shipped the
/// discipline — the rule table, the produce → dedup → commit-or-pool
/// path, the hand-off pool — typed on characters; SIM-042 widens the
/// owner domain to \c AgentId (objective_generation.hpp's SIM-042
/// paragraph) and adds the four threat rules: pursue, investigate
/// disturbance, search last-known location, guard location. SIM-044
/// appends the attack and retreat rules (the module's rule bodies grow
/// to six); SIM-045 appends the search and hide rules (the bodies grow
/// to eight). This module owns the threat side of that split: the walk,
/// the kind-scoped dispatcher, the rule bodies and the system entry. The shared
/// commit step (\c commitGeneratedCandidates) is composed, not
/// duplicated — the discipline is shared, the rule sets are not
/// (sim-042 proposal D2).
///
/// \par What the rules read
/// Each rule reads exactly three things, all the generating threat's own
/// (the SIM-020 D5 boundary, extended to threats): its
/// \c ThreatDefinition (the capability gates and the preference scales —
/// authored data, never world state, via \c findThreatDefinition), its
/// \c AgentState (its own room, via \c findAgent), and its own \c
/// KnowledgeBase (freshness-gated beliefs via \c findKnownEntity's
/// container, heard disturbances via \c recentHearings). It never reads
/// another agent's knowledge, never a target's authoritative position
/// (\c findAgent on a target is a liveness check only — SIM-041's
/// consumer contract, recorded in knowledge.md's boundaries), never the
/// perception system directly.
///
/// \par The rules (sim-042 proposal D3; SIM-044 appends the attack and
/// retreat pair; SIM-045 appends the search and hide pair)
/// \code
/// kPursueTarget            — fresh belief, live character, believed
///                             HERE   → kFollow    (priority 0.7)
/// kInvestigateDisturbance  — a hearing within the retention window
///                             → kInvestigate at the most recent
///                               heard point       (priority 0.6)
/// kSearchLastKnown         — fresh belief, live character, believed
///                             ELSEWHERE, canSearch
///                             → kInvestigate at the last-known
///                               position          (priority 0.5)
/// kGuardLocation           — no fresh belief about any live
///                             character, canGuard
///                             → kStay (hold position)  (priority 0.3)
/// kAttackTarget            — fresh belief, live character, believed
///                             HERE, canAttack
///                             → kAttack (strike)  (priority 0.9)
/// kRetreatTarget           — the pending-withdrawal record present,
///                             canRetreat
///                             → kRetreat (withdraw) (priority 1.0)
/// kSearchHidden            — fresh belief, live character, believed
///                             HERE, lastObserved older than
///                             kSearchSightGap, canSearch
///                             → kSearchArea at the
///                               last-known position  (priority 0.8)
/// kHideSelf                — no fresh belief about any live
///                             character, not already concealed,
///                             canHide
///                             → kHide (lurk)       (priority 0.35)
/// \endcode
/// "Approach detected character" is absorbed by \c kPursueTarget (the
/// same knowledge fact, the same output — proposal D3.1); retreat landed
/// whole with SIM-044 (Q1-A — its trigger is the attack resolution's
/// pending-withdrawal record, which only exists once attacks exist); the
/// SIM-020-era hide deferral resolved with SIM-045 (\c canHide got its
/// consumer — \c kHideSelf). The
/// pursue-vs-search discriminator is the **room** the belief places the
/// character in, not the belief's age: \c updateKnowledge prunes
/// fully-stale entries before generation runs in the same turn, so every
/// surviving belief is fresh (proposal D3.2's correction to SIM-041
/// D4's assumption); \c factIsStale remains the rules' freshness gate,
/// load-bearing when per-fact windows diverge. SIM-045 adds a second,
/// finer discriminator — the belief's \c lastObserved age against the
/// unobserved gap (\c kSearchSightGap): a fresh belief about a
/// character believed HERE that has gone unobserved past the gap is the
/// hidden case (\c kSearchHidden), while the same belief observed within
/// the gap is the visible case (\c kPursueTarget / \c kAttackTarget).
///
/// \par Determinism
/// Inherited discipline, applied: the threat walk is a sorted token list
/// (the SIM-012 rule), the belief scan iterates \c std::map key order,
/// dispatch is fixed table order, multi-candidate selection is the
/// lowest entity token, "most recent" hearing is the delivery-order
/// tail, and no randomness is consumed anywhere. Two identical worlds +
/// the same step sequence produce bit-identical holdings, pool contents
/// and event streams (pinned by the two-run test).
///
/// \par Scope boundaries
/// This module **generates**: no selection, no planning, no movement, no
/// sweep for threats. Committed threat objectives are consumed by the
/// decision loop's chain since SIM-043 (the same agent-scoped chain as
/// characters — the inert gap SIM-042 D6 named is closed); this header
/// stays generation-only (the include list makes it so — it cannot name a
/// scoring, plan, action or scheduler type). No diagnostics (the store is
/// character-keyed; a threat's work runs unrecorded). No per-threat
/// generation overload (the first-consumer rule — no threat editor surface
/// exists).

#include "barricade/core/time.hpp"
#include "barricade/world/objective_generation.hpp"

namespace barricade {

class WorldState; ///< The system entry takes it by reference only.

// ---------------------------------------------------------------------------
// SIM-045's isolated constant
// ---------------------------------------------------------------------------

/// \brief The unobserved gap: how old the target's most recent
/// observation must be before the threat searches instead of pursuing.
///
/// The \c kSearchHidden rule's trigger gate (SIM-045 D8): the entry's
/// \c lastObserved older than this gap → the threat has lost sight of
/// the target → the search owns the case; observed within the gap → the
/// visible case belongs to pursue/attack. The age comparison mirrors
/// \c factIsStale's posture verbatim (\c (now − lastObserved) > window —
/// "older than" is strictly past).
///
/// **Gameplay placeholder** (SIM-045 D8, flagged): the shipped
/// belief-freshness constant is \c 2 simulation seconds — isolated here,
/// one edit point, SIM-063 owns the final tuning. Shared between the
/// rule body (threat_objectives.cpp) and the premise re-check
/// (objective_generation.cpp — the collection-time re-measurement must
/// read the SAME constant; the two consumers are one trigger's two
/// measurement points, D8's recorded edge).
inline constexpr SimDuration kSearchSightGap{2};

/// \brief The per-turn threat generation system: every live threat
/// proposes, dedups and commits (or pools) its self-generated objectives.
///
/// A \c SimTask (\c void(WorldState&)), registered in phase 4 after \c
/// generatePersonalObjectives and before \c runDecisionLoop (canonical
/// order #9, SIM-042). Per run: every live threat (\c ThreatState view)
/// is processed once in ascending token order (the SIM-012 rule); each
/// threat's pool entry is rebuilt at its turn (the scoped D3 reset — the
/// threat run never clears the whole pool, which belongs to the
/// world-wide personal run and reaps dead threats' stale entries in the
/// meantime, hidden by \c findGeneratedCandidates' liveness filter); the
/// threat rules run over the threat's own definition, state and
/// beliefs; survivors commit through \c commitGeneratedCandidates — the
/// shared step — with \c ObjectiveSource::kInternal and the
/// preference-scaled priority. \c kSlotsFull candidates land in the pool.
///
/// The only events a run causes are the instance layer's \c
/// ObjectiveStarted for committed candidates (D6 — generation publishes
/// nothing of its own). Fail-safe throughout: a dead or component-less
/// threat contributes nothing and changes nothing; the function never
/// throws.
void generateThreatObjectives(WorldState &world);

} // namespace barricade