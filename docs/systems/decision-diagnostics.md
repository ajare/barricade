# Decision diagnostics

SIM-029 (M2 — the debugging-practicality ticket) adds the decision
chain's **why-log**: a `WorldState`-owned, bounded, per-agent timeline of
what each decision *was* — its candidates, its scores with per-factor
breakdowns, its reasons — queryable after the turn. Every surface it
records ships and is tested on its own: collection proposes
([objectives.md](objectives.md)), scoring weighs and selection decides
(SIM-022/023), the planner and plan manager guard the sequence
([planning.md](planning.md)), the executor runs steps
([action-execution.md](action-execution.md)), and the loop composes them
([decision-loop.md](decision-loop.md)). The diagnostics layer adds no new
mechanism to any of them: no new event types, no instrumented code in the
pure layers, and the event stream's contract is untouched — the stream
stays the decision log; diagnostics are the why-log beside it
([event-system.md](event-system.md)).

## The idea

One owner, one shape:

- **`DiagnosticsStore`** — a `WorldState` state category
  ([world-state.md](world-state.md)'s ownership table), held by value as
  `diagnostics_` and reached via `world.diagnostics()`. Per-agent
  append-only rings of `DiagnosticRecord`s: each agent's history is a
  `std::deque` bounded by `kDefaultDiagnosticRecordCap` (64) — the oldest
  record evicts when the cap is exceeded, so the store needs no purge
  mechanism and a busy agent can never evict a quiet one's history
  (the ring is per-agent, SIM-029 Q5).
- **Write-only with respect to the simulation.** Nothing in the pipeline
  reads the store: every recorded value is a pure function of the world
  state at the moment of the decision, and clearing the store changes no
  future decision or event (pinned bit-exactly, `tests/
  test_decision_diagnostics.cpp` T11). The store amends the earlier
  tickets' "stored nowhere" rulings **by reference** — the scoring and
  selection layers still return values and store nothing
  (SIM-022 guarantee 6, SIM-023 guarantee 6); the recording happens at
  the loop tier, into the store, beside the layers.

## The record kinds

One `DiagnosticRecord` aggregate — agent, time stamp, kind, and exactly
one engaged payload (the typed appenders make the one-of structural):

| Kind | Payload | What it answers |
|---|---|---|
| `kSelection` | `SelectionDiagnostics` | What was decided, from what: the collection record (swept ids, evaluated entries with identity, exclusion lists), every score with its per-factor breakdown, the resolved decision context and the per-candidate relationship values (SIM-037 — the inputs that produced the modulated raws, so "why was risk damped?" answers from the record alone), the suppression list, the `SelectionDecision` itself, and what the commit did (`SelectionCommitResult` — the record never claims a commit the manager rejected). |
| `kHold` | `HoldRecord` | Why the loop skipped this agent: the suspended primary that holds it (SIM-028's guard semantics, recorded). |
| `kPlanReconciliation` | `PlanReconciliationRecord` | What reconciliation did to the primary: the outcome row (the matrix's closed enum), the validity verdict when the engaged row ran the check, the replan result when it replanned. |
| `kPlanFailure` | `PlanFailureRecord` | Why a plan failed: the objective, the failure reason, and the planner's `NoPlanReason`/`InvalidContextReason` detail — event-derived (below). |
| `kActionInterrupted` | `ActionInterruptRecord` | Why an action stopped early: the action id and the closed `ActionInterruptReason`. |
| `kActionFailed` | `ActionFailedRecord` | Why an action failed: the action id and the closed `ActionFailureReason`. |

The exclusion vocabulary (`CollectionFilterReason`, `ExcludedHeld`,
`ExcludedGenerated`) lives in the collection layer
(`objective_candidates.hpp`), not in the diagnostics header — the store
records the collection layer's own verdicts rather than redefining them.

## What is recorded when

Within one canonical turn ([turn-resolution.md](turn-resolution.md)):

- **Phase 4** — the decision loop's per-agent work (the loop is the
  ninth canonical system) appends, in ascending-agent order: the `kHold`
  record (when the hold check skips the agent), otherwise the
  `kSelection` record (the traced chain below) and the
  `kPlanReconciliation` row.
- **Phase 5** — delivery appends the outcome records (`kPlanFailure`,
  `kActionInterrupted`, `kActionFailed`) in delivery order, derived from
  the published events.

So one agent's history within a turn reads: loop records first, outcome
records after — and every record of the turn carries the same `time`
stamp (`world.now()`). One caveat for completeness: an event published
*during* phase-5 delivery would be stamped with the next step's clock
(the bus's next-step rule) and land after the next turn's loop records —
no installed handler publishes, so no shipped producer triggers it. The
outcome records are **event-derived by construction**: `installDecisionLoop`
subscribes three thin handlers
(`PlanFailed`, `ActionInterrupted`, `ActionFailed`) that append from the
event payload. The reason detail lives on the published event; enriching
the planner's or executor's returns for a diagnostics consumer would run
the dependency the wrong way (SIM-029 Q4), so the subscriptions add zero
instrumented code to the layers they observe.

## The traced chain

The pipeline record is assembled by traced variants of the shipped chain,
one tier deeper than the loop calls:

- `runDecisionSelectionTraced(world, agent, terms...)` — the same chain
  (`runDecisionSelection` calls), with the record assembled from the
  intermediates: a before/after holding-id snapshot brackets the sweep
  and the diff becomes `sweptInvalid`; collection runs in its detailed
  variant; scoring and selection are the shipped calls; the decision is
  committed exactly as before. SIM-037 extended the record with two
  more fields — the resolved `EvaluationContext` and the per-candidate
  `towardTargets` vector — captured from the chain's own context
  resolution (nothing re-derived; the mirror contract holds: both are
  index-aligned with `collection.evaluated`).
- `collectObjectiveCandidatesDetailed(world, agent)` — the same
  collection, returning the `CollectionResult`: the evaluation set plus
  the exclusion lists (held entries filtered with the filter reason and,
  when the target was invalid, the per-kind validity verdict; generated
  candidates whose rule premise no longer holds).

Both untraced entry points delegate to their traced counterparts and
return the plain value — `runDecisionSelection` returns
`result.decision`, `collectObjectiveCandidates` returns
`result.set` — so the shipped behaviour is bit-identical by construction,
pinned by the suites those tickets shipped.

One derivation is re-applied rather than instrumented: **same-type
suppression**. The pure selector (`selectObjective`) is deliberately not
instrumented; the traced chain re-applies the selector's policy predicate
at the composition tier (a generated candidate matching an eligible
held entry's type is declined) and records the decline — candidate plus
the matching held id — in the record. The pin that the derivation tracks
the selector is a test: a suppressed challenger appears in the record
with its `matchedHeld` (T6).

## Bounds and determinism

- **Memory**: `O(agents × 64 × record size)`; a pipeline record's
  dominant cost is the evaluated/scored vectors — M2's sets are a handful
  of entries. Bounded without any purge mechanism; dead agents' records
  age out with the ring (proactive purge is SIM-068's lifecycle
  territory).
- **Determinism** (SIM-012): every recorded value is a pure function of
  (world state, terms, delivery order) — the scorer is already pure, the
  sweep diff and suppression derivation are set functions, the event
  payloads are shipped values, and `world.now()` is the deterministic
  world clock. Pinned bit-exactly (T12): two identically-seeded worlds
  produce identical record histories, floats included.
- **Cadence**: one `kSelection` record per agent per loop run — the
  record-channel parity with `ObjectiveSelected` (a retain publishes its
  event exactly as it records its decision), pinned in T15.

## The query surface

- `latest(agent)` — the newest record or `nullptr` (the "what just
  happened" query).
- `history(agent)` — the ring as references, oldest first (the "why"
  walk).
- `clear(agent)` / `clear()` — empty one ring or the store (idempotent;
  the write-only pin's lever).
- `recordCap()` — the ring bound (the one constant, not a per-world knob:
  the cap, not a switch, is the bound — SIM-029 Q3).

No whole-world walk ships: queries are per-agent, and a world-wide view,
if ever needed, sorts by `(time, agent)` explicitly (SIM-029 Q5's note —
the SIM-012 rule, not re-litigated).

## References

- Proposal and decisions: `docs/proposals/sim-029-decision-diagnostics.md`
- Tests: `tests/test_decision_diagnostics.cpp` (tag `[diagnostics]`)
- Related: [decision-loop.md](decision-loop.md) (the recorder),
  [objectives.md](objectives.md) (collection, scoring, selection),
  [planning.md](planning.md) (the reconciled plans),
  [action-execution.md](action-execution.md) (the observed outcomes),
  [event-system.md](event-system.md) (the stream the store sits beside),
  [world-state.md](world-state.md) (the ownership table),
  `CONTEXT.md` (Decision diagnostics glossary)