# SIM-105 — Extend the scenario format with a threats slot (implementation record)

| | |
|---|---|
| **Ticket** | [#106 — SIM-105: Extend the scenario format with a threats slot](https://github.com/ajare/barricade/issues/106) |
| **Milestone** | M4 — Threat AI |
| **Difficulty** | `hard` | **Priority** | `high` |
| **Depends on** | SIM-038 ✅ (#38 — committed, character differentiation test scenarios — the format this ticket extends), SIM-039 ✅ (#39 — committed, threat definitions and runtime state — the engine seam this ticket exposes) |
| **Unblocks** | SIM-106 (#107, editor threat support), SIM-046 (#46, complete survival encounter — the M4 deliverable) |
| **Status** | **Implemented** — the owner ordered the ticket directly (the issue body carried the proposal); §3 records the design decisions |

## 0. Overview

The scenario format (`barricade.scenario` v1, SIM-038) could author characters
and their placements, but nothing else: a threat in a scenario had to be
hand-coded into a world-build recipe. The M4 deliverable — the survival
encounter (SIM-046) — is authored as a saved scenario, so the format needed a
threats slot before the encounter could exist as data.

This ticket adds the slot end-to-end on the core side: the document carries
authored threat types, the loader parses and validates them fail-closed, the
shared evaluator's bindings gain an agent-domain token, and the runner builds
and runs threat instances through the engine's existing threat surface
(`spawnThreat`, `ThreatDefinition`). The editor's reflection of the slot —
authoring, placement, play-window cards — is SIM-106 (#107); until it lands the
session refuses a threat scenario's load, fail-closed, and that intermediate
contract is pinned in tests (§5).

The owner's Q2-A ruling (recorded in the ticket): full editor support is a
hard M4 requirement — the format ticket and the editor ticket both ship, and
SIM-046 is blocked by both.

## 1. Scope

**Shipped:**

- `ScenarioDocument.threats` — the authored threat-type list (optional section;
  an absent or empty array both mean "no threats", so every file shipped before
  this ticket is bit-identical in content).
- `Instance.threat` + `Instance.hasState` — the kind key and the
  state-optional flag; `InstanceBindings.agent` — the agent-domain token.
- Loader: the threats vocabulary, the kind invariant, the threat-side
  required/optional rules, the reference and duplicate-name guards, the
  noPlan-on-threat refusal (§3).
- Evaluator: `PrimaryTracker` samples the committed primary through the
  agent-domain token; the noPlan scan stays character-keyed (SIM-066 owns the
  threat-side diagnostics).
- Runner: threat-definition registration into the catalog (validate-first),
  kind-branched spawn, optional seeded state, agent-domain objective
  insertion, cross-kind follow targets.
- Fixture `tests/scenarios/threat-move.json` + the `scenario_threat-move`
  CTest registration; the loader battery (two new test cases), the runner
  reproducibility + cross-kind-follow pins, and the session-refusal pins.
- Docs: `docs/systems/scenarios.md` (schema, threats section, assertion and
  fail-closed notes, worked-example pointer).

**Deliberately not shipped (ticket-indexed follow-ups):**

- The editor surface — SIM-106 (#107).
- Threat-side decision diagnostics / why-log / noPlan observability — SIM-066.
- Reusable threat-definition references across scenarios — SIM-059 (M6).
- Threat tuning constants — SIM-063.

## 2. Contracts

The schema is the contract; `docs/systems/scenarios.md` carries the normative
text. The load-bearing points:

- A threat type carries **all** sections required: `name`, `attributes` (the
  same seven, 0..100), `capabilities` (all five flags), `senses` (flags +
  finite non-negative metre ranges), `priorityScales` (one finite scale per
  executable objective type), `attack` (`damage` int 0..100, `accuracy`
  finite ≥ 0). No defaulted fields — D8's full-explicitness posture.
- An instance names **exactly one** type pool: `character` XOR `threat`. The
  loader refuses both and neither; the runner refuses hand-built violations of
  the same rule (the document is pure data — a consumer may build one by
  hand).
- A threat instance's `state` is optional and carries health and fatigue only;
  a `fear` key is refused (threats have no `PsychologyState`). An omitted
  state leaves the engine's spawn defaults in place.
- A threat instance's `objectives` is optional (threats also self-generate); a
  present array is non-empty. Character instances keep their required,
  non-empty objectives — the pinned loader messages are unchanged.
- `noPlan` is refused on threat instances: the verdict rides the decision
  diagnostics, which are character-keyed until SIM-066 — the expectation could
  never be satisfied, so the loader refuses it by name (the `avoidArea`
  precedent: the format carries no construct that can never reach an
  assertable outcome). The same expectation on a character instance still
  parses.
- `priorityScales` refuses `avoidArea` by name, mirroring the deferred
  objective type exactly.

## 3. Design decisions

- **D1 — Types and placements stay split.** Threat types live in `threats[]`,
  placements in `instances[]` via the `threat` key — the characters' own
  split, mirrored. A scenario may place the same threat type more than once
  (`threat-move.json` places "stalker" twice).
- **D2 — Every threat field required.** The engine's `ThreatDefinition`
  defaults nothing at the format level; a threat type missing any section or
  key is a load error naming the construct and listing the supported
  vocabulary. This is D8 applied to the new slot, not a new policy.
- **D3 — The priority-scale vocabulary is the executable objective set.**
  Eight scales, one per objective type the engine can actually run;
  `avoidArea` is refused by name (deferred posture). Negative scales pass
  through (the engine multiplies; only finiteness is checked) — the format
  does not second-guess an author's priorities.
- **D4 — The kind invariant is loader-enforced and runner-enforced.** The
  document is pure data; a hand-built instance with both or neither kind key
  must not crash a consumer, so the runner fails closed on the same rule the
  loader pins.
- **D5 — Threat state is optional, health/fatigue only.** `hasState` on the
  instance records whether the author wrote a state; the runner seeds only
  what was authored. `fear` is refused because the engine's threat carries a
  `PhysicalCondition` and no `PsychologyState` — the format does not carry a
  field the engine cannot store.
- **D6 — Threat objectives are optional but never empty when present.** A
  threat with no authored objectives is legitimate (its wants are its own
  generation rules); an empty present array is an author error. The
  character-side messages ("missing required field \"objectives\" (an
  array)", "must hold at least one objective") are pinned by existing tests
  and unchanged.
- **D7 — noPlan on a threat instance is refused at load.** The evaluator's
  noPlan scan reads the decision diagnostics, which are character-keyed until
  SIM-066; a threat's decision work runs unrecorded, so the expectation could
  never be satisfied. Refusing by name follows the `avoidArea` precedent
  (SIM-038) rather than shipping a construct with an impossible verdict.
- **D8 — `InstanceBindings` gains `agent` beside `character`.** The
  agent-domain surfaces (the committed-primary sampling in `PrimaryTracker`,
  objective insertion) are kind-agnostic; the character token stays for the
  diagnostics-keyed noPlan scan and the verdict's instance naming. The
  session's bindings builder upcasts character → agent (the session reflects
  characters only until SIM-106); the runner binds each instance's actual
  agent id.
- **D9 — Follow targets cross kinds.** A character may follow a threat and a
  threat may follow a character: the target pool is agent-domain
  (`EntityTarget{AgentId}` upcasts). The fixture's runner test pins the
  cross-kind resolution end-to-end.
- **D10 — The threats section is optional with no ≥ 1 floor.** An absent or
  empty `threats` array both mean "no threats"; a character-only scenario is
  still valid (the characters/instances floors are unchanged). Every shipped
  file parses to a bit-identical document plus an empty threats vector.
- **D11 — The session refuses threat loads until SIM-106, pinned.**
  `SimSession::loadScenario`'s cast guard fails closed on a threat instance
  ("unknown character" — the intermediate behaviour, named in the parity
  test). The shipped-scenario batteries that need a loadable session skip
  threat files with a SIM-106 note; the parity test pins the refusal itself.
  This is the honest intermediate state, not a gap: the runner runs the
  scenario, the session refuses it, both halves are pinned.
- **D12 — Threat definitions register before spawn, validate-first.** The
  runner registers each authored threat type as the engine's
  `ThreatDefinition` catalog variant (attribute set created through
  `AttributeSet::tryCreate`, priority scales mapped from the executable
  vocabulary) before any `spawnThreat` call — the catalog is the engine's
  validate-first gate. One naming note for future readers: inside
  `namespace barricade::scenario` the document's own `ThreatCapabilities` /
  `ThreatSenses` shadow the engine's same-named structs, so the runner
  qualifies the engine types (`barricade::ThreatCapabilities{...}`).

## 4. Change map

| File | Change |
|---|---|
| `include/barricade/scenario/scenario_document.hpp` | `ThreatCapabilities`, `ThreatSenses`, `ThreatAttack`, `ThreatType`; `Instance.threat` + `Instance.hasState`; `ScenarioDocument.threats`. |
| `src/scenario/scenario_loader.cpp` | The threats vocabulary and parsers (capabilities, senses, attack, priority scales); `parseInstance` rewritten for the kind XOR and the threat-side optional rules; `validateReferences` gains the threat-name uniqueness, per-kind reference, and noPlan-on-threat refusals; `requireBool` / `requireFiniteNumber` helpers. |
| `include/barricade/scenario/scenario_evaluator.hpp` | `InstanceBindings.agent` (the agent-domain token, documented beside `character`). |
| `src/scenario/scenario_evaluator.cpp` | `PrimaryTracker::observe` samples through `agent`; the noPlan scan skips invalid-agent bindings honestly. |
| `tools/scenario_runner/scenario_runner.cpp` | Step 5b (threat-definition registration), step 6 (kind-branched spawn + optional seeded state), step 7 (agent-domain objective insertion + cross-kind follow targets); `objectiveTypeByName` mapping. |
| `tools/blueprint_editor/src/sim_session.cpp` | `scenarioBindings` populates `agent` (upcast — the session reflects characters only until SIM-106). No other session change: the cast guard's refusal is the pinned intermediate contract. |
| `tests/scenarios/threat-move.json` | The fixture: threat type + three instances (authored state + objective, bare, character holding) + the completed assertion. |
| `tests/test_scenario_format.cpp` | Two new cases: the threats-slot parse battery and the fail-closed battery (every branch of §2/§3 by name); `bindingsFor` sets `agent`. |
| `tests/test_sim_session.cpp` | The runner reproducibility + cross-kind-follow case; the parity test's threat branch (session-refusal pin); `documentHasThreatInstances` skip in the cast, export-round-trip, and verdict-round-trip batteries. |
| `tools/scenario_runner/CMakeLists.txt` | No change — the scenario CTest glob is configure-time; re-running cmake registers `scenario_threat-move`. |
| `docs/systems/scenarios.md` | Schema block, the threats section, assertion-model notes, fail-closed list, worked-example pointer, code-layout test note. |

## 5. Verification

- **Baseline at ticket start: 786 cases / 274,488 assertions** (the SIM-045
  state). Final: **789 cases / 274,625 assertions / 0 failures** (+3 cases:
  the two format batteries and the runner reproducibility case). CTest: 5/5,
  including the new `scenario_threat-move` (the CLI runs the fixture to its
  verdict, exit 0).
- **Determinism / reproducibility:** two independent loads and runs of
  `threat-move.json` give bit-identical verdicts (every field, the contract
  strings included) — the pinned record in the `[editor]` suite. Threat
  spawns and seeded state ride the scenario seed like every other spawn.
- **The fixture proves the full threat path end-to-end:** the threat spawns,
  plans, moves west→east through the door, and completes its authored
  move-to-location objective (the assertion); the bare instance exercises the
  optional-state and optional-objectives paths; the character instance proves
  the character side is untouched.
- **Cross-kind follow resolution:** a character given a threat to follow runs
  to completion with no setup error and the fixture's verdict stands (the
  agent-domain target pool, D9).
- **The intermediate contract is pinned, not assumed:** the parity test
  requires the session to refuse `threat-move.json` with the cast guard's
  "unknown character" error until SIM-106 changes it.
- Clean-rebuild verification: fresh configure (`clang++-19`,
  `RelWithDebInfo`, `BARRICADE_BUILD_TOOLS=ON`) + full build + full suite in
  a separate directory: **789 cases / 274,625 assertions / 0 failures**,
  exit 0 — the incremental state's numbers reproduce from scratch.

## 6. Follow-ups (ticket-indexed)

- **SIM-106 (#107)** — editor threat support: authoring, placement, play
  cards, session reflection, export/round-trip, diagnostics subscription.
  The refusal pins in `tests/test_sim_session.cpp` are the hand-off points;
  each is replaced by the reflected behaviour as SIM-106 lands.
- **SIM-066** — threat decision diagnostics (why-log, noPlan observability):
  when it lands, the noPlan-on-threat refusal (D7) is lifted and the
  diagnostics-keyed scan extends to threats.
- **SIM-059 (M6)** — reusable threat-definition references across scenarios.
- **SIM-063** — threat tuning constants (the format carries authored values;
  the tuning work is engine-side).
- **SIM-046 (#46)** — the survival encounter: now unblocked on the format
  side once SIM-106 lands (the encounter is authored as a saved scenario).
- The autonomous-escape follow-up (Q6-A, "pending" in #46's body) remains
  unfiled pending the owner's ordering.

## 7. Open questions

None. The ticket's Q2-A ruling (full editor support is a hard M4 requirement)
was recorded at ticket-creation time and honoured: this ticket ships the
format half, SIM-106 (#107) is queued for the editor half, and SIM-046 stays
blocked by both.