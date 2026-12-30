// SIM-042: Threat objective generation — where a threat's self-generated
// wants come from. See threat_objectives.hpp for the public surface and the
// design decisions (D1-D6 of the ticket), docs/proposals/
// sim-042-threat-objectives.md for the rationale, and
// docs/systems/objectives.md for the high-level concept doc.

#include "barricade/world/threat_objectives.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/character.hpp" // findAgent, findCharacter
#include "barricade/world/concealment.hpp" // findConcealment (SIM-045)
#include "barricade/world/knowledge.hpp" // knowledge queries
#include "barricade/world/threat.hpp"    // findThreatDefinition, ThreatState
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace barricade {
namespace {

// ---------------------------------------------------------------------------
// Enumeration (the characterTokens / knowledgeHolders precedent)
// ---------------------------------------------------------------------------

/// Every live threat as an entity token, in ascending order.
///
/// The SIM-012 determinism rule: entt's iteration order depends on the
/// create/destroy history, so every walk that could ever become observable
/// sorts explicitly. \c ThreatState is the threat-ness marker — every
/// threat carries it (spawn-attached, the Senses/KnowledgeBase precedent);
/// the view cannot silently widen to characters or other kinds.
std::vector<EntityId> threatTokens(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<EntityId> out;
  auto view = registry.view<ThreatState>();
  for (const entt::entity entity : view) {
    out.push_back(EntityRegistry::tokenFromEntt(entity));
  }
  std::sort(out.begin(), out.end());
  return out;
}

// ---------------------------------------------------------------------------
// Preferences (SIM-042 D5): the per-type scale, fail-closed to neutral
// ---------------------------------------------------------------------------

/// The definition's priority scale for \c type — 1.0 for a non-finite
/// entry (the scoring normaliser's posture: a NaN scale must never poison
/// a committed priority). The index bound is unreachable (the array is
/// indexed by \c kObjectiveTypeCount); fail-closed anyway.
float objectiveScale(const ThreatDefinition &def, ObjectiveType type) {
  const std::size_t index = static_cast<std::size_t>(type);
  if (index >= def.properties.objectives.priorityScale.size()) {
    return 1.0f;
  }
  const float scale = def.properties.objectives.priorityScale[index];
  return std::isfinite(scale) ? scale : 1.0f;
}

// ---------------------------------------------------------------------------
// The rules (SIM-042 D3): zero or one candidate each, own knowledge only
// ---------------------------------------------------------------------------

/// Pursue: a fresh belief about a live character believed to be in the
/// threat's own room — \c kFollow on the lowest-token qualifier (the \c
/// std::map key order is the total-order tie-break; the \c
/// kRemainWithGroup posture, extended).
///
/// The target liveness gate is \c findCharacter, not \c findAgent: a
/// threat pursuing or searching for another threat is not authored, and
/// the gate keeps it that way even though threats observe each other (the
/// SIM-040 D11 seam). The belief scan reads the threat's own \c
/// KnowledgeBase only — never the target's authoritative position (SIM-041
/// 's consumer contract): a character that moved after the last
/// observation is still pursued toward where it was believed to be.
void pursueTarget(const WorldState &world, ThreatId threat,
                  std::vector<ObjectiveCandidate> &out) {
  const ThreatDefinition *def = findThreatDefinition(world, threat);
  if (def == nullptr) {
    return; // Fail-closed: no definition, no rules.
  }
  const KnowledgeBase *kb = findKnowledge(world, threat);
  if (kb == nullptr) {
    return; // No knowledge: no beliefs, nothing to pursue.
  }
  const AgentState *self = findAgent(world, threat);
  if (self == nullptr) {
    return; // Defensive: a walked threat always carries AgentState.
  }
  const GenerationRule &rule =
      generationRuleFor(GenerationRuleId::kPursueTarget);
  for (const auto &[token, entry] : kb->known) {
    if (token == EntityId(threat)) {
      continue; // Self: the rule's own semantics exclude it (the
                // perception rules never produce self-records anyway).
    }
    // The CharacterId construction is the raw() domain exit the ids.hpp
    // contract documents: the token came from the threat's own belief
    // index, and the gate asks "is it a live character" — exactly what
    // findCharacter answers.
    if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
      continue; // Not a live character: not a pursuit target.
    }
    // Freshness gate: act on fresh belief only (the SIM-020 D5
    // discipline). kRoom is the trigger fact the same-room split reads;
    // M2's uniform staleness window makes the fact choice moot — a
    // future per-fact window divergence is a revisit point (the
    // kRemainWithGroup case's note, SIM-021 §3.5).
    if (factIsStale(entry, KnowledgeFact::kRoom, world.now())) {
      continue;
    }
    if (entry.lastKnownRoom != self->room) {
      continue; // Believed elsewhere: search's domain, not pursuit's.
    }
    out.push_back(ObjectiveCandidate{
        rule.definition, EntityTarget{token},
        rule.priority * objectiveScale(*def, rule.definition.type),
        GenerationRuleId::kPursueTarget});
    return; // Zero or one: the lowest-token qualifying character.
  }
}

/// Investigate disturbance: a point heard within the retention window —
/// \c kInvestigate at the most recent hearing's position.
///
/// Entity-agnostic: the rule reads the **log** (disturbances are point
/// beliefs — CONTEXT.md's Disturbance term: "where did I hear
/// something?", never "what is where"), so it fires for any heard
/// disturbance whatever the observed entity is. "Most recent" is the
/// delivery-order tail of \c recentHearings' answer — deterministic;
/// within-run time ties resolve to delivery order (the log's own order).
void investigateDisturbance(const WorldState &world, ThreatId threat,
                            std::vector<ObjectiveCandidate> &out) {
  const ThreatDefinition *def = findThreatDefinition(world, threat);
  if (def == nullptr) {
    return;
  }
  const std::vector<Observation> hearings =
      recentHearings(world, threat, world.now());
  if (hearings.empty()) {
    return; // No disturbance within the window.
  }
  const Observation &latest = hearings.back();
  const GenerationRule &rule =
      generationRuleFor(GenerationRuleId::kInvestigateDisturbance);
  out.push_back(ObjectiveCandidate{
      rule.definition, PointTarget{latest.position},
      rule.priority * objectiveScale(*def, rule.definition.type),
      GenerationRuleId::kInvestigateDisturbance});
}

/// Search last-known location: a fresh belief about a live character
/// believed **elsewhere** — \c kInvestigate at that belief's
/// \c lastKnownPosition. Gated \c canSearch (the capability's first
/// reader — SIM-041 §6): unset degrades silently, it does not fail
/// ("permissions, never obligations").
///
/// The trigger is the **room** the belief places the character in, not
/// the belief's age: \c updateKnowledge prunes fully-stale entries before
/// generation runs in the same turn, so every surviving belief is fresh
/// (sim-042 proposal D3.2's correction). \c factIsStale remains the
/// freshness gate — load-bearing when per-fact windows diverge.
void searchLastKnown(const WorldState &world, ThreatId threat,
                     std::vector<ObjectiveCandidate> &out) {
  const ThreatDefinition *def = findThreatDefinition(world, threat);
  if (def == nullptr) {
    return;
  }
  if (!def->properties.capabilities.canSearch) {
    return; // Capability gate: the threat does not search.
  }
  const KnowledgeBase *kb = findKnowledge(world, threat);
  if (kb == nullptr) {
    return;
  }
  const AgentState *self = findAgent(world, threat);
  if (self == nullptr) {
    return; // Defensive.
  }
  const GenerationRule &rule =
      generationRuleFor(GenerationRuleId::kSearchLastKnown);
  for (const auto &[token, entry] : kb->known) {
    if (token == EntityId(threat)) {
      continue; // Self.
    }
    if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
      continue; // Not a live character.
    }
    if (factIsStale(entry, KnowledgeFact::kPosition, world.now())) {
      continue; // Stale: no fresh handle on the position.
    }
    if (entry.lastKnownRoom == self->room) {
      continue; // Believed here: pursue's domain, not search's.
    }
    out.push_back(ObjectiveCandidate{
        rule.definition, PointTarget{entry.lastKnownPosition},
        rule.priority * objectiveScale(*def, rule.definition.type),
        GenerationRuleId::kSearchLastKnown});
    return; // Zero or one: the lowest-token qualifying character.
  }
}

