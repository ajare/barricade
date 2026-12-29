# Character-differentiation scenarios

SIM-038 adds a declarative way to describe a small, deterministic simulation run
and assert what became of each objective a character was given. The format's
rules live in the core (SIM-088: `include/barricade/scenario/`, `src/scenario/`)
— the scenario format is a client-facing contract, so every client consumes one
site. Two clients consume it: the headless runner `barricade_scenario`
(`tools/scenario_runner/`) and the blueprint editor (SIM-089:
`SimSession::loadScenario` — File > Open Scenario, or `--scenario FILE.json`;
SIM-090: the session runs the scenario to its turn limit and answers the
assertions through this site's evaluator; SIM-091: File > Save Scenario
exports the session's authored content back into the format — the writer is
tool-side, the loader stays the format's one door; SIM-096: File > New
Scenario authors a scenario from scratch — the editor becomes the format's
authoring surface, and every file it exports still enters through this
loader).
Both are gated behind `BARRICADE_BUILD_TOOLS` (default **OFF**), so the default
build is unaffected — but the format itself, and its loader and verdict tests,
are always built (see [Code layout](#code-layout)).

A scenario is a test of the **decision layer**. You author a cast of characters
(attributes and personality), place them in a blueprint's rooms with an explicit
starting state, give each one objectives, and assert the fate of a given
objective. Nothing that changes behaviour is hidden: every such field is
required.

Design rationale and the decision model behind the three outcomes:
[docs/proposals/sim-038-character-differentiation-scenarios.md](../proposals/sim-038-character-differentiation-scenarios.md).

## Running a scenario

Build with the tools enabled, then run any scenario file:

```sh
cmake -S . -B build-scenario -DBARRICADE_BUILD_TOOLS=ON
cmake --build build-scenario -j --target barricade_scenario
./build-scenario/tools/scenario_runner/barricade_scenario tests/scenarios/completed-move.json
```

`--verbose` prints the parsed cast, instances and objectives before running.
Exit codes: `0` every assertion held, `1` at least one failed, `2` the scenario
could not be loaded or the world could not be built/run.

Each `tests/scenarios/*.json` is also registered as a CTest test
(`scenario_<name>`) at configure time, so `ctest -R scenario` runs them all. The
glob is evaluated at configure time — re-run cmake after adding a scenario file.

## The file format

A scenario is one JSON object. Every field below is **required** unless marked
optional; unknown fields are rejected (the loader is fail-closed).

```text
format:     "barricade.scenario"      # required, exact string
version:    1                         # required
name:       <string>                  # optional, descriptive
notes:      <string>                  # optional, descriptive
seed:       <uint64>                  # required — reproducibility record
run:
  turnLimit: <int 1..1000000>         # required — max simulation steps
blueprint:
  file:     <path>                    # required — resolved relative to THIS file
characters:                           # required, ≥1
  - name:       <string>              # required, unique
    attributes:                       # required — all 7, integer 0..100 (neutral 50)
      bravery intelligence awareness strength agility stealth leadership
    personality:                      # required — all 4, integer -100..100 (neutral 0)
      riskPreference sociability caution emotionalStability
instances:                            # required, ≥1
  - name:       <string>              # required, unique
    character:  <string>              # required — a characters[].name
    room:       <string>              # required — a blueprint room name
    position:   [x, y]                # required — placement, world units
    state:                            # required — all explicit
      fear:    <int 0..100>
      health:  <int 0..100>
      fatigue: <int 0..100>
    objectives:                       # required, ≥1
      - label:  <string>              # required — unique within the instance
        type:   <see below>
        target: <per type — see below>
assertions:                           # required, ≥1
  - check:    "objectiveOutcome"      # the only check
    instance: <string>                # an instances[].name
    objective: <string>               # the given objective's label
    expect:   <completed|rejected|planFailed|noPlan>
```

`blueprint.file` points at a `barricade.blueprint` file (rooms and doors — see
[blueprint-editor.md](blueprint-editor.md)). It is resolved **relative to the
scenario file**, not the working directory, so a scenario runs the same from any
cwd. The `seed` records reproducibility; the simulation is deterministic today,
so it does not vary outcomes.

## Objective types and targets

| `type` | `target` |
|---|---|
| `moveToLocation` | `{ "room": <name> }` |
| `follow` | `{ "instance": <name> }` |
| `stay` | *(omit `target`)* |
| `investigate` | `{ "point": [x, y] }` |

A target carries exactly one kind — `room`, `point`, or `instance` — and the
pairing is the engine's `ObjectiveTargetOf` table mirrored at load time: each
type takes one kind and only one (`moveToLocation` a room, `investigate` a
point, `follow` an instance, `stay` none). A target that does not pair, or a
target mixing kinds, is a load error — never a run-time refusal. A `follow` may
not target its own instance.

`avoidArea` is **deferred**: the planner has no semantics for it
(`kGoalUnsupported` — the objective could never complete or fail
observably), so the loader refuses the type by name rather than offering a
construct that can never reach an assertable outcome. The area target shape
(`center` + `radius`) is retired with it and re-enters only if the planner
gains the semantics.

## The assertion model

One check, `objectiveOutcome`, asserts the fate of one given objective (named by
its `label`, so the reference stays unambiguous even when an instance holds
several objectives):

| `expect` | Meaning |
|---|---|
| `completed` | The objective was committed and its plan ran to completion. |
| `rejected` | It was never committed; the character committed a personal (self-generated) objective instead. |
| `planFailed` | It was pursued but its plan failed, and it did not go on to complete. |
| `noPlan` | It was committed, but the planner never produced a plan for it. |

A `rejected` expectation is only meaningful when the scenario places a second
character the subject can perceive — perception is same-room, and a personal
objective only exists if the generation rule fires. Otherwise nothing competes
with the given objective and `rejected` could never occur.

`noPlan` is the one expectation that does not read the event stream. A planner
that cannot plan never engages a plan, and `failPlan` records only against an
engaged one, so a never-plannable objective publishes no event at all (SIM-026
deliberate silence: the verdict is the finding, reported by the return value and
the why-log). The shared evaluator observes it in the decision diagnostics — a
reconciliation record whose primary is the given objective and whose replan
result is `kPlannerNoPlan`. As with `planFailed`, a later completion voids the
expectation: `noPlan` asserts the planner never got off the ground, not that it
struggled on the way up.

## Fail-closed loading

The loader reports every problem it can see and refuses the scenario otherwise:
unknown fields, missing required fields, out-of-range values, an unknown
objective `type` or `expect`, a deferred objective `type` (`avoidArea`), a
target that does not pair with its type, a target mixing kinds, duplicate
character/instance names or objective labels, and dangling references (an
instance naming a character that does not exist, an assertion naming an
instance or label that does not). Each error names the construct and lists the
supported vocabulary.

## Worked example

`tests/scenarios/completed-move.json` — a scout is given a move-to-location
objective and is expected to carry it out:

```json
{
  "format": "barricade.scenario",
  "version": 1,
  "name": "scout-completes-move",
  "seed": 1,
  "run": { "turnLimit": 300 },
  "blueprint": { "file": "../fixtures/blueprints/two_rooms_door.json" },
  "characters": [
    { "name": "scout",
      "attributes": { "bravery": 50, "intelligence": 50, "awareness": 50,
                      "strength": 50, "agility": 50, "stealth": 50, "leadership": 50 },
      "personality": { "riskPreference": 0, "sociability": 0,
                       "caution": 0, "emotionalStability": 0 } }
  ],
  "instances": [
    { "name": "scout-1", "character": "scout", "room": "west",
      "position": [5.0, 5.0],
      "state": { "fear": 0, "health": 100, "fatigue": 0 },
      "objectives": [
        { "label": "move-east", "type": "moveToLocation",
          "target": { "room": "east" } }
      ] }
  ],
  "assertions": [
    { "check": "objectiveOutcome", "instance": "scout-1",
      "objective": "move-east", "expect": "completed" }
  ]
}
```

## Code layout

The format is a client-facing contract, so its rules live in the core (SIM-088)
rather than behind a tooling library — the headless runner and the blueprint
editor (SIM-089 loads a scenario into the session; SIM-090 evaluates it;
SIM-091 exports the session's content back out; SIM-096 authors one from
scratch) and any future client all consume one site:

| Seam | Site | Role |
|---|---|---|
| Document | `include/barricade/scenario/scenario_document.hpp` | The parsed, validated scenario as pure data. No engine types, no JSON — standard library only, so a client that only reads documents never pays for the parser. |
| Loader | `include/barricade/scenario/scenario_loader.hpp`, `src/scenario/scenario_loader.cpp` | The one door **in** to the format: JSON text → validated document, fail-closed, blueprint-path resolution. The only JSON *parser*, which is why `nlohmann_json` is a PUBLIC dependency of `barricade_core`. The one door out is the editor's writer (`saveScenarioFile`, SIM-091) — tool-side, the core stays parse-only. |
| Evaluator | `include/barricade/scenario/scenario_evaluator.hpp`, `src/scenario/scenario_evaluator.cpp` | The four verdict rules and the per-turn primary tracking (`PrimaryTracker`), in one site. Pure with respect to the world-build: it consumes evidence a client collected while running (bindings, events, tracking) plus the world only for the `noPlan` scan. Verdict detail strings are pinned by tests — they are the runner's verdict output, so a reword is a behaviour change. |
| Runner | `tools/scenario_runner/` | The CLI + the world-build recipe + the run loop. Deliberately per-consumer: the runner builds through `SimHarness`, the editor through `SimSession` — two world owners, so the build is not shared (lifting it would drag test support into the core). Gated behind `BARRICADE_BUILD_TOOLS` like the editor. |
| Editor | `tools/blueprint_editor/` | The scenario client (SIM-089 loads, SIM-090 runs and verdicts): `SimSession::loadScenario` reflects the cast into the session — definitions, seeded placements, scenario objectives — the world builds with the scenario's seed, and recompiles re-apply the whole cast. Room mapping is keep-and-flag (the editor's philosophy over the runner's fail-loud). `runScenarioToLimit` steps the session's turns to the scenario's limit (the runner's loop body, turn by turn: the tracker samples after every completed turn, the turn log's `ObjectiveCompleted` / `PlanFailed` join the run accumulators), and `evaluateScenario` feeds this site's evaluator from the session's evidence — the shipped scenarios' session verdicts are bit-identical to the runner's (pinned in `tests/test_sim_session.cpp`, which links the runner's run loop). SIM-091 closes the loop: `exportScenario` turns the session's authored content back into a `ScenarioDocument` (full explicitness, D8 — the writer emits exactly the schema's fields, and the loader's fail-closed parse is the round-trip guard), `saveScenarioFile` writes it, and the blueprint reference is computed at the save site's request (the D6 inverse — relative to the scenario file's directory). The authoring mutators (`addScenarioAssertion` &c.) edit the held document in place, so the expectation side lands in the next run or verdict with no reload. The round-trip — export → load → identical session and bit-identical verdicts — is pinned in the `[editor]` suite, as is the brave-vs-timid pair exporting to a valid `rejected`-expecting scenario. SIM-096 closes the authoring loop end to end: `beginScenarioAuthoring` holds a fresh empty scenario, the from-scratch path (define → place → objectives → seed → assertions → export) round-trips to an identical session with deterministic verdicts, and a dangling assertion refuses the export. |

Tests: `tests/test_scenario_format.cpp` is the format's drift guard and runs in
the ungated default build (the format is core, so no tools need be enabled) —
the shipped files' parse is pinned file by file, every fail-closed branch is
pinned by name, and the evaluator's verdicts and detail strings are pinned
branch by branch. The end-to-end parity guard remains the `scenario_*` CTest
registrations, which run the runner binary over `tests/scenarios/`; the
editor's parity against the same ground is pinned in the `[editor]` suite
(`tests/test_sim_session.cpp` links the runner's run loop — the two world
owners must answer identically), together with the SIM-091 round-trip:
every shipped scenario exported and reloaded is an identical session with
bit-identical verdicts.
