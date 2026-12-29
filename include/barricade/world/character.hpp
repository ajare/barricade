#pragma once

/// \file
/// \brief Character runtime state and definitions (SIM-010).
///
/// \par What this is
/// The initial runtime representation of characters: the shared \c
/// AgentState (location), the character-specific \c CharacterState
/// (composition over the shared state plus an immutable definition
/// reference), the authored \c CharacterDefinition and its store
/// \c AgentCatalog, and the controlled operations that spawn characters,
/// move them and query their location.
///
/// \par The definition / runtime split
/// \c CharacterDefinition is immutable authored data and lives only in the
/// \c AgentCatalog; runtime state stores an \c AgentDefinitionId **by
/// value** — never definition data, never a pointer into the catalog. Two
/// characters spawned from the same definition share one catalog entry;
/// mutating runtime state can never touch the definition, and there is no
/// synchronisation obligation between the two — the invariant is
/// structural. Definitions outlive instances: destroying a character
/// removes its component, the catalog entry is untouched.
///
/// \par Agent-level plumbing, character-level type
/// The catalog and id domain are agent-level (\c AgentCatalog, \c
/// AgentDefinitionId) — and SIM-039 exercised exactly that: \c
/// ThreatDefinition (threat.hpp) lives in the same catalog store, through
/// the same id domain, without renaming ids, components or tests ("add
/// threats without duplicating the agent architecture"). There is
/// deliberately **no AgentDefinition base type**: the shared layer is the id
/// domain, the catalog and the \c AgentState component — composition over
/// inheritance, matching the plan's architectural principles.
///
/// \par Identity
/// Identity is the entity token minted by \c EntityRegistry (SIM-002);
/// characters are entt entities per the SIM-002 scope rule. Identity is
/// **not** a component field — storing an \c EntityId inside the state
/// would create a second source of truth that could drift from the
/// registry. \c AgentDefinitionId is unrelated to entity identity: it has
/// no upcast trait to \c EntityId, so the mix-up cannot compile.
///
/// \par Location model
/// \c AgentState::position is a **global world-space** \c Vec2 (SIM-001:
/// metres, float precision) — the environment is one shared coordinate
/// plane (adjacent rooms reference the same walls; \c pointInPolygon
/// tests positions against ring vertices). Room association is the
/// semantic layer over the same space: navigation and same-room perception
/// are room-granular (SIM-011/013), exact location is
/// coordinate-granular. The invariant
/// \c pointInPolygon(position, room.vertices()) holds at all times: every
/// write path validates room and position **together**, atomically.
///
/// \par Behaviour
/// State types are inert data. Spawning, location mutation and queries are
/// free functions taking \c WorldState& (SIM-003 access contract); no
/// method runs the simulation. Movement progress, goals, knowledge and
/// perception belong to their own tickets' components (SIM-012/013/014/
/// 017+), not here.

#include "barricade/core/ids.hpp"
#include "barricade/core/status.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/world/attribute.hpp"
#include "barricade/world/personality.hpp"
#include "barricade/world/threat.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <variant>

