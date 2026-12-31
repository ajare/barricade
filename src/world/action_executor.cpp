// ---------------------------------------------------------------------------
// SIM-027: action execution — implementation.
//
// The executor's dispatch, the start pipeline, the interruption/cancellation/
// failure matrix, the event publication and the bus handlers. See
// action_executor.hpp for the public surface and the design contract,
// docs/proposals/sim-027-action-execution.md for the rationale (D1–D13) and
// docs/systems/action-execution.md for the high-level concept doc.
//
// Determinism: ascending token order; fixed check orders (first failure
// wins); ordered std::map storage; no clock reads beyond the world's
// simulation time; handler stamps are order-independent; the one-turn
// visibility lag (D8) is uniform. SIM-044's kAttack resolution adds the
// codebase's first production RNG draw — the seeded hit check from the
// executor's own stream (kAttackStreamKey; the SIM-006
// stream-independence property); SIM-045's kSearch resolution adds the
// second — the seeded contest roll from kSearchStreamKey, drawn once per
// resolution and only when a concealed contender exists. The same setup
// plus the same operation journal (and the same master seed) yields
// identical state and an identical event stream.
//
// Include discipline (plan_manager.cpp's): the catalog (events.hpp) and the
// evaluation surface (predicate_eval.hpp) live here, not in the header;
// world_state.hpp is included for the accessor surface the systems reach
// through.
// ---------------------------------------------------------------------------

#include "barricade/world/action_executor.hpp"

#include "barricade/core/entity_registry.hpp"
#include "barricade/world/character.hpp"
#include "barricade/world/concealment.hpp"
#include "barricade/world/environment.hpp"
#include "barricade/world/events.hpp"
#include "barricade/world/knowledge.hpp"
#include "barricade/world/movement.hpp"
#include "barricade/world/physical_condition.hpp"
#include "barricade/world/predicate_eval.hpp"
#include "barricade/world/psychology.hpp"     // accumulateFear (SIM-044)
#include "barricade/world/random_service.hpp" // RandomStream::chance (SIM-044)
#include "barricade/world/relationship.hpp"   // applyRelationshipDelta
#include "barricade/world/sound.hpp"          // emitSound (SIM-048)
#include "barricade/world/threat.hpp"
#include "barricade/world/world_state.hpp"

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <vector>

