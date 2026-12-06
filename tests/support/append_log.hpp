#pragma once

/// \file
/// \brief Append-only inspection log (SIM-007 test support).
///
/// \par What this is
/// \c AppendLog is the smallest useful recorder shape: items are appended in
/// order and read back in that order. It is the storage behind
/// \c EventRecorder and the documented pattern for the decision/plan
/// recorders later tickets add (SIM-023+, SIM-026+, SIM-027+): a system's narrative is
/// appended to an \c AppendLog, and tests assert on the log.
///
/// Test-only infrastructure: not part of \c barricade_core; no production
/// code links it.

#include <cstddef>
#include <utility>
#include <vector>

namespace barricade::test {

/// \brief Append-only log of \c T items, in append order.
///
/// Single-threaded, like the rest of the library. Copyable: a log is plain
/// data, and copying gives the copy its own history.
template <typename T>
class AppendLog {
 public:
  /// \brief Append \c item; append order is read-back order.
  void append(T item) { items_.push_back(std::move(item)); }

  std::size_t size() const noexcept { return items_.size(); }
  bool empty() const noexcept { return items_.empty(); }

  /// \brief Element \c index (append order).
  ///
  /// Throws \c std::out_of_range for an out-of-range index: an out-of-range
  /// read is a programming error in test code, not an expected failure.
  const T &at(std::size_t index) const { return items_.at(index); }

  /// Drop all recorded items.
  void clear() { items_.clear(); }

  auto begin() const noexcept { return items_.begin(); }
  auto end() const noexcept { return items_.end(); }

 private:
  std::vector<T> items_;
};

} // namespace barricade::test