/// Guard location: \c kStay — hold position — when nothing fresher wants
/// the threat. Gated \c canGuard.
///
/// The negative trigger gives guarding complementary semantics: it is
/// what a threat wants **when it has no one to pursue or search for**.
/// A held guard objective survives a later detection (the
/// held/generated asymmetry — a committed want outlives its triggering
/// belief), and generation's dedup keeps the set stable. The location is
/// the threat's current position (sim-042 proposal D4): authored guard
/// points, if SIM-063's archetypes need them, extend the preferences.
void guardLocation(const WorldState &world, ThreatId threat,
                   std::vector<ObjectiveCandidate> &out) {
  const ThreatDefinition *def = findThreatDefinition(world, threat);
  if (def == nullptr) {
    return;
  }
  if (!def->properties.capabilities.canGuard) {
    return; // Capability gate: the threat does not guard.
  }
  const KnowledgeBase *kb = findKnowledge(world, threat);
  if (kb != nullptr) {
    for (const auto &[token, entry] : kb->known) {
      if (token == EntityId(threat)) {
        continue; // Self.
      }
      if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
        continue; // Not a character: beliefs about other threats do not
                  // suppress guarding.
      }
      if (!factIsStale(entry, KnowledgeFact::kRoom, world.now())) {
        return; // A fresh character belief: something fresher wants the
                // threat (pursue/search); guarding stands down.
      }
    }
  }
  // No fresh character belief — or no knowledge base at all, which is
  // trivially no fresh belief (and matches the kGuardLocation premise
  // case): the negative trigger holds, so guard.
  const GenerationRule &rule =
      generationRuleFor(GenerationRuleId::kGuardLocation);
  out.push_back(ObjectiveCandidate{
      rule.definition, StayTarget{},
      rule.priority * objectiveScale(*def, rule.definition.type),
      GenerationRuleId::kGuardLocation});
}

