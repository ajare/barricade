# M7 --- LLM Decision Path (ticket specification)

**Document purpose:** the complete specification for milestone M7 — an
LLM-driven alternative to the rule-based objective decision path. These
seven tickets are the ticket definitions for M7; **GitHub issues are
deliberately not created** — they are filed from this document when the
milestone is picked up. The plan-doc edit (M7 row in the milestone table,
ticket list entries) is a landing step, not part of this document.

**Source basis:** the design rulings settled in the M7 grilling session
(recorded in *Design rulings* below, so this document is self-contained),
derived from the Game Design Specification's architecture principles
(headless core, determinism, explainability) as amended by the two
doctrine amendments recorded below.

**Ratchet rule (one-way, per the milestone ruling):** M7 has **zero
dependencies on any open ticket** — every ticket here is implementable
against the shipped codebase today, with no waiting on SIM-051+ — and
**zero dependents**: no M5/M6 ticket may reference M7, and M7 ships
additively beside the rule path. The rule path remains the default and
the fallback; M7 never modifies its behaviour.

------------------------------------------------------------------------

## Milestone definition

| | |
|---|---|
| **Milestone** | M7 --- LLM decision path |
| **Focus** | An LLM as an alternative objective decider: the candidate objectives, the character's situation and personality are rendered into a prompt; the model chooses; the choice commits through the existing machinery. |
| **Intended result** | Characters (and threats) can be run with the LLM as the primary decision technique, with the rule path available as the fallback and as a shadow comparison, toggled per scenario and per turn. |
| **Exit gate** | SIM-116 |

------------------------------------------------------------------------

## Design rulings (the settled contract)

These rulings are the spec's source of truth; ticket details below
inherit them.

### Scope

1.  **The LLM replaces scoring + selection** (SIM-022/023) on its path.
    Generation (SIM-020) and collection (SIM-021) still supply the
    candidate set; the six-factor arithmetic is bypassed on the LLM path.
2.  **The prompt spine** (ruled verbatim): *"You are \<character
    name\>, a \<character description\>, in \<current situation\>. Your
    options are: \<options\>: which do you choose and why?"* First-person
    role; kind-neutral (characters and threats both carry definition
    names).
3.  **Numbers with scale context**: attribute/personality/condition
    values render as "40/100"-style, never bare; signed scales (−100…+100)
    make their neutral point explicit. No qualitative banding. CONTEXT.md
    vocabulary verbatim in all rendering.
4.  **Faithful, belief-framed situation** (principle 5 intact): the
    prompt is rendered only from the agent's own knowledge, own state,
    own holdings, and own authored data. Never authoritative truth, never
    another agent's beliefs. Staleness is rendered explicitly ("you
    believe X is in Y, last seen N turns ago").
5.  **Options**: held objectives (the primary marked as *currently
    pursuing*; keeping it is a legal explicit choice) plus generated
    candidates with positional handles (generated candidates have no ids
    until issued). Each option rendered in simple language via an
    `ObjectiveType` → phrase table.
6.  **Response contract**: JSON required — `{"choice": ..., "rationale":
    ...}`. The rationale is the LLM path's explanation artifact (the
    substitute for the per-factor breakdown): recorded, never required
    for the decision. Parsing requests `response_format:
    {"type": "json_object"}` where the endpoint supports it and extracts
    the first JSON object leniently; a response that is not usable JSON
    is a failure (see below), not a repair target.
7.  **Validation**: the choice must resolve to exactly one enumerated
    option. Unknown handle, out of range, missing, or unparseable → not
    a usable result → failure path.
