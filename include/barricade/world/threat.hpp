#pragma once

/// \file
/// \brief Threat definitions and runtime state (SIM-039).
///
/// \par What this is
/// The first agent kind beside characters: the authored \c ThreatDefinition
/// and its properties (attributes, capabilities, senses — the content M4's
/// tickets consume), the runtime \c ThreatState, and the controlled
/// operations that spawn threats, move them and query their state. Threats
/// are agents **without duplication**: they reuse the agent-level
/// infrastructure SIM-010 built for characters — the \c AgentCatalog
/// definition store (threat definitions live in the same variant as character
/// definitions), the \c AgentDefinitionId domain, the shared \c AgentState
/// location component (\c findAgent resolves threats through its standalone
/// arm) and the \c EntityId-based resolver signatures (\c findAttributeSet,
/// \c attributeFractionsOf) — whose contracts promised exactly this
/// extension ("SIM-039's threats resolve through the same signature once
/// ThreatState exists — no signature change").
///
/// \par The definition / runtime split
/// Identical to characters (character.hpp): \c ThreatDefinition is immutable
/// authored data that lives only in the \c AgentCatalog; runtime state stores
/// an \c AgentDefinitionId **by value** — never definition data, never a
/// pointer into the catalog. Two threats spawned from the same definition
/// share one catalog entry; mutating runtime state can never touch the
/// definition, and the invariant is structural. Definitions outlive
/// instances: destroying a threat removes its components, the catalog entry
/// is untouched.
///
/// \par No subclassing — variety is data
/// The ticket's "avoid one hard-coded subclass per monster archetype": there
/// is no threat type hierarchy, no virtual dispatch and no per-archetype
/// code. Threat variety is authored \c ThreatDefinition data — attributes
/// (the SIM-030 \c AttributeSet, reused as-is), explicit capabilities
/// (\c ThreatCapabilities), sensory configuration (\c ThreatSenses) — and
/// the systems that read it (SIM-040 perception, SIM-042 objective
/// generation, SIM-043/044/045 actions) branch on the data, never on a type.
/// \c ThreatProperties follows the \c CharacterProperties doctrine: it gains
/// exactly one member per content type, when its ticket lands (behaviour
/// configuration arrives with SIM-042; the struct is the extension point).
///
/// \par Location model
/// A threat's location is a **standalone \c AgentState component**, not
/// composed inside \c ThreatState — the shape \c findAgent's contract
/// reserved for future agent kinds ("for future agent kinds that carry a
/// standalone \c AgentState component, that component directly",
/// character.hpp). Every kind-agnostic system reads threat location through
/// \c findAgent with no kind check; the strict-interior invariant and its
/// validation are character.hpp's, applied identically by \c spawnThreat and
/// \c setThreatLocation (the rule is a private validation rule of each
/// module — the movement.cpp precedent).
///
/// \par Component set at spawn
/// A threat spawns with the agent infrastructure M4 consumes: \c ThreatState
/// (kind + definition reference), the standalone \c AgentState (location),
/// the idle \c MovementState (SIM-012 R1 — always present, never detached),
/// the \c Senses mapped from the authored \c ThreatSenses (SIM-040 D6 —
/// fail-closed per sense; a threat that authors no senses gets the empty
/// component, attached and detecting nothing), the empty \c KnowledgeBase
/// (SIM-014 — always present, never detached; filled from spawn by the
/// shipped handlers, and SIM-041's read-side query — \c recentHearings —
/// surfaces its heard disturbances) and the healthy \c PhysicalCondition
/// (SIM-043 Q1-A — the same component and \c healthy() shape
/// spawnCharacter attaches; the condition gate's landing: with the
/// component present the single fail-closed rule decides for threats
/// exactly as for characters, and threats tire under exertion). The
/// remaining character-family runtime components (\c PsychologyState, \c
/// RelationshipMap) are **not** attached: their modules' write paths are
/// character-kind-guarded, and no ticket requires them on a threat — the
/// fail-closed resolvers (psychology, relationship) answer null for agents
/// without the component. SIM-044 made threats damageable through the
/// condition channel — the attack's fatigue effect tires the attacker and
/// the gate refuses attacks from a hurt body — with the condition already
/// shipped; the character-family producers (fear, hostility) stay
/// character-kind-guarded, so threats still carry no \c PsychologyState /
/// \c RelationshipMap.
///
/// \par Behaviour
/// State types are inert data. Spawning, location mutation and queries are
/// free functions taking \c WorldState& (SIM-003 access contract); no method
/// runs the simulation. Perception, knowledge, objectives and actions belong
/// to their own tickets' systems (SIM-040…045), not here. One consequence
/// of the spawn component set is already live: the shipped M1 perception
/// and knowledge systems are component-based, not kind-based — \c
/// updatePerception collects every \c Senses holder and the \c
/// ObservationMade handler writes every \c KnowledgeBase holder, so a
/// threat whose authored senses wired any capability is an observer through
/// the existing pipeline from spawn (\c ObservationMade flows, its \c
/// KnowledgeBase fills and prunes; a threat that detects a character also
/// emits \c ThreatDetected — SIM-040 D8; the \c Observation record shape
/// was built with threats in mind — its observer/observed are \c EntityId's
/// "that survive threats and world objects without change"). As of SIM-043
/// the *acting* systems are agent-scoped too (movement, planning,
/// execution and the decision loop walk every agent kind), so a threat with
/// authored capabilities plans and acts through the same chain as a
/// character; psychology remains character-guarded until its ticket.
/// Detection remains detection (SIM-040 D9/D10).

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/objective.hpp"
#include "barricade/world/physical_condition.hpp"