namespace barricade {

namespace {

// ---------------------------------------------------------------------------
// SIM-044: the attack resolution's isolated constants (flagged, the
// kMinHealthForAction posture — SIM-063's archetypes tune them)
// ---------------------------------------------------------------------------

/// The attack stream's key (SIM-044 — the codebase's FIRST production
/// RNG consumer). The SIM-006 convention: an \c inline constexpr key
/// adjacent to the system that draws, so the stream's provenance is
/// visible at the call site and the stream-independence property holds
/// (the attack's draws never affect any other stream).
inline constexpr std::uint64_t kAttackStreamKey = 0x0444A77C5ULL;

/// The hostility placeholder delta (SIM-044 D5 / Q2-A — isolated
/// placeholder, flagged for SIM-063's archetype tuning): the attacked
/// character's hostility toward its attacker rises by this much per
/// attack resolution, hit or miss.
inline constexpr RelationshipValue kAttackHostilityDelta = 5;

/// The trust placeholder loss (SIM-044 D5 / Q2-A — isolated placeholder,
/// flagged for SIM-063): an attack lowers the attacked character's trust
/// in its attacker by this much, hit or miss.
inline constexpr RelationshipValue kAttackTrustLoss = 5;

// ---------------------------------------------------------------------------
// SIM-045: the search resolution's isolated constants (flagged, the
// kAttackStreamKey posture — SIM-063's archetypes tune them)
// ---------------------------------------------------------------------------

/// The search stream's key (SIM-045 — the codebase's SECOND production
/// RNG consumer). The SIM-006 convention: an \c inline constexpr key
/// adjacent to the system that draws, so the stream's provenance is
/// visible at the call site and the stream-independence property holds
/// (the search's draws never affect any other stream — the attack's
/// draws included). Arbitrary constant, chosen once and documented (the
/// kAttackStreamKey precedent).
inline constexpr std::uint64_t kSearchStreamKey = 0x045000045ULL;

/// The search's base contest chance (SIM-045 — isolated placeholder,
/// flagged for SIM-063): the seeded roll's baseline before the three
/// attribute terms. Neutral/neutral/neutral is \c × 1.0f on every term,
/// so the neutral contest is exactly this constant.
inline constexpr float kSearchBaseChance = 0.5f;

/// How much the searcher's awareness shifts the contest chance (SIM-045
/// — isolated placeholder, flagged for SIM-063): the centred multiplier
/// \c (1 + (a − 0.5) × 2 × this) — neutral (0.5) is \c × 1.0f exactly
/// (the \c kAwarenessRangeWeight shape).
inline constexpr float kSearchAwarenessWeight = 0.3f;

/// How much the contender's stealth shifts the contest chance (SIM-045 —
/// isolated placeholder, flagged for SIM-063): the inverted centred
/// multiplier \c (1 − (s − 0.5) × 2 × this) — neutral is \c × 1.0f
/// exactly (the \c kStealthVisibilityWeight shape).
inline constexpr float kSearchStealthWeight = 0.3f;

/// How much the contender's agility shifts the contest chance (SIM-045 —
/// isolated placeholder, flagged for SIM-063): the inverted centred
/// multiplier \c (1 − (g − 0.5) × 2 × this) — neutral is \c × 1.0f
/// exactly.
inline constexpr float kSearchAgilityWeight = 0.3f;

// ---------------------------------------------------------------------------
// Enumeration (the objective_generation / movement precedent)
// ---------------------------------------------------------------------------

/// Every live agent as an \c AgentId, in ascending order (SIM-043: the
/// merged walk — characters and threats interleave by token, the
/// movement.md token-order argument extended to execution).
///
/// The SIM-012 determinism rule: entt's iteration order depends on the
/// create/destroy history, so every walk that could ever become observable
/// sorts explicitly. The two kind views merge: both kinds carry their
/// kind marker (\c CharacterState / \c ThreatState, spawn-attached), so
/// this walk cannot silently widen to an unmarked kind.
std::vector<AgentId> liveAgents(const WorldState &world) {
  const auto &registry = world.entities().enttRegistry();
  std::vector<AgentId> out;
  {
    auto view = registry.view<CharacterState>();
    for (const entt::entity entity : view) {
      out.push_back(AgentId(EntityRegistry::tokenFromEntt(entity).raw()));
    }
  }
  {
    auto view = registry.view<ThreatState>();
    for (const entt::entity entity : view) {
      out.push_back(AgentId(EntityRegistry::tokenFromEntt(entity).raw()));
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

// ---------------------------------------------------------------------------
// Kind-keyed lookups
// ---------------------------------------------------------------------------

/// True iff \c kind delegates its duration to the movement system (kMove,
/// kFollow — D7): the movement-outcome stamp decides, not the duration.
bool isDelegatedKind(ActionKind kind) noexcept {
  return kind == ActionKind::kMove || kind == ActionKind::kFollow;
}

/// The interruption policy of \c kind (SIM-024's table). The sentinel
/// (\c kCount) is not a real kind; the defensive answer is the permissive
/// one (a garbage record is interruptible — the safe direction for a
/// caller-facing control).
ActionInterruptionPolicy policyOf(ActionKind kind) noexcept {
  const std::size_t index = static_cast<std::size_t>(kind);
  if (index >= kActionKindCount) {
    return ActionInterruptionPolicy::kInterruptible;
  }
  return kActionInterruptionPolicies[index];
}

// ---------------------------------------------------------------------------
// The current step (D3, D5)
// ---------------------------------------------------------------------------

/// \brief An agent's resolved current step: the objective whose plan is
/// running, the step index, and the step (copied — the plan may be
/// re-fetched, the copy is what the start pipeline works on).
struct CurrentStep {
  ObjectiveId objective{};
  std::size_t stepIndex = 0;
  PlannedAction step;
};

/// \brief Resolve the agent's current step (D3).
///
/// The primary slot → \c kActive → the managed plan is \c kEngaged with
/// steps remaining. Everything else (no primary, suspended, no plan,
/// interrupted / failed / completed) resolves to no current step: the
/// agent does nothing this turn. Secondaries are never read (D3 — the
/// rule is structural).
std::optional<CurrentStep> resolveCurrentStep(const WorldState &world,
                                              AgentId agent) {
  const ObjectiveSet *set = world.objectives().findSet(world, agent);
  if (set == nullptr || !set->primary.has_value()) {
    return std::nullopt;
  }
  const ObjectiveInstance &instance = set->primary->instance;
  if (instance.status != ObjectiveStatus::kActive) {
    return std::nullopt;
  }
  const ManagedPlan *plan = world.plans().find(world, instance.id);
  if (plan == nullptr || plan->state != PlanState::kEngaged) {
    return std::nullopt;
  }
  if (plan->currentStep >= plan->plan.steps.size()) {
    return std::nullopt; // Completion condition: nothing left to pursue.
  }
  CurrentStep out;
  out.objective = instance.id;
  out.stepIndex = plan->currentStep;
  out.step = plan->plan.steps[plan->currentStep]; // Copy (the plan may move).
  return out;
}

// ---------------------------------------------------------------------------
// Satisfaction (D5 step 1, D7's table)
// ---------------------------------------------------------------------------

/// \brief Is the step's goal already true for this agent?
///
/// The per-kind satisfaction check (§3.6's table): a satisfied step is
/// skipped via \c advanceStep with **no action events** (nothing was run).
/// The door kinds require the door to resolve (a no-door address is neither
/// satisfied nor startable — the door-resolution step fails it closed). A
/// malformed parameter is not satisfied (the later steps fail it closed).
bool isSatisfied(const WorldState &world, AgentId agent,
                 const PlannedAction &step, ActionKind kind) {
  switch (kind) {
  case ActionKind::kMove: {
    const RoomParameter *param = std::get_if<RoomParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    // Agent-scoped (SIM-043): the room read is findAgent's — characters'
    // composed and threats' standalone AgentState alike.
    const AgentState *agentState = findAgent(world, agent);
    return agentState != nullptr && agentState->room == param->room;
  }
  case ActionKind::kOpenDoor: {
    const DoorParameter *param = std::get_if<DoorParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    const std::optional<DoorStatus> status = world.environment().doorStatus(
        param->door.room, param->door.edgeIndex, param->door.t);
    return status.has_value() && statusAllowsPassage(*status);
  }
  case ActionKind::kCloseDoor: {
    const DoorParameter *param = std::get_if<DoorParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    const std::optional<DoorStatus> status = world.environment().doorStatus(
        param->door.room, param->door.edgeIndex, param->door.t);
    return status.has_value() && !statusAllowsPassage(*status);
  }
  case ActionKind::kWait:
    return false; // Never satisfied — the timing sink.
  case ActionKind::kFollow: {
    const EntityParameter *param = std::get_if<EntityParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    // The target's known room (D12's minimal follow): already there = the
    // step's goal is true. An unknown target is not satisfied (the
    // kKnowsAgent precondition fails it closed).
    const KnownEntity *known =
        findKnownEntity(world, agent, param->entity);
    if (known == nullptr) {
      return false;
    }
    const AgentState *agentState = findAgent(world, agent);
    return agentState != nullptr && agentState->room == known->lastKnownRoom;
  }
  case ActionKind::kStop: {
    const MovementState *movement = findMovement(world, agent);
    return movement != nullptr && movement->status == MovementStatus::kIdle;
  }
  case ActionKind::kAttack:
    // SIM-044: never satisfied — the goal is achieved by RESOLUTION
    // (the completion's damage), not by a state predicate already
    // holding; a repeated swing is a fresh attack, not a skip.
    return false;
  case ActionKind::kHide: {
    // SIM-045: satisfied iff the agent's ConcealmentState already says
    // hidden — the already-hidden skip (the step's goal is true; no
    // re-hide runs). The skip is the standard satisfaction shape:
    // startNext advances the step with **no action events** (nothing was
    // run). A missing component (entt-seam injection only) answers NOT
    // hidden: the action runs, and the completion's write degrades
    // fail-safe.
    const ConcealmentState *concealment = findConcealment(world, agent);
    return concealment != nullptr && concealment->hidden;
  }
  case ActionKind::kSearch:
    // SIM-045: never satisfied — the goal is achieved by RESOLUTION
    // (the seeded contest), not by a state predicate already holding
    // (the kAttack precedent); a repeated search is a fresh contest,
    // not a skip.
    return false;
  case ActionKind::kCount:
    break; // Sentinel: never a real kind.
  }
  return false;
}

// ---------------------------------------------------------------------------
// SIM-044: the attack resolution (the completion point's kind-aware block,
// proposal D2; SIM-045 appends the kSearch sibling — resolveSearch below)
// ---------------------------------------------------------------------------

/// The resolution's verdict: \c kResolved (the writes landed and
/// \c AttackResolved published) or the executor-precise failure reason
/// (\c kTargetUnavailable — the world moved under the swing;
/// \c kPreconditionFailed — the unresolvable config, a non-threat
/// attacker, fail-closed).
enum class AttackResolutionOutcome {
  kResolved,
  kTargetUnavailable,
  kPreconditionFailed,
};

/// \brief Apply one attack's resolution, in D2's fixed order: the
/// authoritative re-check, the config, the seeded hit check, the damage,
/// the producers (Q2-A), the pending-withdrawal record (Q1-A), and the
/// \c AttackResolved publication. The caller completes or fails the
/// record on the verdict — the resolution's writes precede
/// \c ActionCompleted (the door precedent).
///
/// The re-check is authoritative (SIM-027 D6's split): the target
/// resolves as a live agent **with a \c PhysicalCondition** and shares
/// the attacker's room; any divergence fails closed with \c
/// kTargetUnavailable (the component arm is belt-and-braces — every
/// spawned kind carries one since SIM-043 Q1-A). The config reads the
/// threat definition's \c ThreatAttackProperties; an unresolvable
/// definition (a non-threat attacker — hand-built only, unreachable via
/// generation) fails closed with \c kPreconditionFailed. The hit check is
/// the codebase's first production draw (\c kAttackStreamKey); \c chance
/// degrades per its contract — NaN and negatives miss, accuracy ≥ 1
/// always hits — so authors own the [0, 1] range (the fail-closed default
/// 0.0 misses; D6 ships no validation factory).
AttackResolutionOutcome resolveAttack(WorldState &world, AgentId attacker,
                                      AgentId target) {
  // (a) Re-check (authoritative): both agents resolve, the target carries
  //     a PhysicalCondition, and the rooms are equal.
  const AgentState *attackerState = findAgent(world, attacker);
  const AgentState *targetState = findAgent(world, target);
  if (attackerState == nullptr || targetState == nullptr ||
      findPhysicalCondition(world, target) == nullptr ||
      targetState->room != attackerState->room) {
    return AttackResolutionOutcome::kTargetUnavailable;
  }
  // (b) Config: the threat definition's attack properties (the one-member-
  //     per-ticket doctrine's second exercise). Unresolvable — a non-threat
  //     attacker — fails closed.
  const ThreatDefinition *def =
      findThreatDefinition(world, ThreatId(attacker.raw()));
  if (def == nullptr) {
    return AttackResolutionOutcome::kPreconditionFailed;
  }
  const ThreatAttackProperties &attack = def->properties.attack;
  // (c) Hit check — the seeded draw (SIM-006's stream-independence: this
  //     stream's draws never affect any other stream).
  const bool hit =
      world.random().stream(kAttackStreamKey).chance(attack.accuracy);
  // (d) Damage (hit only): clamped ≥ 0 at the arithmetic site — an attack
  //     never heals (the signed channel stays SIM-051's reserved recovery
  //     channel). The write path clamps to [0, 100] and publishes
  //     event-only-on-change (a hit on an incapacitated target at health
  //     0 lands at the floor: silent — no death, the clamp is the
  //     semantics, SIM-032's boundary).
  const ConditionValue damage =
      hit ? (attack.damage > 0 ? attack.damage : 0) : 0;
  if (hit) {
    static_cast<void>(applyConditionDelta(
        world, target, PhysicalDimension::kHealth, -damage));
    // SIM-045 — a landed blow blows cover; a miss leaves concealment
    // intact (concealment.hpp's reveal path 2). The reveal is a write,
    // so it lands here with the other resolution writes — before the
    // AttackResolved publication (the house order). The component
    // resolver answers null fail-safe (entt-seam injection only — both
    // spawn paths attach it): nothing to reveal, the resolution carries
    // on.
    entt::entity targetEntity{};
    if (EntityRegistry::tokenToEntt(EntityId(target), targetEntity)) {
      if (ConcealmentState *concealment =
              world.entities().enttRegistry().try_get<ConcealmentState>(
                  targetEntity)) {
        concealment->hidden = false;
      }
    }
  }
  // (e) Producers (Q2-A) — the character target ONLY (the producers are
  //     character-side components; a non-character target takes damage
  //     and skips them — fail-closed degradation, the resolvers answer
  //     null; unreachable via generation — the rule's findCharacter
  //     gate). Fires at the resolution, hit or miss: the danger is
  //     perceived; fear scales with damage (a miss → signal 0 → the
  //     channel's silent no-op), hostility/trust are fixed placeholders.
  const CharacterId targetCharacter(target.raw());
  if (findCharacter(world, targetCharacter) != nullptr) {
    PsychologyValue signal = 0;
    if (hit && damage > 0) {
      // Clamped to the channel's [0, 100] contract at the arithmetic
      // site (the clamp protects the resolution, not the channel —
      // out-of-range signals are rejected by accumulateFear anyway).
      signal = static_cast<PsychologyValue>(
          damage > kMaxPsychologyValue ? kMaxPsychologyValue : damage);
    }
    static_cast<void>(accumulateFear(world, targetCharacter, signal));
    // Hostility up + trust down (the placeholders). SIM-103 widened the
    // write path's target guard to accept any live agent (findAgent),
    // so a threat attacker now lands: hostility rises, trust falls
    // (clamped — a no-op at the 0 floor on a neutral victim). SIM-039
    // recorded this widening as its extension point.
    static_cast<void>(applyRelationshipDelta(
        world, EntityId(targetCharacter), EntityId(attacker),
        RelationshipDimension::kHostility, kAttackHostilityDelta));
    static_cast<void>(applyRelationshipDelta(
        world, EntityId(targetCharacter), EntityId(attacker),
        RelationshipDimension::kTrust, -kAttackTrustLoss));
  }
  // (f) Retreat record (Q1-A): the pending-withdrawal record — the
  //     threat owes a withdrawal for its most recent attack (overwritten
  //     per resolution; consumed when the kRetreat objective commits —
  //     decision_loop.cpp's ObjectiveStarted subscription). The registry
  //     write is the ThreatState component's only mutation site outside
  //     spawn (the drawer's landing); try_get answers "is a threat"
  //     fail-closed (unreachable for a resolved config — a threat
  //     definition resolved in (b) — but the guard costs nothing).
  entt::entity attackerEntity{};
  if (EntityRegistry::tokenToEntt(EntityId(attacker), attackerEntity)) {
    if (ThreatState *state =
            world.entities().enttRegistry().try_get<ThreatState>(
                attackerEntity)) {
      state->retreatFrom = target;
    }
  }
  // (g) Publish (D10): the outcome record — after the resolution's
  //     writes, before the caller's finishComplete (the door precedent:
  //     the world change precedes ActionCompleted). Misses publish too
  //     (hit = false, damage 0 — the attack resolved).
  world.events().publish(AttackResolved{attacker, target, hit, damage});
  // SIM-048 D6.3: the swing is audible — kImpact at the attacker's
  // position, hit OR miss (a miss is still a swing). The attacker is the
  // source; the emission rides the same house order (the resolution's
  // writes, the event, then the sound — before the caller's finishComplete).
  if (const AgentState *attackerState = findAgent(world, attacker)) {
    emitSound(world, SoundSpec{SoundCategory::kImpact, attacker,
                               attackerState->room, attackerState->position,
                               kImpactSoundRange});
  }
  return AttackResolutionOutcome::kResolved;
}

// ---------------------------------------------------------------------------
// SIM-045: the search resolution (the completion point's second kind-aware
// block — the resolveAttack template)
// ---------------------------------------------------------------------------

/// \brief Apply one search's resolution, in SIM-045's fixed order: the
/// searcher's own room, the concealed-contender filter (the observables
/// seam, ascending token order), ONE contender (the first — lowest
/// token), the attribute-driven contest chance, the seeded roll, the
/// reveal + observation on success, and the \c SearchResolved publication.
/// The caller always completes the record afterwards: every outcome
/// publishes (found / missed / no concealed contender) — there is no
/// executor-precise failure shape here (an unresolvable searcher and an
/// empty room both resolve \c kNoConcealed). The resolution's writes
/// precede \c ActionCompleted (the \c AttackResolved precedent).
///
/// The same-room filter is **resolution-time truth, not AI detection**:
/// the contender's authoritative room is re-read through \c findAgent
/// (the \c resolveAttack authoritative-recheck precedent) — a search
/// finds who is actually there, whatever the searcher believes. ONE
/// contender per resolution — the first (lowest token): a success reveals
/// it, dropping it out of the concealed set, so later searches contest
/// the next concealed agent in token order; a miss leaves the contender
/// hidden (the contest may repeat against the same agent).
void resolveSearch(WorldState &world, AgentId searcher) {
  // (a) The searcher's own room (own state — findAgent, the agent-scoped
  //     resolver). Unresolvable (the world moved under the step): nothing
  //     can share "the searcher's room" — the kNoConcealed outcome below.
  const AgentState *searcherState = findAgent(world, searcher);

  // (b) Contenders: the observables seam (R1 — ascending token order by
  //     construction), filtered to the entities that are not the
  //     searcher, share the searcher's room (the authoritative
  //     findAgent re-check above — resolution-time truth, not AI
  //     detection), and are concealed (findConcealment → hidden; a
  //     missing component answers NOT hidden — fail-safe, the gate's
  //     posture). The first match is THE contender: one per resolution.
  EntityId contender = invalidId<EntityId>();
  if (searcherState != nullptr) {
    for (const EntityId candidate : findObservables(world)) {
      if (candidate == EntityId(searcher)) {
        continue; // Self-searching is not a contest.
      }
      const AgentState *candidateState = findAgent(world, candidate);
      if (candidateState == nullptr) {
        continue; // Defensive: the seam answers observable entities only.
      }
      if (candidateState->room != searcherState->room) {
        continue; // Resolution-time same-room truth.
      }
      const ConcealmentState *concealment =
          findConcealment(world, candidate);
      if (concealment == nullptr || !concealment->hidden) {
        continue; // Not concealed: not a contender.
      }
      contender = candidate;
      break; // The first (lowest token): ONE contender per resolution.
    }
  }

  // (c) No concealed contender: the kNoConcealed outcome — \c target is
  //     the invalid AgentId marker (the payload doc's contract). NO draw
  //     is made: a stream's draws depend on the draw count (SIM-006), so
  //     drawing for an empty room would shift every later draw of the
  //     stream; the contest draws only when there is someone to contest
  //     (determinism holds — the draw script is a function of the world,
  //     not of the walk's length).
  if (!contender.valid()) {
    world.events().publish(
        SearchResolved{searcher, invalidId<AgentId>(), false,
                       SearchOutcomeReason::kNoConcealed});
    return;
  }

  // (d) The contest chance: base × the searcher's awareness term × the
  //     contender's stealth term × the contender's agility term — the
  //     centred-multiplier shape of the detection family
  //     (effectiveRangeFrom's pattern), each fraction sanitised through
  //     attributeFractionNormalised (non-finite → neutral 0.5 — the
  //     fail-closed normaliser; an unresolvable definition is average,
  //     never extreme) and the arithmetic order fixed (determinism). At
  //     neutral/neutral/neutral every term is × 1.0f exactly, so the
  //     neutral contest is kSearchBaseChance bit-for-bit.
  const std::array<float, kAttributeCount> searcherFractions =
      attributeFractionsOf(world, searcher);
  const std::array<float, kAttributeCount> contenderFractions =
      attributeFractionsOf(world, contender);
  const float awareness = attributeFractionNormalised(
      searcherFractions[static_cast<std::size_t>(AttributeKind::kAwareness)]);
  const float stealth = attributeFractionNormalised(
      contenderFractions[static_cast<std::size_t>(AttributeKind::kStealth)]);
  const float agility = attributeFractionNormalised(
      contenderFractions[static_cast<std::size_t>(AttributeKind::kAgility)]);
  const float awarenessTerm =
      1.0f + (awareness - 0.5f) * 2.0f * kSearchAwarenessWeight;
  const float stealthTerm =
      1.0f - (stealth - 0.5f) * 2.0f * kSearchStealthWeight;
  const float agilityTerm =
      1.0f - (agility - 0.5f) * 2.0f * kSearchAgilityWeight;
  float chance = kSearchBaseChance * awarenessTerm * stealthTerm * agilityTerm;
  // The clamp: chance() degrades gracefully per its contract (p ≤ 0
  // always misses, p ≥ 1 always hits), but the clamped value is what the
  // seeded roll consumes AND what the observation's confidence records
  // — an out-of-range probability must not ride out as a confidence
  // either (the weights are placeholders: extreme attribute extremes
  // could push the raw product past a bound until SIM-063 tunes).
  if (chance < 0.0f) {
    chance = 0.0f;
  } else if (chance > 1.0f) {
    chance = 1.0f;
  }

  // (e) The seeded roll — ONE draw (SIM-006's stream-independence: this
  //     stream's draws never affect any other stream — the attack's
  //     included).
  const bool found = world.random().stream(kSearchStreamKey).chance(chance);

  if (found) {
    // (f) Success: cover blown — the contender's hidden flag clears
    //     (concealment.hpp's reveal path 3). The write precedes the
    //     publications (the house order). The component resolver answers
    //     null fail-safe (entt-seam injection only — both spawn paths
    //     attach it): nothing to reveal, the resolution still records
    //     the find.
    entt::entity contenderEntity{};
    if (EntityRegistry::tokenToEntt(contender, contenderEntity)) {
      if (ConcealmentState *concealment =
              world.entities().enttRegistry().try_get<ConcealmentState>(
                  contenderEntity)) {
        concealment->hidden = false;
      }
    }
    // The observation — the ONE observation channel: observer=searcher,
    // observed=contender, the contender's ACTUAL current position
    // (findAgent — resolution-time truth; the defensive null is
    // unreachable — the contender resolved moments ago inside this
    // resolution), time = world.now(), confidence = the contest chance
    // (the graded-confidence field's first grader — the field existed
    // for exactly this, perception.hpp's R5 placeholder), reason =
    // kSameRoom. NO ThreatDetected rides out: recognition stays
    // perception's job (SIM-040 D8); future fear wiring may subscribe to
    // the search event instead (the recorded seam).
    const AgentState *contenderState = findAgent(world, contender);
    if (contenderState != nullptr) {
      world.events().publish(ObservationMade{Observation{
          searcher, contender, contenderState->room,
          contenderState->position, world.now(), chance,
          ObservationKind::kSameRoom, searcher}});
    }
    // The raw() domain exit (the resolveAttack precedent): the seam's
    // EntityId re-tags into the executor's AgentId domain for the
    // payload — the lookup, not the tag, decided it is an agent.
    world.events().publish(SearchResolved{
        searcher, AgentId(contender.raw()), true, SearchOutcomeReason::kFound});
    return;
  }

  // (g) Miss: the contender stays hidden; the search resolved anyway
  //     (the record publishes — a miss is an outcome, not a failure).
  world.events().publish(SearchResolved{
      searcher, AgentId(contender.raw()), false, SearchOutcomeReason::kMissed});
}

// ---------------------------------------------------------------------------
// Route selection (D5 step 5, D12)
// ---------------------------------------------------------------------------

/// \brief Compute the delegated kind's route (the caller-side route selection
/// movement.hpp R5 names — the executor is the planned-move caller).
///
/// kMove routes to the parameter's room; kFollow routes to the target's
/// **known** room (D12's minimal follow — full tracking is SIM-028's). The
/// route is the edge list \c startMovement consumes (the door decisions
/// travel with it). False when the endpoints do not resolve or no route
/// exists (the caller fails the step \c kNoRoute).
bool computeRoute(const WorldState &world, AgentId agent,
                  const PlannedAction &step, ActionKind kind,
                  std::vector<NavigationEdge> &outRoute) {
  // Agent-scoped (SIM-043): the start room is findAgent's.
  const AgentState *agentState = findAgent(world, agent);
  if (agentState == nullptr) {
    return false;
  }
  const RoomId from = agentState->room;
  RoomId to;
  if (kind == ActionKind::kMove) {
    const RoomParameter *param = std::get_if<RoomParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    to = param->room;
  } else { // kFollow
    const EntityParameter *param = std::get_if<EntityParameter>(&step.parameter);
    if (param == nullptr) {
      return false;
    }
    const KnownEntity *known =
        findKnownEntity(world, agent, param->entity);
    if (known == nullptr) {
      return false; // Unknown target: the kKnowsAgent precondition fails it.
    }
    to = known->lastKnownRoom;
  }
  std::vector<RoomId> path; // The room chain: not consumed here, but the
                            // edge overload requires the out-parameter.
  const PathResult result =
      world.environment().findPath(from, to, path, outRoute);
  return result == PathResult::kOk;
}

// ---------------------------------------------------------------------------
// Progress (D13)
// ---------------------------------------------------------------------------

/// \brief Write the objective's progress from its plan's consumption.
///
/// \c consumedSteps / \c totalSteps, read from the managed plan **after**
/// \c advanceStep moved the index (so a completion reads \c 1.0). An empty
/// plan (\c totalSteps == 0) has no formula — \c syncCompletedProgress's
/// observation writes its \c 1.0 instead. Writes through the sanctioned
/// mutable \c find (the manager adds no mutator — SIM-018's rule honoured);
/// a missing holding (the objective ended) is a no-op. Never touches the
/// objective's status (reaching 1.0 auto-completes nothing).
void writeProgressFromPlan(WorldState &world, ObjectiveId objective) {
  const ManagedPlan *plan = world.plans().find(world, objective);
  if (plan == nullptr) {
    return;
  }
  const std::size_t total = plan->plan.steps.size();
  if (total == 0) {
    return;
  }
  const float progress =
      static_cast<float>(plan->currentStep) / static_cast<float>(total);
  if (ObjectiveEntry *entry = world.objectives().find(world, objective)) {
    entry->instance.progress = progress;
  }
}

} // namespace

// ---------------------------------------------------------------------------
// ActionExecutor: the public surface
// ---------------------------------------------------------------------------

const ActionInstance *ActionExecutor::find(const WorldState &world,
                                           AgentId agent) const
    noexcept {
  // Dead-owner invisibility: a dead agent's record is invisible here
  // (the reasoned sweep clears it, never silently).
  if (findAgent(world, agent) == nullptr) {
    return nullptr;
  }
  const auto it = records_.find(agent);
  if (it == records_.end()) {
    return nullptr;
  }
  return &it->second;
}

ActionInterruptResult ActionExecutor::interruptAction(WorldState &world,
                                                      AgentId agent) {
  // Fixed check order (agent → record → policy); the rejections change
  // nothing and publish nothing.
  if (findAgent(world, agent) == nullptr) {
    return ActionInterruptResult::kUnknownCharacter;
  }
  const auto it = records_.find(agent);
  if (it == records_.end()) {
    return ActionInterruptResult::kNoAction;
  }
  if (policyOf(it->second.kind) == ActionInterruptionPolicy::kUninterruptible) {
    return ActionInterruptResult::kWrongPolicy; // Committed once begun.
  }
  // Interruptible: clear the record, publish the reasoned ending. A
  // delegated movement is NOT cancelled (D9's flagged ruling — it runs to
  // its natural end; its arrival stamp finds no record). The plan is
  // untouched (the caller composes the plan-level response).
  const ActionId action = it->second.action;
  records_.erase(it);
  world.events().publish(ActionInterrupted{action, agent,
                                           ActionInterruptReason::kExplicit});
  return ActionInterruptResult::kInterrupted;
}

// ---------------------------------------------------------------------------
// ActionExecutor: the handler-facing stamps (friend: installActionExecutor)
// ---------------------------------------------------------------------------

void ActionExecutor::stampArrived(AgentId agent) noexcept {
  const auto it = records_.find(agent);
  if (it == records_.end() || !isDelegatedKind(it->second.kind)) {
    return; // No record, or a non-delegated record ignores movement events.
  }
  // Collision guard (D9's stamp attribution): a record carries at most one
  // movement outcome. If its movement already ended, an arrival landing now
  // belongs to a *different* movement (an external takeover whose replacement
  // finished in the same resolve window) and must not complete the step.
  // The movement system publishes the old movement's terminal event before
  // the new plan's events (movement.hpp R6), so the first stamp is the
  // in-flight movement's — first stamp wins.
  if (it->second.ended) {
    return;
  }
  it->second.arrived = true;
}

void ActionExecutor::stampMovementEnded(AgentId agent,
                                        MovementInterruptReason reason)
    noexcept {
  const auto it = records_.find(agent);
  if (it == records_.end() || !isDelegatedKind(it->second.kind)) {
    return;
  }
  // Collision guard (see stampArrived): first stamp wins. An outcome already
  // recorded is the in-flight movement's; a later stamp belongs to a different
  // movement and must not overwrite it (nor the routed reason).
  if (it->second.arrived || it->second.ended) {
    return;
  }
  it->second.ended = true;
  it->second.endingReason = reason;
}

void ActionExecutor::stampPlanReplaced(ObjectiveId objective) noexcept {
  for (auto &[agent, record] : records_) {
    if (record.objective == objective) {
      record.planReplaced = true;
    }
  }
}

// ---------------------------------------------------------------------------
// ActionExecutor: the endings (friend: updateActions)
// ---------------------------------------------------------------------------

void ActionExecutor::finishComplete(WorldState &world, AgentId agent,
                                    const ActionInstance &record,
                                    bool bridgeToPlan) {
  const ActionId action = record.action;
  const ObjectiveId objective = record.objective;
  const ActionKind kind = record.kind; // Copy: the record is erased below.
  records_.erase(agent); // State first: the record is gone before the
                             // event describes it (the house order).
  world.events().publish(ActionCompleted{action, agent});
  // SIM-032: the action's exertion lands at completion — the per-kind
  // table (physical_condition.hpp), applied after ActionCompleted (the
  // completion is recorded, then its bodily consequence) and before the
  // plan bridge. Empty table entries (wait, stop) are no-ops. The record
  // guaranteed a live agent with the component, so the call cannot
  // fail validation.
  static_cast<void>(applyActionConditionEffects(world, agent, kind));
  if (bridgeToPlan) {
    // The action event precedes the plan-layer event (ordering rule);
    // advanceStep's guard no-ops for a non-engaged plan (index preserved).
    world.plans().advanceStep(world, objective);
    writeProgressFromPlan(world, objective);
  }
}

void ActionExecutor::finishInterrupted(WorldState &world,
                                       AgentId agent,
                                       const ActionInstance &record,
                                       ActionInterruptReason reason) {
  const ActionId action = record.action;
  records_.erase(agent);
  world.events().publish(ActionInterrupted{action, agent, reason});
  // No plan-layer call: an interruption does not touch the plan — the
  // caller composes the plan-level response (SIM-028).
}

void ActionExecutor::finishFailed(WorldState &world, AgentId agent,
                                  const ActionInstance &record,
                                  ActionFailureReason reason,
                                  bool bridgeToPlan) {
  const ActionId action = record.action;
  const ObjectiveId objective = record.objective;
  records_.erase(agent);
  // ActionFailed precedes the plan-layer event (cause before effect).
  world.events().publish(ActionFailed{action, agent, reason});
  if (bridgeToPlan) {
    // The failure bridge (SIM-026 D5): kExecutionFailed carries no
    // sub-reason (the action's diagnostics ride its own records); the
    // persistence differential runs inside failPlan — a transient objective
    // ends through it exactly once.
    world.plans().failPlan(
        world, objective,
        PlanFailure{PlanFailureReason::kExecutionFailed});
  }
}

void ActionExecutor::tryCompleteTimed(WorldState &world,
                                      AgentId agent,
                                      const ActionInstance &record,
                                      bool bridgeToPlan) {
  const SimDuration elapsed = world.now() - record.startedAt;
  if (elapsed < record.duration) {
    return; // Still running — the duration is not consumed.
  }
  // The completion instant: a door kind applies its validated transition;
  // a rejection is the executor-precise failure (the broken-door edge —
  // SIM-024 §3.3). SIM-044's kAttack applies its resolution block (D2 —
  // the kind-aware site the ticket adds, the only reader of threat
  // content); a rejection is the same
  // executor-precise failure shape, with kTargetUnavailable separating
  // "the world moved under the swing" from body refusal (D8). SIM-045's
  // kHide is a state write (the ConcealmentState set — no domain event,
  // no failure shape) and kSearch applies the search resolution block
  // (every outcome publishes SearchResolved; the completion always
  // follows). kWait has no transition and completes directly.
  if (record.kind == ActionKind::kAttack) {
    const EntityParameter *param =
        std::get_if<EntityParameter>(&record.parameter);
    if (param == nullptr) {
      // Malformed (out of contract): the attack kind's parameter is not
      // an EntityParameter. Fail closed.
      finishFailed(world, agent, record,
                   ActionFailureReason::kPreconditionFailed, bridgeToPlan);
      return;
    }
    // The raw() domain exit: the grounded EntityParameter's entity is an
    // EntityId; the resolution's writes and the AttackResolved payload are
    // AgentId-scoped (the executor's domain — the upcast doctrine).
    switch (resolveAttack(world, agent, AgentId(param->entity.raw()))) {
    case AttackResolutionOutcome::kTargetUnavailable:
      finishFailed(world, agent, record,
                   ActionFailureReason::kTargetUnavailable, bridgeToPlan);
      return;
    case AttackResolutionOutcome::kPreconditionFailed:
      finishFailed(world, agent, record,
                   ActionFailureReason::kPreconditionFailed, bridgeToPlan);
      return;
    case AttackResolutionOutcome::kResolved:
      break; // The resolution's writes precede ActionCompleted (D2 step 8).
    }
  } else if (record.kind == ActionKind::kHide) {
    // SIM-045: the completion sets the agent's ConcealmentState — the
    // state write first, then the lifecycle event (the house order;
    // finishComplete's ActionCompleted follows). No domain event for
    // hide: the state change + ActionCompleted are the record. A missing
    // component (entt-seam injection only — both spawn paths attach it)
    // degrades fail-safe: nothing to conceal, the completion carries on.
    entt::entity entity{};
    if (EntityRegistry::tokenToEntt(EntityId(agent), entity)) {
      if (ConcealmentState *concealment =
              world.entities().enttRegistry().try_get<ConcealmentState>(
                  entity)) {
        concealment->hidden = true;
      }
    }
  } else if (record.kind == ActionKind::kSearch) {
    // SIM-045: the search resolution — the kind-aware block the
    // resolveAttack template. Every outcome publishes SearchResolved
    // (the resolution's writes precede the event, the event precedes
    // ActionCompleted — the house order); there is no executor-precise
    // failure shape, so the completion always follows.
    resolveSearch(world, agent);
  } else if (record.kind == ActionKind::kOpenDoor ||
             record.kind == ActionKind::kCloseDoor) {
    const DoorParameter *param = std::get_if<DoorParameter>(&record.parameter);
    if (param == nullptr) {
      // Malformed (out of contract): the door kind's parameter is not a
      // DoorParameter. Fail closed.
      finishFailed(world, agent, record,
                   ActionFailureReason::kPreconditionFailed, bridgeToPlan);
      return;
    }
    const Status transition =
        (record.kind == ActionKind::kOpenDoor)
            ? world.environment().openDoor(param->door.room,
                                           param->door.edgeIndex, param->door.t)
            : world.environment().closeDoor(param->door.room,
                                            param->door.edgeIndex,
                                            param->door.t);
    if (transition != Status::kOk) {
      finishFailed(world, agent, record,
                   ActionFailureReason::kDoorTransitionRejected, bridgeToPlan);
      return;
    }
    // SIM-048 D6.2: the door creaks — kDoor at the actor's position/room,
    // after the successful transition (the world change precedes the sound;
    // a rejected transition above emitted nothing and returns — no
    // transition, no creak). The actor is the source (a heard creak is a
    // belief about the actor — what kInvestigate consumes). The door
    // position (wall lerp) was considered and refused for v1: geometry work
    // no consumer reads.
    if (const AgentState *actorState = findAgent(world, agent)) {
      emitSound(world, SoundSpec{SoundCategory::kDoor, agent,
                                 actorState->room, actorState->position,
                                 kDoorSoundRange});
    }
  }
  finishComplete(world, agent, record, bridgeToPlan);
}

// ---------------------------------------------------------------------------
// ActionExecutor: the consume path (D4, D8, D9)
// ---------------------------------------------------------------------------

void ActionExecutor::consumeRecord(WorldState &world, AgentId agent) {
  const auto it = records_.find(agent);
  if (it == records_.end()) {
    return; // Defensive: transitionAgent guarantees a record here.
  }
  const ActionInstance &record = it->second;

  // The plan bridge: look the record's objective up. A null result is the
  // dead-owner / not-held invisibility (the holding lookup filters; an
  // orphaned plan is invisible) — the objective ended or the owner died.
  const ManagedPlan *plan = world.plans().find(world, record.objective);
  if (plan == nullptr) {
    finishInterrupted(world, agent, record,
                      ActionInterruptReason::kObjectiveEnded);
    return;
  }

  const bool uninterruptible =
      policyOf(record.kind) == ActionInterruptionPolicy::kUninterruptible;

  // Plan replaced (the PlanReplanned stamp): the plan the step belonged to
  // is gone. Interruptible → stop (the new plan is picked up fresh); the
  // uninterruptible kinds (the door ops) run to completion without advancing
  // (the plan is gone — advancing would advance the replacement).
  if (record.planReplaced) {
    if (uninterruptible) {
      tryCompleteTimed(world, agent, record, /*bridgeToPlan=*/false);
    } else {
      finishInterrupted(world, agent, record,
                        ActionInterruptReason::kPlanReplaced);
    }
    return;
  }

  // Plan interrupted: the unconditional plan-level interruption (SIM-026
  // D6) meets the action policy here — the reconciliation the ticket names.
  if (plan->state == PlanState::kInterrupted) {
    if (uninterruptible) {
      // Run to completion; advanceStep guards to kEngaged (no-ops), so the
      // index is preserved for a later resume.
      tryCompleteTimed(world, agent, record, /*bridgeToPlan=*/true);
    } else {
      finishInterrupted(world, agent, record,
                        ActionInterruptReason::kPlanInterrupted);
    }
    return;
  }

  // Plan completed / failed under the action (out of contract — the caller
  // ended the plan while an action ran; SIM-068's territory). The matrix
  // does not cover it; clear the record with the closest reason and no plan
  // call (the plan layer already recorded its own ending).
  if (plan->state != PlanState::kEngaged) {
    finishInterrupted(world, agent, record,
                      ActionInterruptReason::kPlanInterrupted);
    return;
  }

  // Plan engaged — the normal consume.
  if (isDelegatedKind(record.kind)) {
    if (record.arrived) {
      // Arrival: the movement system already wrote the room and position
      // (the +kInRoom resolution point is movement's); the executor consumes
      // the step and completes.
      finishComplete(world, agent, record, /*bridgeToPlan=*/true);
    } else if (record.ended) {
      if (record.endingReason == MovementInterruptReason::kNoRoute ||
          record.endingReason == MovementInterruptReason::kPathInvalid) {
        // Give-up: the step's goal is unreachable and the sequence broke.
        finishFailed(world, agent, record,
                     ActionFailureReason::kMovementInterrupted,
                     /*bridgeToPlan=*/true);
      } else {
        // kCancelled / kSuperseded — external takeover (today still the
        // order channel's). The plan is NOT at fault; it is untouched.
        finishInterrupted(world, agent, record,
                          ActionInterruptReason::kCancelled);
      }
    }
    // Else: still running — the stamp has not arrived (the one-turn lag).
    return;
  }

  // Timed kind (wait, openDoor, closeDoor, attack): the duration
  // consumption.
  tryCompleteTimed(world, agent, record, /*bridgeToPlan=*/true);
}

// ---------------------------------------------------------------------------
// ActionExecutor: the start pipeline (D5)
// ---------------------------------------------------------------------------

void ActionExecutor::startNext(WorldState &world, AgentId agent) {
  const std::optional<CurrentStep> current =
      resolveCurrentStep(world, agent);
  if (!current.has_value()) {
    return; // Nothing to pursue this turn.
  }
  const ObjectiveId objective = current->objective;
  const PlannedAction step = current->step; // Copy (the plan may move).

  // (2) Registry: the step's ActionId resolves. (Checked first among the
  // failure sources — a step whose action does not resolve is malformed and
  // fails closed before anything else reads it.)
  const ActionDefinition *def = world.actions().get(step.action);
  if (def == nullptr) {
    world.events().publish(
        ActionFailed{step.action, agent,
                     ActionFailureReason::kPreconditionFailed});
    world.plans().failPlan(
        world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
    return;
  }
  const ActionKind kind = def->kind;

  // (1) Satisfaction check: the goal already true → skip via advanceStep,
  // no action events. (The resume reconciliation falls out of it — D10.)
  if (isSatisfied(world, agent, step, kind)) {
    world.plans().advanceStep(world, objective);
    writeProgressFromPlan(world, objective);
    return;
  }

  // (3) Door resolution: the DoorRef addresses a live door (the planner's
  // address is re-read against Environment's state); no door → fail closed.
  if (kind == ActionKind::kOpenDoor || kind == ActionKind::kCloseDoor) {
    const DoorParameter *param = std::get_if<DoorParameter>(&step.parameter);
    if (param == nullptr ||
        !world.environment()
             .doorStatus(param->door.room, param->door.edgeIndex,
                         param->door.t)
             .has_value()) {
      world.events().publish(
          ActionFailed{step.action, agent,
                       ActionFailureReason::kPreconditionFailed});
      world.plans().failPlan(
          world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
      return;
    }
  }

  // (4) Preconditions: the kind's declared preconditions, grounded with the
  // step's parameter and evaluated against **authoritative** state (the
  // planner's simulated evaluation is a model; this is the truth — D6). Any
  // ungroundable or unheld precondition fails the step closed.
  for (const PredicateKind pk :
       kActionPreconditions[static_cast<std::size_t>(kind)]) {
    const std::optional<Predicate> grounded = groundPredicate(pk, step.parameter);
    if (!grounded.has_value() ||
        !holdsPredicate(world, agent, *grounded)) {
      world.events().publish(
          ActionFailed{step.action, agent,
                       ActionFailureReason::kPreconditionFailed});
      world.plans().failPlan(
          world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
      return;
    }
  }

  // (4b) Capability (SIM-032): the single execution question — may this
  // body attempt this kind right now? The executor's only contact with
  // physical condition (actionPossibleNow resolves the live component and
  // consults the one rule). A refusal fails the step closed through the
  // same bridge as a precondition failure: the condition changed since the
  // plan was made — the mid-route bite (SIM-032 proposal §3.7: the leg in
  // flight ran to completion; this is the next boundary).
  if (!actionPossibleNow(world, agent, kind)) {
    world.events().publish(
        ActionFailed{step.action, agent,
                     ActionFailureReason::kPreconditionFailed});
    world.plans().failPlan(
        world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
    return;
  }

  // (5) Route (delegated kinds): the caller-side route selection movement.hpp
  // R5 names; the edge list startMovement consumes.
  std::vector<NavigationEdge> route;
  if (isDelegatedKind(kind) &&
      !computeRoute(world, agent, step, kind, route)) {
    world.events().publish(
        ActionFailed{step.action, agent, ActionFailureReason::kNoRoute});
    world.plans().failPlan(
        world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
    return;
  }

  // kStop is instantaneous (duration 0): the event trio in queue order
  // (ActionStarted → MovementInterrupted{kCancelled} → ActionCompleted),
  // then the plan advances. No record lingers — the action started and
  // completed within this update.
  if (kind == ActionKind::kStop) {
    world.events().publish(ActionStarted{step.action, agent});
    cancelMovement(world, agent); // Publishes kCancelled iff moving (the
                                      // satisfaction check guaranteed moving).
    world.events().publish(ActionCompleted{step.action, agent});
    // SIM-032: kStop's table entry is empty today; the call keeps every
    // completion path uniform (a no-op until the table says otherwise),
    // in the same relative order as finishComplete.
    static_cast<void>(applyActionConditionEffects(world, agent, kind));
    world.plans().advanceStep(world, objective);
    writeProgressFromPlan(world, objective);
    return;
  }

  // Delegated kinds: hand the route to the movement system (the +kMoving
  // resolution point is movement's — the kMoving contract stays in sync). A
  // validate-first rejection fails the step closed (a failed start leaves no
  // record).
  if (isDelegatedKind(kind)) {
    const Status started = startMovement(world, agent, route);
    if (started != Status::kOk) {
      world.events().publish(
          ActionFailed{step.action, agent, ActionFailureReason::kNoRoute});
      world.plans().failPlan(
          world, objective, PlanFailure{PlanFailureReason::kExecutionFailed});
      return;
    }
  }

  // (6) Commit: the record exists (state populated), then ActionStarted
  // publishes (the house order — a delivered event always describes a made
  // record).
  ActionInstance record;
  record.action = step.action;
  record.objective = objective;
  record.stepIndex = current->stepIndex;
  record.kind = kind;
  record.parameter = step.parameter;
  record.startedAt = world.now();
  record.duration = def->estimatedDuration;
  record.delegated = isDelegatedKind(kind);
  records_[agent] = record;
  world.events().publish(ActionStarted{step.action, agent});
}

// ---------------------------------------------------------------------------
// ActionExecutor: the per-turn drive (friend: updateActions)
// ---------------------------------------------------------------------------

void ActionExecutor::sweepDeadRecords(WorldState &world) {
  // Phase A: a dead owner's record is cleared through the reasoned path,
  // never silently (the guarantee §3.15). The erase uses the returned
  // iterator (safe mid-iteration); the event carries the dead agent's
  // id as data (an event payload is a snapshot, never a live token).
  for (auto it = records_.begin(); it != records_.end();) {
    if (findAgent(world, it->first) == nullptr) {
      const ActionId action = it->second.action;
      const AgentId agent = it->first;
      it = records_.erase(it);
      world.events().publish(ActionInterrupted{action, agent,
                                               ActionInterruptReason::kObjectiveEnded});
    } else {
      ++it;
    }
  }
}

void ActionExecutor::transitionAgent(WorldState &world,
                                         AgentId agent) {
  // The completed-plan progress housekeeping first (D13): an empty plan
  // that completed at engage carries 1.0 (its 0/0 has no formula).
  syncCompletedProgress(world, agent);
  if (records_.find(agent) != records_.end()) {
    consumeRecord(world, agent);
  } else {
    startNext(world, agent);
  }
}

void ActionExecutor::syncCompletedProgress(WorldState &world,
                                           AgentId agent) {
  const ObjectiveSet *set = world.objectives().findSet(world, agent);
  if (set == nullptr || !set->primary.has_value()) {
    return;
  }
  const ObjectiveInstance &instance = set->primary->instance;
  if (instance.status != ObjectiveStatus::kActive) {
    return;
  }
  const ManagedPlan *plan = world.plans().find(world, instance.id);
  if (plan == nullptr || plan->state != PlanState::kCompleted) {
    return;
  }
  // A completed plan is a completed pursuit: progress 1.0 (the empty plan's
  // already-satisfied goal included). Idempotent; never touches the status.
  if (ObjectiveEntry *entry = world.objectives().find(world, instance.id)) {
    entry->instance.progress = 1.0f;
  }
}

// ---------------------------------------------------------------------------
// The systems
// ---------------------------------------------------------------------------

void updateActions(WorldState &world) {
  ActionExecutor &executor = world.executions();
  // Phase A: clear the dead owners' records (the reasoned path).
  executor.sweepDeadRecords(world);
  // Phase B: every live agent, ascending token order, one transition
  // each (the SIM-012 rule; at most one transition per agent per turn —
  // D4).
  for (const AgentId agent : liveAgents(world)) {
    executor.transitionAgent(world, agent);
  }
}

void installActionExecutor(WorldState &world) {
  // The three thin handlers (D8): they stamp the in-flight records and leave
  // all judgement to updateActions. Once per world, before the first resolve
  // (the bus has no unsubscribe API — the installKnowledge precondition).
  world.events().subscribe<MovementCompleted>(
      [](const MovementCompleted &event, WorldState &target) {
        target.executions().stampArrived(event.character);
      });
  world.events().subscribe<MovementInterrupted>(
      [](const MovementInterrupted &event, WorldState &target) {
        target.executions().stampMovementEnded(event.character,
                                               event.reason);
      });
  world.events().subscribe<PlanReplanned>(
      [](const PlanReplanned &event, WorldState &target) {
        target.executions().stampPlanReplaced(event.objective);
      });
}

} // namespace barricade