# Implementation Proposal — SIM-039: Implement threat definitions and runtime state

| | |
|---|---|
| **Ticket** | [#39 — SIM-039](https://github.com/ajare/barricade/issues/39) |
| **Milestone** | M4 — Threat AI |
| **Status** | Implemented. See [docs/systems/threats.md](../systems/threats.md). §7 records the implementation (files, deviations, verification numbers, review-round dispositions). |
| **Depends on** | The ticket's whole blocked-by list, satisfied: SIM-010 (#10, character runtime state ✅ — the agent infrastructure this ticket reuses), SIM-030 (#30, attributes ✅ — the `AttributeSet` reused verbatim). Inherited seams this design consumes, none of them modified: SIM-002's `EntityRegistry` (✅), SIM-012/013/014's spawn-attached components (✅), SIM-036's `attributeFractionsOf` (✅). |
| **Blocks** | SIM-040 (#40) and SIM-042 (#42) list this ticket as a dependency; so do #59, #60 and #63 (M5/M6). It is the root of M4's critical path. |

## 0. At a glance

The whole ticket in six lines:

1. **A new module** — `threat.hpp` / `threat.cpp`: the authored
   `ThreatDefinition` (name + `ThreatProperties`), the runtime `ThreatState`,
   and the controlled operations `spawnThreat` / `findThreat` /
   `setThreatLocation`.
2. **Threats are agents, not a new kind of thing**: the same `AgentCatalog`
   (whose variant gained `ThreatDefinition` — the one-line change SIM-010
   promised), the same `AgentDefinitionId` domain, the same `AgentState`
   location component (standalone — the shape `findAgent` reserved for
   future agent kinds), the same `EntityId`-based resolver signatures.
3. **Variety is data**: no subclass per monster archetype, no virtual
   dispatch. `ThreatCapabilities` is five explicit default-false flags;
   `ThreatSenses` is inert authored configuration until SIM-040 reads it.
4. **The spawn component set is the M4 infrastructure**: `ThreatState` +
   standalone `AgentState` + idle `MovementState` + same-room `Senses` +
   empty `KnowledgeBase`. The character-family trio (`PhysicalCondition`,
   `PsychologyState`, `RelationshipMap`) is deliberately absent — guarded
   write paths, no M4 consumer, fail-closed resolvers already answer null.
5. **The resolvers stretched exactly as promised**: `findAttributeSet`
   gained a `ThreatState` arm (no signature change); `findAgent` needed
   **zero** change (its standalone arm resolved threats from day one);
   personality and condition answer null for threats — the correct answer,
   not a gap.
6. **`setThreatLocation` ships now** (the ticket lists location among the
   shared infrastructure to reuse; SIM-043 will need a threat write path);
   movement-system integration stays SIM-043's decision.

## 1. Scope

### 1.1 What this proposal designs

The threat **data model** (definition, properties, state), the **controlled
operations** (spawn, locate, query) and the **resolver extensions** that let
the shared agent infrastructure treat threats and characters alike —
everything SIM-040…045 consume. The ticket's acceptance criteria, restated
as design obligations:

1. Threats use shared agent infrastructure → D1, D2, D6.
2. Different threat types can be configured through data → D3, D4.
3. Threat-specific capabilities are represented explicitly → D4.
4. Character and threat state can coexist in the same world → D5, D6, §5.

### 1.2 What is deliberately out

- **Threat behaviour** — perception, knowledge content, objective
  generation, planning, movement driving, attacks, hiding: SIM-040…045.
  This ticket ships the data their systems read, nothing more (the
  `CharacterProperties` doctrine: one member per content type, when its
  ticket lands).
- **Scenario/blueprint authoring of threats.** SIM-038's D3 ("No threats
  slot") reserved *nothing* for threats in the scenario format: "When
  threats arrive, they enter as new executable constructs, and any scenario
  using them before then already fails closed under D2." Threat authoring
  arrives with SIM-046's encounter (or a format-extension ticket); the
  fail-closed loader already covers the interim.
- **Blueprint-editor UI** for threats (same rationale; the editor's
  scenario surface grows with the format).
- **Movement-system generalisation.** `setLocation` is character-guarded;
  whether SIM-043 drives threat movement through a generalised write path
  or a threat arm is SIM-043's decision (D7).
- **Threat damageability.** No M4 ticket requires damaging a threat; the
  condition revisit is named in D5 (SIM-044).

### 1.3 Terminology

- **Threat** — an agent entity spawned from a `ThreatDefinition`; the
  antagonist kind (CONTEXT.md: "An entity that acts in the built
  environment: a character or a threat").
- **Threat type / definition** — the immutable authored data
  (`ThreatDefinition`), one catalog entry shared by all instances of a type.
- **Threat instance** — a spawned entity: `ThreatState` + the spawn
  component set.
- **Kind marker** — a component whose *presence* answers "is this entity of
  kind X" (`try_get<ThreatState>`); the codebase's replacement for type
  hierarchies.
- **Standalone `AgentState`** — the location component attached directly to
  the entity, as opposed to characters' *composed* `CharacterState::agent`.

## 2. Current state (verified against the tree)

The milestone's seams were pre-wired by earlier tickets — SIM-039 is
seam-turning work, not architecture work:

| Seam | Where | State before SIM-039 |
|---|---|---|
| `ThreatId` + implicit upcast to `EntityId` | `core/ids.hpp` | existed |
| `ThreatDetected` event | `world/events.hpp` | existed (SIM-040 fires it) |
| `AgentCatalog` variant store | `world/character.hpp` | one alternative; doc promised "SIM-039 adds `ThreatDefinition` with a one-line change" |
| `findAgent` standalone-`AgentState` arm | `src/world/character.cpp` | **live code**, reserved for "future agent kinds" |
| `EntityId` resolver signatures | `world/character.hpp` | contracts promised "SIM-039's threats resolve through the same signature — no signature change" |
| Entity-registry scope | `core/entity_registry.hpp` | "entt entities are used only for characters, threats and world objects" |
| Fail-closed condition/relationship resolvers | `physical_condition.hpp`, `relationship.hpp` | comments anticipated "SIM-039's threats are the first entity kind that could lack" the component |
| Agent vocabulary | `CONTEXT.md` | "a character or a threat" |

What did **not** exist: any threat type, any spawn path, a second catalog
alternative, or a threat test.

## 3. Design decisions

### D1 — A new `threat.hpp` module; the shared layer stays in `character.hpp`

Threats get their own module (`include/barricade/world/threat.hpp`,
`src/world/threat.cpp`), parallel to `character.hpp`. The shared layer
(`AgentCatalog`, `AgentDefinitionId`, `AgentState`) stays where it is —
threats *consume* it, never own it. Considered and rejected: extracting
`AgentState` into a new `agent.hpp` to break the include direction
(`threat.hpp` needs `AgentState` for a composed `ThreatState`; `character.hpp`
needs `ThreatDefinition` for the catalog variant — a cycle). D2's decision
removes the need entirely: `ThreatState` carries no `AgentState`, so
`threat.hpp` never includes `character.hpp`, and `character.hpp` includes
`threat.hpp` for the variant. One include direction, no new shared header,
no moved code.

### D2 — `ThreatState{definition}` + standalone `AgentState`; not composed

The ticket names `ThreatState` without a shape. Two candidates:

- **(a) composed** — `ThreatState{definition, agent}`, mirroring
  `CharacterState` exactly; requires the `agent.hpp` extraction of D1.
- **(b) standalone** — `ThreatState{definition}` (the kind marker +
  definition reference) with the location as a standalone `AgentState`
  component beside it.

**(b) won**, because the codebase explicitly reserved exactly that shape:
`findAgent`'s contract reads "resolves a character's composed `AgentState`
and, **for future agent kinds that carry a standalone `AgentState`
component, that component directly**" — and the arm is live code, not
speculation (`return registry.try_get<AgentState>(entity);` runs for every
non-character entity today). SIM-039 is that future agent kind. With (b):
`findAgent` resolves threat location with **zero** change and no kind check
at any call site; the resolver arms need only the definition reference
(which `ThreatState` carries); and "threats use shared agent infrastructure"
becomes literally true of the location read on the day the ticket lands.
The cost — structural asymmetry with `CharacterState` — is paid in one doc
paragraph (`threat.hpp` "Location model") and is moot in practice:
`findAgent` exists precisely as the unified reader for kind-agnostic
systems. (a) was rejected on diff size (extraction touches every consumer's
include graph for a nested struct) and on leaving the reserved arm dead.

### D3 — The catalog variant: the promised one-line change, and it pays immediately

`AgentCatalog`'s storage becomes
`std::variant<CharacterDefinition, ThreatDefinition>`. `add<Def>`/`get<Def>`
are templates — nothing else moves. The type safety pays for itself the
same day: `spawnThreat` on a character definition id is a rejected `get`
(structural, not coded), and `spawnCharacter` on a threat id likewise —
neither can misread fields, and no new validation code exists to rot.

### D4 — `ThreatProperties`: attributes reused, capabilities explicit, senses inert, behaviour deferred

The ticket lists "threat-specific capabilities, attributes, senses and
behaviour configuration". The resolution, member by member:

- **Attributes** — the SIM-030 `AttributeSet`, reused verbatim (validate-once,
  neutral-until-authored). This is what lets `findAttributeSet` /
  `attributeFractionsOf` resolve both kinds through one signature, and
  therefore what lets fear, modifiers and every other attribute consumer
  treat threats and characters alike without a threat-specific branch.
- **Capabilities** — `ThreatCapabilities`: five `bool`s, all default-false,
  one per behaviour M4's tickets name — `canAttack` (SIM-044), `canHide`
  (SIM-045), `canRetreat` (SIM-042/043), `canSearch` (SIM-041/043),
  `canGuard` (SIM-042). Default-false is the fail-closed direction (a
  threat that can do nothing until authored), and the flags are
  *permissions, never obligations* — a system reading an unset flag
  degrades, it does not fail. This is acceptance criterion 3 ("capabilities
  are represented explicitly") as data.
- **Senses** — `ThreatSenses`: vision/hearing booleans + ranges. The ticket
  lists senses among SIM-039's definition content, so the data ships; but
  `ObservationKind` has exactly one member today (`kSameRoom`), so there is
  nothing to wire — the struct is **inert until SIM-040** adds the kinds and
  owns the ranges' interpretation, geometry validation and the
  detection-vs-selection split. Shipping inert, documented data now beats
  guessing SIM-040's runtime shape.
- **Behaviour configuration** — **deferred to SIM-042**, a recorded
  deviation from the ticket's content list. The `CharacterProperties`
  doctrine governs: "this struct gains exactly one member per content type,
  when its ticket lands" (character.hpp) — and SIM-010→SIM-030→SIM-031
  each exercised exactly that pattern, closing their deferred revisits.
  Shipping an empty `ThreatBehaviour` struct now would be a placeholder the
  format has to honour later (SIM-038's D3 rationale); SIM-042 knows the
  preference shape ("threat-specific candidate-generation rules... keep
  threat-specific preferences configurable") and adds the member then. The
  struct is the documented extension point.

### D5 — The spawn component set: five attached, three deferred with a named revisit

`spawnThreat` attaches the infrastructure M4 consumes, following the
always-present-never-detached discipline of the character spawn
(character.cpp):

| Component | Attached | Why |
|---|---|---|
| `ThreatState` | ✅ | kind marker + definition reference |
| `AgentState` | ✅ | standalone location (D2) |
| `MovementState` | ✅ | SIM-012 R1; SIM-043 drives threat movement through the same system |
| `Senses` (`{kSameRoom}`) | ✅ | SIM-013 R3; the M1 capability set until SIM-040 (character.cpp's comment already reserved "definition-level authoring of senses... with SIM-039/040") |
| `KnowledgeBase` | ✅ | SIM-014 discipline; SIM-041 fills it ("Give each threat a KnowledgeBase" — the ticket's words; the component is the uniform spawn, the *content* is SIM-041's) |
| `PhysicalCondition` | ❌ | the module's write path (`applyConditionDelta`) is character-kind-guarded; no M4 ticket requires a damageable threat. **Named revisit: SIM-044** — if threats become damageable, that ticket extends the guard and attaches condition then (the fail-closed resolver answers null until — exactly what physical_condition.hpp's comment anticipated). |
| `PsychologyState` | ❌ | fear is character-side (SIM-033); threat retreat is behaviour (SIM-042), not emotion; the module's write path is character-guarded. |
| `RelationshipMap` | ❌ | `applyRelationshipDelta`'s holder guard is `CharacterState`-only; unreachable for threats without a module change no M4 ticket asks for (relationship.hpp: "SIM-039 widens this if authored relationships involving threats are wanted" — not wanted). |

The deferred trio keeps "always present" true *per family* rather than
per-entity, and keeps the M3 fail-closed comments literally accurate.

**A consequence worth recording (added on review)**: D5's `Senses` /
`KnowledgeBase` attachments make threats *perceptually live* from spawn in
a running simulation — the shipped M1 perception and knowledge systems are
component-based, not kind-based (`updatePerception` collects every `Senses`
holder; the `ObservationMade` handler writes every `KnowledgeBase` holder),
so a threat is a same-room observer from day one and observations flow into
its `KnowledgeBase` through the existing pipeline. This is the capability
contract ("observers are those who have senses") working as designed; it is
deterministic and action-free — every *acting* system (decision loop,
movement, psychology) is character-guarded until SIM-043+. The `Observation`
record shape was built for it (its observer/observed are `EntityId`s "that
survive threats and world objects without change"). SIM-040's threat
perception (authored senses, ranges, detection) is still ahead. Pinned by a
dedicated test ("Perceptual liveness: a spawned threat is an M1 observer
from day one"); recorded in threat.hpp's Behaviour section and the systems
doc.

### D6 — Resolver posture: extend what was promised, leave the rest answering null

- `findAttributeSet` — the promised extension: a `ThreatState` arm after
  the `CharacterState` arm, resolving through
  `catalog().get<ThreatDefinition>`. `attributeFractionsOf` inherits it
  free (one path, one scale rule — SIM-036's doctrine).
- `findAgent` — **zero change** (D2).
- `findPersonalityDefinition` — **zero change**: threats carry no
  personality (`ThreatProperties` has no such member) and answer null
  through the existing fail-safe path. Documented as *the correct answer,
  not a gap* — a system asking a threat for personality gets an honest
  "none", fail-closed.
- `findSenses` — zero change (component-based, `EntityId`).
- `findPhysicalCondition` / psychology / relationship resolvers — zero
  change: character-guarded, null for threats, fail-closed consumers
  handle it (the M3 overloads exist for precisely this).

### D7 — `setThreatLocation` ships now

The ticket lists "location" among the shared infrastructure to reuse, and
SIM-043 will need a threat location write path (`setLocation` is
character-guarded — movement.cpp:443). Shipping the validated operation now
(atomic room+position swap, strict-interior validation, kind guard both
ways) keeps SIM-039 self-contained and testable on the location invariant,
and leaves SIM-043 free to decide *how* the movement system reaches it
(generalise `setLocation`, or a threat arm — its decision, not this
ticket's).

### D8 — `isPlaceableIn` is a module-private rule, duplicated deliberately

The strict-interior validation is character.hpp's invariant, but the rule
lives as a private helper in each module that enforces it — the
movement.cpp precedent, verbatim: "duplicated here because it is
deliberately a private validation rule of each module." No shared export,
no API widening, no include-graph coupling; the two copies are pinned by
the same invariant battery (each module's tests).

### D9 — No validation factory (the `CharacterDefinition` doctrine)

`ThreatDefinition` has no `tryCreate`: its only fallible content — the
attribute set — is validate-once itself (attribute.hpp); capabilities and
senses are plain data with fail-closed defaults. A definition built from any
`ThreatProperties` already satisfies its invariants; a validation factory
would be ceremony (character.hpp's SIM-010→SIM-030→SIM-031 revisit history,
applied).

### D10 — Extension doctrine, stated in the header

`ThreatProperties`, `ThreatCapabilities` and `ThreatSenses` each gain a
member when a ticket needs one — the `CharacterProperties` doctrine,
written into `threat.hpp` so the next ticket finds the rule where it will
look. SIM-042 adds the behaviour member; SIM-040 may reshape `ThreatSenses`
(its doc says so); SIM-044/045 consume capability flags, not add them
(unless a new behaviour appears).

## 4. Change map

| File | Change |
|---|---|
| `include/barricade/world/threat.hpp` | **new** — the module (types + operations + the contracts) |
| `src/world/threat.cpp` | **new** — `spawnThreat`, `findThreat`, `setThreatLocation`, private `isPlaceableIn` |
| `include/barricade/world/character.hpp` | include `threat.hpp`; catalog variant += `ThreatDefinition`; doc updates (the SIM-039-anticipated passages, now past tense) |
| `src/world/character.cpp` | `findAttributeSet` state arm (character → threat); `findAgent` comment (the standalone arm is the threat path) |
| `CMakeLists.txt` | `src/world/threat.cpp` in the core sources |
| `tests/test_threats.cpp` | **new** — the battery (§5) |
| `tests/CMakeLists.txt` | the test source |

**Unchanged, and why**: `findAgent`'s code (D2 — the arm was already live);
`findSenses` / `findPersonalityDefinition` / `findPhysicalCondition`
(D6 — null is the correct answer); the psychology/relationship modules
(D5 — guards stay); the entity registry (threats are entities already, per
its scope rule); `events.hpp` (`ThreatDetected` waits for SIM-040); the
scenario format and loader (SIM-038 D3 — authoring arrives with SIM-046).

## 5. Test plan

`tests/test_threats.cpp`, following `test_characters.cpp`'s conventions;
the battery maps to the acceptance criteria:

1. **Type traits** (static_asserts): state/definition/property types
   copyable; `ThreatId` → `EntityId` converts; `EntityId` → `ThreatId` and
   `AgentDefinitionId` → any agent id do **not** compile.
2. **Spawn battery** (criteria 1, 4): valid spawn resolves through
   `findThreat` with the definition reference intact; `EntityCreated`
   fires; the rejection battery (character definition id, unknown id,
   unregistered room, wall/vertex/outside/NaN positions) mints no entity,
   fires no event, leaves the registry unchanged.
3. **Coexistence** (criterion 4): one world, one character, one threat —
   `findAgent` resolves both (composed vs standalone); `findAttributeSet`
   and `attributeFractionsOf` resolve both kinds; authored threat attributes
   come back as fractions; character values unaffected.
4. **Data-driven variety** (criteria 2, 3): two definitions with different
   capabilities/senses/attributes both spawn and round-trip through
   `catalog().get<ThreatDefinition>`; defaults are all-false/neutral.
5. **Resolver posture** (D6): `findPersonalityDefinition` and
   `findPhysicalCondition` answer null for threats; `findSenses` answers
   `{kSameRoom}`; `findThreat` fail-safe (invalid/stale/garbage, and a
   character entity passed as a raw `ThreatId`).
6. **Location** (D7): `setThreatLocation` valid move + `findAgent` agrees;
   rejected moves leave both fields untouched (atomicity); the kind guard
   both ways; the strict-interior battery.
7. **Definition lifetime**: destroy → `findThreat`/`findAgent` null; the
   catalog entry survives (definitions outlive instances).
8. **Determinism**: mixed character/threat catalog adds issue sequential
   ids in add order.

Gate: the full suite green before and after (house regression rule).

## 6. Follow-ups (ticket-indexed)

- **SIM-040** — wire `ThreatSenses` through new `ObservationKind`s (vision,
  hearing); ranges' geometry validation; fire `ThreatDetected`; keep
  detection distinct from selection (the ticket's ruling).
- **SIM-041** — `KnowledgeBase` content for threats (detected characters,
  last-known positions, heard disturbances); staleness; investigation of
  remembered locations; no authoritative-location leak.
- **SIM-042** — the behaviour-configuration member (D4's deferred piece);
  capability consumers (`canGuard`, `canSearch`, `canRetreat`); candidate
  generation from definition + state + knowledge.
- **SIM-043** — movement integration: decide how the movement system reaches
  `setThreatLocation` (generalise `setLocation` vs a threat arm — D7 left
  it open); pursuit/search/guard/hide/retreat actions within capabilities.
- **SIM-044** — `canAttack` consumer; attack resolution and damage; **D5's
  named revisit**: does a threat carry `PhysicalCondition` (extend the
  guard, attach at spawn) — decided here, not before.
- **SIM-045** — `canHide`; concealment state; stealth/awareness in detection
  (attribute consumers already resolve threats via D6).
- **SIM-046** — the encounter; scenario-format threat authoring as a new
  executable construct (SIM-038 D3's reserved door; fail-closed until then).

## 7. Implementation record

**Files as built** — exactly the §4 change map, nothing more: new
`include/barricade/world/threat.hpp`, `src/world/threat.cpp`,
`tests/test_threats.cpp`; the `character.hpp` / `character.cpp` seams
(catalog variant + `findAttributeSet`'s `ThreatState` arm + doc updates);
one line each in the root `CMakeLists.txt` and `tests/CMakeLists.txt`;
docs: this proposal, `docs/systems/threats.md`, and the discharged
obligation in `docs/systems/characters.md`.

**Deviations from the ticket text** — one, recorded in D4: behaviour
configuration ships no `ThreatProperties` member yet (deferred to SIM-042
per the one-member-per-content-ticket doctrine). `ThreatSenses` ships as
inert data (D4, pinned against authored-senses definitions by a test), and
the spawn component set defers the character-family trio with SIM-044 as
the named revisit (D5).

**Recorded on review** — D5's consequence (threats are live M1 perception
observers from spawn, through the kind-agnostic shipped pipeline) was
surfaced by both reviewers; it is recorded here, in threat.hpp's Behaviour
section and the systems doc, and pinned by a dedicated test. The test had
to install the `ObservationMade` handler explicitly (`installKnowledge`)
and resolve the deferred bus (`resolveObservations`) — a direct pipeline
call mirroring the per-step order a stepped run drives; that the bus is
deferred is by design (event_bus.hpp), not a defect.

**Verification** — `[threat]`: 435 assertions / 13 test cases, all pass.
Full suite: 270,754 assertions / 705 test cases, all pass (no regressions;
the pre-ticket full-suite baseline was 270,735 / 704). Full build of all
targets clean.

**Review-round dispositions** — round 1 (ticket-conformance review:
CONFORMS WITH NOTES; quality/safety review: SHIP WITH NOTES; no blockers,
no major findings):

1. §7 was an empty placeholder while the Status line promised it → filled
   (this section). *(both reviewers)*
2. Perceptual liveness unrecorded and unpinned → recorded in D5,
   threat.hpp and the systems doc; pinned by a new test. *(both reviewers)*
3. `threat.cpp` used `AgentState` via a transitive include → direct
   `#include "barricade/world/character.hpp"` added (a .cpp-level include;
   no header cycle — D1's rule governs `threat.hpp`, which stays clean).
   *(both reviewers)*
4. `character.hpp`'s `findAttributeSet` / `attributeFractionsOf` docs still
   described a character-only resolution chain → updated to the two-state
   chain. *(ticket review)*
5. `threats.md`'s opening said "two components" against the five-component
   spawn set → clarified. *(ticket review)*
6. Authored-senses inertness unpinned → assertion added to the Variety
   test (the authored-senses threat's runtime `Senses` stays `{kSameRoom}`).
   *(ticket review)*
7. The catalog-variant line ran 89 columns (and one 82-column test line) →
   wrapped. *(both reviewers)*
8. `findAttributeSet`'s both-states arm precedence was silent → comment
   clause added (no path attaches both states; the order is a convention,
   not a resolution rule). *(quality review)*
9. Two test lines dereferenced resolver results without a null check →
   null-checked first, matching the file's own pattern. *(quality review)*
10. Unused `<cmath>` include in the test file → removed. *(quality review)*

No finding was rejected. The reviewers' positive confirmations (per-AC
mapping, D1–D10 agreement, fail-safe / determinism / seam-discipline
checks) are on record in the review reports.