#include <array>
#include <string>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// Definitions (authored, immutable)
// ---------------------------------------------------------------------------

/// \brief Threat capabilities: what this threat **type** can do.
///
/// Explicit data, the ticket's "threat-specific capabilities are
/// represented explicitly" — every flag defaults false (a threat that can
/// do nothing until authored; the fail-closed direction for a capability a
/// system has not yet earned). The fields are the behaviours M4's tickets
/// name, one per consuming ticket:
///
/// - \c canAttack — SIM-044 (attack resolution and damage; the generation
///   rule \c kAttackTarget is the reader);
/// - \c canHide — SIM-045 (concealment);
/// - \c canRetreat — SIM-044 (resolved there, Q1-A: the generation rule
///   \c kRetreatTarget is the reader; the trigger is the pending-withdrawal
///   record the attack resolution sets). SIM-042 declined the retreat rule
///   — no knowledge input distinguishes retreat from pursuit, sim-042
///   proposal D3.4 — and SIM-043's Q2 ruling deferred the whole behaviour
///   to SIM-044: with attacks there was no trigger input yet, and shipping
///   the vocabulary earlier would be the first dormant flag in the codebase;
/// - \c canSearch — SIM-042/043 (searching last-known locations — SIM-042
///   ships the generation rule's reader; SIM-043 the action. SIM-041
///   shipped the knowledge inputs the search reads);
/// - \c canGuard — SIM-042 (guard-location objectives — the generation
///   rule's reader shipped; the action side is SIM-043).
///
/// A system that reads a flag the definition does not set must degrade, not
/// fail (the capabilities are permissions, never obligations). The struct
/// gains a member when a ticket adds a capability — the same one-member-per-
/// ticket doctrine as \c ThreatProperties.
struct ThreatCapabilities {
  bool canAttack = false;   ///< The threat may attack (SIM-044).
  bool canHide = false;     ///< The threat may conceal itself (SIM-045).
  bool canRetreat = false;  ///< The threat may retreat (SIM-044).
  bool canSearch = false;   ///< The threat may search (SIM-042/043).
  bool canGuard = false;    ///< The threat may guard a location (SIM-042).
};