/// Attack: a fresh belief about a live character believed to be in the
/// threat's OWN room — \c kAttack on the lowest-token qualifier. Gated
/// \c canAttack (the capability's reader — SIM-044 D3): unset degrades
/// silently ("permissions, never obligations").
///
/// Mirrors \c pursueTarget's body — the same gates (self-skip, the
/// \c findCharacter target gate, the fresh \c kRoom belief, the
/// same-room check, the lowest-token qualifier, zero or one candidate,
/// own knowledge only) — with two differences: the output is the \c
/// kAttack definition (priority 0.9 — above pursuit's 0.7: a fresh
/// attack target beats following) and the target payload is an \c
/// AttackTarget (the distinct type; \c std::get stays unambiguous).
/// The same-room check is the attack's range: belief at generation,
/// truth re-checked at the executor's start (D2).
void attackTarget(const WorldState &world, ThreatId threat,
                  std::vector<ObjectiveCandidate> &out) {
  const ThreatDefinition *def = findThreatDefinition(world, threat);
  if (def == nullptr) {
    return; // Fail-closed: no definition, no rules.
  }
  if (!def->properties.capabilities.canAttack) {
    return; // Capability gate: the threat does not attack.
  }
  const KnowledgeBase *kb = findKnowledge(world, threat);
  if (kb == nullptr) {
    return; // No knowledge: no beliefs, nothing to attack.
  }
  const AgentState *self = findAgent(world, threat);
  if (self == nullptr) {
    return; // Defensive: a walked threat always carries AgentState.
  }
  const GenerationRule &rule =
      generationRuleFor(GenerationRuleId::kAttackTarget);
  for (const auto &[token, entry] : kb->known) {
    if (token == EntityId(threat)) {
      continue; // Self: the rule's own semantics exclude it.
    }
    // The CharacterId construction is the raw() domain exit the ids.hpp
    // contract documents: the token came from the threat's own belief
    // index, and the gate asks "is it a live character" — a threat
    // attacking another threat is not authored (SIM-042's liveness-gate
    // posture extends).
    if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
      continue; // Not a live character: not an attack target.
    }
    if (factIsStale(entry, KnowledgeFact::kRoom, world.now())) {
      continue; // Freshness gate: act on fresh belief only.
    }
    if (entry.lastKnownRoom != self->room) {
      continue; // Believed elsewhere: not in range (the attack's room).
    }
    out.push_back(ObjectiveCandidate{
        rule.definition, AttackTarget{token},
        rule.priority * objectiveScale(*def, rule.definition.type),
        GenerationRuleId::kAttackTarget});
    return; // Zero or one: the lowest-token qualifying character.
  }
}