namespace barricade {

class WorldState; ///< Free functions below take it by reference only.

// ---------------------------------------------------------------------------
// Definitions (authored, immutable)
// ---------------------------------------------------------------------------

/// \brief Character properties: the authored content of a character
/// definition (SIM-030 fills SIM-010's placeholder).
///
/// Attributes are the first content: a validate-once \c AttributeSet (see
/// attribute.hpp — every instance holds seven values in the 0--100 range,
/// so no invalid set can exist here), neutral (all-50, "an average
/// character") until authored. The neutral member default keeps the
/// aggregate's default construction meaningful: \c CharacterProperties{}
/// and every construction site predating SIM-030 keep compiling and mean
/// "average across the board".
///
/// Personality is the second content (SIM-031): a validate-once \c
/// PersonalityDefinition of four behavioural tendencies (risk preference,
/// sociability, caution, emotional stability) on the signed −100…+100
/// scale, neutral (all-0, "no leaning") until authored. Attributes say
/// what the character *can* do; personality says how it *tends to
/// behave* — the two are independent axes, never derived from one another
/// (SIM-031 proposal §3.5).
///
/// Physical condition (SIM-032) is *current* bodily state and lands as
/// runtime state beside \c CharacterState, not here; skills have no ticket
/// and are deliberately absent (the attributes/personality/condition
/// separation is structural: this struct gains exactly one member per
/// content type, when its ticket lands).
struct CharacterProperties {
  /// The validated attribute set; neutral until authored (SIM-030).
  AttributeSet attributes = AttributeSet::neutral();
  /// The validated personality; neutral (no leaning) until authored
  /// (SIM-031). Independent of the attribute set — never derived from it.
  PersonalityDefinition personality = PersonalityDefinition::neutral();
};

/// \brief Immutable definition of a character type: name, properties.
///
/// Value type: copyable, no identity, no behaviour. Unlike \c
/// RoomDefinition there is no \c tryCreate: the definition's only
/// fallible content — the attribute set and the personality — is
/// validate-once itself (attribute.hpp, personality.hpp), so a definition
/// built from any \c CharacterProperties already satisfies its invariants
/// and a definition-level validation factory would be ceremony. That is
/// SIM-010's deferred revisit question, discharged by SIM-030 (proposal
/// §5 Q2); SIM-031 exercised the real revisit it reserved and declined
/// the factory again — both members are validate-once and no cross-member
/// invariant is justified (attributes↔personality independence is exactly
/// what SIM-031's ticket demands), so the revisit is closed
/// (SIM-031 proposal §5 Q4).
///
/// \c name describes the **type**, not the instance ("Guard"): two spawned
/// characters share one definition id. It is never used for identity or
/// lookup; duplicates are allowed (precedent: \c RoomDefinition::name).
struct CharacterDefinition {
  std::string name;              ///< Diagnostic label; not an identity.
  CharacterProperties properties; ///< The authored properties (SIM-030).
};

/// \brief Store of authored agent definitions; issues \c AgentDefinitionIds.
///
/// The character-side analogue of \c Blueprint for rooms: definitions are
/// immutable once added (the store only grows this milestone), held in a
/// \c std::map keyed by issued id (ascending issuance, ordered iteration —
/// determinism). The catalog is **not** an entt store and never touches
/// \c EntityRegistry: definitions are authored data, not entities (SIM-002
/// scope rule).
///
/// Storage is a \c std::variant over the concrete definition types, so the
/// sum stays type-safe: \c get<Def> returns \c nullptr on unknown id **or
/// type mismatch** rather than misinterpreting fields. SIM-010 shipped one
/// alternative (\c CharacterDefinition); SIM-039 added \c ThreatDefinition
/// with the promised one-line change — and the type safety paid for it:
/// \c spawnThreat on a character definition id (and \c spawnCharacter on a
/// threat definition id) is a rejected \c get, not a misread.
class AgentCatalog {
public:
  /// \brief Construct an empty catalog: no definitions.
  AgentCatalog() = default;

  /// \brief Append a definition and issue its identity.
  ///
  /// The definition is moved into the catalog; the caller keeps no
  /// reference to it. Issued ids start at 1 and never take the invalid
  /// sentinel.
  ///
  /// \tparam Def a definition type stored in the catalog's variant
  ///   (\c CharacterDefinition, \c ThreatDefinition; a type outside the
  ///   variant does not compile — the type safety is structural).
  /// \param out receives the issued id on success.
  /// \return \c Status::kOk and a valid \c out, or \c Status::kFailure with
  ///   no state change if the id space is exhausted (practically
  ///   unreachable; keeps the invalid sentinel unallocatable for every
  ///   input, mirroring \c Blueprint::addRoom's guard).
  template <typename Def>
  Status add(Def def, AgentDefinitionId &out) {
    if (nextDefinitionId_ >= AgentDefinitionId::kInvalidRaw) {
      return Status::kFailure;
    }
    const AgentDefinitionId id(nextDefinitionId_);
    defs_.emplace(id, Def{std::move(def)});
    out = id;
    ++nextDefinitionId_;
    return Status::kOk;
  }

  /// \brief The definition for \c id as \c Def, or \c nullptr if the id is
  /// unknown or does not hold a \c Def.
  template <typename Def>
  const Def *get(AgentDefinitionId id) const noexcept {
    const auto it = defs_.find(id);
    if (it == defs_.end()) {
      return nullptr;
    }
    return std::get_if<Def>(&it->second);
  }

  /// \brief True iff \c id resolves to a stored definition of any type.
  bool has(AgentDefinitionId id) const noexcept {
    return defs_.find(id) != defs_.end();
  }

  /// \brief Number of stored definitions.
  std::size_t definitionCount() const noexcept { return defs_.size(); }

private:
  /// Definitions keyed by issued id. Ordered map: deterministic iteration
  /// in id order.
  std::map<AgentDefinitionId,
           std::variant<CharacterDefinition, ThreatDefinition>>
      defs_;