/// \brief Threat senses: the authored sensory configuration.
///
/// SIM-040's content ("vision, hearing hooks, detection range and target
/// recognition... allow threat definitions to configure sensory
/// capabilities"), shipped as data by SIM-039 and **read by \c spawnThreat
/// since SIM-040** (D6): each sense is wired into the runtime \c Senses
/// component iff its flag is true and its range is finite and positive —
/// the mapping is fail-closed at the authoring boundary, and the garbage
/// never reaches a detection gate. Vision feeds the \c kSameRoom rule's
/// base range. Hearing (SIM-048): the \c kHearing kind's radius is the
/// threat's **listener sensitivity** over the neutral anchor — it hears a
/// sound iff the sound's remaining budget is non-negative against \c range ×
/// (hearingRange / kDefaultHearingRange). The authoring surface is unchanged
/// (the same \c ThreatSenses fields); only the documented meaning shifted
/// from "hears entities up to R metres" to "listener sensitivity".
/// Zero/false means "no such sense" — the fail-closed direction, enforced
/// at spawn: a threat that authors nothing detects nothing.
struct ThreatSenses {
  bool vision = false;        ///< The threat sees (SIM-040).
  float visionRange = 0.0f;   ///< Vision range in metres (SIM-040).
  bool hearing = false;       ///< The threat hears (SIM-040).
  float hearingRange = 0.0f;  ///< Listener sensitivity's numerator (SIM-048):
                              ///< heard iff a sound's remaining budget ≤
                              ///< range × (this / kDefaultHearingRange). The
                              ///< authored radius reinterpreted as sensitivity
                              ///< (SIM-040's field, SIM-048's meaning).
};

/// \brief The neutral scale factory: every entry 1.0 — constexpr, usable
/// as the default member initializer (the \c AttributeSet::neutral()
/// precedent inside \c ThreatProperties).
constexpr std::array<float, kObjectiveTypeCount>
makeNeutralPriorityScale() noexcept {
  std::array<float, kObjectiveTypeCount> out{};
  for (float &scale : out) {
    scale = 1.0f;
  }
  return out;
}

/// \brief Threat objective preferences: the configurable behaviour
/// configuration SIM-042's ticket named ("keep threat-specific preferences
/// configurable"), and the \c ThreatProperties member the one-member-per-
/// ticket doctrine reserved for it.
///
/// One \c float per \c ObjectiveType (SIM-017's policy key — the same
/// indexing the scoring table uses): a **multiplicative scale** on the
/// generation rule row's priority, applied at candidate production (the
/// threat rule bodies, threat_objectives.cpp). Multiplicative, not
/// additive: a scale preserves the table's relative ordering, where a bias
/// could invert it. Neutral is 1.0 — the default member initializer
/// guarantees a default-constructed definition carries it, and non-finite
/// entries fail closed to 1.0 at the arithmetic site (the scoring
/// normaliser's posture — a NaN scale must never poison a committed
/// priority). A **negative** scale is the one value that passes through:
/// it would invert the ordering the multiplicative form exists to
/// preserve, and nothing validates it at authoring time yet (SIM-063 owns
/// the tuning and may add a clamp). The scale never touches the manager's
/// committed-priority validation (the product of two finite values is
/// finite by construction).
///
/// This is the knob SIM-063's archetypes tune ("slow persistent pursuer" =
/// a high \c kFollow scale; "sound-investigating threat" = a high
/// \c kInvestigate scale) — configurable without a code change per
/// definition. Authored guard points, if the archetypes ever need them,
/// extend this struct (sim-042 proposal D4's landing zone).
struct ThreatObjectivePreferences {
  std::array<float, kObjectiveTypeCount>
      priorityScale = makeNeutralPriorityScale(); ///< Per-type priority scale.
};

/// \brief Threat attack configuration (SIM-044 D6).
///
/// The one-member-per-ticket doctrine on \c ThreatProperties exercised a
/// second time (after SIM-042's \c objectives). Fail-closed defaults (the
/// \c ThreatSenses posture — "a threat that authors nothing does nothing"):
/// \c damage 0 (a hit, no movement — the clamp makes it silent), \c accuracy
/// 0 (never hits). \c damage is clamped ≥ 0 at the resolution's arithmetic
/// site (an attack never heals — the signed channel stays SIM-051's reserved
/// recovery channel). \c accuracy is a raw float: \c RandomStream::chance
/// degrades per its contract (NaN and negatives miss; accuracy ≥ 1 always
/// hits), so authors own the [0, 1] range — the fail-closed default is 0.
/// Plain data, no validation factory (the \c ThreatDefinition precedent —
/// a definition built from any \c ThreatProperties already satisfies its
/// invariants).
struct ThreatAttackProperties {
  ConditionValue damage = 0; ///< Health points removed per hit (0–100).
  float accuracy = 0.0f;     ///< Hit chance as a [0, 1] fraction.
};

