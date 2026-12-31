// SIM-047: Communication — the two channels (information and requests).
// See communication.hpp for the public surface and the design decisions
// (D1-D11), docs/proposals/sim-047-communication-system.md for the
// rationale and the owner rulings, and docs/systems/communication.md for
// the high-level concept doc.

#include "barricade/world/communication.hpp"

#include "barricade/world/character.hpp"
#include "barricade/world/decision_diagnostics.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/psychology.hpp"
#include "barricade/world/relationship.hpp"
#include "barricade/world/sound.hpp" // emitSound (SIM-048 D6.4/D10)
#include "barricade/world/threat.hpp"
#include "barricade/world/world_state.hpp"

#include "barricade/core/entity_registry.hpp"

#include <algorithm>
#include <vector>

namespace barricade {

namespace {

// ---------------------------------------------------------------------------
// Local helpers (the psychology.cpp convention — "a convention, not an API")
// ---------------------------------------------------------------------------

/// The live characters, ascending token order (the SIM-012 determinism
/// rule — entt's iteration order depends on the create/destroy history,
/// so every walk that could ever become observable sorts explicitly).
/// \c CharacterState is the character-ness marker: spawn-attached on every
/// character, so the walk cannot silently widen (threats are excluded —
/// D10's characters-only scope).
std::vector<CharacterId> liveCharacters(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<CharacterId> out;
  auto view = registry.view<CharacterState>();
  for (const entt::entity entity : view) {
    out.push_back(CharacterId(EntityRegistry::tokenFromEntt(entity).raw()));
  }
  std::sort(out.begin(), out.end());
  return out;
}

/// The agent's emotional stability as a [−1, 1] fraction, fail-closed
/// 0.0f (the psychology.cpp convention — a convention, not an API; the
/// gate's panic term needs it per sender, and \c fearFraction's public
/// sibling does not exist).
float stabilityFractionOf(const WorldState &world, EntityId id) noexcept {
  const PersonalityDefinition *personality =
      findPersonalityDefinition(world, id);
  if (personality == nullptr) {
    return 0.0f;
  }
  return tendencyFraction(
      personality->get(PersonalityTraitKind::kEmotionalStability));
}

// ---------------------------------------------------------------------------
// The pass's frozen read model (phase A)
// ---------------------------------------------------------------------------

/// One character's frozen state for the share pass — the snapshot's read
/// model (the SIM-034 group-fear precedent): phase A fills one per live
/// character, phases B/C read only the frozen values, so the apply-phase
/// writes cannot feed back into the compute-phase arithmetic.
struct FrozenCharacter {
  CharacterId id{};
  RoomId room{};
  Vec2 position{};
  float fearFraction = 0.0f; ///< [0,1]; the gate's panic term + the
                             ///< kDanger premise floor.
  float stabilityFraction =
      0.0f; ///< [-1,1]; the gate's panic term's second input (D3).
  bool inNeed = false;       ///< Physical condition below the shipped
                             ///< action-feasibility thresholds: the
                             ///< kCondition premise + the request premise.
};

// ---------------------------------------------------------------------------
// The pass's decision model (phase B)
// ---------------------------------------------------------------------------

/// One shareable content item — the sender's side of a candidate
/// delivery (the \c Message's pre-gate form): kind, subject, and the
/// room/position the item carries (the entity kinds' novelty compares
/// the receiver's belief content against these).
struct ShareItem {
  ContentKind kind{};
  EntityId subject{};
  RoomId room{};
  Vec2 position{};
};

/// One gate evaluation's outcome — the pass's apply-phase unit: the
/// diagnostics record (every gate evaluation is recorded — shares AND
/// withholds, owner ruling Q3; the record's own \c admitted field is the
/// outcome — one field, no duplicate to drift out of sync), the message
/// (valid iff admitted) and the fear-nudge flag (admitted \c kDanger
/// only, D6).
struct ShareDecision {
  CharacterId sender{};
  ShareRecord record{};
  Message message{};
  bool nudgeFear = false;
};

} // namespace

void updateCommunication(WorldState &world) {
  // Phase A — freeze: every live character's state, ascending token order
  // (the SIM-012 rule). The snapshot is the pass's only read of the
  // mutable state, so phase C's writes cannot feed back into phase B's
  // decisions.
  const SimTimePoint now = world.now();
  std::vector<FrozenCharacter> snapshot;
  for (const CharacterId id : liveCharacters(world)) {
    const EntityId eid = id; // CharacterId -> EntityId upcast (SIM-001).
    const CharacterState *character = findCharacter(world, id);
    if (character == nullptr) {
      continue; // Fail-safe; unreachable for spawned characters.
    }
    FrozenCharacter frozen;
    frozen.id = id;
    frozen.room = character->agent.room;
    frozen.position = character->agent.position;
    frozen.fearFraction = fearFraction(world, eid);
    frozen.stabilityFraction = stabilityFractionOf(world, eid);
    const PhysicalCondition *condition = findPhysicalCondition(world, eid);
    // The v1 premise (D4): the shipped action-feasibility thresholds —
    // conditionIndicatesNeed states them kind-agnostically (a missing
    // component is not in need — fail-safe; spawned characters always
    // carry it).
    frozen.inNeed = conditionIndicatesNeed(condition);
    snapshot.push_back(frozen);
  }

  // Phase B — compute: every gate evaluation from the frozen reads, in
  // fixed order (senders ascending; receivers ascending — the snapshot's
  // order; items in walk order: belief-map key order, then the condition
  // item). Novelty first (the silent anti-noise bound — a system dedup,
  // not a decision, so its skips record nothing), then the gate (the
  // character-level decision — every outcome records), then admit.
  std::vector<ShareDecision> decisions;
  for (const FrozenCharacter &sender : snapshot) {
    const EntityId senderId = sender.id;

    // The sender's share items (D4's premise gates, checked here):
    // entity items from the sender's own fresh beliefs about live agents
    // (characters AND threats — the subject domain is D10's sender/
    // receiver scope, not a narrowing: the warning chain's subject is the
    // threat); the condition item from the sender's own state, riding the
    // request's publication turn (once per need episode).
    std::vector<ShareItem> items;
    const KnowledgeBase *kb = findKnowledge(world, senderId);
    if (kb != nullptr) {
      for (const auto &[subject, entry] : kb->known) {
        if (subject == senderId) {
          continue; // Self-belief: not shareable content.
        }
        // The raw() domain exit (the threat_objectives precedent): the
        // token came from the sender's own belief index; the gate asks
        // "is it a live agent" (findAgent resolves characters and
        // threats alike — the belief's subject is an agent by the
        // perception rules' construction).
        if (findAgent(world, subject) == nullptr) {
          continue; // Not a live agent.
        }
        if (factIsStale(entry, KnowledgeFact::kPosition, now)) {
          continue; // Stale belief: the sender does not hold it.
        }
        items.push_back(ShareItem{ContentKind::kSighting, subject,
                                  entry.lastKnownRoom,
                                  entry.lastKnownPosition});
        // The kDanger item shares the sender's belief set, grounded in
        // the subject's kind AND the sender's fear (D4's v1 grounding):
        // "X is dangerous" requires X to BE a threat (findThreat — the
        // v1 grounding of the assessment; a belief-grounded danger
        // assessment — "it attacked me" — is SIM-049's) and the sender
        // to actually fear it. A scared sender never broadcasts danger
        // about innocents: the threat requirement is what keeps the
        // warning honest.
        if (sender.fearFraction >= kDangerFearFloor &&
            findThreat(world, ThreatId(subject.raw())) != nullptr) {
          items.push_back(ShareItem{ContentKind::kDanger, subject,
                                    entry.lastKnownRoom,
                                    entry.lastKnownPosition});
        }
      }
    }
    // The condition report rides the request's publication turn — once
    // per need episode, together with the proposal that asks for help
    // (the information-channel companion of the request). Per-receiver
    // novelty would suppress it exactly for receivers who can SEE the
    // sender (their fresh position-belief would mask the report — the
    // report is the only channel that carries the condition at all, v1
    // having no condition perception), so the ride is the bound.
    if (sender.inNeed &&
        !world.pendingRequests().containsRequester(sender.id)) {
      items.push_back(
          ShareItem{ContentKind::kCondition, senderId, sender.room,
                    sender.position});
    }
    if (items.empty()) {
      continue; // Nothing to share: the sender records nothing.
    }

    // The relationship component resolves once per sender (the gate's
    // readability input is sender-scoped; the pair query stays per
    // receiver).
    const bool senderReadable =
        findRelationshipMap(world, senderId) != nullptr;

    // The receiver set: the nearby — same room, v1 (D9). The snapshot is
    // ascending, so the receiver walk is deterministic by construction.
    for (const FrozenCharacter &receiver : snapshot) {
      if (receiver.id == sender.id) {
        continue; // Self.
      }
      if (receiver.room != sender.room) {
        continue; // Not nearby (D9 — SIM-048 widens the seam).
      }
      const EntityId receiverId = receiver.id;

      for (const ShareItem &item : items) {
        // The subject needs no report of itself (v1): "I saw you" told
        // to you installs a self-belief, and self-belief slots are a
        // hazard for rules that walk the belief index. The novelty and
        // gate never see this pair.
        if (item.subject == receiverId) {
          continue;
        }
        // The novelty gate — the silent anti-noise bound: content
        // novelty for the entity kinds (a stationary subject, already
        // known, ends the loop without a record); the condition report
        // rides its publication turn and carries no per-receiver bound.
        bool novel = true;
        if (item.kind != ContentKind::kCondition) {
          const KnowledgeBase *receiverKb = findKnowledge(world, receiverId);
          const KnownEntity *receiverBelief = nullptr;
          if (receiverKb != nullptr) {
            const auto it = receiverKb->known.find(item.subject);
            if (it != receiverKb->known.end()) {
              receiverBelief = &it->second;
            }
          }
          novel = noveltyAdmitsEntity(receiverBelief, item.room,
                                      item.position);
        }
        if (!novel) {
          continue; // Up to date: the loop ends, no record (system dedup).
        }

        // The share gate (D3) — the character-level decision. Fail-closed:
        // an unreadable relationship component withholds.
        ShareGateInput input;
        input.readable = senderReadable;
        input.badNews = isBadNewsContent(item.kind);
        if (input.readable) {
          const Relationship *relationship =
              findRelationship(world, senderId, receiverId);
          // An absent pair is the neutral zero (the lazy-entry rule) —
          // a live receiver resolves either way; null here is defensive.
          if (relationship != nullptr) {
            input.hostility =
                relationship->get(RelationshipDimension::kHostility);
          }
        }
        input.senderFearFraction = sender.fearFraction;
        input.senderStabilityFraction = sender.stabilityFraction;
        const ShareWithholdReason reason = evaluateShareGate(input);

        ShareDecision decision;
        decision.sender = sender.id;
        decision.record.content = item.kind;
        decision.record.subject = item.subject;
        decision.record.receiver = receiverId;
        decision.record.admitted = reason == ShareWithholdReason::kNone;
        decision.record.reason = reason;
        if (decision.record.admitted) {
          decision.message.kind = item.kind;
          decision.message.sender = senderId;
          decision.message.subject = item.subject;
          decision.message.room = item.room;
          decision.message.position = item.position;
          decision.message.time = now;
          decision.nudgeFear = item.kind == ContentKind::kDanger;
        }
        decisions.push_back(std::move(decision));
      }
    }
  }

  // Phase C — apply: the diagnostics record first (every gate evaluation
  // — shares AND withholds; the sender's ring, the sender's why-log),
  // then the admitted deliveries (the uniform message record: observer =
  // receiver, observed = subject, reason kMessage, source = sender —
  // D5), then the kDanger fear nudge (D6 — the receiver's own damping via
  // the shipped accumulation arithmetic, the single write path). Ascending
  // decision order: senders ascending, receivers ascending, items in walk
  // order — the publication order is deterministic by construction.
  for (const ShareDecision &decision : decisions) {
    world.diagnostics().appendShare(decision.sender, now, decision.record);
    if (!decision.record.admitted) {
      continue;
    }
    world.events().publish(ObservationMade{Observation{
        decision.record.receiver, decision.message.subject,
        decision.message.room, decision.message.position, now,
        kDefaultObservationConfidence, ObservationKind::kMessage,
        decision.message.sender}});
    if (decision.nudgeFear) {
      // The nudge rides the shipped accumulation channel (SIM-107's
      // producer precedent — validate, resolve the fractions fail-closed,
      // damp through the one arithmetic site, single write path): the
      // receiver's own bravery and stability damp the warning, and the
      // receiver's fear only moves if it lands (event-only-on-change).
      (void)accumulateFear(world,
                           CharacterId(decision.record.receiver.raw()),
                           static_cast<PsychologyValue>(kDangerFearNudge));
    }
  }

  // SIM-048 D6.4/D10: voice — one kVoice per sender per pass whose gate
  // admitted content (a sender whose gate withheld everything stays
  // silent). Emission follows admission; the sender's position is the
  // source. Ascending sender order (decisions are sorted by sender
  // ascending, so each sender's admitted decisions are contiguous) —
  // deterministic. The voice records ride the pass's own self-resolve
  // below (D2's cadence — installed before generation reads them).
  {
    EntityId lastVoiced{}; // Invalid sentinel initially.
    bool haveLast = false;
    for (const ShareDecision &decision : decisions) {
      if (!decision.record.admitted) {
        continue;
      }
      const EntityId senderId = decision.sender; // CharacterId -> EntityId.
      if (haveLast && senderId == lastVoiced) {
        continue; // This sender already voiced this pass.
      }
      lastVoiced = senderId;
      haveLast = true;
      if (const AgentState *senderState = findAgent(world, senderId)) {
        emitSound(world, SoundSpec{SoundCategory::kVoice, senderId,
                                   senderState->room, senderState->position,
                                   kVoiceSoundRange});
      }
    }
  }

  // The pass resolves its own ObservationMade deliveries mid-phase-4 (the
  // bus's documented mid-phase resolveType — simulation.cpp registers the
  // pass after resolveObservations, so the queue holds only the pass's
  // records): message-derived beliefs install before generation reads
  // them in the same turn (D2's cascade bound — one pass per turn, no
  // second pass, so the installation cannot re-trigger sharing).
  if (!decisions.empty()) {
    world.events().resolveType<ObservationMade>(world);
  }

  // The store sweep (the SIM-014 EntityDestroyed-cleanup precedent the
  // proposal §4.4 cites): a proposal whose requester is gone or whose
  // premise resolved is dropped HERE — the collection's premise check
  // stays as the second line, but the store never carries zombies, a
  // recovered sender can re-publish on re-injury, and the why-log stays
  // free of dead candidates. The sweep runs before publication so the
  // dedup below sees the cleaned store. Silent maintenance (the
  // EntityDestroyed handler is silent too): store integrity is not a
  // character decision.
  {
    std::vector<EntityId> requesters;
    for (const RequestProposal &proposal : world.pendingRequests().all()) {
      requesters.push_back(proposal.requester);
    }
    for (const EntityId requester : requesters) {
      // Requesters are always live characters at publication; an
      // unresolvable requester is a destroyed token (the raw() domain
      // exit — the token came from the store's own index).
      if (findCharacter(world, CharacterId(requester.raw())) == nullptr ||
          !conditionIndicatesNeed(
              findPhysicalCondition(world, requester))) {
        world.pendingRequests().removeRequester(requester);
      }
    }
  }

  // The request publication (D7): the sender's own state justifies the
  // proposal; the pending store's requester dedup is what keeps an
  // injured sender from re-publishing every turn. Ascending sender order.
  for (const FrozenCharacter &sender : snapshot) {
    if (!sender.inNeed) {
      continue;
    }
    if (world.pendingRequests().containsRequester(sender.id)) {
      continue; // Already pending: one proposal while the premise holds.
    }
    const RequestProposal proposal{sender.id, RequestKind::kRequestHelp, now};
    world.pendingRequests().append(proposal);
    world.events().publish(
        RequestProposed{sender.id, proposal.kind, proposal.time});
  }
}

} // namespace barricade