  /// Next id to issue. Starts at 1 (0 is never issued, keeping ids
  /// unambiguous in diagnostics) and stops short of the invalid sentinel.
  std::uint64_t nextDefinitionId_ = 1;
};

// ---------------------------------------------------------------------------
// Runtime state (entt components)
// ---------------------------------------------------------------------------

/// \brief Shared runtime state of every agent: characters now, threats from
/// SIM-039. Attached to registry entities through the \c enttRegistry()
/// seam (SIM-002); inert data — behaviour lives in systems.
struct AgentState {
  RoomId room;    ///< The room the agent currently occupies.
  Vec2 position;  ///< World-space location inside that room (strict
                  ///< interior; validated together with \c room by every
                  ///< write path — they change atomically or not at all).
};

/// \brief Character-specific runtime state (SIM-010).
///
/// Composition, not inheritance: the character-specific part is the
/// **reference** to the immutable definition; the shared location part is
/// the composed \c AgentState. In M1 this is the whole extent of character
/// state — movement progress (SIM-012), goals (SIM-017+) and knowledge
/// (SIM-014) arrive as their own components. \c definition is immutable
/// for life: an agent's kind does not change mid-simulation, and no API
/// exposes it for mutation.
struct CharacterState {
  AgentDefinitionId definition; ///< Reference into the \c AgentCatalog.
  AgentState agent;             ///< Shared location state.
};

// ---------------------------------------------------------------------------
// Controlled operations (system-side behaviour; free functions)
// ---------------------------------------------------------------------------

/// \brief Spawn a character into a room at a position.
///
/// Validate-first: the definition must exist in the world's catalog, the
/// room must be registered in the blueprint, and the position must lie
/// **strictly inside** the room ring (\c pointInPolygon semantics: on a
/// wall, on a vertex, outside, or non-finite is rejected). A failed
/// validation changes nothing — no entity is minted, no \c EntityCreated
/// event fires, no slot leaks; \c out is untouched. (The only theoretical
/// post-create failure — a token that cannot convert to an entt handle —
/// is unreachable given the registry's issuance invariant; were it ever
/// reached, the rollback fires a matched \c EntityCreated/\c EntityDestroyed
/// pair so observers stay consistent.)
///
/// On success: the entity is created through \c EntityRegistry (identity),
/// a \c CharacterState component is attached through the \c enttRegistry()
/// seam (state) — alongside the idle \c MovementState SIM-012 attaches at
/// spawn (R1: always present, never detached), the \c Senses
/// component SIM-013 attaches at spawn with the \c kSameRoom capability
/// (R3: always present, never detached) and the empty \c KnowledgeBase
/// SIM-014 attaches at spawn (always present, never detached; mutated only
/// by the knowledge system — the handlers \c installKnowledge subscribes
/// and the \c updateKnowledge prune task), the \c PhysicalCondition
/// SIM-032 attaches at spawn (always present, never detached; moved only
/// through the condition module's write path), the \c PsychologyState
/// SIM-033 attaches at spawn (always present, never detached; moved only
/// through the psychology module's write paths) and the empty
/// \c RelationshipMap SIM-035 attaches at spawn (always present, never
/// detached; lazily populated by \c applyRelationshipDelta, the module's
/// single write path, and cleaned of destroyed targets by the subscriber
/// \c installRelationships) — and \c out receives the
/// character's id (the token's upcast to \c CharacterId is explicit — the
/// raw values are identical).
///
/// \return \c Status::kOk on success; \c Status::kFailure on any invalid
///   input, with no state change.
Status spawnCharacter(WorldState &world, AgentDefinitionId definition,
                      RoomId room, const Vec2 &position, CharacterId &out);

/// \brief Move a character to a new room/position.
///
/// The only mutation path for \c AgentState. Validates exactly as
/// \c spawnCharacter (definition is irrelevant here); on success \c room
/// and \c position are replaced **atomically**, preserving the
/// strict-interior invariant. On failure nothing changes. Fails for
/// invalid/stale/foreign tokens and for live entities without a \c
/// CharacterState (a character operation never acts on a non-character
/// entity).
///
/// \return \c Status::kOk on success; \c Status::kFailure otherwise.
Status setLocation(WorldState &world, CharacterId id, RoomId room,
                   const Vec2 &position);

/// \brief The character's runtime state, or \c nullptr.
///
/// Null for invalid, stale, foreign or garbage tokens (same safety
/// posture as \c EntityRegistry::valid — never throws, never UB) and for
/// live entities without a \c CharacterState. After \c destroy the
/// component is gone and this answers null; no dangling.
const CharacterState *findCharacter(const WorldState &world,
                                    CharacterId id) noexcept;

/// \brief The agent's shared location state, or \c nullptr.
///
/// Cross-kind read for systems that treat characters and threats alike
/// (SIM-013 perception): resolves a character's composed \c AgentState
/// and, for agent kinds that carry a standalone \c AgentState component,
/// that component directly — SIM-039's threats are exactly that kind
/// (threat.hpp "Location model"): \c findAgent resolves a threat's location
/// with no change and no kind check at the call site. Null under the same
/// fail-safe semantics as \c findCharacter. A \c CharacterId (or \c
/// ThreatId) converts to \c EntityId implicitly (SIM-001 upcast).
const AgentState *findAgent(const WorldState &world, EntityId id) noexcept;

/// \brief The attributes of the agent's definition, or \c nullptr.
///
/// The single resolution path for attribute access (SIM-030's
/// centralised access): token validity → live entity → the agent's state
/// component (\c CharacterState, or SIM-039's \c ThreatState) → catalog
/// definition → \c properties.attributes. Null at any step — invalid,
/// stale, foreign or garbage tokens, dead entities, and live entities
/// without either agent state component — the \c findCharacter/\c findAgent
/// safety posture (never throws, never UB). Consumers (SIM-033's fear,
/// SIM-036's modifiers) go through here instead of re-deriving the
/// component → catalog → definition chain at every call site.
///
/// The parameter is \c EntityId per the \c findAgent precedent: a \c
/// CharacterId (or \c ThreatId) converts implicitly (SIM-001 upcast), and
/// SIM-039 extended the state arm to resolve \c ThreatState — no signature
/// change, exactly as promised. Both agent kinds resolve; everything else
/// answers null.
const AttributeSet *findAttributeSet(const WorldState &world,
                                     EntityId id) noexcept;

/// \brief The agent's seven attributes as [0, 1] fractions (SIM-036).
///
/// The centralised resolution every attribute consumer reads through:
/// \c findAttributeSet + \c attributeFraction per kind, in \c
/// kAllAttributes order — one path, one scale rule, no call site
/// re-deriving the component → catalog → definition chain.
///
/// **Fail-closed to the neutral set.** Where the set cannot be resolved
/// (invalid, stale, foreign or garbage tokens, dead entities, live
/// entities without an agent state component — \c findAttributeSet's whole
/// fail-safe battery) the answer is all \c kNeutralAttributeValue
/// fractions (0.5f): unresolvable means *average*, never extreme —
/// \c AttributeSet::neutral()'s doctrine, and exact under every centred
/// consumer formula (\c attributeFractionNormalised's neutral branch).
/// This differs deliberately from SIM-033's .cpp-local \c
/// braveryFractionOf (fail-closed 0.0f — fear's shipped neutral, "no
/// fear"); that resolver predates this doctrine and stays as shipped.
///
/// The parameter is \c EntityId per the \c findAgent precedent: a \c
/// CharacterId (or \c ThreatId) converts implicitly, and SIM-039's threats
/// resolve through the same signature via \c findAttributeSet's extended
/// state arm — no signature change.
std::array<float, kAttributeCount> attributeFractionsOf(const WorldState &world,
                                                        EntityId id) noexcept;

/// \brief The personality of the agent's definition, or \c nullptr.
///
/// The single resolution path for personality access (SIM-031's
/// counterpart of \c findAttributeSet): token validity → live entity → \c
/// CharacterState → catalog definition → \c properties.personality. Null
/// at any step — invalid, stale, foreign or garbage tokens, dead entities,
/// and live entities without a \c CharacterState — the \c
/// findCharacter/\c findAgent/\c findAttributeSet safety posture (never
/// throws, never UB). Consumers (SIM-033's fear, SIM-035's relationships,
/// SIM-036/037's modifiers) go through here instead of re-deriving the
/// component → catalog → definition chain at every call site.
///
/// The parameter is \c EntityId per the \c findAgent/\c findAttributeSet
/// precedent: a \c CharacterId (or \c ThreatId) converts implicitly (SIM-001
/// upcast), and future agent kinds resolve through the same signature once
/// their state components exist — no signature change. Only \c
/// CharacterState resolves (threats carry no personality — ThreatProperties
/// has no such member — and answer null through the fail-safe path, which
/// is the correct answer, not a gap).
const PersonalityDefinition *findPersonalityDefinition(const WorldState &world,
                                                       EntityId id) noexcept;

} // namespace barricade