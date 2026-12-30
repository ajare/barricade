# Threats

SIM-039 (M4 — Threat AI) introduces the first agent kind beside characters:
the authored threat *type* and its runtime state — where threats are, what
kind they are, and the controlled operations that move them (see
[CONTEXT.md](../../CONTEXT.md) for the Agent term: "an entity that acts in
the built environment: a character or a threat"). Threats are agents
**without duplication**: they ride the infrastructure SIM-010 built for
characters ([characters.md](characters.md)) — the same catalog, the same id
domain, the same location component, the same resolver signatures. The
design proposal is
[sim-039-threat-definitions.md](../proposals/sim-039-threat-definitions.md).

## The idea

A **threat** is an entity (SIM-002 scope rule: characters, threats and
world objects are entt entities). Its runtime state is inert data — the
kind pair is two components (the spawn carries three more: the M1
infrastructure set, tabulated below):

- **`AgentState`** — the shared location state of every agent: the room it
  occupies (`RoomId`) and its world-space position (`Vec2`). For threats
  this component is **standalone** — attached directly to the entity — the
  shape `findAgent`'s contract reserved for future agent kinds ("for future
  agent kinds that carry a standalone `AgentState` component, that component
  directly"). Characters compose it inside `CharacterState`; threats carry
  it beside `ThreatState`. Kind-agnostic systems read every agent's
  location through `findAgent` with no kind check.
- **`ThreatState`** — the threat-specific part: the reference to the
  immutable definition (`AgentDefinitionId`). The component's *presence* is
  the kind marker (`try_get<ThreatState>` answers "is a threat") — the
  codebase's replacement for type hierarchies.

Identity is **not** a field: the entity token minted by `EntityRegistry` is
the identity. There is deliberately **no threat class hierarchy** — the
ticket's "avoid one hard-coded subclass per monster archetype": variety is
authored data, and the systems that read it (SIM-040…045) branch on the
data, never on a type.

## Definitions: the AgentCatalog

Threat *types* are authored data, never entities, and they live in the
**same catalog** as character types:

- **`ThreatDefinition`** — immutable value: a diagnostic `name` (describes
  the type, not the instance; duplicates allowed) and `ThreatProperties`:
  - `attributes` — the SIM-030 `AttributeSet`, reused verbatim
    ([attributes.md](attributes.md)): validate-once, neutral-until-authored.
    This is what lets `findAttributeSet`/`attributeFractionsOf` resolve
    both agent kinds through one signature — fear, modifiers and every
    other attribute consumer treat threats and characters alike with no
    threat-specific branch.
  - `capabilities` — `ThreatCapabilities`: five explicit `bool`s, all
    default-false, one per behaviour M4's tickets name — `canAttack`
    (SIM-044), `canHide` (SIM-045), `canRetreat` (SIM-043/044 — SIM-042
    declined the retreat rule: no knowledge input exists yet),
    `canSearch` (SIM-042/043 — SIM-042 ships the generation rule's
    reader), `canGuard` (SIM-042 — the generation rule's reader; the
    action side is SIM-043). Default-false is the fail-closed direction
    (a threat that can do nothing until authored); the flags are
    *permissions, never obligations* — a system reading an unset flag
    degrades, it does not fail.
  - `senses` — `ThreatSenses`: vision/hearing booleans + ranges. **Read by
    `spawnThreat` since SIM-040** (proposal D6): a sense is wired into the
    runtime `Senses` component iff its flag is true and its range is finite
    and positive — the mapping is fail-closed at the authoring boundary,
    and a threat that authors nothing detects nothing. Vision feeds the
    `kSameRoom` rule's base range; hearing is the `kHearing` kind's radius
    (same-room, no sightline). No geometry validation is needed: the
    same-room rules bound the domain (SIM-040 D7).
  - `objectives` — `ThreatObjectivePreferences` (SIM-042): the
    behaviour-configuration member the one-member-per-ticket doctrine (the
    `CharacterProperties` precedent: the struct gains exactly one member per
    content type, when its ticket lands) deferred until SIM-042 made the
    preference shape known. One multiplicative priority scale per objective
    type (default: neutral `1.0`), read by the threat generation rules
    (threat_objectives.cpp) — the knob SIM-063's archetypes tune.
- **`AgentCatalog`** — shared with characters
  ([characters.md](characters.md)): `add<Def>` issues an
  `AgentDefinitionId` from 1 across **both** definition types (one id
  space, sequential issuance); `get<Def>` answers `nullptr` on unknown id
  **or type mismatch**. The variant gained `ThreatDefinition` with the
  one-line change SIM-010 promised — and the type safety pays for itself:
  `spawnThreat` on a character definition id (and vice versa) is a rejected
  `get`, structural, not coded.

There is no validation factory on `ThreatDefinition` (the
`CharacterDefinition` doctrine): its only fallible content — the attribute
set — is validate-once itself; capabilities and senses are plain data with
fail-closed defaults.

## The definition/runtime split

Identical to characters: `ThreatDefinition` is immutable authored data that
lives only in the catalog; runtime state stores an `AgentDefinitionId`
**by value** — never definition data, never a pointer into the catalog. Two
threats spawned from the same definition share one catalog entry; mutating
runtime state can never touch the definition, and the invariant is
structural. Definitions outlive instances: destroying a threat removes its
components, the catalog entry is untouched.

## Controlled operations

Free functions taking `WorldState&` (SIM-003 access contract), mirroring
the character set operation-for-operation:

- **`spawnThreat(world, definition, room, position, out)`** — validate-first
  (the definition must exist **as a `ThreatDefinition`**; the room must be
  registered; the position must lie **strictly inside** the room ring — the
  same `pointInPolygon` invariant, applied as a module-private rule per the
  movement.cpp precedent). A failed validation changes nothing: no entity
  minted, no `EntityCreated` event, no slot leaked. On success the spawn
  component set attaches through the `enttRegistry()` seam.
- **`findThreat(world, id)`** — the `ThreatState`, or `nullptr` for invalid,
  stale, foreign or garbage tokens and for live entities without a
  `ThreatState` (never throws, never UB — the `findCharacter` safety
  posture). The threat's **location** is not here: `findAgent` resolves it.
- **`setThreatLocation(world, id, room, position)`** — the `setLocation`
  analogue: the only mutation path for a threat's `AgentState`; validates
  exactly as `spawnThreat` (definition irrelevant), swaps room and position
  **atomically**, preserves the strict-interior invariant. The kind guard
  runs both ways: a token whose entity lacks a `ThreatState` is rejected —
  including a raw `ThreatId` value pointing at a character entity (a
  character moves through `setLocation`).

## The spawn component set

A threat spawns with the agent infrastructure M4 consumes, following the
always-present-never-detached discipline of the character spawn:

| Component | At spawn | Purpose |
|---|---|---|
| `ThreatState` | ✅ | kind marker + definition reference |
| `AgentState` | ✅ | standalone location (the `findAgent` reserved shape) |
| `MovementState` | ✅ | idle (SIM-012 R1); **SIM-043 drives threat movement** (the merged movement walk reaches it through the agent-scoped `findMovement`/`startMovement`) |
| `Senses` | ✅ | mapped from the authored `ThreatSenses` at spawn (SIM-040 D6 — fail-closed per sense; empty when nothing is authored; always attached, never detached) |
| `KnowledgeBase` | ✅ | empty at spawn (SIM-014); the shipped M1 pipeline fills it as the threat observes (*Perceptually live from spawn*, below); SIM-041's content is read-side — `recentHearings` surfaces the threat's heard disturbances from the log, with no new storage (SIM-041 D1/D2) |
| `PhysicalCondition` | ✅ | **healthy at spawn (SIM-043 Q1-A)** — the condition gate's landing: `spawnThreat` attaches `PhysicalCondition::healthy()`, and the agent-scoped `applyConditionDelta`/`applyActionConditionEffects` (widened `CharacterId`→`AgentId`) now reach it, so a threat tires from moving (+fatigue per `kMove`/`kFollow`, strength-scaled) and the gate refuses gated kinds at fatigue ≥ 90. No recovery until SIM-051. |

The remaining character-family runtime components are **deliberately absent**:

- **`PsychologyState`** — fear is character-side (SIM-033); threat retreat
  is behaviour (SIM-044), not emotion. The fail-closed resolver answers null.
- **`RelationshipMap`** — `applyRelationshipDelta`'s holder guard is
  `CharacterState`-only; unreachable for threats without a module change no
  M4 ticket asks for. The fail-closed resolver answers null.
- **`PersonalityState`** — threats carry no personality; `findPersonalityDefinition`
  answers null (the correct answer, not a gap).

`PhysicalCondition` was the exception that SIM-043 closed: SIM-039 left it
absent (the module's write path was character-kind-guarded and no M4 ticket
then required a condition-carrying threat — the named revisit was SIM-044).
Q1-A ruled the other way — the condition gate is one rule, and widening the
acting chain to `AgentId` (SIM-043's whole point) makes the threat's fatigue
fall out of the existing effect path rather than a threat-specific branch.

**Perceptually live from spawn.** The shipped M1 perception and knowledge
systems are component-based, not kind-based: `updatePerception` collects
every `Senses` holder, and the `ObservationMade` handler writes every
`KnowledgeBase` holder. A threat whose authored senses wired a capability
(SIM-040) is therefore an observer through the existing pipeline from
spawn — observations flow into its `KnowledgeBase`, and a threat that
detects a character also emits `ThreatDetected` (the recognition channel;
SIM-040 D8). The `Observation` record shape was built with threats in
mind: its observer/observed are `EntityId`s that "survive threats and
world objects without change". Detection remains detection on its own — what
SIM-043 added is the *acting* half: the decision loop, movement and the
action executor now walk every agent kind, so a threat's generated
objectives are selected, planned and executed (see *Planning and movement
(SIM-043)*, below). SIM-039's original "same-room observer from day one"
consequence is now authored-driven: a threat that authors no senses observes
nothing (the fail-closed half of the mapping).

## Resolvers: one signature, both kinds

The SIM-010 resolver contracts promised "SIM-039's threats resolve through
the same signature — no signature change", and SIM-039 delivered exactly
that:

| Resolver | Threat resolution | Change |
|---|---|---|
| `findAgent` | the standalone `AgentState` | **none** — the reserved arm was already live |
| `findAttributeSet` / `attributeFractionsOf` | `ThreatState` → catalog → `properties.attributes` | the promised state arm |
| `findSenses` | the component | none (component-based) |
| `findThreatDefinition` | `ThreatState` → catalog → the `ThreatDefinition` (SIM-042 — the `findPersonalityDefinition` precedent, resolving the definition the generation rules read) | the SIM-042 addition |
| `findPersonalityDefinition` | `nullptr` — threats carry no personality | none — the correct answer, not a gap |
| `findPhysicalCondition` | the **healthy** condition (SIM-043 Q1-A — `spawnThreat` attaches it; the resolver guard widened `CharacterState`→`findAgent`) | the SIM-043 change |
| psychology / relationship | `nullptr` — fail-closed | none |

## Objective generation (SIM-042)

SIM-042 makes threats the first agent kind beside characters to *generate*
objectives. The generation module (`threat_objectives.cpp`) reads this
module's authored data — the capability gates (`canSearch`, `canGuard`) and
the `ThreatObjectivePreferences` priority scales — through
`findThreatDefinition`, plus the threat's own `AgentState` and
`KnowledgeBase`; it produces `kFollow` (pursue), `kInvestigate` (investigate
a heard disturbance, or search a last-known position) and `kStay` (guard)
candidates that commit through the shared objective manager (owner domain
`AgentId`). The full rule table, the pursue-vs-search room discriminator and
the preference arithmetic live in [objectives.md](objectives.md); this module
ships the **data** they read and the **resolver** that reaches it. (SIM-042
left committed threat objectives inert — no consumer read a threat holding
yet; SIM-043 wires the threat decision chain, below.)

## Planning and movement (SIM-043)

SIM-043 is a **domain completion**, not new behaviour: the acting chain —
objective selection, GOAP planning, action execution and movement — was
widened from `CharacterId` to `AgentId`, so threats run the *same* decision
pipeline as characters through the *same* systems. No new canonical system
(the order stays ten), no new `ActionKind`, no new event type. `CharacterId`
and `ThreatId` call sites compile unchanged by implicit upcast to `AgentId`
/ `EntityId` (SIM-001 static polymorphism; no downcast exists).

What ships, in terms of this module's data:

- **The merged walk.** The systems that used to walk `liveCharacters`
  (movement, the action executor, the decision loop) now collect **both**
  `registry.view<CharacterState>()` and `registry.view<ThreatState>()` into
  one `std::vector<AgentId>`, `std::sort`ed into global ascending token order
  — door crossings serialise across kinds, and the determinism argument is
  unchanged (the token order is the total order).
- **The four behaviours, zero new machinery.** Each is a data-driven
  composition of the existing rules and actions:
  - *pursuit* — `kPursueTarget` → `kFollow` on a character believed in the
    threat's room. The planner's `kFollow` goal is the believed room, so a
    same-room pursuit is already satisfied → an **empty plan that completes
    immediately** (the threat is already with the target); real movement is
    the search case below.
  - *search* — `kSearchLastKnown` (gated `canSearch`) → `kInvestigate` at
    the believed `lastKnownPosition`; the planner resolves the containing
    room and plans a `kMove`, so the threat **walks to the room it believes
    the character was in**. Belief-vs-truth holds structurally: the plan
    targets the believed room, never the authoritative position.
  - *investigate* — `kInvestigateDisturbance` → `kInvestigate` at a heard
    point (the hearing rule), same `kMove` composition.
  - *guard* — `kGuardLocation` (gated `canGuard`) → `kStay` → an empty plan
    (the two-turn commit-then-complete cycle).
  - **Hide defers to SIM-045** (`canHide` stays unread); **retreat defers to
    SIM-044** (`canRetreat` — Q2: shipping it now would be a dormant stub,
    which the no-stub doctrine forbids).
- **The condition gate (Q1-A).** Because `spawnThreat` attaches a healthy
  `PhysicalCondition` and the effect path is agent-scoped, a threat tires
  from moving (+3 fatigue per `kMove`/`kFollow`, strength-scaled) and the
  single gate rule refuses gated kinds at fatigue ≥ 90 (~30 move actions).
  No recovery until SIM-051. This is the existing rule and the existing
  thresholds — the ticket widened the guard, it did not touch the rule.
- **Diagnostics stay character-keyed.** SIM-042 D6 stands (the first-consumer
  rule): a threat's unit of work runs selection + reconciliation **unrecorded**
  in the decision diagnostics store. SIM-066 is the named ticket if a threat
  why-log demand lands.

The proposal is
[sim-043-threat-planning-and-movement.md](../proposals/sim-043-threat-planning-and-movement.md)
(decisions D1–D8, the change map, the §8 implementation record).

## Determinism

The catalog is shared and ordered: one id space, ascending issuance, ordered
iteration (no hash order, no pointer values). Spawning is a pure function of
(catalog, blueprint, arguments): the same operation sequence on two worlds
produces the same tokens, components and events. The kind guards and the
validate-first battery are order-independent reads.

## Boundaries

- **Behaviour is not here.** Perception ships as the module's data +
  SIM-040's system-side wiring (authored `ThreatSenses` → runtime
  `Senses`, `kHearing`, the `ThreatDetected` emitter —
  [perception.md](perception.md)); knowledge content landed with SIM-041
  on the knowledge layer — `recentHearings` and the staleness lifecycle,
  no new threat-side storage ([knowledge.md](knowledge.md)); objective
  generation landed with SIM-042 on the **generation** layer
  ([objectives.md](objectives.md)) — this module ships the data it reads
  (capabilities, preference scales) and the resolver (`findThreatDefinition`);
  planning and movement driving landed with SIM-043 as a **domain
  completion** of the acting chain (above — no new threat-side system, the
  shared systems widened to `AgentId`); attacks (SIM-044), hiding (SIM-045)
  and retreat (SIM-044) are their own systems; this module ships the data
  they read, nothing more.
- **No scenario/blueprint authoring yet.** SIM-038's D3 ("No threats slot")
  reserved nothing for threats in the scenario format — they enter as new
  executable constructs, and the fail-closed loader covers the interim.
  Authoring arrives with SIM-046's encounter (or a format-extension ticket).
- **Movement is generalised, location mutation is not.** SIM-043 made the
  movement *system* agent-scoped (the merged walk drives `startMovement` /
  `findMovement` for both kinds, dispatching the position write to
  `setLocation` or `setThreatLocation` by kind). But `setLocation` and
  `setThreatLocation` remain the two kind-guarded mutation paths — the
  generalisation is in the walk and the query, not a single kind-agnostic
  setter.
- **State types are inert data.** No method runs the simulation; spawning,
  location mutation and queries are free functions taking `WorldState&`.

## References

- Proposal: [sim-039-threat-definitions.md](../proposals/sim-039-threat-definitions.md)
  (decisions D1–D10, the change map, the follow-up index).
- Proposal (SIM-042 — threat objectives): [sim-042-threat-objectives.md](../proposals/sim-042-threat-objectives.md).
- Proposal (SIM-043 — threat planning & movement): [sim-043-threat-planning-and-movement.md](../proposals/sim-043-threat-planning-and-movement.md).
- Shared infrastructure: [characters.md](characters.md),
  [attributes.md](attributes.md), [entity-system.md](entity-system.md),
  [movement.md](movement.md), [perception.md](perception.md),
  [knowledge.md](knowledge.md), [objectives.md](objectives.md).
- Code: `include/barricade/world/threat.hpp` (the contracts),
  `src/world/threat.cpp`, `src/world/character.cpp` (the resolver arms),
  `include/barricade/world/threat_objectives.hpp`,
  `src/world/threat_objectives.cpp`, `tests/test_threats.cpp`,
  `tests/test_threat_objectives.cpp`, `tests/test_threat_planning.cpp`.