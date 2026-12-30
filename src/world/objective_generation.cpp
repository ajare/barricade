// SIM-020: Personal objective generation — where self-generated wants come
// from. See objective_generation.hpp for the public surface and the design
// decisions (D1-D11), docs/proposals/sim-020-personal-objective-generation.md
// for the rationale, and docs/systems/objectives.md for the high-level
// concept doc.

#include "barricade/world/objective_generation.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/concealment.hpp" // findConcealment (SIM-045)
#include "barricade/world/knowledge.hpp"
#include "barricade/world/objective_manager.hpp"
#include "barricade/world/threat.hpp" // findThreatDefinition, findThreat
#include "barricade/world/threat_objectives.hpp" // kSearchSightGap (SIM-045)
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <variant>
#include <vector>

namespace barricade {

namespace {

// ---------------------------------------------------------------------------
// Enumeration (the knowledgeHolders / movement precedent)
// ---------------------------------------------------------------------------

/// Every live character as an entity token, in ascending order.
///
/// The SIM-012 determinism rule: entt's iteration order depends on the
/// create/destroy history, so every walk that could ever become observable
/// sorts explicitly. \c CharacterState is the character-ness marker — every
/// character carries it (spawn-attached, the Senses/KnowledgeBase
/// precedent); future non-character entities will not, so this walk cannot
/// silently widen.
std::vector<EntityId> characterTokens(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<EntityId> out;
  auto view = registry.view<CharacterState>();
  for (const entt::entity entity : view) {
    out.push_back(EntityRegistry::tokenFromEntt(entity));
  }
  std::sort(out.begin(), out.end());
  return out;
}

// ---------------------------------------------------------------------------
// Dedup (D2): same-type suppression
// ---------------------------------------------------------------------------

/// True iff \c owner holds an objective of \c type — any slot, any status.
///
/// "Held means held": a suspended objective still occupies its slot and its
/// type, so it still suppresses (a suspended follow is not a free follow).
/// The manager permits multiple same-type holdings; generation's policy is
/// deliberately stricter (proposal §3.6) — predictable beats permissive.
bool holdsType(const WorldState &world, AgentId owner,
               ObjectiveType type) {
  const ObjectiveSet *set = world.objectives().findSet(world, owner);
  if (set == nullptr) {
    return false; // Erase-on-empty: no entry means holds nothing.
  }
  const std::optional<ObjectiveEntry> *slots[3] = {
      &set->primary, &set->secondaries[0], &set->secondaries[1]};
  for (const std::optional<ObjectiveEntry> *slot : slots) {
    if (slot->has_value() &&
        (*slot)->instance.definition.type == type) {
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// The live rule (D9): remain with group
// ---------------------------------------------------------------------------

/// Remain with the group, naively: if the agent freshly believes another
/// live character is in its current room, propose following that agent.
///
/// Emits **zero or one** candidate — "remain with group", not "follow
/// everyone". The belief scan iterates \c KnowledgeBase::known in ascending
/// token order, so the first qualifying match is the lowest-token agent:
/// the total-order tie-break, no randomness (D3).
///
/// The rule reads exactly the three things a rule may read (D5): its own \c
/// AgentState, its own \c KnowledgeBase (freshness-gated), nothing of
/// another agent's. The liveness check on the believed token is a
/// domain/liveness check on the target (the manager's owner-validation
/// posture — it answers "is this token a live character", never "where is
/// it"), which keeps the rule's semantics honest for the future: follow
/// means following *agents*, and when SIM-039/040 make threats observable,
/// a threat belief will not silently become a follow target. It also keeps \c
/// kTargetInvalid unreachable from live rules (proposal §3.4).
void remainWithGroup(const WorldState &world, CharacterId owner,
                     std::vector<ObjectiveCandidate> &out) {
  // Own state — the one authoritative read, and only about the agent itself
  // (the ticket: "the agent's current state and knowledge").
  const AgentState *self = findAgent(world, owner);
  if (self == nullptr) {
    return; // Dead or garbage: contributes nothing, changes nothing.
  }
  const KnowledgeBase *kb = findKnowledge(world, owner);
  if (kb == nullptr) {
    return; // No component: contributes nothing, changes nothing.
  }

  const GenerationRule rule =
      generationRuleFor(GenerationRuleId::kRemainWithGroup);
  const EntityId selfToken = owner; // CharacterId -> EntityId upcast.
  for (const auto &[token, entry] : kb->known) {
    if (token == selfToken) {
      // Self-belief slots never arise from perception (the perception rules
      // never name the observer), but records are data — the skip is one
      // comparison and the rule never follows itself.
      continue;
    }
    if (factIsStale(entry, KnowledgeFact::kRoom, world.now())) {
      continue; // The freshness gate: act on fresh belief only (D5).
    }
    if (entry.lastKnownRoom != self->room) {
      continue; // Believed elsewhere — not "here".
    }
    if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
      continue; // Not a live character (dead, destroyed, never existed).
    }
    out.push_back(ObjectiveCandidate{
        rule.definition, EntityTarget{token}, rule.priority,
        GenerationRuleId::kRemainWithGroup});
    return; // Zero or one: the lowest-token qualifying agent.
  }
}

// ---------------------------------------------------------------------------
// Dispatch (D4): fixed table order
// ---------------------------------------------------------------------------

/// Consult the rule table over one agent's state and beliefs; append every
/// produced candidate.
///
/// Fixed order, one body per live rule — the append pattern (proposal
/// §5.1): a new rule adds its \c GenerationRuleId value, table row, and a
/// dispatch line here; the completeness static_asserts in the header fail
/// the build at the add site if the table steps are missed.
void generateCandidates(const WorldState &world, CharacterId owner,
                        std::vector<ObjectiveCandidate> &out) {
  remainWithGroup(world, owner, out);
}

/// One character agent's generation run: produce, then the shared commit.
void processAgent(WorldState &world, CharacterId owner) {
  std::vector<ObjectiveCandidate> candidates;
  generateCandidates(world, owner, candidates);
  commitGeneratedCandidates(world, owner, candidates);
}

} // namespace

// ---------------------------------------------------------------------------
// The shared commit step (SIM-042): dedup, then commit or pool (D1, D2)
// ---------------------------------------------------------------------------

/// One agent's produced candidates: dedup, then commit-or-pool.
///
/// Dedup is one pass, first-wins: a candidate whose type was already
/// produced this run, or is already held, is suppressed (D2). Survivors
/// commit through \c insertObjective with \c ObjectiveSource::kInternal and
/// the candidate's priority — \c kInserted is done (the instance layer
/// published \c ObjectiveStarted; generation publishes nothing of its own,
/// D6), \c kSlotsFull lands the candidate in the pool (SIM-019 §5.1: a full
/// set rejecting generation is correct behaviour, not a failure), and any
/// other rejection is dropped — unreachable from live rules by construction
/// (owner from a live walk; target liveness-checked in the rule; priority
/// compile-checked finite; id exhaustion is the manager's
/// practically-unreachable guard) and pinned as such in the tests. A future
/// rule that can produce a legitimate rejection reopens the drop line
/// deliberately.
///
/// SIM-042 extracted this from the character walker's processAgent so the
/// threat walker composes the identical discipline — the code is shared,
/// the rule sets are not.
void commitGeneratedCandidates(WorldState &world, AgentId owner,
                               const std::vector<ObjectiveCandidate>
                                   &candidates) {
  // Within-run collapse: at most one candidate per type per agent per run
  // (fixed array indexed by type — the table pattern; generative bounds
  // come from kObjectiveTypeCount, so a new ObjectiveType extends it for
  // free).
  std::array<bool, kObjectiveTypeCount> produced{};
  for (const ObjectiveCandidate &candidate : candidates) {
    const std::size_t typeIndex =
        static_cast<std::size_t>(candidate.definition.type);
    if (typeIndex >= kObjectiveTypeCount) {
      continue; // Fail-closed: an out-of-range enumerator (unreachable —
                // the table's definitions are vocabulary-checked) is
                // dropped like any other rejected candidate (D1).
    }
    if (produced[typeIndex]) {
      continue; // Already produced this run.
    }
    if (holdsType(world, owner, candidate.definition.type)) {
      continue; // Already held (any slot, any status).
    }
    produced[typeIndex] = true;

    ObjectiveId id;
    const ObjectiveInsertResult result =
        world.objectives().insertObjective(world, owner, candidate.definition,
                                           candidate.target,
                                           ObjectiveSource::kInternal,
                                           candidate.priority, id);
    if (result == ObjectiveInsertResult::kSlotsFull) {
      world.candidatePool().add(owner, candidate);
    }
    // kInserted: done. Any other result: dropped (unreachable from live
    // rules — see the function doc).
  }
}

// ---------------------------------------------------------------------------
// ObjectiveCandidatePool (D8)
// ---------------------------------------------------------------------------

void ObjectiveCandidatePool::clear() noexcept { pools_.clear(); }

void ObjectiveCandidatePool::remove(AgentId owner) noexcept {
  pools_.erase(owner);
}

void ObjectiveCandidatePool::add(AgentId owner,
                                 const ObjectiveCandidate &candidate) {
  pools_[owner].push_back(candidate);
}

const std::vector<ObjectiveCandidate> *ObjectiveCandidatePool::find(
    AgentId owner) const noexcept {
  const auto it = pools_.find(owner);
  return it == pools_.end() ? nullptr : &it->second;
}

bool ObjectiveCandidatePool::empty() const noexcept { return pools_.empty(); }

// ---------------------------------------------------------------------------
// The systems
// ---------------------------------------------------------------------------

void generatePersonalObjectives(WorldState &world) {
  // Rebuild the pool each run (D3): candidates are a per-turn hand-off,
  // not a cache — clearing at run start is what makes that true, and it
  // erases dead owners' entries as a side effect (no separate purge path).
  world.candidatePool().clear();

  // Ascending token order (the SIM-012 rule) — the one processing order.
  for (const EntityId token : characterTokens(world)) {
    // The domain conversion is the established pattern (movement.cpp's
    // character walk): the view guarantees character-ness, the raw token
    // becomes the CharacterId the manager's APIs take.
    processAgent(world, CharacterId(token.raw()));
  }
}

void generatePersonalObjectives(WorldState &world, CharacterId owner) {
  // D12: dead = invisible. An invalid, dead or foreign owner contributes
  // nothing and changes nothing - the pool entry included (the same
  // liveness boundary findGeneratedCandidates makes).
  if (findCharacter(world, owner) == nullptr) {
    return;
  }
  // The scoped D3: this owner's entry is the run-start reset - every
  // other owner's pool entry is untouched, which is what makes this a
  // per-agent run rather than a world-wide one.
  world.candidatePool().remove(owner);
  processAgent(world, owner);
}

const std::vector<ObjectiveCandidate> *findGeneratedCandidates(
    const WorldState &world, AgentId owner) noexcept {
  // The liveness boundary (the SIM-019 D12 pattern): a dead owner's
  // candidates are invisible, never actionable. Fail-safe: null for
  // invalid, dead or foreign tokens; null for a live owner with no
  // unaccepted candidates. SIM-042: findAgent — the kind-agnostic check,
  // so threat owners resolve too.
  if (findAgent(world, owner) == nullptr) {
    return nullptr;
  }
  return world.candidatePool().find(owner);
}

bool rulePremiseHolds(const WorldState &world, AgentId agent,
                      const ObjectiveCandidate &candidate) noexcept {
  // Per-rule dispatch (SIM-021 §3.5, D4): the rule layer owns its rules'
  // trigger knowledge; the candidate layer composes the answer, never
  // re-derives it. Fail-closed on the sentinel (the staleDurationFor
  // posture) — unreachable for produced candidates: the pool never holds a
  // kCount-rule entry.
  switch (candidate.rule) {
    case GenerationRuleId::kRemainWithGroup: {
      // The candidate must carry the kind the rule produces — a
      // hand-mismatched candidate fails closed.
      const EntityTarget *entity =
          std::get_if<EntityTarget>(&candidate.target);
      if (entity == nullptr) {
        return false;
      }
      // A degenerate self-target fails closed too: the rule's own
      // semantics exclude it (the rule body never follows itself), so a
      // candidate carrying one is malformed, not merely stale — the
      // kind-check's same posture. Unreachable for produced candidates:
      // the rule body's self-skip keeps self-targets out of the pool.
      if (entity->entity == EntityId(agent)) {
        return false;
      }
      // World half: the target still resolves as a live agent — the
      // validity authority for kFollow (SIM-017 D4), the same one
      // checkObjectiveValidity uses.
      if (findAgent(world, entity->entity) == nullptr) {
        return false;
      }
      // Knowledge half: the agent still has a fresh belief record for the
      // target — checked against kRoom, the trigger fact the rule gated on
      // (M2's uniform staleness window makes the fact choice moot; a future
      // per-fact window divergence is a revisit point, SIM-021 §3.5).
      const KnowledgeBase *kb = findKnowledge(world, agent);
      if (kb == nullptr) {
        return false;
      }
      const auto belief = kb->known.find(entity->entity);
      if (belief == kb->known.end()) {
        return false; // No record: no handle on the target.
      }
      return !factIsStale(belief->second, KnowledgeFact::kRoom, world.now());
    }
    case GenerationRuleId::kPursueTarget: {
      // Mirrors the rule body (SIM-042): an EntityTarget resolving as a
      // live **character** — the rule's findCharacter gate, so a threat
      // belief never silently becomes a pursuit target — and the agent
      // still holds a fresh belief record for it. The CharacterId
      // construction is the raw() domain exit the ids.hpp contract
      // documents: the token came from the agent's own belief index.
      const EntityTarget *entity =
          std::get_if<EntityTarget>(&candidate.target);
      if (entity == nullptr) {
        return false;
      }
      if (entity->entity == EntityId(agent)) {
        return false; // Self-target: malformed, the same posture.
      }
      if (findCharacter(world, CharacterId(entity->entity.raw())) == nullptr) {
        return false;
      }
      const KnowledgeBase *kb = findKnowledge(world, agent);
      if (kb == nullptr) {
        return false;
      }
      const auto belief = kb->known.find(entity->entity);
      if (belief == kb->known.end()) {
        return false;
      }
      return !factIsStale(belief->second, KnowledgeFact::kRoom, world.now());
    }
    case GenerationRuleId::kInvestigateDisturbance: {
      // The point still answers to a hearing: a record at the candidate's
      // position (exact value match — the rule body copied that record's
      // position) within the retention window.
      const PointTarget *point =
          std::get_if<PointTarget>(&candidate.target);
      if (point == nullptr) {
        return false;
      }
      const std::vector<Observation> hearings =
          recentHearings(world, agent, world.now());
      for (const Observation &obs : hearings) {
        if (obs.position == point->point) {
          return true;
        }
      }
      return false;
    }
    case GenerationRuleId::kSearchLastKnown: {
      // The agent still holds a fresh belief about a live character whose
      // last-known position matches the candidate's point.
      const PointTarget *point =
          std::get_if<PointTarget>(&candidate.target);
      if (point == nullptr) {
        return false;
      }
      const KnowledgeBase *kb = findKnowledge(world, agent);
      if (kb == nullptr) {
        return false;
      }
      for (const auto &[token, entry] : kb->known) {
        if (token == EntityId(agent)) {
          continue; // Self: malformed, the same posture.
        }
        if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
          continue; // Not a character: the rule's gate.
        }
        if (factIsStale(entry, KnowledgeFact::kPosition, world.now())) {
          continue; // Stale: no fresh handle.
        }
        if (entry.lastKnownPosition == point->point) {
          return true;
        }
      }
      return false;
    }
    case GenerationRuleId::kGuardLocation: {
      // The negative trigger still holds: no fresh belief about any live
      // character exists. (When a belief appears, the guard proposal is
      // excluded; a held guard survives — the held/generated asymmetry.)
      const KnowledgeBase *kb = findKnowledge(world, agent);
      if (kb == nullptr) {
        return true; // No knowledge: trivially no fresh belief.
      }
      for (const auto &[token, entry] : kb->known) {
        if (token == EntityId(agent)) {
          continue; // Self: not a character belief.
        }
        if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
          continue; // Not a character.
        }
        if (!factIsStale(entry, KnowledgeFact::kRoom, world.now())) {
          return false; // A fresh character belief: the trigger lapsed.
        }
      }
      return true;
    }
    case GenerationRuleId::kAttackTarget: {
      // SIM-044: mirrors kPursueTarget's premise — an AttackTarget
      // resolving as a live character with a fresh belief record — PLUS
      // the capability re-check (canAttack is part of the trigger) and
      // the recorded asymmetry: the SAME-ROOM condition (the attack's
      // validity is position-dependent — a candidate whose believed room
      // has drifted from the agent's room is excluded at collection, no
      // churn; pursue's premise omits it deliberately).
      const AttackTarget *attack =
          std::get_if<AttackTarget>(&candidate.target);
      if (attack == nullptr) {
        return false;
      }
      if (attack->entity == EntityId(agent)) {
        return false; // Self-target: malformed, the same posture.
      }
      if (findCharacter(world, CharacterId(attack->entity.raw())) == nullptr) {
        return false; // Not a live character: the rule's gate.
      }
      // The capability is part of the trigger: no canAttack, no premise.
      const ThreatDefinition *def =
          findThreatDefinition(world, ThreatId(agent.raw()));
      if (def == nullptr || !def->properties.capabilities.canAttack) {
        return false;
      }
      const AgentState *self = findAgent(world, agent);
      if (self == nullptr) {
        return false;
      }
      const KnowledgeBase *kb = findKnowledge(world, agent);
      if (kb == nullptr) {
        return false;
      }
      const auto belief = kb->known.find(attack->entity);
      if (belief == kb->known.end()) {
        return false; // No record: no handle on the target.
      }
      if (factIsStale(belief->second, KnowledgeFact::kRoom, world.now())) {
        return false; // Stale: the trigger lapsed.
      }
      // The same-room condition (D3's asymmetry): the believed room
      // still equals the agent's own room.
      return belief->second.lastKnownRoom == self->room;
    }
    case GenerationRuleId::kRetreatTarget: {
      // SIM-044 (Q1-A): canRetreat && the pending-withdrawal record
      // still present (and matching the candidate's target) && the
      // record's target is a live character. The record's consumption
      // is commit-side (the kRetreat objective's commit clears it —
      // decision_loop.cpp's ObjectiveStarted subscription), so the
      // premise stays consistent: the record is present at generation
      // and collection, consumed only at commit.
      const RetreatTarget *retreat =
          std::get_if<RetreatTarget>(&candidate.target);
      if (retreat == nullptr) {
        return false;
      }
      const ThreatDefinition *def =
          findThreatDefinition(world, ThreatId(agent.raw()));
      if (def == nullptr || !def->properties.capabilities.canRetreat) {
        return false;
      }
      const ThreatState *state = findThreat(world, ThreatId(agent.raw()));
      if (state == nullptr || !state->retreatFrom.valid()) {
        return false; // No pending withdrawal: the trigger lapsed.
      }
      if (state->retreatFrom != retreat->entity) {
        return false; // The record moved (a newer attack overwrote it).
      }
      if (findCharacter(world, CharacterId(retreat->entity.raw())) == nullptr) {
        return false; // The record's target is not a live character.
      }
      return true;
    }
    case GenerationRuleId::kSearchHidden: {
      // SIM-045: mirrors the rule body's gates — canSearch (the
      // capability is part of the trigger, the kAttackTarget posture),
      // a live character, a fresh kRoom belief, the believed room still
      // the agent's own, and the unobserved gap. The position-match scan
      // is the kSearchLastKnown premise's shape (the candidate's point
      // is the belief's lastKnownPosition, exact value match).
      //
      // The gap re-check runs at COLLECTION time — a turn after the rule
      // body fired it — and reads the SAME constant (kSearchSightGap,
      // threat_objectives.hpp: the two consumers are one trigger's two
      // measurement points, D8's recorded edge). The age only grows
      // between the two readings (no observation refreshes a concealed
      // target's record), so a produced candidate passes unless the
      // belief itself moved — the re-check stays honest either way.
      const SearchAreaTarget *area =
          std::get_if<SearchAreaTarget>(&candidate.target);
      if (area == nullptr) {
        return false; // Wrong payload kind: malformed, fail-closed.
      }
      const ThreatDefinition *def =
          findThreatDefinition(world, ThreatId(agent.raw()));
      if (def == nullptr || !def->properties.capabilities.canSearch) {
        return false;
      }
      const AgentState *self = findAgent(world, agent);
      if (self == nullptr) {
        return false;
      }
      const KnowledgeBase *kb = findKnowledge(world, agent);
      if (kb == nullptr) {
        return false;
      }
      for (const auto &[token, entry] : kb->known) {
        if (token == EntityId(agent)) {
          continue; // Self: malformed, the same posture.
        }
        if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
          continue; // Not a live character: the rule's gate.
        }
        if (entry.lastKnownPosition != area->point) {
          continue; // Not the candidate's belief record.
        }
        if (factIsStale(entry, KnowledgeFact::kRoom, world.now())) {
          continue; // Stale: the trigger lapsed.
        }
        if (entry.lastKnownRoom != self->room) {
          continue; // Believed elsewhere: searchLastKnown's domain.
        }
        if ((world.now() - entry.lastObserved) <= kSearchSightGap) {
          continue; // Observed within the gap: the visible case.
        }
        return true;
      }
      return false;
    }
    case GenerationRuleId::kHideSelf: {
      // SIM-045: mirrors the rule body — canHide (the capability is part
      // of the trigger), the negative trigger (no fresh character belief
      // exists — the kGuardLocation premise's shape), and the
      // own-concealment gate (the threat is not already hidden — the
      // retreatFrom precedent: the rule reads the agent's OWN state).
      // The candidate carries no target data (HideTarget is empty), so
      // the premise IS the trigger, re-measured.
      const ThreatDefinition *def =
          findThreatDefinition(world, ThreatId(agent.raw()));
      if (def == nullptr || !def->properties.capabilities.canHide) {
        return false;
      }
      const ConcealmentState *concealment = findConcealment(world, agent);
      if (concealment != nullptr && concealment->hidden) {
        return false; // Already concealed: the premise fails.
      }
      const KnowledgeBase *kb = findKnowledge(world, agent);
      if (kb == nullptr) {
        return true; // No knowledge: trivially no fresh belief.
      }
      for (const auto &[token, entry] : kb->known) {
        if (token == EntityId(agent)) {
          continue; // Self: not a character belief.
        }
        if (findCharacter(world, CharacterId(token.raw())) == nullptr) {
          continue; // Not a character.
        }
        if (!factIsStale(entry, KnowledgeFact::kRoom, world.now())) {
          return false; // A fresh character belief: the trigger lapsed.
        }
      }
      return true;
    }
    case GenerationRuleId::kCount:
    default:
      return false;
  }
}

} // namespace barricade