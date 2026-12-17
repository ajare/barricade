# Implementation Proposal — SIM-024: Implement action definitions and registry

| | |
|---|---|
| **Ticket** | [#24 — SIM-024](https://github.com/ajare/barricade/issues/24) |
| **Milestone** | M2 — Objectives and decision-making |
| **Status** | Implemented (D1–D10 as proposed; implementation record §7) |
| **Depends on** | SIM-001 (#1, core identifiers and types) ✅, SIM-009 (#9, world objects and doors) ✅, SIM-012 (#12, movement system) ✅ |
| **Blocks** | SIM-025 (#25, GOAP planner) and SIM-027 (#27, action execution) by the plan's dependency list; SIM-026 (#26, plan management) transitively via SIM-025; SIM-028/029 and the M2 exit behind them. M5's action-routed tickets — SIM-051/052/053/055/056 — all list SIM-024 too: this representation is what they extend |

## 1. Scope

Ticket purpose, verbatim:

> Define the concrete operations available to planners.

Ticket implementation details, verbatim:

> - Implement immutable `ActionDefinition` and `ActionRegistry`.
> - Define preconditions, effects, duration/cost estimates, resource requirements and interruption policy.
> - Register initial actions: move, open door, close door, wait, follow and stop.
> - Separate declarative action data from specialised execution handlers where complex behaviour requires code.
> - Make action capabilities discoverable by the planner.

Acceptance criteria, verbatim:

> - Actions are independent of objectives.
> - Definitions can be registered and queried.
> - Preconditions and effects have a consistent representation.
> - Action execution details are not embedded in objective definitions.

**The gap this fills.** The M2 decision chain now ends at selection:
SIM-023's `commitSelection` changes what an agent *holds*, and between a
selected objective and the world there is nothing — no plan (SIM-026), no
actions (SIM-024, this ticket; SIM-027). M1's only action channel is the
order interpreter's direct movement commit (SIM-015), which spends intent
the moment it lands. The plan's M2 deliverable — *"a character can receive
a high-level order, select an objective, plan a sequence of actions,
execute it and recover sensibly from interruptions"* — needs the triad's
third member. This ticket mints the action layer's type vocabulary: what
actions exist, what each needs as a ground parameter, what each establishes
and removes, what each costs, how each may be interrupted — the
discoverable capability set SIM-025's planner searches over and SIM-027's
executor will dispatch on.

The codebase already anticipates the ticket in four places:

- `movement.hpp` names it: *"**Initial** route selection is the caller's
  job (SIM-015's order interpreter, SIM-024's move action)"* — the move
  action is a pre-announced future caller of `startMovement`.
- `orders.hpp` R2 (recorded in objective.hpp) deferred `follow` to
  re-enter *"as an objective type and an action"* — the type half shipped
  with SIM-017 (`ObjectiveType::kFollow`); the action half lands here.
- `ids.hpp` pre-placed `ActionId` (*"actions, M2"*) — untouched until now.
- `events.hpp` pre-declared `ActionStarted`/`ActionCompleted` with
  `ActionId` payloads (SIM-005) — this ticket makes the payload's id
  resolvable; publishing them stays SIM-027's.

Like SIM-017, this ticket is vocabulary plus one store: it creates no
behaviour, fires no events, and changes no turn semantics. The difference
is that the ticket names a registry, so unlike `ObjectiveDefinition` (held
by value, no catalog — SIM-017 D8) the action vocabulary ships with a
runtime-discoverable store: `ActionRegistry`, world-owned, pre-loaded with
the engine-builtin six. Its acceptance criteria are about *representation*
— independence from objectives, registered and queried definitions, a
consistent precondition/effect representation — and this proposal ships
exactly that and nothing more (plan §6.1: do not overbuild early).

### 1.1 Terminology used in this proposal

- **Action** (new `CONTEXT.md` term, §4.1): a concrete operation an agent
  performs in the built environment — the triad's third member (plan
  principle 6: *"an objective describes what an agent wants to achieve, a
  plan describes a proposed sequence, and actions are concrete
  operations"*). The plan entry itself arrives with SIM-026, which can
  define it against real behaviour — the same sequencing SIM-017 §4.1 used.
- **Action definition** (this ticket): the immutable, reusable description
  of one action *kind* — kind, ground-parameter requirement, duration/cost
  estimates, interruption policy — plus, by kind, its preconditions and
  effects over the predicate vocabulary. The analogue of
  `CharacterDefinition` (SIM-010) and `ObjectiveDefinition` (SIM-017):
  authored data, never runtime state.
- **Action registry** (this ticket): the world's store of action
  definitions; issues `ActionId`s and is the planner's discovery surface.
  The analogue of `AgentCatalog` (SIM-010), one store per definition type.
- **Predicate** (new `CONTEXT.md` term, §4.1): a proposition over the
  simulation that goals, preconditions and effects are stated in — an
  agent is in a room, a door is passable, an agent is known. Predicates
  are vocabulary, not truth: which lens evaluates one (authoritative world
  state, an agent's knowledge, the agent's own state) is SIM-025's
  decision, never the vocabulary's. The name deliberately avoids *fact*:
  the knowledge domain owns that term (`KnowledgeFact`, SIM-014; CONTEXT.md
  *Knowledge*).
- **Ground parameter** (this ticket): what an action kind needs as a value
  to be invoked against — move needs a room, open/close door a door, follow
  an entity, wait/stop nothing. *Grounding* is the binding of a concrete
  parameter to an action kind; SIM-025 implements it (e.g. binding
  `kMoveToLocation`'s `RoomTarget` to a move action's room parameter).
  This ticket defines the requirement side (the parameter triangle, §3.2)
  and the binding rule (§3.4), not the search.
- **Executor** (SIM-027, *not* here): the code that runs an action over
  simulation time. This ticket records the mapping each builtin kind will
  execute through (§3.7, D10) so nothing is reinvented later.

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement immutable `ActionDefinition` | `struct ActionDefinition` — pure aggregate: kind + duration/cost estimates + interruption policy; `is_aggregate`/`is_trivially_copyable` asserts (§3.5) |
| …and `ActionRegistry` | `class ActionRegistry` — `AgentCatalog` shape (add/get/has, ids from 1, ordered iteration), world-owned, pre-loaded with the builtins (§3.6) |
| Define preconditions | Kind-keyed declaration table over the predicate vocabulary: per-kind lists of `PredicateKind` that must hold (§3.3–3.4) |
| …effects | Same mechanism + `EffectPolarity::{kAdd, kRemove}` — the `ActionEffect` entries per kind (§3.4) |
| …duration/cost estimates | `ActionDefinition::estimatedDuration`/`estimatedCost` fields, filled per kind from indexed default tables at install time (§3.5) |
| …resource requirements | Folded into the predicate vocabulary — requirements are predicate preconditions, consumption/production are `kRemove`/`kAdd` effects; SIM-032/051/052 are the first consumers that add resource predicates (D7, §1.4) |
| …interruption policy | `enum class ActionInterruptionPolicy` + per-kind table (§3.5) |
| Register initial actions: move, open door, close door, wait, follow and stop | `ActionKind`'s six values + `installBuiltinActions` registering exactly those, in fixed order (§3.1, §3.7) |
| Separate declarative action data from specialised execution handlers | The definition is behaviour-free (the aggregate asserts guarantee it); the handler mapping — which existing operation each kind will execute through — is recorded for SIM-027 (§3.7, D10) |
| Make action capabilities discoverable by the planner | Registry enumeration (deterministic, id-ordered) + the kind/parameter/predicate/declaration tables: what exists, what each action needs, what it establishes and removes (§3.6) |
| AC: actions independent of objectives | Include-level and structural: `action.hpp` cannot name an objective type; the goal-condition mapping (objective target → goal predicate) is SIM-025's, keeping the dependency one-directional (D8, §3.8) |
| AC: definitions can be registered and queried | `ActionRegistry::add/get/has` + ordered iteration; invalid ids resolve to `nullptr`/`false` (§3.6) |
| AC: preconditions and effects have a consistent representation | One predicate vocabulary and one declaration mechanism serve all six kinds — no per-action ad-hoc shapes (§3.3–3.4) |
| AC: execution details are not embedded in objective definitions | `objective.hpp` is untouched; its immutability asserts and suite re-run unchanged (D8) |

### 1.3 Decisions on record (design discussion)

This proposal is SIM-024's first design artefact, but it inherits six
shipped commitments that bind its shape — all cited in the sections below:

1. **`movement.hpp` (SIM-012)** names SIM-024's move action as a future
   `startMovement` caller and assigns *initial route selection* to that
   caller (R5: movement validates the route it is handed, never re-picks).
   The move action therefore plans its route via `NavigationGraph` at
   execution time — recorded for SIM-027 (§3.7), and the reason move's
   duration estimate is path-dependent in principle (§3.5).
2. **`orders.hpp` R2** (via objective.hpp): follow *"re-enters as an
   objective type and an action"* — the action half is `ActionKind::kFollow`
   here.
3. **SIM-005** pre-declared `ActionStarted`/`ActionCompleted` with
   `ActionId` payloads; SIM-005's three-place extension rule governs any
   later addition (`ActionInterrupted`/`ActionFailed` are SIM-027's, if
   needed).
4. **SIM-017 AC1** made objectives structurally independent of actions
   (docs/systems/objectives.md: *"it cannot even name an action, so
   'objectives are represented independently of actions' is an include-level"*
   guarantee). This ticket mirrors it from the other side (D8).
5. **`door.hpp` (SIM-009)**: doors have **no id domain** — they are
   addressed by authoring coordinates `(room, edgeIndex, t)`, stable across
   recompiles. Door facts name doors by coordinates, never by a new identity
   (§3.3).
6. **`ids.hpp` (SIM-001)**: `ActionId` exists, tagged *"actions, M2"*; no
   new id domain is introduced here (`DoorRef` is a coordinate address, not
   an identity — D3).

### 1.4 Decisions proposed (flagged for review)

- **D1 — `ActionId` identifies action *definitions*.** The registry issues
  `ActionId`s exactly as `AgentCatalog` issues `AgentDefinitionId`s (from 1,
  monotonic, invalid sentinel never allocated). Action *instance* identity
  is deferred: SIM-026's plan step can be `(ActionId, parameter binding)`,
  and if instances ever need identity a new tag is added to `ids.hpp` then
  (append-only precedent: `ObjectiveId`/`ActionId` were pre-placed the same
  way). Rationale: SIM-005's `ActionStarted` payload becomes resolvable
  now, and no speculative second id domain is minted. Alternative —
  `ActionDefinitionId` now, `ActionId` reserved for instances — rejected as
  machinery without a consumer.
- **D2 — `ActionKind` enum + a parameter triangle, the SIM-017 pattern
  applied to actions.** Six kinds named as the ticket names them
  (`kMove, kOpenDoor, kCloseDoor, kWait, kFollow, kStop` + `kCount`). Each
  kind requires exactly one ground parameter: move → room, open/close door
  → door, follow → entity, wait/stop → none. The requirement side is a
  compile-checked triangle (`kActionParameterKinds` indexed by kind,
  `ActionParameterTraits`/`ActionParameterOf` traits, generative folds —
  §3.2), because *groundability* is part of a capability's description:
  SIM-025 binds objective targets to parameters, and the planner must know
  what an action needs to be invocable at all. Note the deliberate
  asymmetry with SIM-017: kind→payload is **many-to-one** here (two door
  kinds, two no-parameter kinds), so the kind-level bijection check does
  not apply; the parameter-kind↔payload bijection does.
- **D3 — the precondition/effect vocabulary is `PredicateKind`, not
  "Fact", and door facts are passability-derived.** The name avoids *fact*
  (owned by the knowledge domain, `KnowledgeFact`); *predicate* matches
  SIM-025's ticket language ("world-state predicates") while staying
  lens-neutral — `kKnowsAgent` is a knowledge-lens proposition, so the
  vocabulary is not strictly "world-state" and the evaluation lens is
  SIM-025's decision per predicate (§3.3). The initial set is the minimum
  the six actions and the five objective goal-shapes need: `kInRoom`,
  `kDoorPassable`, `kDoorBlocked`, `kAtDoor`, `kMoving`, `kKnowsAgent`.
  The door pair is **derived from `statusAllowsPassage`** (door.hpp's
  single passability truth) rather than status-equality: it aligns with
  navigation (which already treats blocked doors as no-route) and with M2's
  de-facto binary door reality (open/closed); broken/locked refinements are
  flagged for SIM-025/027 (§3.3). Sub-decision, flagged: the door address
  type `DoorRef {room, edgeIndex, t}` is **added to `door.hpp`** as the
  named form of its own "addressed by authoring coordinates" declaration —
  additive, no behaviour change, and SIM-025/027/lock-mechanics reuse it.
  Alternative: keep the struct local to `action.hpp` (zero amendment to a
  shipped header) — recorded, reviewer's choice.
- **D4 — precondition/effect declarations live in kind-keyed tables;
  effects carry polarity.** The SIM-017 precedent is exact: its ticket said
  "represent target requirements" and the requirements shipped as an
  indexed table, *not* as a field on `ObjectiveDefinition`. M2's facts are
  per-kind constants, so the declarations ship as per-kind constexpr lists
  (preconditions: `PredicateKind`s; effects: `ActionEffect{kind, polarity}`)
  with completeness asserts; the exact container form (span vs pointer+size
  aggregate) is an implementation detail — the properties are indexed by
  `ActionKind`, complete, compile-time. **Polarity is included, not
  deferred**, because M2 has real consumers: `stop` removes `kMoving`, the
  door actions swap the passable/blocked pair. Grounding is deferred to
  SIM-025 with the binding rule documented now: the kind's single parameter
  binds to the payload field of matching type (§3.4). Two structural rules
  carry the rest: `kInRoom` is **functional** (an agent is in exactly one
  room, so `+kInRoom(x)` replaces any other — move's old-room removal needs
  no declaration) and `kDoorPassable`/`kDoorBlocked` are **mutually
  exclusive per door** (one `DoorStatus`, one truth). Alternative —
  definition-carried fact lists (the literal ticket reading) — rejected:
  two sources of truth for per-kind constants and a definition that is no
  longer a small POD.
- **D5 — `ActionDefinition` is a pure aggregate with estimate fields; the
  builtin values are placeholders.** `{kind, estimatedDuration,
  estimatedCost, interruptionPolicy}` + the `ObjectiveDefinition`
  immutability asserts (`SimDuration` is `chrono::seconds` — trivially
  copyable; no containers, so no storage hazards). Per-kind default values
  ship as indexed tables (`kFactStaleDurations` precedent) read by
  `installBuiltinActions` — the single place builtin values are spelled.
  **The values themselves are placeholders pending review and tuning**
  (§3.7): move's true duration is path-dependent (the estimate is a nominal
  seed SIM-025 should refine from `NavigationGraph` path cost — recorded as
  a downstream obligation, because a zero or nominal move cost makes plan
  comparisons degenerate); stop is instantaneous (`cancelMovement` is
  synchronous); the rest are round numbers. SIM-022's central-terms-table
  precedent applies if these become gameplay knobs. No member initialisers:
  values are kind-keyed, so value-initialisation yields a seemingly valid
  `kMove` — documented exactly as objective.hpp documents the same shape.
- **D6 — interruption policy: two values, door operations committed.**
  `enum class ActionInterruptionPolicy { kInterruptible,
  kUninterruptible }` + per-kind table. Proposal: move/wait/follow/stop
  interruptible; open/close door **uninterruptible** (committed once begun —
  a half-opened door is an incoherent state and SIM-027's executor stays
  simple). These are gameplay values, flagged: the uniform alternative
  (all six interruptible in M2, per-kind differentiation arriving with a
  consumer) also ships a complete representation, and the enum is
  append-only if SIM-033+ ever needs finer interruption semantics.
- **D7 — resource requirements fold into the predicate vocabulary; no
  separate resource machinery in M2.** No resources exist yet: physical
  condition arrives with SIM-032 (the first consumer), inventory items with
  SIM-052 ("allow actions to require, consume or produce items"). Under
  this decision both arrive as predicate-vocabulary extensions (resource
  facts; requirement = precondition, consume = `kRemove`, produce =
  `kAdd`) — GOAP-consistent (resources are state), and it satisfies the
  ticket's "define resource requirements" at the representation level
  without inventing resource kinds nobody consumes (the house rule from
  objective.hpp: a sentinel without a table is noise). The M5 tickets
  confirm the representation is the receptacle: SIM-051 wants "medical
  actions with appropriate preconditions, resources and durations", SIM-055
  "reusable interaction preconditions, durations, costs and effects" — both
  route through the mechanism defined here. **Flagged prominently**: if the
  reviewer reads "resource requirements" as a dedicated definition field,
  the change is one field; the rest is unaffected.
- **D8 — independence from objectives is structural, and goal conditions
  are NOT built here.** `action.hpp` includes only `ids.hpp`, `status.hpp`,
  `time.hpp`, `door.hpp` and standard headers (§3): it cannot name
  `ObjectiveType`. The objective-target → goal-predicate mapping (e.g.
  `kMoveToLocation`'s `RoomTarget{room}` → goal `kInRoom{room}`) lives in
  SIM-025, which may include both headers — one-directional dependency,
  mirroring SIM-017's include-level guarantee from the other side. AC4
  ("execution details are not embedded in objective definitions") is
  satisfied by leaving `objective.hpp` untouched: its static asserts and
  suite re-run unchanged.
- **D9 — `ActionRegistry`: world-owned, `AgentCatalog` shape, builtins
  installed at construction.** `Status add(ActionDefinition, ActionId&)`
  (ids from 1, exhaustion guard — the `AgentCatalog` guards verbatim),
  `get`, `has`, `definitionCount`, plus deterministic id-ordered iteration
  (form an implementation detail) — the discovery surface the ticket asks
  for. Storage: `std::map<ActionId, ActionDefinition>` (ordered map,
  ascending issuance — the catalog's determinism rationale verbatim). No
  variant: one definition type, unlike the catalog's future-`ThreatDefinition`
  hedge; a second action-definition *type* would be the moment to add one.
  `WorldState` gains the `actions_` member + `actions()` accessors + an
  ownership-list line, and its constructor calls
  `installBuiltinActions(actions_)` — deterministic ids across every world,
  no caller precondition (unlike `installKnowledge`'s once-before-first-
  resolve ordering, there is nothing here to order against). Duplicate
  installs are caller discipline, not policed — the `installSimulationSystems`
  posture. Two flagged sub-choices: **(a)** construction-time install vs an
  empty registry the harness fills — recommended: builtins are engine data,
  always present beats remembered precondition; **(b)** the name: the
  ticket says `ActionRegistry`, but the definition-store naming precedent is
  `AgentCatalog` — kept as `ActionRegistry` (ticket text is normative),
  one-word rename available if reviewers prefer domain consistency.
- **D10 — execution handlers are deferred to SIM-027; the mapping is
  recorded now.** Definitions carry no behaviour (the aggregate asserts
  guarantee it — "declarative action data" made structural). The ticket's
  "separate declarative action data from specialised execution handlers
  where complex behaviour requires code" is honoured by the split, not by
  building handlers: §3.7 records which existing operation each builtin
  will execute through (`move` → route selection + `startMovement`;
  open/close door → `Environment` door ops resolved via `DoorRef`; `wait`
  → time passes; `follow` → movement toward the *known* target position,
  SIM-014 knowledge, never authoritative state; `stop` → `cancelMovement`),
  so SIM-027 wires rather than invents. Effect resolution points
  (`+kMoving` at movement start, `+kInRoom` at arrival, `−kMoving` at
  cancel/arrival) are the executor's synchronisation duty, recorded for
  SIM-027 — and plan §7's open question 2 (action resolution model) stays
  open; nothing here commits to it.

### 1.5 Out of scope

- **GOAP planner, fact evaluation, grounding, goal-condition mapping**:
  **SIM-025** (#25). This ticket defines what the planner searches over;
  the search, the knowledge-vs-world evaluation lens and the objective →
  goal mapping are its own.
- **Plan and plan-step types, plan manager**: **SIM-026** (#26). A plan
  step is expected to be `(ActionId, parameter binding)`; nothing here
  builds plans.
- **`ActionExecutor`/`ActionSystem`, effect application, action lifecycle
  events** (`ActionInterrupted`/`ActionFailed` if needed): **SIM-027**
  (#27). `ActionStarted`/`ActionCompleted` stay declared-but-unpublished.
- **Order → action wiring**: **SIM-028** (#28). `interpretOrder` keeps
  creating objectives/movement as today; SIM-028 rewires bodies, not this
  vocabulary. A follow *order* kind (distinct from the follow objective
  and action) remains SIM-028's decision if players ever issue one.
- **Decision diagnostics**: **SIM-029** (#29) and SIM-066. Kind/predicate
  enums here are stable structured keys for its records; it records nothing
  itself.
- **Resource/item predicates**: SIM-032/051/052 are the tickets that add
  them (D7); SIM-055/056 route door/machinery/barricade interactions
  through this representation.
- **Threat actions**: SIM-039+ reuses the registry and kinds; threat-
  specific actions are registrations or new `ActionKind` values (append-
  only), never a parallel vocabulary.
- **Objective-side changes of any kind**: none — AC4 is structural
  (D8); `objective.hpp`, its tests and docs/systems/objectives.md are
  untouched.
- **Serialisation of action definitions**: the six builtins are engine
  data, not authored content; the blueprint file format does not grow.
  Authored action libraries (M6, SIM-059/062) use the registry's `add`.

## 2. Ground rules inherited

- **Plan principle 3 (definitions separate from runtime state)**: "immutable
  data describes entity/action/objective types; mutable state describes the
  current simulation" — this ticket is the action-types half, verbatim.
- **Plan principle 6 (objectives, plans and actions are distinct)**: the
  triad's third member. The action vocabulary must not reach toward
  objectives (D8) or plans (SIM-026); the include list in §3 makes the
  first structural.
- **Plan principle 7 (data-driven content)**: kinds, parameters, estimates
  and policies are data in tables and aggregates; behaviour belongs to
  SIM-025–027.
- **Plan principle 8 (determinism)**: every table is `inline constexpr`,
  registry iteration is id-ordered, builtin ids are fixed by install order;
  no randomness, no world access, no unordered iteration — the vocabulary is
  bit-identical across runs by construction.
- **SIM-010 definition/runtime split + `AgentCatalog` precedent**:
  definitions are immutable values in an ordered store issuing ids from 1;
  the store "only grows"; definitions are data, never entities (SIM-002
  scope rule — `ActionRegistry` is not an entt store and never touches
  `EntityRegistry`).
- **SIM-017 definition-vocabulary precedent**: closed enum + `kAll…` array
  + generative completeness checks; fail-closed traits (undefined primary
  templates); payload variant aligned with the enum order; the structural
  checks are folds over every kind, not hand-written per kind (SIM-017 §7.2
  deviation 1 — the lesson the bug hunt bought).
- **Closed-enum / closed-sum discipline** (`ObservationKind`/`KnowledgeFact`/
  `PlayerOrder` patterns): closed enums, append-only; variants visited
  fail-closed.
- **SIM-001 typed ids**: `ActionId`/`RoomId`/`EntityId` from `ids.hpp`; no
  new id domain (`DoorRef` is coordinates, not identity — door.hpp's "no id
  is issued" stays true).
- **SIM-009 door addressing**: doors are named by `(room, edgeIndex, t)`,
  stable across recompiles; `DoorRef` gives that address a name.
- **SIM-006/012 determinism rule**: no hidden global state of any kind in
  the new header.

## 3. Design

One new header, `include/barricade/world/action.hpp`, header-only (the
`AgentCatalog` precedent: the registry is a small inline class; no `.cpp`
unless the implementation grows one — the core `CMakeLists.txt` then stays
untouched). Its include list is deliberately small: `barricade/core/ids.hpp`
(`ActionId`, `RoomId`, `EntityId`), `barricade/core/status.hpp` (the
registry's `Status`), `barricade/core/time.hpp` (`SimDuration`),
`barricade/world/door.hpp` (`DoorRef`, D3) and standard headers
(`<cstddef>`, `<map>`, `<type_traits>`, `<utility>`, `<iterator>`,
`<variant>`, plus `<span>` if the declaration tables use it). No
`WorldState`, no objective, no events, no movement, no navigation — D8's
independence is an include-list fact, not a convention.

### 3.1 `ActionKind`: the six operations

```cpp
enum class ActionKind {
  kMove,      ///< Travel a route to a room (the move action; SIM-027 executes
              ///< it through startMovement — movement.hpp R5).
  kOpenDoor,  ///< Open a door the agent is at (Environment door ops).
  kCloseDoor, ///< Close a door the agent is at.
  kWait,      ///< Consume time without changing anything.
  kFollow,    ///< Track and stay with a known entity.
  kStop,      ///< Cancel the agent's current movement.
  kCount,     ///< Sentinel: never a real kind; keeps the completeness
              ///< static_asserts compile-checked.
};

inline constexpr ActionKind kAllActionKinds[] = {
    ActionKind::kMove, ActionKind::kOpenDoor, ActionKind::kCloseDoor,
    ActionKind::kWait, ActionKind::kFollow, ActionKind::kStop};
```

The plan's six, named as the plan names them. The enum is a **policy key**
(the `KnowledgeFact` pattern): SIM-025 looks up parameters, declarations,
policies and estimates by kind; SIM-027's executor dispatches on it. It is
deliberately not a storage key — the store holds definitions, and the
kind→everything link is the indexed tables below, structural not
conventional.

### 3.2 The parameter triangle (D2)

What each kind needs as a ground parameter, and what the parameter data is:

```cpp
enum class ActionParameterKind {
  kRoom,   ///< A destination room (kMove).
  kDoor,   ///< A door to operate on (kOpenDoor, kCloseDoor).
  kEntity, ///< An agent to follow (kFollow).
  kNone,   ///< No parameter (kWait, kStop).
};

/// Required parameter kind per action kind, indexed by enum value.
inline constexpr ActionParameterKind kActionParameterKinds[] = {
    ActionParameterKind::kRoom,   // kMove
    ActionParameterKind::kDoor,   // kOpenDoor
    ActionParameterKind::kDoor,   // kCloseDoor
    ActionParameterKind::kNone,   // kWait
    ActionParameterKind::kEntity, // kFollow
    ActionParameterKind::kNone};  // kStop

struct RoomParameter   { RoomId room; };
struct DoorParameter   { DoorRef door; };
struct EntityParameter { EntityId entity; };
struct NoParameter     {};   // the StayTarget{} precedent — keeps the sum total

using ActionParameter =
    std::variant<RoomParameter, DoorParameter, EntityParameter, NoParameter>;
```

Compile-time correspondence (the SIM-017 triangle, adapted):

- `ActionParameterTraits<T>::kKind` — payload → required kind; primary
  template **undefined** (fail-closed).
- `ActionParameterOf<ActionKind>::Type` — kind → payload; primary template
  **undefined**; generative folds instantiate it per kind, so a new kind
  without a specialisation fails the build *at the add site*.
- Generative checks (folds over every kind/alternative, per SIM-017 §7.2):
  (a) `kAllActionKinds` holds every kind exactly once, in declaration
  order; (b) `kActionParameterKinds` is complete (one entry per kind);
  (c) the triangle agrees — every kind's registered payload carries exactly
  its table's required kind; (d) the variant's alternative order aligns
  with `ActionParameterKind` declaration order (index `i` is kind `i`'s
  payload); (e) the parameter-kind↔payload relation is a bijection.
- **Not checked, deliberately**: kind→payload bijection. The relation is
  many-to-one by design (two door kinds, two no-parameter kinds); asserting
  injectivity would be wrong.

`DoorRef` (D3 sub-decision) — added to `door.hpp`, additive:

```cpp
/// The door's authoring-coordinate address: the named form of door.hpp's
/// "addressed by authoring coordinates … no id is issued".
struct DoorRef {
  RoomId room;           ///< The room the door was authored against.
  std::size_t edgeIndex; ///< Edge index in that room's vertex ring.
  float t;               ///< Position along that edge, in [0, 1].
};
```

No runtime validation lives here: whether a room is known, a door exists,
an entity is a live agent — all SIM-025/027 concerns (they are the first
to hold a `WorldState`; the `spawnCharacter` validate-first posture).

### 3.3 The predicate vocabulary (D3)

```cpp
enum class PredicateKind {
  kInRoom,       ///< The agent occupies a room. Functional: exactly one.
  kDoorPassable, ///< A door allows passage (statusAllowsPassage-derived).
  kDoorBlocked,  ///< A door blocks passage. Exclusive of kDoorPassable.
  kAtDoor,       ///< The agent is at a door (evaluation: distance — SIM-025).
  kMoving,       ///< The agent has an active movement plan.
  kKnowsAgent,   ///< The agent knows an entity (knowledge lens).
  kCount,        ///< Sentinel — see the note below.
};
```

Payloads, one per kind, pure value data:

```cpp
struct InRoomPredicate       { RoomId room; };
struct DoorPassablePredicate { DoorRef door; };
struct DoorBlockedPredicate  { DoorRef door; };
struct AtDoorPredicate       { DoorRef door; };
struct MovingPredicate       {};
struct KnowsAgentPredicate   { EntityId agent; };

using Predicate =
    std::variant<InRoomPredicate, DoorPassablePredicate, DoorBlockedPredicate,
                 AtDoorPredicate, MovingPredicate, KnowsAgentPredicate>;
```

Same shape as SIM-017's triangle: `PredicateTraits<T>::kKind` and
`PredicateOf<PredicateKind>::Type` (fail-closed primary templates),
generative order/triangle/bijection checks, variant aligned with
`PredicateKind` declaration order. `kCount` + `kAllPredicateKinds` ship
even though no table is indexed by `PredicateKind` *yet* — SIM-025's
evaluation rules are the first indexed table, next ticket, and the
sentinel earns its keep there (the objective.hpp rule is about sentinels
that will never have tables; this one will, immediately).

**The door pair is derived, not status-equality** (D3): `kDoorPassable(d)`
holds iff the door's `DoorStatus` satisfies `statusAllowsPassage` — the
single passability truth door.hpp already ships. Consequences recorded:

- Navigation alignment: the navigation graph already treats blocked doors
  as no-route, so planner and router agree on what "blocked" means.
- M2 reality: doors are authored open or closed (compile resets every door
  to `kClosed`); `kLocked`/`kBroken`/`kDestroyed` exist for later tickets.
  A known edge case: `kDoorPassable` is true for a *broken* door, which the
  executor cannot close — close-door's runtime validation (SIM-027) rejects
  the transition, the planner's model stays coarse until a ticket needs
  finer door propositions. Flagged, accepted for M2.
- **Lens-neutrality**: predicates are propositions; which lens evaluates
  one — authoritative world state (`kInRoom` for *other* agents, door
  state), the agent's knowledge (`kKnowsAgent`, last-known positions), or
  the agent's own state (`kInRoom`/`kMoving` for itself) — is SIM-025's
  planning-context decision, never encoded here. The vocabulary is the
  shared language; the evaluation contract is the planner's.

### 3.4 Preconditions, effects, and the binding rule (D4)

One representation for every kind — the ticket's consistency AC:

```cpp
enum class EffectPolarity {
  kAdd,    ///< The action establishes the predicate.
  kRemove, ///< The action removes the predicate.
};

struct ActionEffect {
  PredicateKind kind;
  EffectPolarity polarity;
};
```

Per-kind declarations, kind-keyed constexpr tables (completeness-asserted:
one entry-set per `ActionKind`, indexed by it):

```cpp
// Preconditions per kind — PredicateKinds that must hold (ungrounded).
// Effects per kind — ActionEffect lists (ungrounded).
// Exact container form (std::span over inline constexpr arrays, or an
// equivalent {ptr, count} aggregate) is an implementation detail; the
// properties are: indexed by ActionKind, complete, compile-time, and
// grounded nowhere. Empty sets (move's preconditions, wait's both) use the
// container's empty form.
```

| Kind | Preconditions | Effects |
|---|---|---|
| `kMove` | — | `+kMoving`, `+kInRoom(room)` |
| `kOpenDoor` | `kAtDoor`, `kDoorBlocked` | `+kDoorPassable`, `−kDoorBlocked` |
| `kCloseDoor` | `kAtDoor`, `kDoorPassable` | `+kDoorBlocked`, `−kDoorPassable` |
| `kWait` | — | — |
| `kFollow` | `kKnowsAgent` | `+kMoving` |
| `kStop` | `kMoving` | `−kMoving` |

Reading of the table, recorded so SIM-025/027 inherit the intent:

- **Bindings.** Declarations are *ungrounded*: payloads bind from the kind's
  single parameter at grounding time (SIM-025), by the type-matching rule —
  move's room parameter fills `kInRoom`'s `RoomId`; the door parameter fills
  every `DoorRef` field in open/close's declarations; follow's entity
  parameter fills `kKnowsAgent`'s `EntityId`. wait/stop have no parameters
  and no facts carrying payloads. Worked example: grounding `kMove` with room
  `R` yields preconditions `{}` and effects `{+kMoving, +kInRoom{R}}`.
- **`kMoving` lifecycle.** The movement system owns the underlying state
  (`MovementState.status`); the declarations are the planner-facing
  contract — move establishes it at movement start, stop removes it at
  cancel, arrival ends it (the executor keeps state and contract in sync —
  SIM-027's synchronisation duty, §3.7). `stop`'s precondition
  `{kMoving}` is a *planner-model* constraint (stop is planned only while
  moving), not a runtime permission: `cancelMovement` stays the documented
  idempotent no-op it is (movement.hpp's "idempotent-cancel ergonomics").
- **Functional/exclusive rulings.** `kInRoom` is functional (one room per
  agent), so move's effect list needs no old-room removal; the door pair is
  mutually exclusive per door (one `DoorStatus`), and the builtins still
  declare both directions explicitly — the rulings are the consistency
  guarantee, the explicit pair is the declaration.
- **`kWait` is empty by design**: a timing sink that changes nothing — the
  planner's filler and the ticket's "wait". An action with an empty
  planner-facing footprint is legitimate; its duration estimate (§3.5) is
  its whole planner-visible content.
- **`kFollow` is provisional**: its room-level outcome derives from the
  target's *known* position (grounding, SIM-025); full tracking semantics
  (re-plan on target movement) are SIM-027/028's. The declaration records
  the planner-visible core: it requires knowing the target, and it keeps
  the agent moving.

### 3.5 `ActionDefinition`, estimates and interruption policy (D5, D6)

```cpp
enum class ActionInterruptionPolicy {
  kInterruptible,   ///< May be abandoned mid-execution (SIM-027).
  kUninterruptible, ///< Committed once begun.
};

/// Per-kind interruption policy, indexed by ActionKind.
inline constexpr ActionInterruptionPolicy kActionInterruptionPolicies[] = {
    ActionInterruptionPolicy::kInterruptible,   // kMove
    ActionInterruptionPolicy::kUninterruptible, // kOpenDoor  (D6 — flagged)
    ActionInterruptionPolicy::kUninterruptible, // kCloseDoor (D6 — flagged)
    ActionInterruptionPolicy::kInterruptible,   // kWait
    ActionInterruptionPolicy::kInterruptible,   // kFollow
    ActionInterruptionPolicy::kInterruptible};  // kStop

/// Per-kind duration/cost ESTIMATES, indexed by ActionKind. PLACEHOLDERS
/// pending review and tuning (D5); SIM-025 refines move from path cost.
inline constexpr SimDuration kActionDurationEstimates[] = { /* §3.7 */ };
inline constexpr float kActionCostEstimates[] = { /* §3.7 */ };

struct ActionDefinition {
  ActionKind kind;                          ///< The operation kind.
  SimDuration estimatedDuration = SimDuration::zero(); ///< Estimate only.
  float estimatedCost = 0.0f;               ///< Estimate only.
  ActionInterruptionPolicy interruptionPolicy =
      ActionInterruptionPolicy::kInterruptible;
};

static_assert(std::is_aggregate_v<ActionDefinition>, ...);
static_assert(std::is_trivially_copyable_v<ActionDefinition>, ...);
```

- **Estimates are estimates** (the ticket's word): the planner's plan-cost
  input (SIM-025) and SIM-027's progress budgeting seed, never authoritative
  durations. `installBuiltinActions` fills the fields from the indexed
  tables — the single place builtin values are spelled; the member
  initialisers only make value-initialisation well-formed. Value-initialised
  `ActionDefinition{}` yields a seemingly valid `kMove` — documented exactly
  as objective.hpp documents the same shape; the registry's `add` is the
  gate, not the type.
- **No per-kind tables on the definition**: kind, policy and estimates are
  fields because a *custom* registration (M6 scenario actions, SIM-059/062)
  may want values the builtin tables don't carry; the builtins happen to
  coincide with the kind-keyed defaults.
- **Resource requirements are not a field** (D7): they are predicate
  preconditions, arriving with the first resource consumer (SIM-032/052).

### 3.6 `ActionRegistry` and world integration (D9)

```cpp
class ActionRegistry {
public:
  ActionRegistry() = default;

  /// Append a definition and issue its identity. Ids start at 1 and never
  /// take the invalid sentinel (the AgentCatalog guards verbatim: kOk +
  /// valid out, or kFailure with no state change if the id space is
  /// exhausted).
  Status add(ActionDefinition def, ActionId &out);

  const ActionDefinition *get(ActionId id) const noexcept; // nullptr if unknown
  bool has(ActionId id) const noexcept;
  std::size_t definitionCount() const noexcept;

  // Deterministic iteration in id order — the planner's discovery surface.
  // Form (const iterator pair / forEach over entries) is an implementation
  // detail; the property is total, ordered, allocation-free.
};

/// Register the engine-builtin six, in fixed order (move, openDoor,
/// closeDoor, wait, follow, stop → ids 1..6). Install once per registry —
/// caller discipline, documented, not policed (the installSimulationSystems
/// posture).
void installBuiltinActions(ActionRegistry &registry);
```

Storage is `std::map<ActionId, ActionDefinition>` — the catalog's
determinism rationale verbatim (ordered map, ascending issuance, ordered
iteration). No variant alternative: one definition type exists; a second
action-definition *type* would be the moment to mirror the catalog's hedge.

`WorldState` integration (three additions, all mechanical):

1. Ownership-list line in `world_state.hpp`:
   *"- action definitions (the engine-builtin vocabulary) -> ActionRegistry
   (SIM-024; storage and issuance, not planning or execution);"*
2. Member `ActionRegistry actions_;` (declared beside `catalog_` — the
   definition-store family) + `actions()` const/non-const accessors.
3. Constructor: `installBuiltinActions(actions_);` — every world carries
   the six builtins with fixed ids; no caller precondition, no ordering
   hazard (contrast `installKnowledge`'s once-before-first-resolve rule,
   which exists because bus subscriptions must precede resolution; ids
   issued in construction order are inherently ordered).

Existing worlds, tests and the editor's `SimSession` are unaffected
behaviour-wise: the install is additive, and no existing system reads the
registry. The full suite re-runs as the regression gate.

### 3.7 The builtin six — declarations at a glance

| Kind (id) | Parameter | Preconditions | Effects | Policy | Duration | Cost |
|---|---|---|---|---|---|---|
| `kMove` (1) | room | — | `+kMoving`, `+kInRoom(room)` | interruptible | 1 s (nominal seed — SIM-025 refines from path cost) | 1.0 (nominal) |
| `kOpenDoor` (2) | door | `kAtDoor`, `kDoorBlocked` | `+kDoorPassable`, `−kDoorBlocked` | uninterruptible (D6) | 1 s (placeholder) | 1.0 (placeholder) |
| `kCloseDoor` (3) | door | `kAtDoor`, `kDoorPassable` | `+kDoorBlocked`, `−kDoorPassable` | uninterruptible (D6) | 1 s (placeholder) | 1.0 (placeholder) |
| `kWait` (4) | none | — | — | interruptible | 1 s (placeholder) | 1.0 (placeholder) |
| `kFollow` (5) | entity | `kKnowsAgent` | `+kMoving` | interruptible | 1 s (placeholder) | 1.0 (placeholder) |
| `kStop` (6) | none | `kMoving` | `−kMoving` | interruptible | 0 s (instantaneous — `cancelMovement` is synchronous) | 0.0 |

**All non-zero values are placeholders pending review** (D5): there are no
existing constants to derive them from (doorway-crossing costs are
movement-geometry costs, not door-operation durations), and tuning is
SIM-025's (plan-cost realism) and later's (gameplay). The move row carries
the recorded obligation: a nominal move cost makes plan comparisons
degenerate, so SIM-025 must refine it from `NavigationGraph` path cost
before cost-driven plan selection means anything.

**Execution mapping (D10 — recorded for SIM-027, built by no one here):**

| Kind | Executes through |
|---|---|
| `kMove` | Route selection via `NavigationGraph::shortestPath` (movement.hpp R5 names SIM-024's move action as the caller responsible for initial route selection) → `startMovement` (distance-budget semantics; supersede-on-start is `startMovement`'s documented behaviour) |
| `kOpenDoor` / `kCloseDoor` | `Environment::openDoor`/`closeDoor` resolved via the `DoorRef` (`findDoor`), validate-once transitions; effect resolution point: completion |
| `kWait` | Time passes; no state change |
| `kFollow` | Movement toward the target's **known** position (`KnowledgeBase`, SIM-014 — never authoritative state); re-plan on target movement is SIM-027/028's |
| `kStop` | `cancelMovement` (idempotent-cancel ergonomics; `MovementInterrupted{kCancelled}` on a moving character) |

Effect resolution points for the executor to keep in sync: `+kMoving` at
movement start; `+kInRoom` at arrival; `−kMoving` at cancel or arrival.
Whether that needs per-effect timing data or per-kind executor knowledge
is SIM-027's call — and plan §7's deferred question 2 (action resolution
model) stays open; this ticket commits to nothing.

### 3.8 What this ticket deliberately does not build

Worth stating as plainly as the gaps above, because the absence is the
design:

- **No planner, no search, no evaluation.** SIM-025. The vocabulary says
  what preconditions/effects *are*; nothing here evaluates a predicate
  against world state or knowledge, binds a parameter, or maps an objective
  to a goal predicate (D8 keeps that mapping planner-side).
- **No plans, no plan steps.** SIM-026.
- **No executor, no effect application, no new events.** SIM-027.
  `ActionStarted`/`ActionCompleted` stay declared-but-unpublished; nothing
  in this ticket fires any event.
- **No turn integration.** The registry installs at world construction and
  is never read by a turn system yet; `installSimulationSystems`' order is
  untouched.
- **No objective-side change.** `objective.hpp` is untouched (D8/AC4);
  the goal-condition mapping is SIM-025's.
- **No resource vocabulary.** D7 — predicate extensions arrive with
  SIM-032/052, the first consumers.
- **No authored-action serialisation.** Builtins are engine data; the
  blueprint format does not grow.
- **No new id domain.** `ActionId` (pre-placed) is the only identity;
  `DoorRef` is coordinates (door.hpp's "no id is issued" stays true).

### 3.9 Extensibility: adding a kind, end to end

The AC-side contract ("definitions can be registered and queried",
planner-discoverable) is answered by the policy-key design. Adding, say,
a `hide` kind (SIM-045 territory) is:

1. one `ActionKind` enum value (append before `kCount`),
2. one entry in `kAllActionKinds` (generative fold enforces membership
   *and* order),
3. one entry in `kActionParameterKinds` (+ trait specialisations
   `ActionParameterOf`/payload where the parameter kind is new; the folds
   enforce all of them at the add site),
4. one entry each in the precondition/effect/policy/estimate tables
   (completeness asserts),
5. registration — `ActionRegistry::add` for a runtime-registered kind, or
   an `installBuiltinActions` extension for an engine builtin (M6 scenario
   libraries use `add`).

Nothing downstream switches on an open set without a compile-time gap:
SIM-025's search, SIM-027's dispatch and SIM-029's diagnostics each grow
handling where behaviour demands it, fail-closed by their own
trait/visit/assert patterns.

### 3.10 Determinism

Everything in the header is `constexpr` tables or value-initialised PODs;
the registry is an ordered map with monotonic id issuance; builtin ids are
fixed by install order. No randomness, no world access, no unordered
iteration, no allocation in the vocabulary tables. The vocabulary and the
builtin set are bit-identical across runs and across worlds by construction;
the determinism tests are the compile-time asserts plus the id-stability pin
across two constructed worlds (§6).

### 3.11 Guarantees

- Every `ActionKind` has exactly one parameter kind and one registered
  payload; every parameter kind exactly one payload; every predicate kind
  exactly one payload — all enforced at compile time (generative folds,
  SIM-017 §7.2 discipline).
- An `ActionDefinition` is immutable by construction: plain data, no
  mutator, no behaviour, no storage pointers; runtime drift is impossible.
- The action vocabulary is independent of objectives, plans, events and
  world state *structurally* (include-level), not by convention.
- Preconditions and effects have one representation across all kinds:
  predicate kinds + polarity, declared in kind-keyed tables, grounded by
  one documented rule.
- Every world carries exactly the builtin six, with ids 1..6 in fixed
  order; registration extends, never renumbers.
- Adding a kind fails the build if any part of a triangle or table is
  missing.
- No simulation state is created, read or modified; no event fires; no
  turn system changes. The ticket's side-effect surface is: one new world
  member, populated at construction.

## 4. Files

| File | Change |
|---|---|
| `docs/proposals/sim-024-action-definitions.md` | **This proposal.** |
| `include/barricade/world/action.hpp` | **New.** The whole vocabulary + registry: §3.1–3.6. Header-only (`AgentCatalog` precedent); include list limited to §3's list. |
| `include/barricade/world/door.hpp` | **Additive amendment** (D3 sub-decision, flagged): `DoorRef` identity struct — the named form of the file's own coordinate-addressing declaration. No behaviour change; `DoorDefinition`/`DoorRuntime` untouched. |
| `include/barricade/world/world_state.hpp` | `ActionRegistry actions_` member (beside `catalog_`), `actions()` accessors, ownership-list line (§3.6). |
| `src/world/world_state.cpp` | Constructor: `installBuiltinActions(actions_);`. |
| `tests/test_action_definitions.cpp` | **New.** The vocabulary + registry suite (§6), tagged `"[action]"`, `TEST_CASE`s prefixed `"Actions: …"` (house convention). |
| `tests/CMakeLists.txt` | One line in the `barricade_tests` source list (ticket-order shape). No new target, no new link. |
| `CONTEXT.md` | New **Actions** glossary section (§4.1 draft), inserted after **Objectives** — the decision-pipeline order (objective → selection → plan → action). |
| `docs/systems/actions.md` | **New** systems page, shipped with the ticket (SIM-017 §7's revision precedent: a vocabulary page with a "deliberately absent" section documents what the layer is *and is not*). SIM-025–029 extend it. |
| Core `CMakeLists.txt` | **Unchanged** — header-only, no new source file (unless the implementation grows one; then one line). |
| `objective.hpp`, `events.hpp`, `ids.hpp`, `movement.hpp` | **Unchanged.** `ActionId` already exists; the event payloads stay declared-unpublished; objectives stay untouched (AC4). |

No existing file's behaviour changes; the diff is additive except the
glossary, one CMake line, the `WorldState` member/ctor and the new systems
page.

### 4.1 `CONTEXT.md` addition (draft)

New **Actions** section after **Objectives**, matching the existing format:

> ### Actions
>
> **Action**:
> A concrete operation an agent performs in the built environment:
> move, open door, close door, wait, follow, stop. The triad's third
> member — the objective is the durable *why*, the plan (SIM-026)
> proposes the sequence, the action is the operation executed. An
> action is defined once, as immutable data, and its execution is
> runtime behaviour; a definition never executes anything.
> _Avoid_: task, maneuver, execution
>
> **Action definition**:
> The immutable, reusable description of one action kind: its kind,
> the parameter it grounds against (room, door, entity, none), its
> duration and cost estimates and its interruption policy — and, by
> kind, its preconditions and effects over the predicate vocabulary.
> Stored in the action registry and referenced by `ActionId`; never
> runtime state.
> _Avoid_: action type
>
> **Action registry**:
> The world's store of action definitions. Issues `ActionId`s and is
> the planner's discovery surface: what actions exist, what each needs
> as a parameter, what each establishes and removes. Ships with the
> engine-builtin six; extensible by registration.
> _Avoid_: library
>
> **Predicate**:
> A proposition over the simulation that goals, preconditions and
> effects are stated in — an agent is in a room, a door is passable,
> an agent is known. Predicates are vocabulary, not truth: which lens
> evaluates one (authoritative world state, an agent's knowledge, the
> agent's own state) is the planner's decision (SIM-025), never the
> vocabulary's.
> _Avoid_: fact (the knowledge domain — *Knowledge*, SIM-014 — owns
> that term), signal

(The triad's middle member — *plan* — gets its entry when SIM-026 lands
and can define it against real behaviour; the same sequencing SIM-017
§4.1 recorded.)

### 4.2 New API surface at a glance

| Name | Kind | Role |
|---|---|---|
| `ActionKind` | enum class | The six operation kinds; closed, append-only; policy key |
| `kAllActionKinds` | `inline constexpr` array | Every kind in declaration order; generative completeness/order checks |
| `kActionKindCount` | `inline constexpr` | `kCount` as `std::size_t` — the folds' bound |
| `ActionParameterKind` | enum class | What a parameter *is*: room / door / entity / none |
| `kActionParameterKinds` | `inline constexpr` array | Required parameter kind per action kind, indexed by `ActionKind` |
| `RoomParameter`, `DoorParameter`, `EntityParameter`, `NoParameter` | structs | Parameter payloads — pure value data |
| `ActionParameter` | `std::variant` | The closed sum of payloads; fail-closed visits; order-aligned with `ActionParameterKind` |
| `ActionParameterTraits<T>` | trait | Payload → required kind; primary template undefined (fail-closed) |
| `ActionParameterOf<Kind>` | trait | Kind → payload; primary template undefined (fail-closed); generative folds instantiate it per kind |
| `PredicateKind` | enum class | The six planner-facing propositions; closed, append-only |
| `kAllPredicateKinds` | `inline constexpr` array | Every predicate in declaration order; checks |
| `InRoomPredicate`, `DoorPassablePredicate`, `DoorBlockedPredicate`, `AtDoorPredicate`, `MovingPredicate`, `KnowsAgentPredicate` | structs | Predicate payloads — pure value data |
| `Predicate` | `std::variant` | The closed sum; order-aligned with `PredicateKind` |
| `PredicateTraits<T>`, `PredicateOf<Kind>` | traits | Payload ↔ kind correspondence; fail-closed primaries |
| `EffectPolarity` | enum class | `kAdd` / `kRemove` |
| `ActionEffect` | struct | `{kind, polarity}` — one declared effect |
| `kActionPreconditions`, `kActionEffects` | `inline constexpr` tables | Per-kind declarations (container form an implementation detail); completeness-asserted |
| `ActionInterruptionPolicy` | enum class | `kInterruptible` / `kUninterruptible` (D6 — flagged) |
| `kActionInterruptionPolicies` | `inline constexpr` array | Per-kind policy, indexed by `ActionKind` |
| `kActionDurationEstimates`, `kActionCostEstimates` | `inline constexpr` tables | Per-kind placeholder estimates (D5 — flagged); SIM-025 refines move |
| `ActionDefinition` | struct | `{kind, estimatedDuration, estimatedCost, interruptionPolicy}` — immutable value |
| `ActionRegistry` | class | `add`/`get`/`has`/`definitionCount` + ordered iteration; ids from 1; `AgentCatalog` shape |
| `installBuiltinActions` | free function | Registers the builtin six in fixed order (ids 1..6); once per registry (documented posture) |
| `DoorRef` | struct (door.hpp) | The door's authoring-coordinate address (D3 sub-decision — flagged) |
| `WorldState::actions()` | accessor | The world's action registry (ownership line added) |

## 5. Resolved questions

- **Why do preconditions/effects live in kind-keyed tables instead of on
  `ActionDefinition`?** D4 — the SIM-017 precedent is exact (target
  requirements shipped as a table, not a field); M2's facts are per-kind
  constants, so definition-carried lists would be two sources of truth and
  a definition that is no longer a small POD. The literal-ticket-reading
  alternative is flagged in D4 for the reviewer.
- **Why does `ObjectiveDefinition` deliberately have no catalog (SIM-017
  D8) but actions get one?** The ticket names `ActionRegistry`, and the
  asymmetry is defensible: actions are a runtime-discoverable capability
  set (SIM-025 enumerates the registry to search; M6 scenarios may extend
  it via `add`), while objectives are held by value in instances and have
  no discovery problem. One store, one definition type, no variant hedge.
- **Why `PredicateKind` and not `WorldFactKind`/`PlanningFactKind`?**
  "Fact" is owned by the knowledge domain (`KnowledgeFact`, SIM-014) —
  reusing it would blur the knowledge-vs-planning boundary CONTEXT.md
  exists to keep sharp. *Predicate* matches SIM-025's ticket language
  while staying lens-neutral (`kKnowsAgent` is not a world-state
  proposition). Flagged in D3.
- **Why passable/blocked door predicates instead of status-equality
  predicates?** D3 — `statusAllowsPassage` is the shipped single passability
  truth; the pair aligns the planner with navigation (blocked = no-route)
  and with M2's binary door reality. The broken-door edge case (planner
  thinks a passable broken door can be closed; the executor rejects the
  transition) is recorded and accepted for M2.
- **Why `DoorRef` in `door.hpp` rather than local to `action.hpp`?** D3
  sub-decision — door identity belongs to the door domain; `door.hpp`
  already declares coordinate addressing ("no id is issued"); SIM-025/027
  and future lock mechanics reuse the name. Additive, zero behaviour
  change. The local-struct alternative is flagged.
- **Why does `ActionId` mean definition and not instance?** D1 — the
  registry's only identity need is definition lookup; SIM-005's
  `ActionStarted` payload becomes resolvable now; instance identity, if it
  is ever needed, is an append-only `ids.hpp` change at SIM-026/027.
- **Why six predicates — what's deliberately missing?** The minimum the
  six actions and the five objective goal-shapes need. Missing on purpose:
  resource/item predicates (SIM-032/052 — D7), position/visibility
  predicates (perception re-enters the planning lens with SIM-025's
  context design if needed), door-status-precision predicates (the broken
  edge case, §3.3). Adding one is the §3.9 recipe.
- **Why is `stop`'s precondition `{kMoving}` when `cancelMovement` is an
  idempotent no-op?** §3.4 — the precondition is a planner-model
  constraint (stop is *planned* only while moving, so plans stay sound);
  the runtime stays permissive. The two layers answer different questions.
- **Does this ticket amend the ticket text (as SIM-015 did)?** No. The
  shipped scope tracks the ticket text exactly; the interpretive choices
  (D1 definition-ids, D4 table-not-field, D7 resource folding, D9 install
  timing and naming) are flagged for review rather than silently applied,
  and none drops a requirement: preconditions, effects, estimates,
  resource requirements (representationally), interruption policy, the six
  actions, the handler separation and planner discoverability all land.

### 5.1 Notes for downstream tickets

- **SIM-025 (GOAP planner):** owns the three contracts this vocabulary
  anticipates but does not build: **(a)** grounding — bind a kind's
  parameter to predicate payloads by the type-matching rule (§3.4),
  including objective-target → goal-predicate mapping (`kMoveToLocation`'s
  `RoomTarget{room}` → goal `kInRoom{room}`; the mapping lives planner-side
  so the action vocabulary stays objective-free, D8); **(b)** the
  evaluation lens per predicate (world state vs knowledge vs own state,
  §3.3); **(c)** move-cost refinement from `NavigationGraph` path cost —
  the recorded obligation in §3.7 (a nominal move cost makes plan
  comparisons degenerate). A backward-chaining registry query
  (actions producing/consuming a predicate) is a first-consumer extension
  when the search needs it, not built now.
- **SIM-026 (plan management):** a plan step is expected to be
  `(ActionId, parameter binding)`; plan cost is the sum of action
  estimates (possibly refined, per SIM-025). No `ActionInstanceId` exists
  and none is needed unless plans require instance identity — an
  append-only `ids.hpp` change then.
- **SIM-027 (action execution):** dispatch on `ActionKind` through the
  §3.7 mapping; keep the `kMoving` contract and `MovementState` in sync
  (start/arrival/cancel resolution points); `openDoor`/`closeDoor` resolve
  `DoorRef` via `Environment::findDoor` and honour validate-once
  transitions (including the broken-door rejection, §3.3); interruption
  obeys `kActionInterruptionPolicies`; `ActionInterrupted`/`ActionFailed`
  events, if needed, follow SIM-005's three-place extension rule. Plan §7's
  deferred question 2 (action resolution model) is this ticket's to answer
  or keep open — nothing here pre-commits it.
- **SIM-028 (integration):** the end-to-end test ("moving through a
  closed door to a destination room") requires open-door actions to be
  both plannable (this ticket) and executable (SIM-027). The follow
  *order* kind (orders.hpp R2's third half) remains a SIM-028 decision.
- **SIM-029 / SIM-066 (diagnostics, explanations):** `ActionKind`,
  `PredicateKind` and `ActionId` are stable structured keys for records —
  no free-form strings needed.
- **SIM-032/051/052/055/056 (M3 physical condition, M5 items/interactions/
  barricades):** extend the predicate vocabulary with resource/item
  predicates (D7) and route interactions through this representation —
  SIM-055's "reusable interaction preconditions, durations, costs and
  effects" is exactly the mechanism §3.3–3.5 ships. New action kinds follow
  §3.9.
- **SIM-039/042/043 (threats):** threats reuse the registry and kinds;
  threat-specific actions are registrations or new kinds (append-only),
  never a parallel vocabulary.
- **M6 scenarios (SIM-059/062):** `ActionRegistry::add` is the extension
  point if scenario definitions ever author actions; the blueprint file
  format does not grow unless they do.

## 6. Verification

`tests/test_action_definitions.cpp` (tagged `"[action]"`, `TEST_CASE`s
prefixed `"Actions: …"`), following the `test_objective_definitions.cpp`
suite style — vocabulary-tier: no `SimHarness` behaviour needed beyond
constructing a `WorldState` for the integration pin.

1. **Kind-table completeness** — `kAllActionKinds` holds the six kinds in
   declaration order (runtime `REQUIRE`s; the header's generative fold
   enforces membership *and* order at compile time); `kActionParameterKinds`
   maps each kind to the expected parameter kind (six `REQUIRE`s).
2. **Parameter triangle agreement** — for each kind,
   `ActionParameterOf<Kind>::Type` carries exactly
   `ActionParameterTraits<…>::kKind` equal to the table entry;
   `ActionParameter` constructs, holds and visits each payload (fail-closed
   `std::visit` exercised — a missing alternative is a compile error, which
   is the point); the parameter-kind↔payload bijection pinned at runtime.
3. **Predicate vocabulary** — payload↔kind correspondence for all six
   predicates; variant construction/visit per alternative; the
   `kDoorPassable`/`kDoorBlocked` exclusivity and `kInRoom` functional
   rulings documented and pinned where observable (the rulings are
   evaluation-side, SIM-025 — here the pin is that the vocabulary carries
   exactly the pair).
4. **Declaration tables (the consistency AC)** — completeness (one
   entry-set per kind, indexed); the §3.4 table pinned entry by entry
   (open door = `{kAtDoor, kDoorBlocked}` → `{+kDoorPassable, −kDoorBlocked}`;
   close door mirror; move = `{} → {+kMoving, +kInRoom}`; wait = `{} → {}`;
   follow = `{kKnowsAgent} → {+kMoving}`; stop = `{kMoving} → {−kMoving}`).
5. **Definition shape** — aggregate construction per kind; estimates and
   policy as installed; copy semantics (a copied definition equals its
   source field-for-field; mutating the copy touches nothing else); the
   `is_aggregate_v`/`is_trivially_copyable_v` asserts (the header's).
6. **Registry (the registered-and-queried AC)** — `add`/`get`/`has`; ids
   from 1, monotonic, invalid sentinel never issued; `get` of an invalid/
   unknown id → `nullptr`; `has` → `false`; ordered iteration; two
   registries independent (no shared state).
7. **Builtin install + world integration** — a default-constructed
   `WorldState` carries exactly six definitions; ids 1..6 in fixed order
   (`kMove`=1 … `kStop`=6); each definition's kind/parameter/policy/
   estimates as expected; **id stability across two constructed worlds**
   (the determinism pin); a second `add` after install issues id 7 (the
   extension path, D9).
8. **Independence (AC1/AC4)** — compile-level: the test translation unit
   includes `action.hpp` and project core headers only — no objective,
   movement, orders or event header is pulled in (asserted by the build
   itself); `objective.hpp`'s suite re-runs unchanged (AC4: nothing on the
   objective side moved).
9. **Determinism triviality** — tables are `constexpr` and identical across
   two evaluations (spot `REQUIRE`s); no seeds, no world reads in the
   vocabulary.

**Mutation battery** (the SIM-017 §7.4 discipline, now house practice):
each structural claim gets a demonstrated mutant applied to a copy of the
header, compiled under `-Werror` — expected **all rejected**: swapped
`kAllActionKinds` entries; deleted `kActionParameterKinds` entry; missing
`ActionParameterOf` specialisation (new kind); mis-registered predicate
trait; permuted `Predicate` alternatives; deleted precondition-table entry;
permuted `kActionInterruptionPolicies`. Negative control: the unmutated
header compiles clean.

**Gates** (plan §6.2 definition of done, mapped):

- Clean build, zero warnings under `-Wall -Wextra` (house bar); header also
  clean under `-Werror` in isolation.
- Full suite green (`ctest`), plus the **asan preset** run —
  sanitizer-clean is the house bar.
- Public interfaces and ownership documented: header file-level docs +
  `world_state.hpp` ownership line + `docs/systems/actions.md`.
- Invalid inputs explicit: registry guards (id exhaustion, invalid ids),
  no validation ceremony the type can't need (D5's value-init note).
- No rendering/UI/platform dependency (the header is pure simulation data);
  definitions/runtime separation respected (D5/D9); no AI information leak
  (vocabulary only — no world access at all).
- Events/state changes follow update rules: none fire; nothing installs per
  turn; the only state change is construction-time population.
- Diagnostics: kind/predicate enums are structured keys for SIM-029's
  records.

## 7. Implementation record

Shipped as designed (§1–§6): no structural revisions, no API growth beyond
§4.2, no decision revisited. Three recorded refinements in §7.2.

### 7.1 Files

- `include/barricade/world/action.hpp` — new, header-only, as §3:
  `ActionKind` and its tables, the parameter triangle (D2), the predicate
  vocabulary (D3), the precondition/effect declaration tables (D4),
  `ActionDefinition` + estimates/policy (D5/D6), `ActionRegistry` +
  `installBuiltinActions` (D9).
- `include/barricade/world/door.hpp` — `DoorRef`, the door's authoring-
  coordinate address (D3): three authoring fields, no behaviour, no
  identity (SIM-009's no-id-domain rule honoured).
- `include/barricade/world/world_state.hpp` — ownership-list line,
  `actions_` member beside `catalog_`, const/non-const `actions()`.
- `src/world/world_state.cpp` — `installBuiltinActions(actions_)` in the
  constructor; no ordering hazard (§3.6).
- `tests/test_action_definitions.cpp` — new; 8 `TEST_CASE`s tagged
  `"[action]"`.
- `tests/test_world_state.cpp` — one new `"[world]"` case: the builtin-six
  world pin (ids 1..6 in order, estimates/policy as installed, id
  stability across worlds, the extension path issuing id 7, const access).
- `tests/CMakeLists.txt` — one line.
- `CONTEXT.md` — the **Actions** section (Action, Action definition,
  Action registry, Predicate), per §4.1.
- `docs/systems/actions.md` — new vocabulary page.
- Proposal — status line + this section.

### 7.2 Deviations from the proposal text

1. **The world-integration pin lives in the world suite** (§6 item 7).
   The verification sketch left open whether the `[action]` suite
   constructs a `WorldState`; the shipped form puts the pin in
   `test_world_state.cpp` and the `[action]` suite includes no world
   header at all — the include-level independence claim (AC1) is
   therefore stated at its strongest, and the pin's content is exactly
   §6 item 7's.
2. **Registry iteration form** (§3.6 left it open): `definitions()`
   returns the ordered map's const reference, plus `definitionCount()` —
   total, id-ordered, allocation-free as required. The property is what
   the proposal pinned, not the shape.
3. **CONTEXT.md house-style adaptation** (§4.1): the draft's backticks
   and inline ticket references dropped to match the file's conventions
   (the file carries no backticks and no ticket numbers in term entries);
   wording otherwise verbatim.

D6/D7's review flags stand unchanged: door-ops uninterruptible is a
gameplay value awaiting review; resource requirements arrive with the
first resource consumer (SIM-032/052).

### 7.3 Review round

One verification pass against the issue body and this proposal,
pre-commit (2026-12-17): every §1.2 requirement and all four acceptance
criteria mapped to shipped code and tests; gates re-run (§7.4);
`DoorRef`'s resolution path checked against the real
`Environment::findDoor` signature; the mirror guarantee checked in both
directions (`objective.hpp` does not include `action.hpp`). Findings: the
three refinements above, plus the standing observation that the placeholder
estimates (D5) and the door-op policy (D6) are gameplay values awaiting
review — recorded, not blocking. The issue was closed as completed after
the pass. No finding was dismissed without a recorded reason.

### 7.4 Verification

- Full suite: **318 cases / 257,728 assertions, all passing** (baseline
  before SIM-024: 309 / 257,478 — the delta is exactly the new `[action]`
  suite, 8 cases / 204 assertions, and the new `[world]` pin, 1 case /
  46 assertions).
- `[action]` suite in isolation: **8 cases / 204 assertions**.
- `ctest`: 1/1 passed.
- ASan + UBSan build (`-fsanitize=address,undefined
  -fno-sanitize-recover=all`, leak detection on): full suite clean — the
  house bar.
- Header under `-std=c++20 -Wall -Wextra -Werror` in isolation: clean;
  repo-wide flags (`-Wall -Wextra`) produce zero warnings.
- Mutation battery (§6, seven mutants), each applied to a copy of the
  shipped header: **7/7 rejected** —
  - compile-rejected (structural): swapped `kAllActionKinds` entries
    (order fold); deleted `kActionParameterKinds` entry (size assert); a
    seventh kind wired everywhere *except* `ActionParameterOf`
    (undefined-template instantiation — fails at the add site, the
    fail-closed claim made concrete); mis-registered `PredicateTraits`
    kind (triangle fold); permuted `Predicate` variant alternatives
    (alignment fold).
  - suite-rejected (semantic — these compile clean by design; the tables'
    values are pinned, not folded): deleted `kStop` preconditions
    (`REQUIRE(kActionPreconditions[5].size() == 1)` fails); kMove/kOpenDoor
    interruption policies swapped (the `kActionInterruptionPolicies[0]`
    pin fails).
  - Negative control: the unmutated header compiles clean and the suite
    passes.
- Environment note: verified with clang 21 via manual configure (the
  preset's pinned `clang++-19` is absent on this host); nothing above is
  compiler-version-dependent.