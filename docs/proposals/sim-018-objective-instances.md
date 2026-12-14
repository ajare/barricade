# Implementation Proposal — SIM-018: Implement objective instances and lifecycle

| | |
|---|---|
| **Ticket** | [#18 — SIM-018](https://github.com/ajare/barricade/issues/18) |
| **Milestone** | M2 — Objectives and decision-making |
| **Status** | Implemented (D1–D10 as proposed; implementation record §7) |
| **Depends on** | SIM-017 (#17, objective definitions) ✅; transitively SIM-001 (#1, ids/types), SIM-003 (#3, world state), SIM-005 (#5, events), SIM-006 (#6, randomness/time), SIM-010 (#10, character runtime state and spawn) — all ✅ |
| **Blocks** | SIM-019 (#19, objective manager), SIM-026 (#26, plan management), SIM-061 (#61, scenario objectives), SIM-068 (#68, simulation invariant checks) — per the tracker; transitively the rest of the M2 chain (SIM-020 → SIM-029) consumes instances throughout |

## 1. Scope

Ticket purpose, verbatim:

> Represent the changing runtime state of an agent's goals.

Ticket implementation details, verbatim:

> - Implement `ObjectiveInstance` and statuses such as active, suspended, completed and abandoned.
> - Track target, progress and relevant runtime context.
> - Define start, suspend, resume, complete and abandon transitions.
> - Specify how target destruction, target movement or changed conditions affect validity.
> - Preserve an objective when its current plan is interrupted, unless the objective itself is no longer valid.

Acceptance criteria, verbatim:

> - Objective lifecycle transitions are explicit and tested.
> - Temporary interruption does not automatically destroy an objective.
> - Invalid objectives can be identified and ended appropriately.
> - Objective state is independent of plan and action state.

**The gap this fills.** SIM-017 shipped the objective layer's *type*
vocabulary — `ObjectiveDefinition`, the type↔kind↔payload triangle,
source and persistence — and deliberately stopped there: no instances,
no lifecycle, no `WorldState` interaction. orders.hpp's promise names
what comes next: *"Persistent order state and lifecycles belong to
SIM-018/019."* This ticket mints the runtime half of the objective:
the **instance** — one agent's live pursual of one goal — with an
explicit lifecycle, validity rules against the live world, and the
events that make objective state observable. The manager that *stores*
instances (SIM-019), the generator that mints them from knowledge
(SIM-020) and the interpreter that mints them from orders (SIM-028)
all build on what lands here; none of them is built here.

**The shape of the deliverable.** One new header (`objective_instance.hpp`)
plus its implementation TU, five new event payloads, and a test suite.
No storage, no manager, no per-tick update, no plan or action coupling —
the instance exists, transitions, and can be inspected; *who holds it and
when they inspect it* are SIM-019/021 questions. The AC4 independence
requirement is met structurally: the new header includes neither
`movement.hpp` nor any future plan/action header, and the instance
struct cannot *hold* an action or a plan. (`ActionId` itself stays
nameable — `ids.hpp` defines every id domain in one place and must be
included for `ObjectiveId` — but nothing in this layer references it;
the verified claim is that no movement, order or event *type* is
nameable from the header.)

### 1.1 Terminology used in this proposal

- **Instance** — an `ObjectiveInstance`: a definition held by value, a
  concrete target, a status, progress and runtime context, identified by
  an `ObjectiveId` supplied by its holder.
- **Start** — the creation-and-activate transition (`startObjective`);
  the only sanctioned way an instance comes into existence (D3).
- **Transition** — one of suspend / resume / complete / abandon: an
  explicit, status-guarded state change that publishes an event.
- **Validity** — whether an instance's target still satisfies its kind's
  rules against the *live world* (§3.6). Validity is a **query**, never
  a transition input (D4).
- **Holder** — the future owner of instance storage (SIM-019's
  `ObjectiveManager`); SIM-018 defines instances but stores none.

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| `ObjectiveInstance` + statuses active/suspended/completed/abandoned | §3.2 (struct), §3.3 (`ObjectiveStatus`, transition table) |
| Track target, progress and relevant runtime context | §3.2 — `target`, `progress`, plus `owner`, `source`, `startedAt`; definition by value (SIM-017 D2) |
| Start, suspend, resume, complete, abandon transitions | §3.4 (`startObjective`), §3.5 (the four guarded transitions), one closed result enum |
| Target destruction / movement / changed conditions → validity | §3.6 — per-kind validity table + the explicit "movement never invalidates" rule |
| Preserve on plan interruption unless no longer valid | §3.8 — structural (no plan/action references, AC4) + behavioural (suspend/resume preservation tests); the plan layer calls no transition here |
| AC1: transitions explicit and tested | §3.3 transition table + §6 test cases 1–5 |
| AC2: interruption does not destroy | §3.5/§3.8 — mechanical transitions, no auto-termination + §6 case 3 |
| AC3: invalid objectives identified and ended appropriately | §3.6 (`checkObjectiveValidity`) + §3.5 (`abandonObjective` with reason) + §6 cases 2, 6 |
| AC4: state independent of plan/action state | §3.1 include hygiene (structural) + §6 case 4 (movement continues under suspension) |

### 1.3 Decisions on record (inherited)

- **SIM-017 D1**: `ObjectiveSource` is defined on the vocabulary but
  **recorded on instances** — this ticket records it (§3.2).
- **SIM-017 D2**: definitions are immutable values held **by value** by
  instances — no catalog, no definition-id domain.
- **SIM-017 D3**: the type↔kind↔payload triangle is structural;
  `kObjectiveTargetKinds` + `ObjectiveTargetOf` + `ObjectiveTargetTraits`
  are the join keys instance validation consumes (§3.4, §3.6).
- **SIM-017 D7**: `ObjectivePersistence` is provisional and SIM-018
  *"may refine these values (append-only)"* — this ticket refines none
  (D10 below).
- **SIM-017 §5.1**: an instance is expected to be
  `{definition by value, ObjectiveTarget, status, progress, source,
  timestamps}` with creation-time validation and lifecycle events
  declared in events.hpp — §3 delivers exactly that shape.
- **ObjectiveId is pre-placed** (ids.hpp, "objectives, M2"): the
  instance key. Nothing mints it yet; SIM-018 does not either (D2).
- **SIM-017's `kFollow` delegation**: objective.hpp states that the
  followed target being an *agent* is instance-creation validation
  (SIM-018), and SIM-017's proposal pinned the mechanism (`findAgent`
  non-null). §3.6 consumes the delegation — a `kFollow` target must
  resolve as a live *agent*, not merely as a live entity (D6).

### 1.4 Decisions proposed (flagged for review)

- **D1 — new header, vocabulary untouched.** Instances live in
  `include/barricade/world/objective_instance.hpp` (+
  `src/world/objective_instance.cpp`), not in `objective.hpp`. SIM-017's
  header stays pure vocabulary — its "Definitions, not instances"
  boundary and include list are the structural proof of AC4, and
  diluting it would erase that proof. The two headers are one layer;
  the split is the include-hygiene argument made visible.
- **D2 — SIM-018 does not mint `ObjectiveId`s.** The factory takes the
  id as a parameter and validates it; issuance is the manager's job
  (SIM-019 is its first consumer — a registry-like authority for
  objective identity would be building the manager early, against plan
  §6.1). Tests pass hand-made ids (`ObjectiveId(1)` etc.); the
  determinism burden of issuance lands where issuance lands.
- **D3 — four statuses, no `kPending`; `startObjective` is the start
  transition.** The ticket lists "statuses *such as* active, suspended,
  completed and abandoned" — exactly those four. A created-but-not-started
  state would add a fifth status and a start-from-pending transition for
  a state no consumer needs yet: instance creation and activation are
  one atomic act here (validated inputs → active instance +
  `ObjectiveStarted`). Rejected alternative: a `kPending` status with a
  separate start — flagged because it is the one place the ticket's
  "define start … transitions" could be read as requiring a distinct
  pending state. The contract is **enforced, not just documented**: the
  four transitions check `instance.id.valid()` before the status guard
  and reject anything else with `kInvalidInstance` (§3.3), so a
  default-constructed instance cannot enter the state machine. (A
  *hand-rolled* instance carrying a valid id is treated as a real
  instance — the guard checks the sentinel, not a registry; making
  "valid id" meaningful is SIM-019's issuance job, D2.)
- **D4 — transitions are mechanical; validity is a separate query.**
  Suspend/resume/complete/abandon change status and publish; they never
  consult the world for target validity, and `resumeObjective` does
  **not** auto-terminate an objective whose target died during
  suspension. Identification (`checkObjectiveValidity`) and termination
  (`abandonObjective(kTargetInvalid)`) are separate operations the
  holder composes — the ticket's own wording ("invalid objectives can be
  *identified* and *ended*") and AC2 both point this way: an interruption
  cycle must never be a hidden destruction path. The *policy* of when to
  sweep and what to do about invalid objectives is SIM-019/021's.
- **D5 — five lifecycle events, declared and emitted now.**
  `ObjectiveStarted/Suspended/Resumed/Completed/Abandoned` join
  events.hpp (the three-place change: payload + `kIsAnyEventAlternative`
  + `AnyEvent`). Unlike `ActionStarted`/`ActionCompleted` — declared at
  SIM-005 but emitted only when actions exist — these have their
  emitters *in this ticket*, so declaring without emitting does not
  apply. Abandoned carries its reason (§3.7).
- **D6 — validity rules per kind (§3.6 table).** The rules are the
  minimal live-world reading of SIM-017's "a live agent, a sane radius,
  a known room": entity targets resolve as live **agents**
  (`findAgent` — SIM-017 D4 delegated the agent check to this ticket;
  world objects are entities and are no one's follow target); room
  targets exist in the **blueprint** (the durable authority, matching
  the M1 order path's validation — §3.6 argues why not the compiled
  environment); point/area geometry is finite with positive radius (the
  SIM-009 R0 finite-coordinates precedent); `kStay` is never invalid.
  **Target movement never invalidates** — an entity that moved
  is still a follow target (pursuit re-derives positions from knowledge,
  SIM-021/025 territory); a point and an area are values and do not
  move. Knowledge *staleness* is likewise not world-validity — it is
  candidate-filtering, SIM-021's.
- **D7 — minimal abandon-reason vocabulary: `{kExplicit,
  kTargetInvalid}`.** Closed, append-only. SIM-019's replacement rule
  will append `kSuperseded`, and plan failure may append a plan-failure
  reason — as first consumers demand, not preemptively (the SIM-017 D8
  discipline). The reason rides on the `ObjectiveAbandoned` event and
  nowhere else (D9).
- **D8 — `progress` is a plain tracked field, semantics documented, no
  mutator.** Range `[0, 1]`, `0.0f` at start; consumers (SIM-027's
  executor first) write it. No clamp helper, no `advanceProgress` —
  the first-consumer rule; a mutator with no caller is a guess about
  SIM-027's shape. Notably, reaching `1.0` does **not** auto-complete:
  completion is an explicit transition, because *what counts as done*
  is a planner/executor judgement (e.g. "arrived in the room"), not a
  number.
- **D9 — no end-reason field on the instance.** A completed or
  abandoned instance's "why" travels on the event, not in the struct:
  the instance is live state, the event is the record channel, and a
  terminal instance is typically removed by its holder anyway. A field
  would need a meaningless default for the other terminal status —
  noise. Diagnostics (SIM-029) read the event stream.
- **D10 — `ObjectivePersistence` is not refined.** SIM-017 D7 allowed
  this ticket to refine the values; the two (`kPersistent`,
  `kTransient`) suffice: the *differential* semantics (transient
  objectives die when their plan fails) need a plan-failure input that
  does not exist until SIM-026/027. What SIM-018 does fix: invalidity
  ends an objective **regardless of persistence** — "unless the
  objective itself is no longer valid" applies to both values — and
  suspension never ends either value. §6 case 7 pins this.

### 1.5 Out of scope

- **Instance storage, issuance, ownership rules, primary/secondary
  slots** — SIM-019 (the manager mints ids, stores instances, defines
  insertion/replacement/suspension/removal rules).
- **Per-tick objective update** — none exists: nothing advances
  progress, sweeps validity or times out objectives on a schedule. The
  update loop is untouched (same posture as SIM-017; the decision-system
  insertion point, if any, is SIM-028's question).
- **Knowledge-based checks** — staleness windows, "assumptions
  invalidated by new facts", candidate filtering: SIM-021. This
  ticket's validity is live-*world* validity only.
- **Plan/action coupling of any kind** — no `PlanId`/`ActionId`
  reference, no plan-interruption hook: the interruption *rule*
  (§3.8) is expressed as the absence of coupling plus the preservation
  guarantee, and the plan layer's behaviour arrives with SIM-025–027.
- **`interpretOrder` rewiring** — SIM-028 (the signature survives; the
  body switches to `startObjective`).
- **Generation, scoring, selection, planning, execution** — SIM-020–027.
- **Threat-owned objectives** — the owner field is `CharacterId`
  (M2's agents are characters; `findCharacter` is the owner check).
  Threats (SIM-039+) may need an agent-domain owner; that is a
  first-consumer change then, not a speculative widening now (§5).

## 2. Ground rules inherited

- **Plan principle 3 (definitions separate from runtime state)**: the
  definition rides on the instance *by value*, immutable; all mutable
  state (status, progress, timestamps) is instance-side. SIM-017's
  `is_trivially_copyable_v`/`is_aggregate_v` asserts are what make
  "runtime drift on a definition impossible" structural — the instance
  reaps that work.
- **Plan principle 6 (objectives, plans, actions are distinct)**: the
  instance must not reach toward plans or actions — hence D1's header
  split and the include list in §3.1. AC4 is this principle's
  acceptance-criterion form.
- **Plan principle 7 (data-driven content)**: validity rules are a
  closed, per-kind table (§3.6); the persistence policy is data already
  on the definition; nothing here hard-codes per-type behaviour beyond
  the table.
- **Plan principle 8 / SIM-006/012 determinism**: transitions are pure
  functions of `(instance, world)`; no randomness; events are the only
  side channel; the factory's validation order is fixed and documented.
  Instance state is bit-reproducible given the same inputs.
- **SIM-005 event-catalog discipline**: adding an event is the
  deliberate three-place change (payload struct, `AnyEvent` alternative,
  `kIsAnyEventAlternative` specialisation); payloads are by-value
  snapshots — ids in objective events are data, and the instance's
  `ObjectiveId` is *not* registry-managed, so "snapshot" here means
  exactly the id value, valid or not, as supplied.
- **Closed-enum discipline** (the `OrderResult`/`MovementInterruptReason`
  pattern): every new enum is closed; result enums carry the diagnostic
  the caller needs (no bare `bool`s, no `Status` collapse — the
  `PathResult` precedent: `Status` is deliberately too coarse for
  caller-actionable outcomes).
- **Fail-safe conventions**: rejection leaves the instance untouched
  (the `spawnCharacter`/`interpretOrder` no-change-on-failure posture);
  result enums are **success-first** (`ObjectiveStartResult::kStarted`
  is the zero value — the `OrderResult`/`PathResult` convention,
  deliberate: these enums are caller-dispatch values with no
  zero-is-failure reading, and every consumer handles all values), and
  no fallible entry point returns a bare sentinel.
- **SIM-001 typed ids**: `ObjectiveId`/`CharacterId`/`EntityId`/`RoomId`
  are used as-is; no new id domain is introduced. `ObjectiveId` finally
  gets its first consumer — but not a minter (D2).

## 3. Design

### 3.1 Files and layering

New header `include/barricade/world/objective_instance.hpp`,
implementation in `src/world/objective_instance.cpp` (the repo's
declarations-in-header / definitions-in-TU pattern, as
`movement.hpp`/`orders.hpp`; the CMake source list gains one line).

Include list of the new header — the AC4 argument, stated as code:

```cpp
#include "barricade/core/ids.hpp"        // ObjectiveId, CharacterId, EntityId, RoomId
#include "barricade/core/time.hpp"       // SimTimePoint
#include "barricade/world/objective.hpp" // the SIM-017 vocabulary

#include <variant> // ObjectiveTarget is a variant; spell the dependency
```

plus a forward declaration, `class WorldState;` — the free functions
take it by reference only (the `movement.hpp`/`orders.hpp` pattern);
the .cpp includes the real header.

No `movement.hpp`, no `orders.hpp`, no events header (events are
*taken* by the .cpp), no plan/action header (none exists). The instance
struct cannot hold an action or a plan; no movement, order or event
type is nameable from the header (`ActionId` alone stays nameable via
`ids.hpp`, which defines every domain in one place).
`objective.hpp` is **unchanged** — its "SIM-018 introduces instances"
promises are fulfilled from outside it.

### 3.2 `ObjectiveInstance`

```cpp
struct ObjectiveInstance {
  ObjectiveId id;                  ///< Identity, supplied by the holder (D2).
  CharacterId owner;               ///< Whose goal this is.
  ObjectiveDefinition definition;  ///< The type, by value (SIM-017 D2).
  ObjectiveTarget target;          ///< The concrete target (the variant).
  ObjectiveStatus status;          ///< Lifecycle position (§3.3).
  float progress = 0.0f;           ///< [0,1]; consumer-written (D8).
  ObjectiveSource source;          ///< kPlayer / kInternal (SIM-017 D1).
  SimTimePoint startedAt{};        ///< When startObjective activated it.
};
```

A pure aggregate, with the SIM-017 structural asserts continued:
`is_aggregate_v` and `is_trivially_copyable_v` (the variant's
alternatives and `SimTimePoint` are trivially copyable, so this holds —
asserted, not assumed). The holder stores instances **by value**
(SIM-019); copies are independent (the SIM-017 definition-copy test's
instance-scale analogue: mutating a copy's status touches nothing).

Creation is exclusively via `startObjective` (D3): a default-constructed
`ObjectiveInstance` has an invalid `id`, an invalid `owner` and a
zero-init `status` — which reads as `kActive`, the enum's zero value.
That is why every documented entry point rejects it, and why the four
transitions guard on `id.valid()` **before** the status check (§3.3):
a garbage instance cannot enter the state machine (D3's enforcement).
`progress` defaults to `0.0f` and `startedAt` to the clock epoch — the
only member initialisers; the rest are creator-supplied (the
`ObjectiveDefinition` defaults precedent, inverted: a definition may
default, an instance must be *made*).

**Tracked runtime context** (ticket bullet 2): `owner` (whose),
`source` (from where — SIM-017 D1 recorded here at last), `startedAt`
(since when). Deliberately *not* tracked: suspend/resume history
timestamps, validity-check cache, abandonment reason (D9) — each waits
for its first consumer (SIM-019's suspension accounting, SIM-021's
sweep, SIM-029's diagnostics can each add what they need; the
first-consumer rule again).

### 3.3 `ObjectiveStatus` and the transition table

```cpp
enum class ObjectiveStatus {
  kActive,     ///< Pursued: the holder may plan/execute for it.
  kSuspended,  ///< Temporarily set aside; preserved intact (AC2).
  kCompleted,  ///< Terminal: achieved.
  kAbandoned,  ///< Terminal: ended without achievement (§3.5 reason).
};
```

Four values, exactly the ticket's list. `kActive`/`kSuspended` are
non-terminal; `kCompleted`/`kAbandoned` are terminal and absorb no
further transitions. No `kInvalid` status: invalidity is a *query*
result (§3.6), and an invalid objective is *ended* via the normal
terminal transition `abandonObjective(kTargetInvalid)` — one terminal
abandon path, not two (AC3's "ended appropriately").

The complete transition relation (AC1 — this table *is* the spec):

| Operation | From | To | Event published | Rejected with |
|---|---|---|---|---|
| `startObjective` | — (creates) | `kActive` | `ObjectiveStarted` | one of the start results (§3.4) |
| `suspendObjective` | `kActive` | `kSuspended` | `ObjectiveSuspended` | `kInvalidInstance` / `kWrongStatus` |
| `resumeObjective` | `kSuspended` | `kActive` | `ObjectiveResumed` | `kInvalidInstance` / `kWrongStatus` |
| `completeObjective` | `kActive` | `kCompleted` | `ObjectiveCompleted` | `kInvalidInstance` / `kWrongStatus` |
| `abandonObjective(reason)` | `kActive`, `kSuspended` | `kAbandoned` | `ObjectiveAbandoned` | `kInvalidInstance` / `kWrongStatus` |

One rejection enum covers all four guarded transitions:

```cpp
enum class ObjectiveTransitionResult {
  kApplied,         ///< Status changed; event published.
  kWrongStatus,     ///< The transition is not defined from the current status.
  kInvalidInstance, ///< id is the invalid sentinel: not a made instance (D3).
};
```

Notes on the edges, each pinned by a test (§6):

- **The id guard comes first.** Every transition checks
  `instance.id.valid()` before the status guard: an instance without a
  valid id was never made by `startObjective` (D3), and is rejected
  with `kInvalidInstance` whatever its (zero-init `kActive`) status
  reads as. Since the only creation path requires a valid id, the check
  *is* the creation contract — enforced, not documented.

- **Complete from `kSuspended` is rejected.** Completion is the
  outcome of *pursuit*; a suspended objective is not being pursued, so
  there is nothing to complete. If a suspended objective's goal becomes
  moot, the holder abandons it (abandon *is* defined from suspended).
- **Abandon from both non-terminal statuses.** Abandonment is the
  general exit — explicit cancellation, invalidation (D4's composed
  identify→end path), replacement (SIM-019, later reason value).
- **Every transition from a terminal status is `kWrongStatus`** —
  terminals are absorbing, fail-safe: a double-complete or
  complete-after-abandon changes nothing and publishes nothing.
- **No transition publishes on rejection** — the `OrderRejected`
  lesson inverted: rejection here is a *caller-side* diagnostic (the
  result enum), not a world-side event; the world sees only what
  happened.

### 3.4 `startObjective` — creation, validation, activation

```cpp
enum class ObjectiveStartResult {
  kStarted,             ///< Instance created and activated; event published.
  kInvalidOwner,        ///< owner does not resolve to a live character.
  kInvalidId,           ///< id is the invalid sentinel.
  kTargetKindMismatch,  ///< target's alternative ≠ the definition type's payload.
  kTargetInvalid,       ///< target fails its kind's validity rules (§3.6).
};

ObjectiveStartResult startObjective(WorldState &world,
                                    ObjectiveInstance &out,
                                    CharacterId owner, ObjectiveId id,
                                    const ObjectiveDefinition &definition,
                                    const ObjectiveTarget &target,
                                    ObjectiveSource source);
```

The one creation path. Behaviour on `kStarted`, atomically:

1. `out` is fully populated: the given id/owner/source, the definition
   **copied by value**, the target copied, `status = kActive`,
   `progress = 0.0f`, `startedAt = world.now()`.
2. `ObjectiveStarted{objective, owner}` is published — after
   population, so a delivered event always describes a made instance.

Validation order is fixed and documented (determinism; first failure
wins, nothing is published, `out` is untouched):

1. **Owner**: `findCharacter(world, owner) != nullptr` — the
   `interpretOrder` kInvalidCharacter precedent: a character operation
   never acts on an invalid, stale or non-character token.
2. **Id**: `id.valid()` (D2: the holder mints, this ticket checks —
   a fail-safe check against the sentinel, not against a registry).
3. **Kind**: `std::holds_alternative<typename
   ObjectiveTargetOf<definition.type>::Type>(target)` — the SIM-017 D3
   machinery consumed at runtime: the variant must hold exactly the
   payload the definition's type requires. This is the runtime face of
   the compile-time triangle; a `kStay` definition with a `RoomTarget`
   is `kTargetKindMismatch`.
4. **Semantics**: `checkObjectiveValidity`-equivalent rules against the
   live world (§3.6) — the check SIM-017 deferred precisely to this
   ticket ("only there does a `WorldState` exist to validate against").

On any rejection: no state change, no event, `out` untouched (the
fail-safe convention). Note what is deliberately *not* checked:
duplicate ids (no registry, no storage — SIM-019's concern), definition
field sanity (SIM-017 D8: validation lands with the first consumer
that scores them — SIM-022), and owner-objective compatibility (no
rule yet — SIM-019's insertion rules).

The out-parameter shape (result enum + `ObjectiveInstance &out`)
follows the `spawnCharacter(world, …, CharacterId &out)` precedent:
the repo defines no `Result<T>` wrapper (status.hpp says so
explicitly), and a by-value return would force a default-constructible
instance to exist — which D3 deliberately does not provide.

### 3.5 The four guarded transitions

```cpp
enum class ObjectiveAbandonReason {
  kExplicit,      ///< The holder ended it deliberately (cancellation).
  kTargetInvalid, ///< The validity query failed (§3.6); D4's end path.
};

ObjectiveTransitionResult suspendObjective(WorldState &world,
                                           ObjectiveInstance &instance);
ObjectiveTransitionResult resumeObjective(WorldState &world,
                                          ObjectiveInstance &instance);
ObjectiveTransitionResult completeObjective(WorldState &world,
                                            ObjectiveInstance &instance);
ObjectiveTransitionResult abandonObjective(WorldState &world,
                                           ObjectiveInstance &instance,
                                           ObjectiveAbandonReason reason);
```

Mechanical, per D4: each checks `instance.id.valid()` first (§3.3's id
guard), then the from-status (§3.3 table), changes the status,
publishes its event, and touches **nothing else** — not `progress` (a
suspended objective keeps its progress; resuming does not reset it),
not the target, not the definition. `abandonObjective`'s reason is
carried into the event and stored nowhere (D9).

None of the four reads the clock or any world *state*: they take
`WorldState &` solely to reach `world.events()` (and for signature
uniformity with the movement/order functions, whose holders will call
them in world-thread context). The only world-state readers in this
ticket are `startObjective`'s validation (§3.4) and the const validity
query (§3.6).

### 3.6 Validity: identification, per-kind rules, and what does not invalidate

```cpp
enum class ObjectiveValidity {
  kValid,
  kEntityDestroyed,   ///< kFollow: the followed entity no longer resolves as an agent.
  kRoomMissing,       ///< kMoveToLocation: the room is not in the blueprint.
  kMalformedGeometry, ///< kInvestigate/kAvoidArea: non-finite point/centre,
                      ///< or non-finite / non-positive radius.
};

ObjectiveValidity checkObjectiveValidity(const WorldState &world,
                                         const ObjectiveInstance &instance);
```

A const query — never mutates, never publishes (D4: identification is
separate from ending; the holder composes `check` →
`abandonObjective(kTargetInvalid)`). The per-kind rules (D6), which
`startObjective` step 4 and any later sweep share:

| Type | Payload | Valid iff | Invalidated by |
|---|---|---|---|
| `kMoveToLocation` | `RoomTarget` | the room exists in the **blueprint** (`world.blueprint().hasRoom`) | the room never having existed — M1/M2 blueprints are static, rooms are not destroyed, so runtime room-loss is not yet a live case (a destruction feature would append here) |
| `kFollow` | `EntityTarget` | `findAgent(world, entity) != nullptr` — the token still resolves as a live **agent** (SIM-017 D4's delegation; world objects are entities and are no one's follow target) | entity destruction (the ticket's "target destruction"; `findAgent`'s stale-token posture answers this with no new machinery) |
| `kStay` | `StayTarget` | always | never — there is nothing to invalidate |
| `kInvestigate` | `PointTarget` | the point is finite (both coordinates) | nothing at runtime — a point is a value; malformedness is only possible at creation |
| `kAvoidArea` | `AreaTarget` | centre finite ∧ radius finite ∧ radius > 0 | nothing at runtime — same reasoning; the R0 finite-coordinates precedent (SIM-009 hardening) is the rule's provenance |

**Why the blueprint, not the environment, for rooms**:
`Environment::roomsRuntime()` holds rooms only after
`Environment::compile`, whereas the M1 order path validates "the room
must be in the **blueprint**" (`interpretOrder`, via
`blueprint().room()`), and the blueprint is the durable authority — it
only grows, rooms are never destroyed. `hasRoom` is therefore the
stable query, and SIM-028's rewiring of `interpretOrder` cannot
silently change what a `MoveToRoom` order accepts. (Checking the
compiled environment instead would make room validity depend on
compile state — a precondition nobody should have to remember.)

**The ticket's "target movement or changed conditions", specified:**

- **Target movement does not invalidate.** A followed entity that moved
  is still a valid follow target — the objective says *follow that
  entity*, and where it is now is knowledge (SIM-014/021), not
  identity. A point/area target cannot move: they are values. This is
  the rule the tests pin (§6 case 6), because "the target moved, is the
  objective still valid?" is exactly the question the ticket asks and
  the answer is load-bearing for SIM-025 (replanning, not invalidation).
- **Changed conditions split in two.** Conditions in the *world* (an
  entity dies, geometry is malformed) are validity — this table.
  Conditions in the agent's *knowledge* (a fact went stale, a belief
  was contradicted) are candidate filtering — SIM-021, which consumes
  this query as its world-side half. The boundary is deliberate:
  `checkObjectiveValidity` reads no `KnowledgeBase`, so an objective
  cannot be invalidated by what the agent merely *stopped believing*;
  it dies only when the world stopped having it.
- **Validity is evaluated on demand**, never cached on the instance
  (§3.2) — no per-tick sweep exists (out of scope), and a cached verdict
  would be a second source of truth.

### 3.7 Events (events.hpp, the three-place change)

Five payloads appended to the catalog (after `OrderRejected`, the
current tail), each with its `kIsAnyEventAlternative` specialisation
and `AnyEvent` alternative:

```cpp
struct ObjectiveStarted   { ObjectiveId objective; CharacterId owner; };
struct ObjectiveSuspended { ObjectiveId objective; CharacterId owner; };
struct ObjectiveResumed   { ObjectiveId objective; CharacterId owner; };
struct ObjectiveCompleted { ObjectiveId objective; CharacterId owner; };
struct ObjectiveAbandoned { ObjectiveId objective; CharacterId owner;
                            ObjectiveAbandonReason reason; };
```

Payload semantics per the events.hpp rules: by-value snapshots; the
`ObjectiveId` is the instance's id as data (no registry behind it —
"resolves" is not a meaningful word for objective ids yet, and no
consumer may assume one). `owner` rides on every payload so handlers
can route per-agent without a lookup — the `ActionStarted{action,
actor}` shape. The abandoned payload's reason makes the end-path
auditable (SIM-029 reads these as structured diagnostic keys; no
free-form strings, the SIM-017 §5.1 note).

No `ObjectiveInvalidated` event: invalidation is not a transition;
the world learns an invalid objective ended via `ObjectiveAbandoned`
with `kTargetInvalid` (D4's composed path — one terminal event type,
not two). No rejection events (D5's note in §3.3).

The wiring runs one way only: events.hpp gains
`#include "barricade/world/objective_instance.hpp"` for
`ObjectiveAbandonReason` — the mirror of §3.1's rule (the instance
header never includes events). The graph stays acyclic:
`objective_instance.hpp` depends on the SIM-017 vocabulary and core
types alone, so the event catalog can name objective payloads without
the objective layer ever naming the catalog. (`docs/systems/event-system.md`'s
catalog enumeration has been stale since SIM-012 — pre-existing, out
of scope here, noted for a follow-up.)

### 3.8 The interruption rule, and persistence at this layer

The ticket's preservation requirement decomposes into three
guarantees SIM-018 can actually make, plus one it hands downstream:

1. **Structural (AC4)**: the instance names no plan and no action; the
   header includes neither. A plan interruption *cannot* reach through
   this layer's types — there is nothing to pull.
2. **Behavioural**: the only operations that end an instance are
   `completeObjective` and `abandonObjective`. Nothing else in this
   ticket's surface destroys or deactivates — in particular
   suspend/resume preserves every tracked field (AC2, §6 case 3), and
   there is no timeout, no decay, no auto-sweep.
3. **The validity exception**: "unless the objective itself is no
   longer valid" — an invalid objective is ended via the explicit
   `abandonObjective(kTargetInvalid)` path, **regardless of
   persistence** (D10). The exception is a transition the holder takes,
   never an automatic one (D4).
4. **Handed downstream**: the *differential* persistence semantics —
   `kTransient` objectives ending when their plan fails, `kPersistent`
   ones surviving replanning — need a plan-failure signal that exists
   only from SIM-026/027. When it arrives, the rule is: plan failure →
   abandon transient objectives with the (then-appended) plan-failure
   reason; persistent objectives are untouched and re-plannable. This
   proposal fixes the *shape* of that rule so SIM-026 finds no
   surprises, but builds none of it.

`ObjectivePersistence` is therefore carried, read by nobody, refined
by nobody in this ticket — data whose consumer is one milestone-layer
down, exactly as SIM-017 intended.

### 3.9 Determinism

- Transitions are pure functions of `(instance, world)`: same status in
  → same status out, same event or same rejection. No randomness
  anywhere; no clock reads except `startObjective`'s `startedAt` (the
  world's own clock, itself deterministic — SIM-016).
- Validation order is fixed (§3.4): the same invalid input always
  yields the same result enum value.
- Events publish through the existing deterministic bus; the objective
  layer introduces no iteration, no allocation beyond the event queue's
  own, no unordered-container contact.
- Instance state is a plain value: two runs with the same inputs
  produce bit-identical instances (the SIM-017 determinism argument,
  extended from tables to state).

### 3.10 Guarantees

- **Explicit lifecycle (AC1)**: the §3.3 table is total — every
  (operation, status) pair has a defined outcome, applied or
  `kWrongStatus`; nothing is undefined, no asserts-as-documentation.
- **Interruption-safe (AC2)**: suspension preserves the objective
  intact; no automatic destruction path exists anywhere in the surface.
- **Auditable endings**: every end publishes an event; abandons carry a
  closed reason; rejections are caller-side values, never silent.
- **Plan/action independence (AC4)**: structural (include list) and
  behavioural (movement keeps running under suspension — §6 case 4).
- **Vocabulary stability**: adding an objective *kind* (SIM-017 §3.6's
  procedure) requires no change here — the kind check and validity
  table are consumed through the D3 machinery; a new kind without a
  validity rule fails loudly (the table is written per kind via the
  visit, fail-closed — a missing alternative is a compile error).

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/objective_instance.hpp` | **new** — status/reason/result/validity enums, `ObjectiveInstance`, the five functions (§3.1–§3.6) |
| `src/world/objective_instance.cpp` | **new** — implementations (event publication lives here; the header stays event-free) |
| `include/barricade/world/events.hpp` | five payloads + specialisations + `AnyEvent` alternatives + the `objective_instance.hpp` include (§3.7) |
| `CMakeLists.txt` | one line: `src/world/objective_instance.cpp` in `barricade_core` |
| `tests/test_objective_instances.cpp` | **new** — the §6 suite, tagged `"[objective]"` |
| `tests/CMakeLists.txt` | one line after `test_objective_definitions.cpp` |
| `docs/systems/objectives.md` | extended with the instances-and-lifecycle section (status table, transition table, validity rules, events, "deliberately absent" updated) |
| `include/barricade/world/objective.hpp` | **unchanged** (D1) |
| `CONTEXT.md` | **unchanged** — the Objective term already states the lifecycle ("ends only when completed, abandoned, or invalidated"); a term addition would describe API, not domain. Revisited only if SIM-019 introduces manager vocabulary the glossary needs |

### 4.1 `docs/systems/objectives.md` extension (outline)

A new "Instances and lifecycle" section after "The definition": the
instance struct's fields and what each tracks; the four-status table
with the transition relation; the validity table (including the
movement-never-invalidates rule and the world-vs-knowledge boundary);
the five events; and the persistence note (carried, not yet
differential). The "What is deliberately absent" section is revised,
not kept: instances/lifecycle/events leave the absent list; storage,
manager, sweeping and plan coupling join it.

### 4.2 New API surface at a glance

| Symbol | Kind | Role |
|---|---|---|
| `ObjectiveInstance` | aggregate struct | the runtime state of one pursual (§3.2) |
| `ObjectiveStatus` | enum (4) | `kActive`, `kSuspended`, `kCompleted`, `kAbandoned` |
| `ObjectiveStartResult` | enum (5) | start outcome incl. the four rejection classes |
| `ObjectiveTransitionResult` | enum (3) | `kApplied` / `kWrongStatus` / `kInvalidInstance` |
| `ObjectiveAbandonReason` | enum (2, append-only) | `kExplicit`, `kTargetInvalid` |
| `ObjectiveValidity` | enum (4) | `kValid` + three invalidity classes |
| `startObjective` | function | the sole creation path: validate → populate → publish |
| `suspendObjective` / `resumeObjective` | functions | the interruption pair; preserve everything |
| `completeObjective` / `abandonObjective` | functions | the two terminal transitions |
| `checkObjectiveValidity` | const query | per-kind live-world validity (§3.6) |
| `ObjectiveStarted` / `Suspended` / `Resumed` / `Completed` / `Abandoned` | event payloads | the observable lifecycle (events.hpp) |

## 5. Resolved questions

- **Why not extend `objective.hpp`?** D1: the vocabulary header's
  purity is load-bearing (AC4's structural proof, the include-list
  argument SIM-017 §6 case 5 already relies on). A second header in the
  same layer costs nothing and keeps that proof intact.
- **Why does `startObjective` take the id instead of minting one?**
  D2: minting needs an authority; the authority is the manager
  (SIM-019), and building a half-registry here would pre-empt its
  design (issuance scheme, generational vs monotonic, per-agent vs
  global) with no consumer to inform it. The check-not-mint split also
  keeps this ticket's determinism story clean: no hidden counter.
- **Why is complete rejected from suspended but abandon allowed?**
  §3.3: completion asserts pursuit succeeded; suspension means not
  pursuing. Abandonment asserts only "this goal is over" — true
  regardless of pursuit state. The asymmetry is semantic, and the test
  suite pins it so a future refactor cannot silently "fix" it.
- **Why no `ObjectiveInvalidated` event or `kInvalid` status?**
  D4/D9/§3.7: invalidity is a property the holder *discovers*, and
  what the world needs recorded is the *ending*, which is a normal
  abandon with a reason. Two terminal statuses or an event per
  discovery would multiply the state machine for a concept that is
  one enum value deep.
- **Why does validity read the world and not knowledge?** §3.6: the
  world-side/knowledge-side split is SIM-021's architecture already
  ("candidates are based on agent knowledge and state"); putting
  knowledge reads here would blur whose job invalidation-by-belief is
  and force a `KnowledgeBase` dependency the instance layer has no
  use for.
- **Should `resumeObjective` re-check validity?** No (D4) — flagged
  as the strongest counter-argument: resume is the natural re-check
  point, and a manager that forgets to check resumes a dead
  follow-target. The defence: auto-termination inside resume would make
  an interruption cycle a destruction path (AC2's exact fear), and the
  check's *result* would have nowhere to go (the transition returns one
  enum). The holder's sweep (SIM-019/021) checks before and after; the
  tests pin that resume itself is mechanical.

### 5.1 Notes for downstream tickets

- **SIM-019 (manager)**: mints `ObjectiveId`s (its authority; a
  monotonic counter is the obvious deterministic choice — this
  proposal neither requires nor forbids one); stores instances by
  value; replacement rule → `abandonObjective` with a then-appended
  reason (D7); its validity sweep calls `checkObjectiveValidity` and
  composes the abandon; primary/secondary eligibility filters on
  `status == kActive`. The instance struct is final-shaped for all of
  this — no field is expected to move.
- **SIM-020 (generation)**: mints definitions + targets from
  `KnowledgeBase` and calls `startObjective` with `kInternal`;
  dedup compares `(definition.type, target)` — payloads remain
  `operator==`-free here; add defaulted ones there if dedup wants
  them (SIM-017 §5.1, unchanged).
- **SIM-021 (candidates)**: the sweep is `checkObjectiveValidity` per
  stored instance (world half) plus knowledge-staleness filtering
  (its own half); invalid → `abandonObjective(kTargetInvalid)`. The
  "explicitly marked" AC option is available via the validity enum
  without touching instances.
- **SIM-022 (utility)**: reads `definition.priorityDefault` /
  `urgencyDefault` and `source`; `progress` is *not* an evaluation
  input here — if commitment-to-progress scoring wants it, that is a
  SIM-022 decision (the field exists and is inspectable).
- **SIM-025/026/027 (plan/execute)**: plan interruption calls **no**
  objective transition (§3.8 — the preservation rule); plan failure
  abandons `kTransient` objectives with the reason value appended then;
  the executor writes `progress` (first consumer, D8) and calls
  `completeObjective` when its goal condition holds. The
  "no-plan vs invalid-context" distinction the planner needs maps to
  `checkObjectiveValidity` (instance side) vs "no plan exists"
  (manager side).
- **SIM-028 (integration)**: `interpretOrder`'s body becomes
  `startObjective(world, …, MoveToRoom → kMoveToLocation + RoomTarget,
  StayPut → kStay + StayTarget, source = kPlayer)`; its signature and
  the M1 fast-path question are untouched (SIM-015 §5.1 / SIM-017
  §5.1). The `OrderResult` surface gains no objective-side failure —
  `startObjective`'s rejections are internal to the interpreter's
  validation, which already covers the same ground (character exists,
  room reachable).
- **SIM-029 (diagnostics)**: the five events are the structured
  objective record stream; `ObjectiveAbandoned.reason` distinguishes
  cancellation from invalidation without string parsing.
- **SIM-039/043 (threats) / SIM-061 (scenarios)**: owner is
  `CharacterId` today; if threats need owned objectives, the
  first-consumer change is an owner-domain widening (or an
  `AgentState`-based check via `findAgent`) — recorded here so it is a
  decision, not a discovery. SIM-061 (scenario objectives) is the
  ticket where authored definitions might finally earn a catalog
  (SIM-017 §5.1's M6 note) — still not here.
- **SIM-068 (invariant checks)**: the invariants this ticket makes
  checkable: status ∈ {active, suspended} ⇒ target validity is a
  query away, never cached; terminal statuses are absorbing; every
  terminal instance was preceded by exactly one terminal event.

## 6. Verification

`tests/test_objective_instances.cpp`, tagged `"[objective]"`,
`TEST_CASE`s prefixed `"Objectives: …"` — the suite family SIM-017
started. Unlike SIM-017's suite this one needs the world: a
`SimHarness`-based fixture in the `test_orders.cpp` shape (harness plus
file-local `addRoom`/`addDefinition` helpers; `spawnCharacter` is the
world free function, called directly), with the blueprint compiled as
`test_orders.cpp` does, because start validation, validity and events
all consume `WorldState`. Event observation goes through the harness's
`EventRecorder` (`ofType<T>()` queries) — the five new payloads are
recorded automatically the moment they join the `AnyEvent` catalog, so
the recorder needs no change; it records *delivered* (resolved) events
only, so tests resolve/step before observing.

1. **Start creates, and says so** — for each of the five kinds: a
   valid start yields `kStarted`; `out` carries the id/owner/source,
   the definition copied by value (mutating the source definition
   afterwards changes nothing — the by-value guarantee), the target,
   `kActive`, `progress == 0.0f`, `startedAt == world.now()`; exactly
   one `ObjectiveStarted` published with the right payload.
2. **Start rejects, quietly** — each rejection class: unknown owner
   (`kInvalidOwner`), invalid id sentinel (`kInvalidId`), kind mismatch
   (`kStay` definition + `RoomTarget`, `kFollow` + `PointTarget`, …—
   at least two mismatches), destroyed-entity target, a `kFollow` whose
   target is a plain (non-agent) registry entity (`kTargetInvalid` —
   D6's agent check), unknown-room target, non-finite point,
   zero/negative/non-finite radius (`kTargetInvalid`); in every case
   the result is the expected enum, `out` is untouched, and **no event
   is published**. Validation-order pin: an input that is both
   owner-invalid and kind-mismatched reports `kInvalidOwner` (fixed
   order, §3.4).
3. **Interruption preserves (AC2)** — suspend an active objective:
   `kSuspended`, `ObjectiveSuspended` published, and every tracked
   field (id, owner, definition, target, progress — set to a
   non-zero value first, source, startedAt) is bit-identical; resume:
   `kActive`, `ObjectiveResumed`, progress unchanged. A full
   suspend→resume→suspend cycle leaves the instance equal to the
   started one modulo status.
4. **Independence, behaviourally (AC4)** — a character with movement
   executing (`startMovement`) whose objective is suspended: advancing
   time runs the movement to completion (`MovementCompleted`), the
   objective is untouched throughout, and resume works afterwards. The
   objective layer neither sees nor steers the movement system.
5. **Terminals absorb; garbage stays out (AC1)** — complete from
   `kActive` → `kCompleted` + `ObjectiveCompleted`; abandon from active
   and from suspended → `kAbandoned` + `ObjectiveAbandoned` (reason
   echoed); complete from `kSuspended` → `kWrongStatus` (the §3.3
   semantic edge); every transition from a terminal status →
   `kWrongStatus` with no state change and no event; double-abandon
   rejected; and a default-constructed instance is rejected by all four
   transitions with `kInvalidInstance` — no state change, no event —
   the id guard's teeth (D3).
6. **Validity rules (AC3)** — `kStay` never invalid; a `kFollow`
   objective whose target entity is destroyed (`world.entities().destroy`)
   reports `kEntityDestroyed`; the same entity merely *moved*
   (`setLocation`) still reports `kValid` (the movement rule); an
   unknown `RoomId` reports `kRoomMissing`; malformed geometry reports
   `kMalformedGeometry` (and the same geometry is refused at start —
   §6 case 2 covers the overlap); the query is const: calling it
   changes no instance field and publishes nothing.
7. **Persistence is carried, not yet differential (D10)** — a
   `kTransient` definition and a `kPersistent` one behave identically
   through start/suspend/resume/complete/abandon, and an invalid
   objective is abandonable (via the composed check→abandon path) under
   both policies. Pins the boundary SIM-026 will extend.
8. **Value semantics** — copying an instance and mutating the copy's
   status/progress touches the original (the trivially-copyable
   asserts are runtime-pinned here, mirroring SIM-017's definition
   copy test).

Build and run, per the repo's verification pattern:

```sh
cmake -S . -B /tmp/barricade-build        # or ./build.sh with BUILD_DIR=…
cmake --build /tmp/barricade-build --target barricade_tests -j8
/tmp/barricade-build/tests/barricade_tests            # full suite green
/tmp/barricade-build/tests/barricade_tests "[objective]"  # the family
```

Expect the existing 247-case suite to grow by this file's cases; the
`[objective]` filter should show the SIM-017 vocabulary cases plus
these. As in SIM-017, the header's `static_assert`s are themselves
tests — a broken aggregate/copyability guarantee fails the build — and
the suite pins the runtime-observable remainder.
## 7. Implementation record

Shipped as designed (§1–§6), with one implementation-level deviation
(§7.2), test coverage added during the review rounds (§7.3) and two
wording-precision fixes.

### 7.1 Files

- `include/barricade/world/objective_instance.hpp` — new; the instance
  struct, the four enums, the five functions, plus the SIM-017-style
  structural asserts (`is_trivially_copyable_v`, `is_aggregate_v`).
- `src/world/objective_instance.cpp` — new; event publication lives
  here only (the header stays event-free); validity rules consumed via
  a fail-closed `std::visit` (`static_assert(sizeof(T) == 0)` on an
  unregistered alternative — a new target kind without a validity rule
  fails the build at the add site, §3.10's claim made structural).
- `include/barricade/world/events.hpp` — the five payloads, their
  `kIsAnyEventAlternative` specialisations and `AnyEvent` alternatives,
  appended after `OrderRejected`; one-way include of
  `objective_instance.hpp` (the graph stays acyclic — §3.7).
- `CMakeLists.txt` — `src/world/objective_instance.cpp` in
  `barricade_core` (alphabetical position).
- `tests/test_objective_instances.cpp` — new; 8 `TEST_CASE`s tagged
  `"[objective]"`, SimHarness + EventRecorder fixture (the orders
  suite's two-rooms-with-door shape, with `updateMovement` registered
  for the AC4 behavioural case).
- `tests/CMakeLists.txt` — one line after `test_objective_definitions.cpp`.
- `docs/systems/objectives.md` — extended with the concepts section
  (§4.1's outline shipped: instance shape, creation contract, lifecycle
  table, validity rules incl. the movement-never-invalidates and
  world-vs-knowledge rulings, persistence-at-this-layer, events, the
  double independence argument); "What is deliberately absent",
  Determinism, Boundaries and References reconciled.
- `include/barricade/world/objective.hpp` — **unchanged** (D1).
- `CONTEXT.md` — **unchanged** (§4: the Objective term already covers
  the lifecycle).

### 7.2 Deviations from the proposal text

1. **The kind check uses the join-key tables, not `holds_alternative`
   pseudocode** (§3.4 step 3). `ObjectiveTargetOf<definition.type>` is
   not expressible with a runtime enum value (template arguments must
   be constant expressions), and the literal reading would not even
   compile for `kCount` (no specialisation exists). The implementation
   compares `kObjectivePayloadKinds[target.index()]` against
   `kObjectiveTargetKinds[typeIndex]` — the same D3 machinery through
   its runtime face (the tables *are* the triangle's runtime join keys)
   — with a `typeIndex >= kObjectiveTypeCount` bound that fail-safely
   rejects `kCount` and garbage enumerators (tested). Equivalent to the
   proposal's intent for all real types; strictly more robust at the
   edges.
2. **The header's include list spells `<type_traits>`** (the structural
   asserts need it) — §3.1's list had `<variant>` only.
3. **Wording precision** (review rounds): D3's "a default-constructed
   *or hand-rolled* instance cannot enter the state machine" was
   tightened — the id guard excludes *sentinel-id* instances; a
   hand-rolled instance with a valid id is treated as real (the guard
   checks the sentinel, not a registry). And the AC4 claim "cannot name
   an `ActionId`" was corrected: `ActionId` stays nameable via
   `ids.hpp` (every domain lives in one file); the verified claim is
   that the struct cannot *hold* an action and no movement, order or
   event *type* is nameable from the header (compile-experiment
   verified).

### 7.3 Review rounds

Two independent reviews ran against the implementation.

**Round 1 — code review** (verdict: sound-with-fixes). D1–D10 conformance
verified cell-for-cell against the code; validation order, fail-safe
behaviour (no mutation/publish on rejection), terminal non-revival and
the include-hygiene argument all confirmed (the last by two /tmp compile
experiments). Findings, all fixed:

- Four test-coverage gaps against the suite's own totality claims: the
  full 16-cell `(operation, status)` transition matrix is now asserted
  cell by cell; D4's mechanical resume is pinned (suspend → destroy the
  followed entity → resume still applies, then the holder explicitly
  abandons with `kTargetInvalid`); kind-before-semantics ordering is
  pinned (`kStay` definition + NaN `PointTarget` → `kTargetKindMismatch`);
  progress-1.0-auto-completes-nothing is pinned (D8).
- An unused `<utility>` include removed from the implementation TU.
- The two wording fixes of §7.2(3).

**Round 2 — adversarial bug hunt** (verdict: no CRITICAL/MAJOR defects;
18/25 mutants killed; full report in the reviewer's `/tmp` kit). All
surviving-mutant holes were genuine spec edges, now pinned:

- **±inf radius** was untested — `!(radius > 0)` alone accepts `+inf`,
  so `std::isfinite` is load-bearing, not belt-and-braces (the code
  comment said as much misleadingly; fixed). Added to both the start
  battery and the validity battery.
- **`out.progress = 0.0f` reset** unpinned (every test started into a
  fresh instance): added a reused-`out` section asserting full
  overwrite.
- **`startedAt` stamp** invisible (no test advanced time before
  starting, so the stamp equalled the epoch default): added a
  non-epoch `advanceBy` section.
- **Blueprint-vs-environment authority** unpinned (the fixture compiles
  immediately, so both authorities agreed everywhere): added a room
  added to the blueprint *after* compile — valid per blueprint, absent
  from `roomsRuntime()` — the only observable divergence.
- **The type-range guard** passed the plain suite by memory-layout
  accident (removing it reads one element out of bounds, which UBSan
  catches but the plain suite does not). Mitigation: the asan-preset
  verification below — the shipped code is sanitizer-clean.
- Two survivors are **not holes**: publish-before-populate is
  unobservable by construction (publish enqueues; the payload does not
  reference `out`), and the index-equality kind check is an *equivalent
  mutant* (the variant-alignment asserts make it indistinguishable).
- Documentation-precision NIT fixed: the header's validity docs now
  state that the rules are implemented per *held payload* (the query's
  honest answer for hand-mismatched instances; for `startObjective`-made
  instances the readings coincide — creation's kind check).

The bug hunt also confirmed the two strongest potential anti-patterns
— semantics-before-kind ordering and resume auto-terminating a dead
target (D4's "strongest counter-argument") — were killed *by the round-1
test additions landing mid-session*.

### 7.4 Verification

- **Full suite** (RelWithDebInfo, clang++-19): 255 cases / 254,258
  assertions green — up from 247 / 253,723 at SIM-017, i.e. +8 cases
  and no regressions.
- **`[objective]` filter**: 12 cases / 617 assertions (4 vocabulary +
  8 instance/lifecycle).
- **ASan + UBSan** (the `asan` preset's flags: `-fsanitize=address,undefined
  -fno-sanitize-recover=all`): full suite green, zero sanitizer reports.
- **Strict header check**: `clang++-19 -std=c++20 -Wall -Wextra -Werror
  -fsyntax-only` clean on the header wrapper TU and the implementation
  TU.
- **Mutation testing**: 25 mutants; the 5 genuine survivors are now
  killed by the §7.3 additions; the 2 non-holes are documented above.
- **AC coverage**: AC1 — the §3.3 table is total and every cell is
  asserted; AC2 — suspension preserves every tracked field across a
  full suspend/resume/suspend cycle, and no auto-destruction path
  exists in the surface; AC3 — invalidity identified by the const query
  and ended via the composed abandon path under both persistence
  policies; AC4 — structural (include list, compile-verified) and
  behavioural (movement runs to completion under suspension).
