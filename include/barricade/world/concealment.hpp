#pragma once

/// \file
/// \brief Concealment: the binary hidden state of an agent (SIM-045).
///
/// \par What this is
/// The concealment module's whole surface: the \c ConcealmentState
/// component and its fail-safe resolver (\c findConcealment). SIM-045
/// (hiding and detection) introduces **binary** concealment: an agent is
/// hidden or it is not — there are no concealment levels, no per-observer
/// concealment values, and no randomness in the state itself. The
/// component is inert data (the \c Senses/\c MovementState precedent):
/// attached at spawn for both agent kinds, never detached, moved only by
/// the module's documented write sites.
///
/// \par The binary rule and the gate
/// One rule, one gate: a hidden agent is excluded from same-room VISION
/// detection — the gate lives in perception's \c detectSameRoom (the
/// same-room rule), not in the observables seam. **Hearing is untouched**
/// (SIM-040 D5's pure authored radius stays; SIM-048's orbit): no noise
/// model exists yet, so concealment has nothing acoustic to gate.
///
/// \par The three reveal paths
/// Concealment ends — the agent becomes visible again — through exactly
/// three paths, each a write site in its owning module:
/// 1. **Room-changing movement** (movement.cpp): crossing into a
///    different room blows cover — concealment is same-room concealment.
/// 2. **A landed attack** (action_executor.cpp's \c resolveAttack): a hit
///    blows cover; a miss leaves concealment intact.
/// 3. **A successful search discovery** (action_executor.cpp's
///    \c resolveSearch): the seeded detection contest's success reveals
///    the contender (cover blown) beside the search's observation.
/// Nothing else writes \c hidden false. (The \c kHide action's completion
/// writes it **true** — concealment is the action's goal, not a reveal.)
///
/// \par Seams left open (recorded, not built)
/// Environmental modifiers feed the same gate later: lighting (SIM-054)
/// and sound (SIM-048) adjust the concealment contest at perception's
/// same-room rule; **noise has no model yet** (SIM-048's orbit), so the
/// hearing gate stays as shipped. The planner-facing predicate effects of
/// the \c kHide/\c kSearch actions land with the decision side's ticket
/// half; the component and the gate are the agent-side foundation both
/// ride on.
///
/// \par Determinism
/// The component is state, not a process: it consumes no randomness (the
/// search contest's seeded draw lives in the executor — SIM-006's
/// stream-independence property). Reads are fail-safe and side-effect-
/// free; the same world setup yields the same hidden states.
///
/// \par Fail-closed posture
/// \c findConcealment answers null for invalid, stale, foreign or garbage
/// tokens and for entities without the component (the \c findSenses
/// posture — never throws, never UB). Consumers treat a missing component
/// as **not hidden**: the perception gate's shipped behaviour stays
/// bit-identical (only entt-seam injection can produce a missing
/// component — both spawn paths attach it), and the write sites degrade
/// fail-safe (nothing to reveal, nothing to conceal).

#include "barricade/core/ids.hpp"

namespace barricade {

class WorldState; ///< The query below takes it by reference only.

// ---------------------------------------------------------------------------
// The component
// ---------------------------------------------------------------------------

/// \brief An agent's concealment state: binary, inert data.
///
/// The \c Senses/\c MovementState family: attached at spawn for both agent
/// kinds (spawnCharacter, spawnThreat) and never detached. \c hidden is
/// **default false** — spawning is not hiding; the \c kHide action's
/// completion sets it true, and the three reveal paths (file comment)
/// clear it. No other site writes the field.
struct ConcealmentState {
  bool hidden = false; ///< True iff the agent is concealed: excluded from
                       ///< same-room vision detection (perception's gate).
};

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

/// \brief The entity's \c ConcealmentState, or \c nullptr.
///
/// Null for invalid, stale, foreign or garbage tokens (same fail-safe
/// posture as \c findSenses — never throws, never UB) and for live
/// entities without the component (unreachable for agents: both spawn
/// paths attach it; the entt seam can still inject a component-less
/// entity, and the answer stays fail-safe). A \c CharacterId or \c
/// ThreatId converts to \c EntityId implicitly (SIM-001 upcast) — the
/// query is kind-agnostic like every resolver in the family.
const ConcealmentState *findConcealment(const WorldState &world,
                                        EntityId id) noexcept;

} // namespace barricade