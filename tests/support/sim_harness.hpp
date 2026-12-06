#pragma once

/// \file
/// \brief Deterministic world+scheduler test fixture (SIM-007).
///
/// \par What this is
/// \c SimHarness bundles the existing primitives — a seeded \c WorldState
/// and a fixed-step \c Scheduler — into one fixture with conveniences for
/// the things every test does: spawn entities, run steps, inspect state,
/// and explain a failure. It is the repeatable-run fixture: same seed +
/// same operations = same run, by construction (SIM-004/006 determinism).
///
/// \par Ownership: a lens, not a second world (proposal §3)
/// The harness owns *containers* only — one \c WorldState and one
/// \c Scheduler, by value. It owns no state category and introduces no
/// second owner: inspection always goes through \c world(), recording
/// happens through an ordinary bus subscriber (\c EventRecorder), and the
/// SIM-003 access contract is untouched (systems still receive
/// \c WorldState& as a parameter).
///
/// \par Reproduction (proposal §4.4)
/// Every fallible operation returns \c Status and is journaled;
/// \c diagnostics() renders seed, step size, step count, pending/recorded
/// event counts and the full journal. Because the run is deterministic,
/// "the seed plus the journal" *is* the reproduction recipe. Attach it to
/// the failure report with \c SIM_HARNESS_CONTEXT (harness_catch.hpp) —
/// the harness itself is deliberately Catch2-free.
///
/// \par Levels of test
/// \c step()/\c runSteps() drive the full simulation step lifecycle
/// (time advance, scheduled tasks, systems, event resolution).
/// \c advanceBy() moves time directly through the world — unit-level tests
/// that want time movement without systems.
///
/// Test-only infrastructure: not part of \c barricade_core.

#include "barricade/world/scheduler.hpp"
#include "barricade/world/world_state.hpp"

#include "event_recorder.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace barricade::test {

/// \brief Fixed default seed for exploratory harness runs.
///
/// Casual tests stay reproducible with it; committed tests pass explicit
/// named seeds instead (proposal §5).
inline constexpr std::uint64_t kTestHarnessSeed = 0x7E57E57ULL;

/// \brief Seeded world+scheduler fixture: the repeatable simulation run.
///
/// Non-copyable, non-movable: the world inside it is, and tokens/observer
/// registrations are only meaningful within one instance.
class SimHarness {
 public:
  /// \brief Construct a harness: world seeded with \c seed, scheduler with
  /// fixed step \c step (default one second, matching \c Scheduler).
  ///
  /// The \c EventRecorder is subscribed to the world's bus here: from
  /// construction on, every resolved event is recorded.
  explicit SimHarness(std::uint64_t seed = kTestHarnessSeed,
                      SimDuration step = SimDuration{1});

  SimHarness(const SimHarness &) = delete;
  SimHarness &operator=(const SimHarness &) = delete;

  /// \brief The world — the only route to state (SIM-003 access contract).
  WorldState &world() noexcept;
  const WorldState &world() const noexcept;

  Scheduler &scheduler() noexcept;
  const Scheduler &scheduler() const noexcept;

  /// \brief Spawn an entity through the world's registry (journaled).
  ///
  /// \c EntityCreated is queued automatically via the world's lifecycle
  /// bridge (SIM-003) and recorded at the next resolution.
  EntityId spawn();

  /// \brief Destroy an entity (journaled); \c EntityDestroyed queues too.
  Status destroy(EntityId id);

  /// \brief Register a system to run every step (journaled).
  void addSystem(SimTask system);

  /// \brief Schedule one-shot work at \c when (journaled).
  void schedule(SimTimePoint when, SimTask task);

  /// \brief Run one full simulation step; \c stepCount() counts the attempt.
  Status step();

  /// \brief Step until \c count steps have run or one fails (whichever
  /// comes first); returns the first failure. A \c count of zero runs
  /// nothing and returns \c Status::kOk; a negative \c count is
  /// \c Status::kFailure with no steps run.
  Status runSteps(int count);

  /// \brief Advance the world's time directly — no systems, no tasks, no
  /// event resolution (unit-level time movement).
  Status advanceBy(SimDuration delta);

  /// \brief This world's event recorder (subscribed at construction).
  EventRecorder &recorder() noexcept;
  const EventRecorder &recorder() const noexcept;

  std::uint64_t seed() const noexcept;
  SimDuration stepSize() const noexcept;
  /// \brief Steps attempted so far, failures included (proposal §4.2).
  ///
  /// \c int is sufficient by construction: reaching 2^31 attempts needs
  /// 2^31 steps of real work (systems, event resolution), unreachable in
  /// tests, and each \c runSteps request is itself capped by its \c int
  /// parameter.
  int stepCount() const noexcept;

  /// \brief Seed, step size, step count, pending/recorded counts and the
  /// full operation journal, as one printable string.
  std::string diagnostics() const;

 private:
  /// Journal one operation (append-only; rendered by \c diagnostics()).
  void note(std::string entry);

  WorldState world_;      ///< The seeded world; the only state owner (SIM-003).
  Scheduler scheduler_;   ///< Fixed-step driver (SIM-004).
  EventRecorder recorder_; ///< Bus subscriber; shares this lifetime.
  std::uint64_t seed_;    ///< The master seed, for reproduction.
  int stepCount_ = 0;     ///< Steps attempted (failures included).
  std::vector<std::string> journal_; ///< Operation log, in order.
};

} // namespace barricade::test