/// \brief Threat properties: the authored content of a threat definition.
///
/// The threat analogue of \c CharacterProperties (character.hpp), and the
/// same extension point: the struct gains exactly one member per content
/// type, when its ticket lands. Attributes are the SIM-030 \c AttributeSet,
/// reused as-is (validate-once, neutral until authored) — \c findAttributeSet
/// and \c attributeFractionsOf resolve threat attributes through the same
/// signatures as character attributes, which is what lets fear, modifiers
/// and every other attribute consumer treat both kinds alike. Capabilities
/// and senses follow the CharacterProperties precedent: real fields where a
/// ticket names them, inert until that ticket's system reads them. Behaviour
/// configuration landed with SIM-042: \c objectives carries the
/// \c ThreatObjectivePreferences the ticket named ("keep threat-specific
/// preferences configurable") — the one-member-per-ticket doctrine's
/// extension point, exercised for the first time. SIM-044 exercised it a
/// second time: \c attack carries the \c ThreatAttackProperties the ticket
/// named ("attack capabilities configurable by threat definition").
struct ThreatProperties {
  /// The validated attribute set; neutral until authored (SIM-030 reuse).
  AttributeSet attributes = AttributeSet::neutral();
  /// The explicit capability flags (default: none).
  ThreatCapabilities capabilities;
  /// The authored sensory configuration (default: none; SIM-040 reads it).
  ThreatSenses senses;
  /// The objective preferences (default: neutral scales — SIM-042 reads
  /// them at candidate production).
  ThreatObjectivePreferences objectives;
  /// The attack configuration (default: damage 0, accuracy 0 — SIM-044
  /// reads it at the resolution point).
  ThreatAttackProperties attack;
};

/// \brief Immutable definition of a threat type: name, properties.
///
/// The threat analogue of \c CharacterDefinition, and its doctrine applies
/// verbatim: a value type — copyable, no identity, no behaviour; no
/// \c tryCreate (the definition's only fallible content — the attribute set
/// — is validate-once itself, attribute.hpp; capabilities and senses are
/// plain data with fail-closed defaults, so a definition built from any
/// \c ThreatProperties already satisfies its invariants and a validation
/// factory would be ceremony). \c name describes the **type**, not the
/// instance ("Stalker"): two spawned threats share one definition id. It is
/// never used for identity or lookup; duplicates are allowed (precedent:
/// \c CharacterDefinition::name).
struct ThreatDefinition {
  std::string name;               ///< Diagnostic label; not an identity.
  ThreatProperties properties;    ///< The authored properties (SIM-039).
};

// ---------------------------------------------------------------------------
// Runtime state (entt components)
// ---------------------------------------------------------------------------

/// \brief Threat-specific runtime state (SIM-039).
///
/// The minimal kind marker: the component's presence **is** the kind
/// (\c try_get<ThreatState> answers "is a threat"), and the definition
/// reference resolves the authored content (attributes, capabilities,
/// senses) through the catalog — immutable for life, exactly as
/// \c CharacterState's is. The location is deliberately **not** composed
/// here: it is the standalone \c AgentState component beside this one, the
/// shape \c findAgent reserves for future agent kinds, so kind-agnostic
/// systems read every agent's location through one signature with no kind
/// check (this file's "Location model"). Future threat runtime state
/// (SIM-045's concealment) lands here as its ticket requires — the struct is
/// the threat's state drawer, not a finished shape. SIM-044 filled the
/// first drawer slot: the pending-withdrawal record (D7).
struct ThreatState {
  AgentDefinitionId definition; ///< Reference into the \c AgentCatalog.
  /// The pending-withdrawal record (SIM-044 D7): the entity this threat
  /// owes a withdrawal for. Set at each attack resolution (overwritten per
  /// resolution — the most recent attack wins), consumed when the \c
  /// kRetreat objective commits. Invalid (the default) = no withdrawal owed.
  EntityId retreatFrom;
};

// ---------------------------------------------------------------------------
// Controlled operations (system-side behaviour; free functions)
// ---------------------------------------------------------------------------

