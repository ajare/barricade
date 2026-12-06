#pragma once

/// \file
/// \brief Catch2 glue for the SIM-007 harness: one-line repro context.
///
/// \par Why this exists (the spike, proposal §4.4)
/// Catch2 v2 keeps \c INFO messages on a stack that is pushed at the
/// statement (the message expression is evaluated eagerly) and popped at
/// scope exit; a failure report includes only the messages **still on the
/// stack at the failing assertion**. Verified empirically against the
/// vendored v2.13.10: \c INFO at test-case scope reaches the report;
/// \c INFO inside a helper function or a fixture constructor/method does
/// not (its scope ended before the failure). So the harness — deliberately
/// Catch2-free — cannot attach its own context; the context must be emitted
/// from the test-case scope, and this macro is that one line.
///
/// \par Usage
/// First statement after constructing a harness, in the test body:
/// \code
/// SimHarness harness(kMySeed);
/// SIM_HARNESS_CONTEXT(harness);
/// \endcode
/// The macro's scope *is* the test case, so any failure in the test prints
/// the harness diagnostics — seed first, which is what makes the failure
/// reproducible (deterministic harness + seed = exact replay). Because
/// evaluation is eager, the message carries the journal *up to that point*;
/// for a mid-run dump at a risky assertion, issue a second
/// \c INFO(harness.diagnostics()) immediately before it — same mechanism.
///
/// Harnesses constructed inside helper functions cannot carry the context
/// (scope rule above); such tests rely on their named seed constants and
/// on comparing the run's data directly.

#include <catch.hpp>

#include "sim_harness.hpp"

/// \brief Attach \c harness's diagnostics to the current test case's
/// failure context (seed + journal). Place it as the first statement after
/// the harness is constructed.
#define SIM_HARNESS_CONTEXT(harness) INFO((harness).diagnostics())