/// Retreat (SIM-044 D7, Q1-A): the pending-withdrawal record present —
/// \c kRetreat on the record's target (flee the one it attacked). Gated
/// \c canRetreat; priority 1.0 (above attack's 0.9). SIM-104 retuned the
/// scoring so the post-swing selection commits this retreat — the
/// hit-and-run composes (the threat attacks, then withdraws). The record's
/// gating (below) is what keeps retreat from winning before any attack.
/// SIM-063 owns the final tuning pass.
///
/// The record is ThreatState's (the reserved drawer — set at each attack
/// resolution, overwritten per resolution); the rule reads it through
/// \c findThreat (its own state — the D5 boundary extends: a threat's
/// own runtime state, never another agent's). The target liveness gate
/// mirrors the attack rule's \c findCharacter gate. Consumption is
/// commit-side (the kRetreat objective's commit clears the record —
/// decision_loop.cpp's ObjectiveStarted subscription), so the premise
/// stays consistent across generation and collection.
void retreatTarget(const WorldState &world, ThreatId threat,
                   std::vector<ObjectiveCandidate> &out) {
  const ThreatDefinition *def = findThreatDefinition(world, threat);
  if (def == nullptr) {
    return; // Fail-closed: no definition, no rules.
  }
  if (!def->properties.capabilities.canRetreat) {
    return; // Capability gate: the threat does not retreat.
  }
  const ThreatState *state = findThreat(world, threat);
  if (state == nullptr || !state->retreatFrom.valid()) {
    return; // No pending withdrawal: nothing owed.
  }
  if (findCharacter(world, CharacterId(state->retreatFrom.raw())) == nullptr) {
    return; // The record's target is not a live character.
  }
  const GenerationRule &rule =
      generationRuleFor(GenerationRuleId::kRetreatTarget);
  out.push_back(ObjectiveCandidate{
      rule.definition, RetreatTarget{state->retreatFrom},
      rule.priority * objectiveScale(*def, rule.definition.type),
      GenerationRuleId::kRetreatTarget});
}