/// \brief Spawn a threat into a room at a position.
///
/// The \c spawnCharacter analogue (character.hpp), operation-for-operation:
/// validate-first — the definition must exist in the world's catalog **as a
/// \c ThreatDefinition** (a character definition id is rejected; the
/// catalog's variant makes the mix-up structural), the room must be
/// registered in the blueprint, and the position must lie **strictly inside**
/// the room ring (\c pointInPolygon semantics). A failed validation changes
/// nothing — no entity is minted, no \c EntityCreated event fires, no slot
/// leaks; \c out is untouched. (The only theoretical post-create failure —
/// a token that cannot convert to an entt handle — is unreachable given the
/// registry's issuance invariant; were it ever reached, the rollback fires a
/// matched \c EntityCreated/\c EntityDestroyed pair so observers stay
/// consistent.)
///
/// On success the entity is created through \c EntityRegistry (identity) and
/// the spawn component set attaches through the \c enttRegistry() seam:
/// \c ThreatState + the standalone \c AgentState (this module), the idle
/// \c MovementState (SIM-012 R1), the \c Senses mapped from the authored
/// \c ThreatSenses (SIM-040 D6 — fail-closed per sense; empty when
/// nothing is authored) and the empty \c KnowledgeBase (SIM-014 — filled
/// from spawn by the shipped handlers; SIM-041's content is read-side).
/// The character-family components are deliberately absent
/// (this file's "Component set at spawn"). \c out receives the threat's id
/// (the token's upcast to \c ThreatId is explicit — the raw values are
/// identical).
///
/// \return \c Status::kOk on success; \c Status::kFailure on any invalid
///   input, with no state change.
Status spawnThreat(WorldState &world, AgentDefinitionId definition,
                   RoomId room, const Vec2 &position, ThreatId &out);

/// \brief The threat's runtime state, or \c nullptr.
///
/// The \c findCharacter analogue: null for invalid, stale, foreign or
/// garbage tokens (same safety posture as \c EntityRegistry::valid — never
/// throws, never UB) and for live entities without a \c ThreatState (a
/// character, a world object, anything else). After \c destroy the component
/// is gone and this answers null; no dangling. The threat's **location** is
/// not here — \c findAgent resolves it (this file's "Location model").
const ThreatState *findThreat(const WorldState &world, ThreatId id) noexcept;

/// \brief The threat's authored definition, or \c nullptr.
///
/// The \c findPersonalityDefinition precedent (character.hpp): the
/// definition behind the threat's \c ThreatState reference, resolved
/// through the catalog. Null for invalid, stale, foreign or garbage tokens
/// (same safety posture as \c findThreat — never throws, never UB), for
/// live entities without a \c ThreatState (a character, a world object,
/// anything else — the catalog's variant makes the kind mix-up
/// structural), and for a dangling definition reference (unreachable from
/// \c spawnThreat, which validates against the catalog — fail-closed
/// anyway). The definition is immutable for life; the pointer is a view
/// into the catalog, valid until the definition is replaced — definitions
/// are never replaced today.
///
/// SIM-042's rules are the first consumers (the capability gates and the
/// preference scales read it); SIM-043's action systems read it, and SIM-044
/// does too (the attack resolution reads \c ThreatProperties.attack through
/// it). SIM-045's concealment will want it as well.
const ThreatDefinition *findThreatDefinition(const WorldState &world,
                                             ThreatId id) noexcept;

/// \brief Move a threat to a new room/position.
///
/// The \c setLocation analogue (character.hpp): the only mutation path for a
/// threat's \c AgentState. Validates exactly as \c spawnThreat (the
/// definition is irrelevant here); on success \c room and \c position are
/// replaced **atomically**, preserving the strict-interior invariant. On
/// failure nothing changes. Fails for invalid/stale/foreign tokens and for
/// live entities without an \c AgentState **or** without a \c ThreatState —
/// the kind guard both ways: a character token is rejected (characters move
/// through \c setLocation; a threat operation never acts on a non-threat
/// entity), and so is a bare \c AgentState on a future non-threat kind.
///
/// \return \c Status::kOk on success; \c Status::kFailure otherwise.
Status setThreatLocation(WorldState &world, ThreatId id, RoomId room,
                         const Vec2 &position);

} // namespace barricade