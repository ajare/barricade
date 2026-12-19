# Implementation Proposal — SIM-038: Implement character differentiation test scenarios

| | |
|---|---|
| **Ticket** | [#38 — SIM-038](https://github.com/ajare/barricade/issues/38) |
| **Milestone** | M3 — Character attributes and psychology |
| **Status** | Proposed — draft, not implemented. |
| **Depends on** | The ticket's whole blocked-by list, all satisfied: SIM-029 (#29, diagnostics ✅), SIM-036 (#36, attribute modifiers ✅), SIM-037 (#37, psychological decision modifiers ✅). Inherited seams this design consumes, none of them modified: SIM-007's `SimHarness` (✅), the blueprint load→rebuild chain (✅), SIM-018/SIM-023's objective lifecycle and selection events (✅), SIM-020's personal-objective generation (✅), SIM-032's physical condition (✅). |
| **Blocks** | SIM-046 (#46, M4) lists this ticket as a dependency. |

## 0. At a glance

The whole ticket in six lines:

1. **A versioned JSON scenario format** — `barricade.scenario` v1 — that is pure
   *data*: which world to load (a reference to an existing blueprint file), which
   characters exist (full attributes + personality, all explicit), where each
   instance stands and in what state, what objectives it is given, and what the
   test expects to happen.
2. **A separate CLI runner** — `tools/scenario_runner/` — that loads a scenario,
   builds the world through the *existing* blueprint chain, runs it on
   `SimHarness`, and evaluates the assertions. Not a Catch2 case; a standalone
   binary that can also be wired into CTest.
3. **One assertion, stated as an outcome**: the *fate* of a given objective —
   `completed`, `rejected` (the character pursued a self-generated personal
   objective instead), or `planFailed`. No event-listing check, no state check.
4. **Full explicitness** — every attribute, trait, state value and objective the
   test leans on is written in the file; there are no hidden code defaults.
5. **Fail-closed loading** — an unrecognised *executable* construct is a hard
   error that lists the supported vocabulary; unrecognised *descriptive* fields
   are tolerated so the format can grow additively.
6. **No engine changes.** This is test infrastructure. It observes shipped
   systems through their existing events and state; it adds nothing to them.

## 1. Scope

### 1.1 What this proposal designs

- The **scenario file format** (`barricade.scenario` v1) and its schema.
- The **loader** — one seam that turns a scenario file (plus its path) into a
  validated in-memory document.
- The **CLI runner** — load → build world → run → assert → report.
- The **assertion model** — the single outcome check and how each outcome is
  observed in the running simulation.

### 1.2 What is deliberately out

- **No engine changes.** Every seam consumed already ships; the runner is a
  client of them.
- **No threats.** Threats are SIM-039 (M4). The format reserves no slot for them
  (D3); a scenario that mentions one fails closed.
- **No assertion vocabulary beyond objective fate.** No "assert this event fired",
  no "assert this state value" — the outcome model is the whole vocabulary (D9).
- **No inline world geometry.** Rooms and doors come from a blueprint file, never
  from the scenario (D5).
- **No mid-run script.** v1 runs purely from initial state and given objectives;
  there is no `script` mechanism for changing anything partway through a run.
  Reserve nothing now — a real scenario that needs a mid-run change adds it later,
  and until then a scenario using one fails closed (same reasoning as the threats
  slot, D3).

### 1.3 Terminology used in this proposal

- **Scenario** — one `.json` file: a world reference, a cast, a run length, and
  assertions. The unit of testing.
- **Character** — an authored *type*: a name plus a complete attribute set and a
  complete personality. Not placed in the world by itself.
- **Instance** — a *spawned* character: which character type it is, which room it
  stands in, where in that room, its initial physical/psychological state, and the
  objectives it is given.
- **Given objective** — an objective the scenario inserts for an instance (source
  `kPlayer`). The thing the test is "about".
- **Personal objective** — a self-generated objective (source `kInternal`). Today
  exactly one rule produces these: *remain-with-group* → a `follow` objective on
  another agent the character believes is present (SIM-020 / D9 there).
- **Outcome** — the fate of a given objective: `completed`, `rejected`, or
  `planFailed` (§5).

## 2. Current state (verified against the tree)

Everything the runner builds on already exists and is tested:

- **`SimHarness`** (`tests/support/sim_harness.hpp`, lib `barricade_test_support`)
  bundles a seeded `WorldState` + fixed-step `Scheduler` + `EventRecorder`.
  `step()`/`runSteps()` drive the full lifecycle; `recorder()` exposes every
  resolved event; `diagnostics()` renders seed + journal — the reproduction
  recipe. It is a "lens, not a second world" and is deliberately Catch2-free.
- **Blueprint chain**: `loadBlueprintFile(path, EditBuffer&)` →
  `rebuildBlueprint(buffer)` → `RebuildReport { Blueprint, roomIds, … }` → the
  compiled world. Rooms carry **names** (`west`, `east`, …), so a scenario can
  reference them by name. Fixtures live in `tests/fixtures/blueprints/*.json` and
  are already drift-guarded by `test_editor_fixtures.cpp`.
- **Objective lifecycle & events**: a plan reaching `kCompleted` drives
  `completeObjective`, which publishes `ObjectiveCompleted { objective, owner }`;
  a plan failure publishes `PlanFailed { objective, agent, reason, noPlan,
  invalidContext }`; a terminal ending publishes `ObjectiveAbandoned`. There is no
  separate "PlanCompleted" event — completion is observed through
  `ObjectiveCompleted`.
- **Objective identity & source**: every objective carries an `ObjectiveSource` —
  `kPlayer` (given by an order/scenario) vs `kInternal` (self-generated).
  `insertObjective(…, ObjectiveId &out)` *issues* the id, so the runner records it
  at insert time rather than trying to predict it.
- **Objective sets**: `findSet(world, owner)` → `ObjectiveSet { primary,
  secondaries[] }`; `primary` is the committed objective.
- **Generation**: the only rule is `kRemainWithGroup` → `kFollow`, and it fires
  only when the character believes another agent is present (same-room
  perception). This is the *entire* source of "personal objectives" today.
- **Determinism**: the simulation has no RNG consumers; it is fully deterministic.
  The scenario's `seed` is therefore a *reproducibility* record today (it matches
  `SimHarness`'s "seed + journal is the recipe" contract), not a source of
  variation. The issue's "run multiple seeds / examine distributions" clause is
  vacuous until randomness exists — noted honestly in §8.2.
- **What each attribute reads today** (so the scenarios can be authored against
  real behaviour, not aspiration): bravery → fear recovery, group reassurance,
  risk pull in scoring; intelligence → planner search reach (shrink-only
  `maxSteps = round(32 × 2f)` below 50); awareness → perception range; strength →
  exertion/fatigue per action; agility → movement budget; stealth → target
  visibility; leadership → the social benefit of follow goals **in the agent's own
  scoring only** (influence on *others* is SIM-050's billing). Feasibility gates:
  `kMinHealthForAction = 25`, `kMaxFatigueForAction = 90`.

## 3. Design decisions

### D1 — JSON, versioned and format-tagged

The scenario is a JSON document tagged `format: "barricade.scenario"`,
`version: 1` — the same shape `barricade.blueprint` v1 already uses. Parsing goes
through the vendored **nlohmann/json** (v3.11.3, `third_party/nlohmann/`, already
sha-manifested). Its `INTERFACE` target currently lives only inside
`tools/blueprint_editor/CMakeLists.txt`; this proposal **lifts that target to the
root `CMakeLists.txt`** so the editor and the runner share one vendored target
(cross-subdirectory links are already proven to work in both directions). All
parsing sits behind **one seam** — a single `loadScenario(path)` entry point — so
the format has exactly one door.

### D2 — Fail closed on unknown executable constructs

The loader recognises a fixed vocabulary. An unrecognised **executable** value —
an unknown `check`, an unknown objective `type`, an
unknown attribute or state field — is a **hard error** that names the offending
construct and lists the supported vocabulary. A test that silently ignores a
typo'd assertion is worse than one that refuses to load. Unrecognised purely
**descriptive** fields (free-text metadata) are tolerated and ignored, so
additive documentation keys never break a run.

### D3 — No threats slot

Threats are SIM-039 (M4) and do not exist yet. The format reserves **nothing** for
them. When threats arrive, they enter as new executable constructs, and any
scenario using them before then already fails closed under D2 with a clear
"unsupported construct" message. Reserving a placeholder now would be a default
the format has to honour later; not reserving keeps v1 honest.

### D4 — A separate CLI runner, reusing `SimHarness`

The runner is a standalone binary under `tools/scenario_runner/`, **not** a Catch2
case. It reuses `SimHarness` for the run (seeded world, fixed step, event
recorder, journal) rather than reimplementing any of it. Rationale: scenarios are
data that should be runnable and reportable on their own — inspectable one file at
a time, with a clear pass/fail per assertion — while `SimHarness` already provides
the deterministic run and the reproduction recipe. (Linking `tools/` →
`barricade_test_support` is a cross-target link that already works.)

### D5 — The world is a reference to an existing blueprint

The scenario does **not** author rooms or doors. It references a blueprint file
(`blueprint.file`), loaded and rebuilt through the existing chain. Rationale:
blueprints already exist, are tested, and are drift-guarded; duplicating world
authoring inside the scenario format would be a second, untested way to build
geometry. The scenario supplies *inhabitants and expectations*, not architecture.

### D6 — Blueprint paths resolve relative to the scenario file

`blueprint.file` is resolved **relative to the scenario file's own directory**, not
the working directory. Consequence (already reflected here): the loader seam takes
the scenario's **path**, not just its text, so it can resolve the reference. This
makes a scenario portable — the folder can be moved as long as the blueprint
travels with it.

### D7 — Characters are types; instances are placements

`characters[]` holds authored **types** (a name, a complete attribute set, a
complete personality). `instances[]` holds **spawned** characters: which type,
which room, a position in that room, initial state, and given objectives. This
separates *what a character is* from *where it is and what state it is in* — the
same cast member can be instanced more than once, and two instances can share a
type while differing in placement, state or objectives.

### D8 — Full explicitness: no hidden defaults

Every field that affects behaviour is **required** and written out: all **7**
attributes, all **4** personality traits, the initial **state** (fear, health,
fatigue), and each instance's **objectives**. There are no implicit code defaults
for any of them. The owner's ruling for this ticket governs: *this is for testing,
so we want to see exactly what is being tested, and not hide defaults in code.*
Optional fields are limited to descriptive metadata (`name`, `notes`). This also
means a scenario is self-contained evidence — reading the file tells you the whole
experiment.

### D9 — One assertion: the fate of a given objective

The only check is `objectiveOutcome` (§5): *given the objective this scenario
placed, what became of it?* The three outcomes are `completed`, `rejected`,
`planFailed`. There is no `events` check and no `state` check — the outcome
vocabulary is deliberately the whole surface, per the "keep it simple" ruling. The
outcome framing subsumes the earlier "which objective is primary" + "did the plan
complete" pair: `completed` implies chosen-and-finished, `rejected` implies
not-chosen, `planFailed` implies chosen-but-did-not-succeed.

## 4. The scenario schema

Full shape (required unless marked optional):

```text
format:     "barricade.scenario"        # required, exact string
version:    1                           # required
name:       <string>                    # optional, descriptive
notes:      <string>                    # optional, descriptive
seed:       <uint64>                    # required — reproducibility record
run:
  turnLimit: <int>                      # required — max simulation steps
blueprint:
  file:     <path>                      # required — resolved rel. to this file (D6)
characters:                             # required, ≥1
  - name:       <string>                # required, unique
    attributes:                         # required — all 7, integer 0..100
      bravery intelligence awareness strength agility stealth leadership
    personality:                        # required — all 4, integer -100..100
      riskPreference sociability caution emotionalStability
instances:                              # required, ≥1
  - name:       <string>                # required, unique
    character:  <string>                # required — a characters[].name
    room:       <string>                # required — a blueprint room name
    position:   [x, y]                  # required — placement within the room
    state:                              # required — all explicit (D8)
      fear:    <int 0..100>
      health:  <int 0..100>
      fatigue: <int 0..100>
    objectives:                         # required, ≥1
      - label:  <string>                # required — unique within the instance
        type:   <moveToLocation|follow|stay|investigate|avoidArea>
        target: <per type — see below>
assertions:                             # required, ≥1
  - check:    "objectiveOutcome"
    instance: <string>                  # an instances[].name
    objective: <string>                 # the given objective's label (§5.4)
    expect:   <completed|rejected|planFailed>
```

Objective `target`, by type (mirrors the engine's `ObjectiveTarget` variant):

| `type` | `target` |
|---|---|
| `moveToLocation` | `{ room: <name> }` or `{ point: [x, y] }` |
| `follow` | `{ instance: <name> }` |
| `stay` | *(none)* |
| `investigate` | `{ room: <name> }` or `{ point: [x, y] }` |
| `avoidArea` | `{ center: [x, y], radius: <r> }` |

### 4.1 Worked example

A scout is given a location objective and is expected to carry it out. (A timid
counterpart scenario would be the same cast with the objective expected to be
`rejected`; the format expresses both with the one check.)

```json
{
  "format": "barricade.scenario",
  "version": 1,
  "name": "scout-completes-move",
  "seed": 20240038,
  "run": { "turnLimit": 200 },
  "blueprint": { "file": "../fixtures/blueprints/two_rooms_door.json" },
  "characters": [
    {
      "name": "scout",
      "attributes": {
        "bravery": 70, "intelligence": 60, "awareness": 60,
        "strength": 50, "agility": 60, "stealth": 40, "leadership": 30
      },
      "personality": {
        "riskPreference": 20, "sociability": 0,
        "caution": -10, "emotionalStability": 30
      }
    }
  ],
  "instances": [
    {
      "name": "scout-1",
      "character": "scout",
      "room": "west",
      "position": [5.0, 5.0],
      "state": { "fear": 0, "health": 100, "fatigue": 0 },
      "objectives": [
        { "label": "move-east", "type": "moveToLocation",
          "target": { "room": "east" } }
      ]
    }
  ],
  "assertions": [
    { "check": "objectiveOutcome", "instance": "scout-1",
      "objective": "move-east", "expect": "completed" }
  ]
}
```

## 5. The assertion model

### 5.1 The three outcomes

The test **gives** an instance an objective and asserts **what became of it**:

| `expect` | What happened to the given objective |
|---|---|
| `completed` | Accepted (committed as primary) and its plan ran to completion. |
| `rejected` | Not pursued — the character committed a **personal (self-generated) objective** instead. |
| `planFailed` | Pursued, but its plan failed (and it did not go on to complete). |

### 5.2 How each outcome is observed

The runner records the `ObjectiveId` of every objective it inserts at setup time
(ids are engine-issued, `insertObjective(…, ObjectiveId &out)`), then evaluates
each assertion against the run:

- **`completed`** — an `ObjectiveCompleted { objective, owner }` event was
  published for the recorded id. (Completion flows plan `kCompleted` →
  `completeObjective` → this event; there is no separate plan-completed event.)
- **`planFailed`** — a `PlanFailed { objective, … }` event was published for the
  recorded id **and** no `ObjectiveCompleted` followed for it. Checking both keeps
  a fail-then-eventually-succeed from reading as a clean failure (failed plans are
  re-plannable, so "a failure occurred" alone is not the outcome).
- **`rejected`** — the given objective is **not** the instance's committed
  `primary`, and the committed `primary` is an objective of source `kInternal`
  (a personal objective). Read from `findSet(world, owner).primary` and each
  objective's `ObjectiveSource`.

### 5.3 The `rejected` precondition

A personal objective only exists if the generation rule fires, and *remain-with-
group* fires only when the character **believes another agent is present** (same-
room perception). So a `rejected` expectation is only meaningful when the scenario
places a second character the subject can perceive — otherwise no personal
objective ever competes and `rejected` could never occur. Authoring a `rejected`
scenario therefore requires that second instance; the loader can warn (not fail)
when a `rejected` assertion names an instance with no perceivable companion.

### 5.4 Identifying the given objective

Every given objective carries a **label** — required, unique within its instance —
and the assertion's `objective` field names it by that label. The label, not the
type, is the key, so the reference stays unambiguous even when an instance holds
several objectives, including two of the same type. The runner resolves the label
to the `ObjectiveId` it recorded at insert time, which keeps the objective
addressable even after it completes or is abandoned and leaves the objective set.

## 6. The runner

`tools/scenario_runner/` is a small CLI:

```
barricade_scenario <scenario.json> [--seed N] [--turns N] [--verbose]
```

Pipeline, in order:

1. **Load** the scenario through the one seam (D1), resolving the blueprint path
   relative to the scenario file (D6). Any unknown executable construct aborts
   here with the supported-vocabulary message (D2).
2. **Build the world**: load + rebuild the referenced blueprint through the
   existing chain, then compile it into the environment.
3. **Install** the canonical system set — `installKnowledge` →
   `installActionExecutor` → `installDecisionLoop` → `installSimulationSystems` —
   onto a `SimHarness` seeded with the scenario's `seed`.
4. **Spawn the cast**: for each instance, create the character (complete
   attributes + personality through the existing creation APIs), place it in the
   named room at the given position, apply the initial state (fear/health/fatigue),
   and insert its given objectives — recording each issued `ObjectiveId`.
5. **Run** `run.turnLimit` steps via `SimHarness::step()`/`runSteps()`.
6. **Assert** each `objectiveOutcome` per §5.2 and report one line per assertion:
   instance, objective, expected vs. observed, pass/fail. `--verbose` additionally
   prints the harness `diagnostics()` (seed + journal) so a failure is
   self-reproducing.

Exit code is non-zero if any assertion fails or the scenario fails to load, so the
binary is CI-friendly. Wiring each scenario file into CTest (`add_test` per file)
is a natural follow-on and is listed as an open question (Q2), not assumed.

## 7. Change map

New:

- `tools/scenario_runner/CMakeLists.txt` — the CLI target; links `barricade_core`,
  `barricade_test_support` (for `SimHarness`), the blueprint-editor library (for
  `loadBlueprintFile`/`rebuildBlueprint`) and `nlohmann_json`.
- `tools/scenario_runner/scenario_document.hpp` — the parsed, validated
  in-memory representation of a scenario.
- `tools/scenario_runner/scenario_loader.{hpp,cpp}` — the one seam (D1/D2): JSON →
  document, fail-closed vocabulary checks, blueprint-path resolution.
- `tools/scenario_runner/main.cpp` (or `runner.cpp`) — the CLI pipeline of §6.

Modified:

- Root `CMakeLists.txt` — lift the `nlohmann_json` `INTERFACE` target out of
  `tools/blueprint_editor/CMakeLists.txt` (D1) and `add_subdirectory` the new
  runner.
- `tools/blueprint_editor/CMakeLists.txt` — drop the now-root-level
  `nlohmann_json` definition (keep its use).

New data:

- `tests/scenarios/*.json` — the scenario files (location is open question Q1).
  Blueprint references point at the existing `tests/fixtures/blueprints/*.json`.

No changes to `src/`, `include/`, or any existing test.

## 8. Serving SIM-038 — what the scenarios can show

### 8.1 Mapping to the ticket

The ticket asks for five comparisons and five acceptance criteria. The outcome
model expresses **decision-driven** differentiation directly — whether a character
carries a given objective out, abandons it for a self-generated one, or fails it:

- **Bravery / timidity** — the same given objective, expected `completed` for the
  brave character and `rejected` (or `planFailed`) for the timid one, with
  bravery/personality and seeded state as the only differences. This is the
  "risk tolerance without recklessness" criterion read as an outcome.
- **Leadership / group behaviour** — a `rejected` expectation *is* the
  remain-with-group behaviour: the character forgoes the given objective to
  follow. (Influence on *others* remains SIM-050's billing; this shows the
  follower side.)
- **Intelligence, indirectly** — `planFailed` can reflect a planner that cannot
  reach a solution, but this is an indirect read (§8.2).

### 8.2 Honest coverage limits

- **No threats yet.** "Approaching danger" cannot be modelled as a physical
  hazard until SIM-039; today the psychological state (fear) is seeded directly
  via `state.fear`. The format supports threats later without change (D3).
- **Perception and strength are not objective-fate outcomes.** Detecting
  information (awareness) and performing demanding actions (strength) do not
  reduce to "what became of an objective". Per the "keep it simple" ruling, those
  attributes remain covered by the existing system tests (`test_perception`,
  `test_physical_condition`, `test_goap_planner`) rather than by a new assertion
  type. This proposal does not claim otherwise.
- **Seeds do not vary outcomes today.** The simulation is deterministic; the
  `seed` field records reproducibility, and the issue's "multiple seeds /
  distributions" clause is vacuous until randomness exists.
- **Rescope consequence.** Because the scenario suite centres on the decision
  layer, the ticket's "Intelligence improves problem-solving" criterion is
  demonstrated only indirectly (via `planFailed`), not as a first-class outcome.
  Flagged for the owner rather than silently absorbed.

## 9. Test plan (for the runner itself)

The runner is infrastructure, so it gets its own tests (Catch2, in the existing
`barricade_tests` binary or a dedicated one):

- **Loader fail-closed**: each unknown executable construct (bad `check`, bad
  objective `type`, bad attribute field) produces a load error naming
  the construct and the supported vocabulary; unknown descriptive fields load fine.
- **Format/tag/version**: wrong `format` string or unsupported `version` is
  rejected.
- **Path resolution**: `blueprint.file` resolves relative to the scenario file,
  not the working directory (a scenario run from a different cwd still loads).
- **Full-cast validation**: a missing attribute/trait/state field, or a missing
  objective label, is a load error (D8), not a defaulted value; duplicate labels
  within one instance are also rejected.
- **Outcome evaluation**: with a hand-built world, each of `completed`,
  `rejected`, `planFailed` is asserted true when it holds and false when it does
  not — including the fail-then-succeed case must read as *not* `planFailed`.
- **Drift guard**: every `tests/scenarios/*.json` loads cleanly (mirroring
  `test_editor_fixtures.cpp`), so a malformed scenario is caught in CI.

## 10. Open questions (flagged for review)

- **Q1 — Where do scenario files live?** `tests/scenarios/` (alongside
  `tests/fixtures/`) is the working assumption; a top-level `scenarios/` is
  possible. Decide before authoring the first file.
- **Q2 — CTest integration.** Register each scenario as its own CTest case, or
  run the CLI manually / as one aggregate test? The binary is CI-friendly either
  way; the choice affects granularity of failure reporting.
- **Q3 — SIM-038 scope.** Confirm the rescope: the scenario suite demonstrates the
  decision layer (bravery, group behaviour) and leaves awareness/strength (and
  direct intelligence) to the existing system tests, per §8.2. This changes what
  the ticket's exit gate shows.

## 11. Out of scope

- Engine changes of any kind; new systems; new events; new attributes.
- Threats, hazards, or any SIM-039+ construct (reserved nowhere, D3).
- Assertion types beyond `objectiveOutcome` (no event/state checks).
- Inline world geometry (D5) and any blueprint *authoring* (blueprints are inputs).
- Mid-run script (reserved nowhere; v1 runs from initial state + given objectives).
- Randomness/distribution analysis (the simulation is deterministic today).
- Influence of leadership on *other* agents (SIM-050).

## References

- Issue: [#38 — SIM-038](https://github.com/ajare/barricade/issues/38)
- `tests/support/sim_harness.hpp` — the run fixture the runner reuses (SIM-007).
- `tools/blueprint_editor/include/barricade_editor/editor_file.hpp` and
  `…/rebuild.hpp` — the blueprint load→rebuild chain the runner consumes.
- `include/barricade/world/objective.hpp` — `ObjectiveSource` (`kPlayer`/
  `kInternal`), `ObjectiveTarget`.
- `include/barricade/world/objective_manager.hpp` — `insertObjective`,
  `findSet`/`ObjectiveSet`.
- `include/barricade/world/objective_generation.hpp` — `kRemainWithGroup` (the
  only personal-objective rule).
- `include/barricade/world/events.hpp` — `ObjectiveCompleted`, `PlanFailed`,
  `ObjectiveAbandoned`.
- Precedent format: `barricade.blueprint` v1 (`tests/fixtures/blueprints/*.json`,
  `tests/test_editor_fixtures.cpp`).
- Related proposals: `sim-036-attribute-modifiers.md`,
  `sim-037-psychological-decision-modifiers.md` (the seams this suite observes).