/// Search hidden (SIM-045): a fresh belief about a live character
/// believed to be in the threat's OWN room whose most recent observation
/// is older than \c kSearchSightGap — the character has gone unseen —
/// \c kSearchArea at the belief's \c lastKnownPosition. Gated
/// \c canSearch ("permissions, never obligations": unset degrades
/// silently).
///
/// Mirrors \c searchLastKnown's body — the same gates (definition, the
/// capability gate, own knowledge, own state, the self-skip, the
/// \c findCharacter target gate, the freshness gate, the lowest-token
/// qualifier, zero or one candidate, own knowledge only) — with the
/// room check INVERTED (believed HERE — \c searchLastKnown owns the
/// elsewhere case) and the trigger extended with the **unobserved gap**
/// (SIM-045 D8): the entry's \c lastObserved older than \c
/// kSearchSightGap → the threat has lost sight of the target → the
/// search owns the case; pursued/attacked own the visible case. The age
/// comparison mirrors \c factIsStale's posture verbatim (strictly past).
/// The emitted point is the belief's \c lastKnownPosition — the
/// rule's grounding input (the knowledge layer's consumer contract:
/// belief only, never the target's authoritative position, SIM-041).
void searchHidden(const WorldState &world, ThreatId threat,
                  std::vector<ObjectiveCandidate> &out) {
  const ThreatDefinition *def = findThreatDefinition(world, threat);
  if (def == nullptr) {
    return; // Fail-closed: no definition, no rules.
  }
  if (!def->properties.capabilities.canSearch) {
    return; // Capability gate: the threat does not search.
  }
  const KnowledgeBase *kb = findKnowledge(world, threat);
  if (kb == nullptr) {
    return; // No knowledge: no beliefs, nothing to search for.
  }
  const AgentState *self = findAgent(world, threat);
  if (self == nullptr) {
    return; // Defensive: a walked threat always carries AgentState.
  }
  const GenerationRule &rule =
      generationRuleFor(GenerationRuleId::kSearchHidden);
  for (const auto &[token, entry] : kb->known) {
    if (token == EntityId(threat)) {
      continue; // Self.
    }
    if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
      continue; // Not a live character.
    }
    // Freshness gate: act on fresh belief only (the SIM-020 D5
    // discipline) — kRoom is the trigger fact the same-room split reads.
    if (factIsStale(entry, KnowledgeFact::kRoom, world.now())) {
      continue; // Stale: pruned territory, not a search trigger.
    }
    if (entry.lastKnownRoom != self->room) {
      continue; // Believed elsewhere: searchLastKnown's domain.
    }
    // The unobserved-gap gate (SIM-045 D8): the target's most recent
    // observation is this old or older → the threat has lost sight of
    // it → search owns the case; pursue/attack own the visible case
    // (observed within the gap). Strictly-past comparison — the
    // factIsStale posture verbatim.
    if ((world.now() - entry.lastObserved) <= kSearchSightGap) {
      continue; // Observed recently: the visible case.
    }
    out.push_back(ObjectiveCandidate{
        rule.definition, SearchAreaTarget{entry.lastKnownPosition},
        rule.priority * objectiveScale(*def, rule.definition.type),
        GenerationRuleId::kSearchHidden});
    return; // Zero or one: the lowest-token qualifying character.
  }
}

