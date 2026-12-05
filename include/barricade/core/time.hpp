#pragma once

/// \file
/// \brief Simulation time and duration types (SIM-001).
///
/// Simulation time is expressed in **whole seconds** on a dedicated clock
/// tag. The clock is a tag only: there is deliberately no way to read the
/// host system's wall clock through these types, so simulation behaviour
/// stays deterministic. Authoritative time acquisition is provided by the
/// simulation clock/scheduler (SIM-004).
///
/// \par Resolution decision
/// Seconds resolution was an explicit review decision. Consequence: all
/// simulation time and scheduled events live on second boundaries. If a
/// later milestone ever needs sub-second pacing, the change is localised to
/// the SimDuration alias.

#include <chrono>

namespace barricade {

/// \brief Simulation time duration: whole seconds.
using SimDuration = std::chrono::seconds;

/// \brief Clock tag for simulation time points.
///
/// Provides the duration/rep/period/time_point typedefs required of a
/// std::chrono clock so SimTimePoint arithmetic and comparison come from
/// <chrono> for free. This type intentionally has **no now()**: simulation
/// time must never be derived from the host clock (SIM-004 owns time).
struct SimClock {
  using duration = SimDuration; ///< Simulation duration type.
  using rep = SimDuration::rep; ///< Underlying integer representation.
  using period = SimDuration::period; ///< Tick period (seconds).
  using time_point = std::chrono::time_point<SimClock>; ///< Simulation instant.
};

/// \brief An instant in simulation time.
using SimTimePoint = SimClock::time_point;

} // namespace barricade