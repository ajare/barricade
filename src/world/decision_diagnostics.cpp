// SIM-029: Implement decision diagnostics — the store. See
// decision_diagnostics.hpp for the public surface and the design decisions
// (D1-D10), docs/proposals/sim-029-decision-diagnostics.md for the
// rationale, and docs/systems/decision-diagnostics.md for the high-level
// concept doc.
//
// The store is plain data machinery: typed appenders funnel through one
// push-and-evict step; queries are per-agent and non-throwing. It owns no
// world reference, publishes nothing, and is never read by the decision
// pipeline (D7's write-only ruling — structural, pinned by test T11).

#include "barricade/world/decision_diagnostics.hpp"

#include <utility>

namespace barricade {

void DiagnosticsStore::appendRecord(DiagnosticRecord record) {
  std::deque<DiagnosticRecord> &ring = byAgent_[record.agent];
  ring.push_back(std::move(record));
  // The cap is a fixed constant (kDefaultDiagnosticRecordCap): oldest
  // evicted first, so the ring keeps the most recent `cap` records. The
  // bound is per agent — one agent's appends never evict another's.
  while (ring.size() > kDefaultDiagnosticRecordCap) {
    ring.pop_front();
  }
}

void DiagnosticsStore::appendSelection(CharacterId agent, SimTimePoint time,
                                       SelectionDiagnostics record) {
  DiagnosticRecord rec;
  rec.agent = agent;
  rec.time = time;
  rec.kind = DiagnosticKind::kSelection;
  rec.selection = std::move(record);
  appendRecord(std::move(rec));
}

void DiagnosticsStore::appendHold(CharacterId agent, SimTimePoint time,
                                  HoldRecord record) {
  DiagnosticRecord rec;
  rec.agent = agent;
  rec.time = time;
  rec.kind = DiagnosticKind::kHold;
  rec.hold = std::move(record);
  appendRecord(std::move(rec));
}

void DiagnosticsStore::appendPlanReconciliation(
    CharacterId agent, SimTimePoint time, PlanReconciliationRecord record) {
  DiagnosticRecord rec;
  rec.agent = agent;
  rec.time = time;
  rec.kind = DiagnosticKind::kPlanReconciliation;
  rec.plan = std::move(record);
  appendRecord(std::move(rec));
}

void DiagnosticsStore::appendPlanFailure(CharacterId agent, SimTimePoint time,
                                         PlanFailureRecord record) {
  DiagnosticRecord rec;
  rec.agent = agent;
  rec.time = time;
  rec.kind = DiagnosticKind::kPlanFailure;
  rec.planFailure = std::move(record);
  appendRecord(std::move(rec));
}

void DiagnosticsStore::appendActionInterrupted(
    CharacterId agent, SimTimePoint time, ActionInterruptRecord record) {
  DiagnosticRecord rec;
  rec.agent = agent;
  rec.time = time;
  rec.kind = DiagnosticKind::kActionInterrupted;
  rec.actionInterrupted = std::move(record);
  appendRecord(std::move(rec));
}

void DiagnosticsStore::appendActionFailed(CharacterId agent, SimTimePoint time,
                                          ActionFailedRecord record) {
  DiagnosticRecord rec;
  rec.agent = agent;
  rec.time = time;
  rec.kind = DiagnosticKind::kActionFailed;
  rec.actionFailed = std::move(record);
  appendRecord(std::move(rec));
}

void DiagnosticsStore::appendShare(CharacterId agent, SimTimePoint time,
                                   ShareRecord record) {
  DiagnosticRecord rec;
  rec.agent = agent;
  rec.time = time;
  rec.kind = DiagnosticKind::kShare;
  rec.share = std::move(record);
  appendRecord(std::move(rec));
}

const DiagnosticRecord *DiagnosticsStore::latest(CharacterId agent)
    const noexcept {
  const auto it = byAgent_.find(agent);
  if (it == byAgent_.end() || it->second.empty()) {
    return nullptr; // Unknown agent or cleared — null, never an error.
  }
  return &it->second.back();
}

std::vector<std::reference_wrapper<const DiagnosticRecord>>
DiagnosticsStore::history(CharacterId agent) const {
  std::vector<std::reference_wrapper<const DiagnosticRecord>> out;
  const auto it = byAgent_.find(agent);
  if (it == byAgent_.end()) {
    return out; // Unknown agent: empty history, not an error.
  }
  out.reserve(it->second.size());
  for (const DiagnosticRecord &rec : it->second) {
    out.push_back(std::cref(rec));
  }
  return out;
}

void DiagnosticsStore::clear(CharacterId agent) { byAgent_.erase(agent); }

void DiagnosticsStore::clear() { byAgent_.clear(); }

std::size_t DiagnosticsStore::recordCap() const noexcept {
  return kDefaultDiagnosticRecordCap;
}

} // namespace barricade