/// Hide self (SIM-045): \c kHide — lurk — when nothing fresher wants
/// the threat and it is not already concealed. Gated \c canHide (the
/// reserved capability's consumer, SIM-039: "The threat may conceal
/// itself (SIM-045)").
///
/// Mirrors \c guardLocation's body — the negative trigger (no fresh
/// character belief — pursue/investigate/search/attack own every fresher
/// case) with the \c canHide gate in place of \c canGuard, plus the
/// **own-concealment gate** (the retreatFrom precedent — the rule reads
/// the threat's OWN state, never another agent's): already concealed →
/// the premise fails, no churn (a hidden threat has nothing to want —
/// the kRetreat record's posture). The kb-null handling mirrors
/// \c guardLocation exactly: no knowledge base is trivially no fresh
/// belief, and the negative trigger holds.
void hideSelf(const WorldState &world, ThreatId threat,
              std::vector<ObjectiveCandidate> &out) {
  const ThreatDefinition *def = findThreatDefinition(world, threat);
  if (def == nullptr) {
    return; // Fail-closed: no definition, no rules.
  }
  if (!def->properties.capabilities.canHide) {
    return; // Capability gate: the threat does not hide.
  }
  // The own-concealment gate: findConcealment resolves the threat's OWN
  // component (the fail-safe posture — missing reads as not hidden, and
  // a missing component cannot suppress the rule).
  const ConcealmentState *concealment = findConcealment(world, threat);
  if (concealment != nullptr && concealment->hidden) {
    return; // Already concealed: the premise fails (no churn).
  }
  const KnowledgeBase *kb = findKnowledge(world, threat);
  if (kb != nullptr) {
    for (const auto &[token, entry] : kb->known) {
      if (token == EntityId(threat)) {
        continue; // Self.
      }
      if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
        continue; // Not a character: beliefs about other threats do not
                  // suppress hiding.
      }
      if (!factIsStale(entry, KnowledgeFact::kRoom, world.now())) {
        return; // A fresh character belief: something fresher wants the
                // threat (pursue/investigate/search/attack); the lurk
                // stands down.
      }
    }
  }
  // No fresh character belief — or no knowledge base at all, which is
  // trivially no fresh belief (the guardLocation posture, mirrored
  // exactly): the negative trigger holds, so lurk.
  const GenerationRule &rule = generationRuleFor(GenerationRuleId::kHideSelf);
  out.push_back(ObjectiveCandidate{
      rule.definition, HideTarget{},
      rule.priority * objectiveScale(*def, rule.definition.type),
      GenerationRuleId::kHideSelf});
}

// ---------------------------------------------------------------------------
// Dispatch: fixed table order (the character dispatcher's shape)
// ---------------------------------------------------------------------------

/// Consult the threat rules over one threat's state and beliefs; append
/// every produced candidate.
///
/// Fixed order — pursue, investigate, search, guard, attack, retreat,
/// searchHidden, hideSelf (SIM-044 appended the attack/retreat pair,
/// SIM-045 the search/hide pair, keeping the deterministic order: the
/// enum's order). Dispatch order is enum order, and the within-run dedup
/// is first-wins per type: when a disturbance candidate and a search
/// candidate coexist (both \c kInvestigate), the disturbance wins the
/// shared slot — consistent with their priorities (0.6 > 0.5) and with
/// the reading that a heard disturbance is the more immediate signal
/// (sim-042 proposal D3.1). The SIM-045 pair shares no type with the
/// earlier rules (kSearchArea vs the pair's kInvestigate; kHide is new)
/// — no new dedup interaction.
void generateThreatCandidates(const WorldState &world, ThreatId threat,
                              std::vector<ObjectiveCandidate> &out) {
  pursueTarget(world, threat, out);
  investigateDisturbance(world, threat, out);
  searchLastKnown(world, threat, out);
  guardLocation(world, threat, out);
  attackTarget(world, threat, out);
  retreatTarget(world, threat, out);
  searchHidden(world, threat, out);
  hideSelf(world, threat, out);
}

} // namespace

// ---------------------------------------------------------------------------
// The system
// ---------------------------------------------------------------------------

void generateThreatObjectives(WorldState &world) {
  // Ascending token order (the SIM-012 rule) — the one processing order.
  for (const EntityId token : threatTokens(world)) {
    // The domain conversion is the established pattern (the character
    // walk's): the view guarantees threat-ness, the raw token becomes the
    // ThreatId the catalog and capability queries take.
    const ThreatId threat{token.raw()};
    // The scoped D3: this threat's pool entry is the run-start reset —
    // the threat run never clears the whole pool, which belongs to the
    // world-wide personal run (and is what reaps dead threats' stale
    // entries, hidden by findGeneratedCandidates' liveness filter in the
    // meantime).
    world.candidatePool().remove(threat);
    std::vector<ObjectiveCandidate> candidates;
    generateThreatCandidates(world, threat, candidates);
    commitGeneratedCandidates(world, threat, candidates);
  }
}

} // namespace barricade