8.  **Commit mapping**: a valid choice commits through the *existing*
    paths — a held entry chosen → `promoteObjective` (or retain when the
    primary is chosen); a generated candidate chosen → `insertObjective`
    (the manager's rules decide placement/rejection); "keep" → retain.
    The five `SelectionReason` values still describe the commit that
    happened — the LLM's choice is input, never a new reason. A manager
    rejection of a *valid* choice (e.g. `kSlotsFull`) is **not** an LLM
    failure: no fallback; the rejection is recorded and holdings stand.
9.  **Oscillation is accepted**: with scoring bypassed there is no margin
    and no mechanical stickiness on this path; no continuity instruction
    is shipped. Flip-flopping is an experimental fact the recorded
    dataset measures.

### Failure policy

10. **Any LLM error is a visible fallback, never a silent one.** Contact
    failure, timeout, HTTP error status, malformed response, empty
    response, invalid choice — every failure that prevents the
    application from getting a usable result triggers: fall back to the
    **scoring method** (lazily score the collected set, run the shipped
    `scoreObjectiveSet → selectObjective → commitSelection` chain),
    commit its result, and **record clearly that the fallback was
    used**. Primary and shadow alike: if the LLM path was asked to run,
    its failure is recorded.
11. **No new event type.** Doctrine amendment (recorded in M7's docs):
    *the event catalog carries game facts, not system facts.* World-state
    transitions are events; pipeline plumbing (endpoint failures,
    provenance) belongs in diagnostics. Visibility for batch runs comes
    from the runner's printing (ticket SIM-115).
12. **Exception-free core preserved.** Failures are gateway *results*
    (closed error-class enum), handled at the composition tier. No
    exception crosses any boundary; the "never throws" doctrine is
    untouched.
13. **Per-call timeout** (default ~30s, configurable) converts a hung
    endpoint into a visible failure. **No retry in v1** — the fallback is
    safe enough that a transient blip degrades one turn, visibly. Retry
    remains a tuning knob.
14. **Misconfiguration at load is a hard, loud failure**: a scenario
    declaring LLM-primary with `BARRICADE_LLM_URL` unset refuses to
    start — a config error surfaces before turn 1, not as a run of
    fallback spam.
15. **Empty candidate set → no LLM call** (nothing to decide;
    `kNoCandidates` as today, recorded).

### Architecture

16. **`LlmGateway` held by value inside `WorldState`**, beside
    `RandomService` (the established precedent: one owner per state
    category, no globals, accessed through the world). It holds: the
    primary-technique toggle (`kRules` default / `kLlm`), the shadow
    flag, endpoint config (url, model, api key, timeout), and the client
    behind a `unique_ptr<LlmClient>` seam (default: the built-in HTTP
    client; setter for test injection). Configured via setters — the
    `WorldState(seed)` constructor is untouched. Consulted **per agent,
    per selection run**, so per-turn flipping via setters works (Q4
    ruling); the default is set at load (scenario JSON).
17. **Two toggles, not one**: *primary technique* (which path commits)
    and *shadow* (run both paths, commit only the primary's result).
    Dual mode exists for live comparison: both paths consume the **same
    collected set** (fair comparison — same candidates, same information,
    only the decider differs); the shadow path writes records only — no
    manager mutation, no events, nothing the reconciliation matrix can
    see.
18. **Built-in transport**: minimal HTTP/1.1 over POSIX sockets, **plain
    HTTP only** (local endpoint; TLS is a documented non-goal), `POST
    /v1/chat/completions`, JSON via the vendored nlohmann, optional
    `Authorization: Bearer` from environment, no redirects, no proxy.
    Zero new dependencies; the hermetic core gains no transport at the
    type level (the gateway depends on the interface).
19. **Prompt template**: `inline constexpr` in the header (the
    "tuning is a table edit" pattern, `kDefaultEvaluationTerms`
    precedent) + a pure, deterministic render function (`WorldState&` +
    agent + candidate set → request). **No version constant** — the
    recorded request bytes are the audit trail.
20. **Deployment via environment variables**: `BARRICADE_LLM_URL`,
    `BARRICADE_LLM_MODEL`, `BARRICADE_LLM_API_KEY` (the bearer secret
    never lives in versioned scenario files). **Policy via scenario
    JSON**: `"llm": { "primary": "rules" | "llm", "shadow": true|false }`.
    No runner toggle flag — the scenario file *is* the toggle.

### Determinism and records

21. **Principle 8 (same-seed reproducibility) is suspended for
    LLM-decided turns, by explicit ruling** — written into the milestone
    documentation, not left implicit. The same world state produces the
    same *request* (the renderer is deterministic and pinned); the
    model's *response* may differ across servers, versions, loads.
22. **Every LLM decision records**: the request bytes (the prompt-audit
    half — "was the prompt identical?" is diffable), the **parsed**
    decision (choice + rationale), provenance (`kLlm` / `kRulesFallback`),
    and the failure class on fallback. The **raw response text is not
    stored** (ruled). Storage shape is the implementation's call; the
    spec's direction: extend the existing per-agent diagnostics record
    (one record per agent per turn; dual mode carries both paths'
    decisions side by side).
23. **Tests stay bit-deterministic** via `FakeLlmClient`; the live path's
    nondeterminism lives only where an endpoint is pointed at. The
    SIM-065 (replay) door stays open — recorded exchanges can be
    re-injected by future work — **without M7 depending on it**.

### Testing and verification

24. Four tiers: (1) pure unit tests — rendering determinism pinned,
    parsing, validation, failure taxonomy, commit mapping, fallback
    triggering; (2) `FakeLlmClient` in `tests/support/` (scripted
    responses, failure injection, call recording) powering unit and
    scenario tests; (3) the hard pin — **toggle off → the existing suite
    is bit-identical**; (4) **manual-only** live verification — a
    documented smoke procedure against a local endpoint, never CI.
25. Dedicated `llm-*.json` scenarios pin shadow/fallback/toggle behaviour
    end-to-end through the runner (scripted fake, no network).

### Out of scope (explicitly deferred, first-consumer rule)

-   Editor surface (the scenario runner is M7's only consumer).
-   Comparison **export file** — printing now; a JSON export lands when
    an analysis workflow exists (a format frozen before real data tends
    to be the wrong one).
-   Retry logic, per-agent toggles, mid-run flipping as a *runner*
    feature (the gateway setters already allow it programmatically),
    prompt versioning, HTTPS/TLS, temperature configuration (server
    default ships; a knob for later).

------------------------------------------------------------------------

## Doctrine amendments (record with M7's docs)

1.  **Events carry game facts, not system facts.** The event catalog is
    for world-state transitions; pipeline plumbing records through
    diagnostics. (Settled when `LlmFailed` was proposed and rejected.)
2.  **Principle 8 is suspended for LLM-decided turns.** Reproducibility
    on the LLM path means: reproducible *requests* (pinned by test) and
    recorded *exchanges*; the model's output is nondeterministic by
    nature. The suspension is written, not assumed.

------------------------------------------------------------------------

# Tickets

### SIM-110 --- LLM client interface and built-in HTTP transport

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** none

**Purpose:** the transport layer — an OpenAI-compatible client with zero
new dependencies, failing as *results*, never as exceptions.

**Implementation details:** - Define `LlmClient` as an abstract
interface: request in, result out; failure is a value in a closed
error-class enum (`kUnreachable`, `kTimeout`, `kHttpError`,
`kMalformedResponse`, `kEmptyResponse`, `kInvalidChoice` — the last two
consumed by SIM-113; the enum is defined complete here, append-only
after). - Define the request/result value types (trivially copyable
aggregates, the house shape): model, message content, optional bearer
token, timeout; result = success content or failure class. - Built-in
implementation: minimal HTTP/1.1 over POSIX sockets — `http://` URL
parsing (host, port, path; `https://` rejected loudly at the boundary),
connect with timeout, `POST /v1/chat/completions`, JSON body via
nlohmann (`model`, `messages`, `response_format: {"type":
"json_object"}`; no temperature field — server default ships, noted as a
future knob), optional `Authorization: Bearer` header, read response with
timeout, status check, body extraction. No redirects, no TLS, no proxy,
no keep-alive in v1. - Everything fail-closed and non-throwing: sockets,
timeouts, partial reads, malformed status lines — all map to result
values.

**Acceptance criteria:** - The repo gains no new dependency. - A spec-shaped
request body is produced for a spec-shaped config (pinned byte-level in
tests). - Timeout produces `kTimeout` — never a hang, never an exception.
- Unreachable/refused produces `kUnreachable`; non-2xx produces
`kHttpError`; non-JSON body produces `kMalformedResponse`. - `https://`
URLs are rejected at the boundary with a clear result, not attempted. -
Tested with a one-shot local test server (test-local code, covering happy
path + each failure class) plus pure-part unit tests.

------------------------------------------------------------------------

### SIM-111 --- LlmGateway service on WorldState + FakeLlmClient fixture

-   **Difficulty:** easy
-   **Priority:** high
-   **Dependencies:** SIM-110

**Purpose:** the world-owned service that carries the two toggles, the
endpoint config, and the client seam — plus the test fixture every later
ticket's tests ride on.

**Implementation details:** - `LlmGateway` held **by value** inside
`WorldState` beside `RandomService`, reached via `world.llm()`; methods
follow the access contract (the gateway holds no world reference of its
own). - State: primary technique (`kRules` default / `kLlm`), shadow flag
(default false), config (url, model, api key, timeout with ~30s default),
client seam (`unique_ptr<LlmClient>`, default = the built-in client,
`setClient` setter for injection). - Mutable per selection run: the
decision path consults the gateway per agent per run, so setters take
effect on the next selection pass (the per-turn flipping mechanism). -
The `WorldState(seed)` constructor is untouched; the gateway default-
constructs disabled. - `FakeLlmClient` in `tests/support/`: scripted
responses (queue and/or prompt-matching callback), failure injection per
error class, call recording (count, requests seen).

**Acceptance criteria:** - A default-constructed world with the gateway
present behaves **bit-identically** to today's (the suite proves it). -
Toggles, config setters and the client seam are exercised by unit tests.
- `FakeLlmClient` supports success scripting, per-class failure
injection, and call assertions (pinned by tests of its own). - The
gateway is non-copyable like the world's other services and owns no world
state of its own.

------------------------------------------------------------------------

### SIM-112 --- Prompt template and faithful context rendering

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-110

**Purpose:** turn (world, agent, candidate set) into the request — pure,
deterministic, faithful, and in the ruled template's shape.

**Implementation details:** - `inline constexpr` template in the LLM
header: *"You are {name}, a {description}, in {situation}. Your options
are: {options}: which do you choose and why?"* with slot fill. - Pure
free function `renderLlmRequest(WorldState&, AgentId, const
ObjectiveCandidateSet&)` — const-correct, no mutation, deterministic. -
**Name slot:** the definition's `name` (both kinds carry one). -
**Description slot:** attributes, personality, physical condition, fear —
numbers with scale context ("40/100"; signed scales annotate their
neutral point), CONTEXT.md vocabulary verbatim. - **Situation slot:** own
room; known entities with last-known room/position *and* staleness
("you believe X is in Y, last seen N turns ago"); heard disturbances;
current holdings (primary marked as what the agent is pursuing). -
**Options slot:** held entries (positional/handle-stable references,
primary marked) plus generated candidates (positional handles), each
rendered in simple language through an `ObjectiveType` → phrase table;
the table's completeness is a generative `static_assert` — a new
objective type without a phrase row fails the build. - **Faithfulness:**
only the agent's own knowledge/state/holdings are read; authoritative
truth and other agents' beliefs are unreachable from the renderer by
construction (review the include/parameter list as the proof).

**Acceptance criteria:** - Determinism pinned: same world state + same
set → byte-identical request. - Truth-leak test: a world fact the agent
has not perceived appears nowhere in the request. - Staleness markers
present on every believed fact; scale context present on every numeric
slot. - Phrase-table completeness enforced at compile time. - The
renderer takes no mutable world access (const-tested).

------------------------------------------------------------------------

### SIM-113 --- LLM decision path: parse, validate, commit, fallback

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-111, SIM-112

**Purpose:** the branch itself — the LLM as primary decider, with the
visible rule fallback and the record that makes both auditable.

**Implementation details:** - A composition tier (new `llm_decision`
header/TU): per agent — sweep → collect (the shipped SIM-021 collection,
trusted input) → **empty set: `kNoCandidates`, no LLM call** → render →
`client.complete(...)`. - **Parse:** JSON object extraction (lenient
extraction, JSON-required contract), `{"choice", "rationale"}`;
rationale optional. **Validate:** the choice resolves to exactly one
enumerated option (held reference, candidate handle, or keep). -
**Commit:** a valid choice maps onto the existing paths — held entry →
`promoteObjective` (primary chosen → retain); generated candidate →
`insertObjective` (manager rules decide); keep → retain. The five
`SelectionReason` values describe the commit; the LLM's choice is input,
not a reason. A manager rejection of a valid choice is **not** an LLM
failure: record, holdings stand, no fallback. - **Fallback:** any failure
result → lazily `scoreObjectiveSet` the collected set →
`selectObjective` → `commitSelection` (the shipped chain, end to end —
events, diagnostics, reconciliation all work on it unchanged); record
provenance `kRulesFallback` + failure class. - **Records:** extend the
per-agent diagnostics record with the LLM section — request bytes,
parsed choice + rationale, provenance, failure class (no raw response
text). - **Loop integration:** the decision loop branches on
`world.llm()`'s primary technique — `kRules` → the existing traced chain,
untouched; `kLlm` → the new path. One call per agent per turn maximum,
ascending token order, blocking. - **No new event types.**

**Acceptance criteria:** - Toggle-off: the entire existing suite is
bit-identical (pinned). - Every error class triggers the fallback, and
every fallback is recorded with its class. - A valid choice commits via
the existing path with the correct `SelectionReason`; a manager rejection
produces no fallback and no state change beyond the rejection itself. -
Empty set skips the call. - No exception crosses any boundary (the path
is noexcept end to end). - Deterministic under `FakeLlmClient` (same
scripts → same commits, same records).

------------------------------------------------------------------------

### SIM-114 --- Shadow mode: run both paths, commit the primary only

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-113

**Purpose:** the live-comparison mode — both paths decide on the same
candidates; only the primary commits; the shadow is recorded, never
applied.

**Implementation details:** - Gateway shadow flag → after the primary
path's decision (and its commit), run the other path over the **same
collected set**: - primary `kLlm` + shadow → lazily score +
`selectObjective` (the rule decision recorded, uncommitted); - primary
`kRules` + shadow → the full LLM branch (render, call, parse, validate)
recorded uncommitted; a shadow failure records its class and leaves the
committed rule decision untouched. - **Shadow contract:** the shadow path
writes records only — no manager mutation, no events, nothing the
reconciliation matrix can observe. - The record carries both decisions
side by side with provenance; agreement is derivable from the record. -
Documented cost: a dual-mode run pays the shadow's call every turn
(inherent to *live* comparison).

**Acceptance criteria:** - A shadow decision never changes world state or
the event stream (pinned by test). - Both paths consume the identical
collected set (fair-comparison pin). - Shadow failure is visible in the
record and harmless to the run. - Agreement/disagreement is derivable
from records alone.

------------------------------------------------------------------------

### SIM-115 --- Scenario and runner surface: policy config, env deployment, visible decisions

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-111, SIM-113, SIM-114

**Purpose:** how the feature is switched on for a run — and how the run
shows what happened while it runs.

**Implementation details:** - Scenario JSON gains `"llm": { "primary":
"rules" | "llm", "shadow": true|false }` — the load-time default (the
scenario file *is* the toggle; no runner flag duplicates it). -
Environment variables: `BARRICADE_LLM_URL`, `BARRICADE_LLM_MODEL`,
`BARRICADE_LLM_API_KEY` — resolved at load and pushed into the gateway;
secrets never live in versioned files. - **Misconfiguration is a hard
load failure:** `primary: "llm"` with `BARRICADE_LLM_URL` unset → the run
refuses to start, before turn 1. - Runner `--llm`: prints each decision
as it happens — LLM choices (with the shadow's agreement/disagreement in
dual mode) and fallbacks with their failure class ("turn N: agent — LLM
FAILED (timeout), fell back to rules: '...'"). - No export file (deferred
by ruling); printing is the visibility mechanism.

**Acceptance criteria:** - A scenario file alone reproduces the setup
(policy in the file, deployment in env). - Env resolution and the
load-time refusal are unit/scenario-tested; a refused run executes zero
turns. - `--llm` shows every LLM decision and every fallback, in order.
- Toggle-off scenarios are unchanged (output and behaviour).

------------------------------------------------------------------------

### SIM-116 --- Scenario tests and the live smoke procedure

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-113, SIM-114, SIM-115

**Purpose:** the end-to-end pins and the documented manual verification —
the milestone's exit gate.

**Implementation details:** - 2–3 `tests/scenarios/llm-*.json` scenarios
driven through the runner with a **scripted fake** — a runner
`--llm-script <file>` injection (versioned script files under `tests/`;
deterministic, no network) — pinning: shadow records both decisions, a
scripted failure produces the recorded fallback, per-turn toggling
switches paths mid-run. - C++ harness-level tests (`tests/test_llm_*.cpp`
on `SimHarness` + `FakeLlmClient`) for the deep pins: record contents,
fallback taxonomy coverage, commit-mapping cases, manager-rejection
asymmetry. - `docs/systems/llm-decision-path.md`: the system doc —
architecture summary, the two toggles, the failure policy, the doctrine
amendments, and the **manual live smoke procedure** (build core, set env
against a local endpoint, run the zombie scenario with `--llm`, expected
output shape, what to check in the records).

**Acceptance criteria:** - The `llm-*` scenarios pass through the runner
with scripts — deterministic, no network. - Harness tests cover every
ruling above (shadow contract, fallback visibility, commit mapping,
empty-set skip, oscillation-acceptance has no guard to test — noted). -
The smoke doc is complete enough for a third party to run the live
verification. - Full suite green; the toggle-off bit-identical pin
holds.

------------------------------------------------------------------------

## M7 exit criteria

-   SIM-110 … SIM-116 complete.
-   Toggle off → the existing suite is bit-identical (pinned, not
    argued).
-   Fake-on scenarios and harness tests pass; the `llm-*` scenarios run
    through the runner deterministically.
-   The documented manual live verification has been performed against a
    local endpoint, with the transcript retained.
-   Both doctrine amendments are recorded in the system docs: events
    carry game facts only; principle 8 is suspended for LLM-decided
    turns.
-   The plan doc carries the M7 milestone row and the ticket list
    (landing step).

------------------------------------------------------------------------

## Ticket dependency graph

```
SIM-110 (client + transport)
   └─ SIM-111 (gateway + fake fixture)      SIM-112 (rendering)  ← also needs 110
          └────────────┬────────────────────┘
                       └─ SIM-113 (decision path: parse/validate/commit/fallback)
                              └─ SIM-114 (shadow mode)
                                     └─ SIM-115 (scenario/runner surface)
                                            └─ SIM-116 (scenarios + smoke doc)  ← also needs 113, 114
```

All seven depend on shipped code only (SIM-021 collection, SIM-022/023
chain, SIM-029 diagnostics, the decision loop, the scenario runner, the
vendored nlohmann). None blocks or feeds any M5/M6 ticket.