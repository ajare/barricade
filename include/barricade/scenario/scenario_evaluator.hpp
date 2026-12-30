#pragma once

/// \file
/// \brief The scenario verdict evaluator (SIM-088): the four outcome rules in
/// one site, shared by every client of the format — the headless runner
/// today, the editor's session next (SIM-089/090/091), and any future client
/// alike. Design: docs/proposals/
/// sim-038-character-differentiation-scenarios.md; SIM-038's D-decisions carry
/// over unchanged, only the seat moved (into the core, not behind a tooling
/// library, because the format is a client-facing contract).
///
/// The evaluator is **pure with respect to the world-build**: it consumes the
/// evidence a client collected while running (the objective-id bindings, the
/// \c ObjectiveCompleted / \c PlanFailed events, the per-turn primary
/// tracking) plus the world itself only for the \c noPlan scan over the
/// decision diagnostics. It never builds a world and never touches a harness
/// or an edit buffer — the build recipe stays per-consumer, so no test support
/// or editor machinery leaks into the core.

#include "barricade/core/ids.hpp"
#include "barricade/scenario/scenario_document.hpp"
#include "barricade/world/events.hpp"

#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace barricade {
class WorldState;
}  // namespace barricade

namespace barricade::scenario {

/// \brief The verdict for a single assertion, plus what was actually observed.
///
/// The detail strings are part of the format's contract: they are pinned by
/// tests, so a refactor may not reword them.
struct AssertionResult {
  std::string instance;   ///< Instance name the assertion targets.
  std::string objective;  ///< Objective label the assertion targets.
  Outcome expect = Outcome::kCompleted;
  bool passed = false;
  std::string detail;  ///< Human-readable note on what was seen.
};

/// \brief One instance's world bindings, as established while building the
/// world: the spawned agent (\c invalidId when the instance was refused) and
/// the label → id map of its given objectives. A vector of these runs
/// parallel to \c ScenarioDocument::instances — same indices, same order —
/// so the evaluator can resolve an assertion's instance by name without the
/// client holding a second mapping.
///
/// \c agent is the instance's token whatever its kind (SIM-105: characters
/// and threats alike) — every agent-scoped surface (the objective set, the
/// committed-primary sampling) resolves through it. \c character stays
/// character-typed for the one surface that is character-keyed: the decision
/// diagnostics behind the \c noPlan verdict (the store records characters
/// only until SIM-066; a threat binding answers invalid here, and the loader
/// refuses \c noPlan expectations on threat instances by name anyway).
struct InstanceBindings {
  CharacterId character = invalidId<CharacterId>();
  AgentId agent = invalidId<AgentId>();
  std::map<std::string, ObjectiveId> objectives;  ///< label -> id.
};

/// \brief Per-turn tracking of which objective (if any) is committed.
///
/// A \c rejected outcome is only observable while it happens: a personal
/// objective that is committed and later completed clears the primary slot,
/// so the committed set must be sampled after every step rather than once at
/// the end. The sampler lives here — with the evaluator — so no client can
/// drift it.
class PrimaryTracker {
public:
  /// One slot per instance, in \c ScenarioDocument::instances order.
  explicit PrimaryTracker(std::size_t instanceCount);

  /// Sample every instance's committed set after one step. Call once per
  /// step, after the step has resolved; instances whose \c agent is
  /// \c invalidId are skipped (they were never spawned).
  void observe(WorldState &world, const std::vector<InstanceBindings> &bindings);

  /// True when \p id was committed as the instance's primary on some step.
  bool wasPrimary(std::size_t instanceIndex, ObjectiveId id) const;

  /// True when any \c kInternal objective was committed as the instance's
  /// primary on some step.
  bool internalPrimarySeen(std::size_t instanceIndex) const;

private:
  std::vector<std::set<ObjectiveId>> primarySeen_;
  std::vector<bool> internalSeen_;
};

/// \brief Evaluate every assertion in \p document against the collected
/// evidence. One verdict per assertion, in document order.
///
/// The rules (SIM-038's documented outcomes):
/// - \c completed — an \c ObjectiveCompleted event for the objective's id.
/// - \c planFailed — a \c PlanFailed event for the id, and no completion
///   (a failed plan is re-plannable, so a later completion makes the
///   expectation ambiguous).
/// - \c rejected — an internal objective was committed as primary for the
///   instance (\c tracking) and the given one never was.
/// - \c noPlan — a \c kPlanReconciliation row about this objective whose
///   replan answered \c kPlannerNoPlan, scanned from the world's decision
///   diagnostics, and no completion. The planner's no-plan verdict is not an
///   event (SIM-026's deliberate silence); it rides the why-log.
///
/// \p completedEvents and \p planFailedEvents are taken by value-collection
/// (the client's recorder output); the world is consulted only for the
/// \c noPlan scan. Pure: the verdicts depend on nothing the caller has not
/// passed in.
///
/// Instance resolution is first-match on the instance name, consistently for
/// the objective-id lookup and the diagnostics scan (the loader refuses
/// duplicate instance names, so this is only observable for a hand-built
/// document — and then first-match is the one defensible answer).
std::vector<AssertionResult> evaluateVerdicts(
    WorldState &world, const ScenarioDocument &document,
    const std::vector<InstanceBindings> &bindings,
    const std::vector<ObjectiveCompleted> &completedEvents,
    const std::vector<PlanFailed> &planFailedEvents,
    const PrimaryTracker &tracking);

}  // namespace barricade::scenario