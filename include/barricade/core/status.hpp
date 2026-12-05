#pragma once

/// \file
/// \brief Shared operation status codes (SIM-001).
///
/// A deliberately minimal cross-module result vocabulary: only kOk and
/// kFailure exist (explicit review decision). Systems that need richer error
/// context should carry diagnostic detail alongside the status or use
/// std::optional; no Result<T> wrapper is defined here because nothing yet
/// consumes one.
///
/// \par Fail-safe convention
/// kFailure is 0, so a zero-initialised Status is a failure. Uninitialised
/// or default-value status therefore fails safe.

#include <cstdint>

namespace barricade {

/// \brief Outcome of a fallible core operation.
enum class Status : std::uint8_t {
  kFailure = 0, ///< Generic failure; also the zero-initialised value.
  kOk,          ///< Success.
};

/// \brief True iff the status indicates success.
inline bool ok(Status status) noexcept { return status == Status::kOk; }

} // namespace barricade