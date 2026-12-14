# Implementation Proposal — SIM-019: Implement objective manager

| | |
|---|---|
| **Ticket** | [#19 — SIM-019](https://github.com/ajare/barricade/issues/19) |
| **Milestone** | M2 — Objectives and decision-making |
| **Difficulty** | medium |
| **Priority** | high |
| **Status** | Proposed |
| **Depends on** | SIM-018 (#18, objective instances) ✅; SIM-010 (#10, character runtime state) ✅ — per the tracker; transitively SIM-001 (#1, ids), SIM-003 (#3, world state), SIM-005 (#5, events), SIM-017 (#17, objective definitions) — all ✅ |
| **Blocks** | SIM-020 (#20, personal objective generation), SIM-021 (#21, candidate generation), SIM-023 (#23, decision selection), SIM-049 (#49, cooperation) — per the tracker |

## 1. Scope

Ticket purpose, verbatim:

> Manage an agent's active intentions and their relative importance.

Ticket implementation details, verbatim:

> - Implement `ObjectiveManager`.
> - Initially support one primary objective and up to two secondary objectives.
> - Define insertion, replacement, suspension and removal rules.
> - Keep objective storage separate from the logic that scores candidates.
> - Provide queries for current and eligible objectives.

Acceptance criteria, verbatim:

> - Agents can hold a primary and secondary objectives.
> - Objective priorities are explicit.
> - Replacing one objective does not corrupt unrelated objectives.
> - Manager behaviour is deterministic and tested.

**The gap this fills.** SIM-017 shipped the objective *vocabulary*
(definitions, the type↔kind↔payload triangle); SIM-018 shipped the
objective *instance* — creation, lifecycle, validity, events — and
deliberately stopped there: no storage, no id minting, no manager
(SIM-018's own words: "who holds it, mints its id and when they sweep are
SIM-019/021's"). This ticket is that holder. It lands the
`ObjectiveManager`: per-agent objective storage (one primary + up to two
secondaries), the authority that mints `ObjectiveId`s, explicit
insertion/replacement/suspension/removal rules, and the queries the
generation→scoring→selection pipeline (SIM-020–023) consumes. It is the
first M2 ticket with a *producer-visible* effect: from here on, an
objective can outlive the call that created it.

**The shape of the deliverable.** One new header (`objective_manager.hpp`)
plus its implementation TU, one new test suite, one appended
`ObjectiveAbandonReason` value (`kSuperseded` — reserved for this ticket
by SIM-018's D7), and one new `WorldState` member + accessor. **No new
event payloads**: every state change the manager causes is already
published by the instance layer (`ObjectiveStarted` from `startObjective`,
`ObjectiveAbandoned` from `abandonObjective`); slot movement is not a
lifecycle transition and stays queryable, not eventful (D11).

### 1.1 Terminology used in this proposal

- **Holding** — one agent's manager-side record: an `ObjectiveInstance`
  (by value) plus the manager-side `priority` and `slot` it occupies.
  Type: `ObjectiveEntry`.
- **Set** — one agent's holdings: `ObjectiveSet` (primary + two secondary
  slots). "The agent's set" is what `findSet` returns.
- **Insertion** — adding a new objective to a set (D5).
- **Replacement** — a new objective taking an occupied slot, displacing
  the occupant (D6). Make-before-break.
- **Suspension** — setting a held objective aside via the instance-layer
  transition, slot retained (D7).
- **Removal** — ending a held objective and freeing its slot (D8), plus
  the two cascades removal leaves behind: auto-promotion and `purgeAgent`.
- **Eligible** — held *and* `status == kActive`: pursuable right now
  (D9; SIM-018 §5.1 already fixed this reading).
- **Issuance** — the manager handing out a fresh `ObjectiveId` from its
  monotonic counter (D4).
- **Terminal wrapper** — the manager's `completeObjective`/`abandonObjective`
  wrappers: instance-layer transition + erase (+ cascade) as one unit (D8).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `ObjectiveManager` | §3.2 (class), §3.3 (WorldState ownership) |
| One primary + up to two secondary objectives | §3.4 (storage model, hard capacity 3) |
| Insertion rules | §3.6 (fixed check order, auto-placement, kSlotsFull) |
| Replacement rules | §3.7 (id-addressed, make-before-break, `kSuperseded`) |
| Suspension rules | §3.8 (slot-retaining, eligibility-excluding, wrappers) |
| Removal rules | §3.9 (terminal wrappers, auto-promotion cascade, `purgeAgent`) |
| Storage separate from candidate scoring | §3.10 (structural: no scoring surface, manager is not a candidate pool) |
| Queries for current and eligible objectives | §3.11 (`findSet`, `find`, counts; eligible = held ∧ `kActive`) |
| AC1: agents hold primary and secondary objectives | §6 cases 1, 8 (multi-agent isolation) |
| AC2: objective priorities are explicit | §3.5 (per-entry explicit priority; required parameter; finite-guard) |
| AC3: replacement does not corrupt unrelated objectives | §3.7 (failure = total no-op; displacement touches one slot) + §6 cases 4, 8 |
| AC4: deterministic and tested | §3.12 (determinism story) + §6 (whole suite) |

### 1.3 Decisions on record (inherited)

- **SIM-018 D2**: the manager is the issuance authority for
  `ObjectiveId`s — SIM-018 checks ids, it does not mint them; "the
  determinism burden of issuance lands where issuance lands" (here).
- **SIM-018 D3**: `startObjective` is the only creation path. The manager
  never constructs an instance itself — every insertion and replacement
  delegates creation to it (owner/id/kind/semantics validation included).
- **SIM-018 D4**: validity is a separate const query; transitions never
  consult the world. The manager likewise never auto-terminates on
  invalidity — its sweep consumer (SIM-021) composes
  `checkObjectiveValidity` → `abandonObjective(kTargetInvalid)` through
  the manager's wrappers.
- **SIM-018 D7**: the minimal abandon-reason vocabulary reserves
  `kSuperseded` for SIM-019's replacement rule — this ticket appends it
  (D10 below), exactly as anticipated.
- **SIM-018 D8**: `progress` is consumer-written with no mutator. The
  manager's mutable `find` (§3.11) is the access path SIM-027's executor
  will use; the manager adds no progress API.
- **SIM-018 D9**: no end-reason field on the instance — the event carries
  it. Consistent: the manager erases terminal instances (D8), it does not
  archive them.
- **SIM-018 §5.1 (manager contract)**: mints ids (a monotonic counter is
  the obvious deterministic choice — "this proposal neither requires nor
  forbids one"); stores instances **by value**; replacement rule →
  `abandonObjective` with a then-appended reason; eligibility filters on
  `status == kActive`; "the instance struct is final-shaped for all of
  this — no field is expected to move." This proposal honours all five
  and moves nothing.
- **SIM-017 D2/D3**: definitions are immutable values held by value by
  instances; the triangle tables are the join keys creation validation
  consumes. The manager treats `ObjectiveType` as an opaque policy key —
  its rules never branch on type (the extensibility criterion made
  structural: adding a kind changes nothing here).
- **WorldState ownership contract (SIM-003)**: "One owner per state
  category, each held **by value** inside the world"; systems receive
  state, they never own it. The manager is the objective-storage category
  (§3.3).
- **AgentCatalog issuance precedent (SIM-010)**: ids start at 1 (0 is
  never issued), the counter stops short of the invalid sentinel,
  exhaustion is a checked failure "practically unreachable" but keeps the
  sentinel unallocatable for every input. D4 below follows this shape.
- **SIM-017 §5.1's storage note is superseded here**: that note suggested
  storing instances "keyed by the pre-placed `ObjectiveId`"; this ticket's
  slot model keys storage by `CharacterId` (the agent is the holding
  unit), with id-addressability preserved through the manager's `find`
  scan (§3.2). The contract this ticket actually inherits — SIM-018
  §5.1 — requires no keying at all, and no instance field moves.

### 1.4 Decisions proposed (flagged for review)

- **D1 — the manager lives in `WorldState`, keyed by `CharacterId`
  internally.** Not a per-agent entt component, not a caller-held object.
  Rationale: (a) issuance is an authority — EntityRegistry, Blueprint
  room ids and AgentCatalog definition ids are all world-held; a
  per-agent component would need a world-level counter anyway, splitting
  the ticket's one named unit in two; (b) WorldState's ownership contract
  asks for exactly this shape; (c) cross-agent views (diagnostics
  SIM-029, the editor's future objective read-out, SIM-049's group
  systems) are natural on a world-held map. The rejected alternative —
  a per-agent component attached at spawn (the shape
  `character.hpp`'s SIM-010 note anticipates: "goals (SIM-017+) … arrive
  as their own components") — gets agent-death cleanup for free, which is
  its one real advantage; D12 + `purgeAgent` (D8) cover the same ground
  without splitting issuance from storage. Flagged because
  `character.hpp`'s forward-looking sentence is a genuine pull toward the
  component shape.
- **D2 — storage: one primary slot + two secondary slots, hard capacity
  three.** Secondaries are an unordered set held in insertion order
  (lowest-index-empty on insert); priority orders *decisions*, never
  *layout* (no re-sorting churn — §5). `ObjectiveSet`/`ObjectiveEntry`
  are plain aggregates; entries are stored **by value** (SIM-018's
  trivially-copyable guarantee is what makes this cheap and copy-safe).
- **D3 — priority is explicit, per-entry, manager-side.** Each holding
  carries a `float priority` the manager stores and hands back;
  insertion takes it as a **required parameter** (AC2: "priorities are
  explicit" — a hidden read of `definition.priorityDefault` would make
  the effective priority implicit). Non-finite priorities are rejected at
  insertion (D5's order): the manager's own auto-promotion (D8) needs a
  total order, and NaN breaks "highest priority" into an arbitrary
  result. The definition's `priorityDefault` stays what it was billed as
  — a *seed* callers may pass; the manager never reads it (first
  scorer is SIM-022).
- **D4 — issuance: per-world monotonic counter, starting at 1.** The
  `AgentCatalog` shape exactly: starts at 1, never issues the invalid
  sentinel, exhaustion is a checked result (`kIdExhausted`) that keeps
  the guarantee for every input. Ids consumed by a *failed* start are
  not reused (a documented gap — §3.6): pre-validating targets before
  issuance would duplicate `startObjective`'s checks; gaps are harmless
  (ids are opaque, ordering is the only thing raw values carry, and
  monotonicity is preserved across gaps).
- **D5 — insertion rules, fixed check order.** Owner → slots → priority
  → issuance → `startObjective` delegation → placement. Slots-full is
  checked **before** issuance (a rejected insert consumes no id);
  owner-first mirrors `startObjective` and the `interpretOrder`
  precedent (a character operation never acts on an invalid, stale or
  non-character token). Placement is automatic: primary if empty, else
  the first empty secondary. Insertion into a **full** set is a rejection
  (`kSlotsFull`), never an implicit eviction — the ticket names
  replacement as a separate rule, and eviction-on-insert would hide a
  decision SIM-023 should make explicitly (§5).
- **D6 — replacement is id-addressed and make-before-break.**
  `replaceObjective(displacedId, …)` starts the new instance *first*
  (publishing `ObjectiveStarted`), and only on success abandons the
  displaced occupant (`kSuperseded`) and swaps it for the new entry in
  the displaced slot (the cascade postcondition then applies, D8b). A
  failed start (bad target, bad priority, unknown displaced id) changes
  **nothing** — the displaced and every other holding survive untouched
  (AC3, made structural). The new objective
  always belongs to the displaced one's owner (replacement is one agent
  changing its mind, not a transfer). Event order is deterministic:
  `ObjectiveStarted` (new) then `ObjectiveAbandoned{reason =
  kSuperseded}` (old) — the new goal exists before the old one formally
  ends.
- **D7 — suspension rules: slot-retaining, eligibility-excluding;
  suspend never cascades, resume enforces the invariant.**
  `suspendObjective(id)`/`resumeObjective(id)` locate the
  holding and delegate to the instance-layer transitions; on success the
  slot keeps its occupant (priority included) and the status change is
  the instance layer's, with the instance layer's events. A suspended
  objective is **not eligible** (D9) but still held: an agent's attention
  budget is three *held* intentions, and suspended ones are still that
  agent's intentions — freeing their slots would orphan them (they would
  occupy neither slot nor any storage). Suspending the primary triggers
  **no** cascade: suspension is "set aside", not "gone"; the slot stays
  occupied and the invariant of D8 is untouched — an active secondary
  waits (its turn comes when the primary is *removed* or a secondary is
  *resumed* into an empty primary slot, D8b — not while the primary is
  merely set aside; suspending → promoting a secondary would make an
  interruption cycle an implicit decision — SIM-018's AC2 fear, "an
  interruption cycle is never a hidden destruction path", reads here
  too: it is never a hidden *promotion* path either). Resume is the
  mirror operation and it is **not** cascade-free: resuming a holding
  while the primary slot is empty activates an eligible holding with
  nothing committed — resume runs D8b's cascade as a postcondition
  (§3.8), so the interruption cycle (suspend-all → primary ends →
  resume-all) lands on a consistent set instead of violating the primary
  invariant.
- **D8 — removal rules: terminal wrappers, an auto-promotion
  postcondition, `purgeAgent`.** (a) The terminal wrappers
  (`completeObjective`, `abandonObjective`) are *delegate + erase* as
  one unit: the instance transition publishes the ending, the erase
  frees the slot (and the agent's map entry if that was the last
  holding — §3.4's erase-on-empty). Erase happens only on `kApplied` (a
  rejected complete leaves the holding in place). (b) **Auto-promotion**
  is part of the removal rules, not a fifth family, and is stated as a
  **postcondition of every state-changing operation**: after any
  operation, if the primary slot is empty and an eligible holding
  exists, the best eligible secondary is promoted. The predicate can
  only become true through a terminal removal that empties the primary,
  a resume, or a replacement that activates a holding while the primary
  is empty (§3.9b); insertion and suspension cannot violate it — the
  manager runs the cascade uniformly rather than enumerating triggers,
  so the invariant is a property of the whole API. The manager does not
  leave "committed to nothing" while holding pursuable intentions: the
  invariant it maintains is *"if any eligible holding exists, the
  primary slot is occupied"* (§3.13 item 3). Promotion rule: among held
  secondaries with `status == kActive`, highest priority wins; ties
  break to the **lowest `ObjectiveId`** (issuance order — a total order,
  since ids are unique and finite-guarded priorities make the first key
  total too). Suspended secondaries never promote. The promoted entry
  keeps every field (priority included) and moves to the primary slot;
  its vacated secondary slot stays empty (no index shuffling — storage
  positions are stable, §3.12). Promotion publishes **no event** (D11).
  (c) `purgeAgent(world, owner)` abandons every held objective with
  `kExplicit` (slot order: primary, secondary[0], secondary[1]) and
  erases the agent's entry. It deliberately does **not** validate owner
  liveness — reclaiming a *dead* agent's entry is its primary job (the
  editor's `SimSession::removeAgent` already destroys characters inside a
  live session; when the editor exposes objectives, removal must purge).
  It delegates to the instance-layer transitions **directly, not through
  the manager's own wrappers** — a wrapper-driven cascade would promote a
  secondary into the emptying primary slot mid-purge and break the
  documented slot order, and for a dead owner the wrappers could not
  find the holdings at all (D12's filtering). `kExplicit` rather than a
  new `kOwnerDestroyed`: a true death consumer (SIM-039+ or editor
  integration) can append one then, per the append-only rule — no
  preemptive vocabulary (§5).
- **D9 — queries: current = `findSet`/`find`; eligible = held ∧
  `kActive`.** `findSet(owner)` returns the agent's set — null iff the
  agent is unknown, **dead** (D12's filtering) or **holds nothing**
  (§3.4's erase-on-empty); `find(id)` locates one
  holding by id, in const and mutable forms (the mutable form is the
  SIM-027 progress-write path, D8-inherited); `ObjectiveSet::heldCount()`
  and `eligibleCount()` answer the counts. Queries are **const and pure**
  (no mutation, no events, no *validity* reads): the one world read they
  perform is the D12 owner-liveness boundary check (`findCharacter`) —
  validity filtering is SIM-021's sweep, not a query concern (an
  objective can be eligible and invalid; the sweep ends it through the
  wrappers). "Eligible" is a status filter only; there is no separate
  eligibility machinery. (The §3.2 sketch below omits the `const
  WorldState&` parameter this requires; the implemented signatures carry
  it — §7.2.1.)
- **D10 — `ObjectiveAbandonReason` gains `kSuperseded`.** The value
  SIM-018's D7 reserved: "SIM-019's replacement rule will append
  `kSuperseded`". It rides the existing `ObjectiveAbandoned` payload —
  the enum is carried by value, so **no event-catalog change** beyond the
  append (the three-place change is not triggered: no new payload, no new
  trait, no new `AnyEvent` alternative). Plan-failure reasons stay
  reserved for SIM-026/027.
- **D11 — no new events.** The manager causes no state change the
  instance layer does not already publish. Slot movement (insertion
  placement, replacement swap, auto-promotion) is *not* a lifecycle
  transition: it is queryable state (`ObjectiveEntry::slot`), and
  diagnostics (SIM-029) diff queries/events rather than needing a
  `ObjectivePromoted` payload. Adding one would multiply the catalog for
  a concept the ticket never asks to be observable — the same reasoning
  SIM-018 applied to a hypothetical `ObjectiveInvalidated`.
- **D12 — dead = invisible; owner liveness is enforced at the boundary;
  dead-owner entries are inert until purged.** `insertObjective`
  validates the owner directly (its step 1, D5); the id-addressed
  operations inherit the check through `find`'s dead-owner filtering —
  a dead owner's holdings are invisible, so they are `kUnknownObjective`
  and there is **no separate dead-owner rejection** (which is why
  `ObjectiveReplaceResult` and `ObjectiveHoldResult` carry no
  `kInvalidOwner`); `findSet`/`find` return null for dead owners;
  `purgeAgent` is the one documented exception — reclaiming a *dead*
  owner's entries is its job (D8c). Correctness does not depend on
  cleanup timing: entt's **generational** handles make a destroyed
  character's token unresolvable and slot reuse unable to make an old
  `CharacterId` refer to a new occupant (`entity_registry.hpp`'s
  identity-safety argument — within the registry's documented capacity
  limits: the 12-bit version wraps after 4096 reuses of one slot, and
  `purgeAgent` reclaims entries long before any such reuse could make an
  old id name a live character) — a dead agent's stale entry can never
  be inherited by a live character. What stale entries cost is memory
  only, reclaimed by `purgeAgent` (D8c) or by the world being rebuilt.

### 1.5 Out of scope

- **Scoring, evaluation, selection** — SIM-022/023. The manager exposes
  no score surface and reads no scores; candidates it has not been asked
  to hold do not exist for it (§3.10).
- **Candidate generation** — SIM-020/021. Generated-but-unselected
  candidates live in the generator/evaluator pipeline, **not** in the
  manager: the manager's capacity is three *held* objectives, and
  scoring must be able to weigh candidates the agent does not hold.
- **Promote/demote API** — no operation moves a *held secondary to
  primary* on caller demand today. Auto-promotion (D8b) fires only on
  primary removal. SIM-023 (decision selection) is the anticipated first
  consumer of an explicit promotion; its shape (promote-with-demotion vs
  replace) is a SIM-023 decision, not a guess made here — the
  first-consumer rule SIM-018 applied to the progress mutator (D8)
  applies identically. Recorded in §5.1 so SIM-023 finds it a decision,
  not a discovery.
- **Manager iteration API** (cross-agent views) — no consumer today
  (SIM-029/068 are later); `std::map` storage keeps the option open
  (deterministic iteration order by `CharacterId`) without exposing it.
- **Per-tick anything** — the manager has no `update()`, no scheduled
  task, no sweep. Every state change is an explicit call. The validity
  sweep is SIM-021's, composed through the manager's queries/wrappers.
- **Persistence/save-load of manager state** — no save system exists;
  entries are plain data when one does (D2's aggregate shape is the
  groundwork, nothing more).
- **Editor exposure** — the blueprint editor has no objective code today
  (its turn log subscribes to movement/order events only). The seam is
  `world.objectives()` + the queries; wiring it is a future editor ticket
  (and SIM-028 gives it something to show first).
- **Threat-owned objectives** (SIM-039+) and **cooperative tasks**
  (SIM-049) — owner is `CharacterId` here; widening the owner domain is
  the first-consumer change those tickets make (SIM-018 §5.1 already
  recorded this).
- **Plan/action coupling** — the manager references no plan or action
  type (its include list proves it, §3.1); interruption handling is
  SIM-026's, execution SIM-027's.

## 2. Ground rules inherited

The layers below this one are finished; this ticket consumes their
contracts verbatim.

1. **`startObjective` is the only creation path** (SIM-018 D3). The
   manager never fabricates an instance: it mints an id, calls
   `startObjective`, and stores what comes back. Every creation
   validation (owner → id → kind → semantics) happens there, once, for
   every producer — order interpreter (SIM-028), generator (SIM-020), or
   hand in tests.
2. **The instance struct is final-shaped** (SIM-018 §5.1: "no field is
   expected to move"). Nothing in this ticket adds, removes or reinterprets
   an `ObjectiveInstance` field. Priority lives manager-side (D3) because
   the instance has none — and must not gain one.
3. **Terminals absorb; transitions are mechanical** (SIM-018 §3.3/§3.5).
   The manager's wrappers delegate status guards wholesale — it adds no
   status logic of its own, so a future status refinement (append-only
   enum) propagates through the wrappers untouched.
4. **Validity is a query, never a transition input** (SIM-018 D4). The
   manager never calls `checkObjectiveValidity` internally — not on
   insert, not on promote, not on resume. Identification and ending stay
   separate operations the sweep consumer composes.
5. **The world is consulted, knowledge is not** (SIM-018 §3.6). The
   manager's only world reads are the delegated ones inside
   `startObjective`/transitions and the D12 owner-liveness boundary
   check the queries perform; queries read nothing else (no *validity*
   reads — that is the sweep's concern, §3.11).
6. **Event catalog discipline** (SIM-005/SIM-018 §3.7): payloads are
   added in three places or not at all; this ticket adds none (D11) and
   appends one enum value (D10) — the enum is carried by an existing
   payload.
7. **Issuance precedents** (SIM-010 AgentCatalog, SIM-009 Blueprint):
   ids start at 1, the sentinel is never issued, exhaustion is a checked
   guard, issuance is deterministic and per-authority.
8. **Determinism discipline** (SIM-003/006): no randomness, no hidden
   mutable state beyond the documented counter, fixed check orders so the
   same invalid input always yields the same result, plain values so two
   runs with the same inputs produce bit-identical state.

## 3. Design

### 3.1 Files and layering

New: `include/barricade/world/objective_manager.hpp` +
`src/world/objective_manager.cpp`. The header includes
`objective_instance.hpp` (the instance, the transitions it delegates to,
the reason enum it appends), `ids.hpp`, `<array>`, `<cstddef>`,
`<cstdint>`, `<map>`, `<optional>`, `<type_traits>` (the §3.4 structural
asserts) — and **nothing else** (every directly-used standard header
spelled, the SIM-018 review's lesson).
Layering facts, made structural:

- `objective_manager.hpp` forward-declares `WorldState` only (the
  SIM-018 pattern): the manager header cannot name a blueprint,
  component, order or event type; the implementation TU takes
  `WorldState&` parameters and calls the instance layer.
- The dependency runs one way: `world_state.hpp` includes
  `objective_manager.hpp` (the world owns the manager); the manager
  header never includes `world_state.hpp`. Acyclic, as everywhere.
- No scoring, candidate, plan or action header is includable — the
  ticket's "keep objective storage separate from the logic that scores
  candidates" is an include-list fact, in the same register as SIM-018's
  AC4 argument.

### 3.2 `ObjectiveManager` — shape

```cpp
class ObjectiveManager {
public:
  // Non-copyable, non-movable (the WorldState/EntityRegistry precedent):
  // a copy would duplicate the issuance counter — see the notes below.
  ObjectiveManager(const ObjectiveManager &) = delete;
  ObjectiveManager &operator=(const ObjectiveManager &) = delete;
  ObjectiveManager(ObjectiveManager &&) = delete;
  ObjectiveManager &operator=(ObjectiveManager &&) = delete;

  // Insertion (D5)
  ObjectiveInsertResult insertObjective(WorldState &world, CharacterId owner,
                                        const ObjectiveDefinition &definition,
                                        const ObjectiveTarget &target,
                                        ObjectiveSource source,
                                        float priority, ObjectiveId &out);

  // Replacement (D6)
  ObjectiveReplaceResult replaceObjective(WorldState &world,
                                          ObjectiveId displaced,
                                          const ObjectiveDefinition &definition,
                                          const ObjectiveTarget &target,
                                          ObjectiveSource source,
                                          float priority, ObjectiveId &out);

  // Suspension (D7) — locate + delegate; slot retained
  ObjectiveHoldResult suspendObjective(WorldState &world, ObjectiveId id);
  ObjectiveHoldResult resumeObjective(WorldState &world, ObjectiveId id);

  // Removal (D8) — locate + delegate + erase (+ cascade postcondition)
  ObjectiveHoldResult completeObjective(WorldState &world, ObjectiveId id);
  ObjectiveHoldResult abandonObjective(WorldState &world, ObjectiveId id,
                                       ObjectiveAbandonReason reason);
  void purgeAgent(WorldState &world, CharacterId owner);

  // Queries (D9) — const, pure; the one world read is the D12
  // owner-liveness boundary check (the sketch below predates that
  // decision's implementation note — §7.2.1; the shipped signatures
  // carry `const WorldState &`)
  const ObjectiveSet *findSet(const WorldState &world, CharacterId owner) const noexcept;
  const ObjectiveEntry *find(const WorldState &world, ObjectiveId id) const noexcept;
  ObjectiveEntry *find(const WorldState &world, ObjectiveId id) noexcept;

private:
  std::map<CharacterId, ObjectiveSet> sets_;
  std::uint64_t nextId_ = 1;
};
```

Notes on the shape:

- **Method names mirror the lifecycle** (`suspendObjective` etc.). They
  coexist with the instance-layer free functions of the same name by
  signature and call syntax: every real call site is a member call
  (`mgr.suspendObjective(world, id)`), never an unqualified free call;
  the manager's implementation TU qualifies the delegated free calls.
  The pairing is documented in both headers: *manager wrapper = find +
  delegate + (erase + cascade)*.
- **`purgeAgent` is the one void operation** — it is reclaim, not a
  guarded transition; its per-objective endings are observable through
  the events it publishes and the queries it empties. It takes
  `WorldState&` because each ending is published through the
  instance-layer `abandonObjective` (the manager holds no world
  reference — D1), and it delegates to that transition **directly, not
  through the manager's own wrappers** (§3.9c — wrapper-driven cascades
  would promote mid-purge, and the wrappers could not see a dead
  owner's holdings at all).
- **Explicitly non-copyable and non-movable** (the `WorldState` /
  `EntityRegistry` precedent — all four special members deleted, not
  left implicit): the manager is held by value in `WorldState` and
  default-constructs to the empty state; a copied manager would
  duplicate the issuance counter, and two authorities issuing from one
  counter family is exactly the identity-confusion the typed-id design
  exists to prevent.
- **`find` is a scan** over sets (O(agents × 3)) — the manager does not
  maintain an id→owner index; at M2 scale a scan is honest, and an index
  would be a second source of truth to keep consistent. SIM-068's
  invariant checks benefit from the same single-source-of-truth shape.

### 3.3 Ownership: `WorldState` gains one member

`WorldState` gains `ObjectiveManager objectives_;` (declared after
`catalog_`, before `environment_` — construction order is irrelevant:
the manager is pure data plus a counter, and its methods take
`WorldState&` as a parameter) and the accessors
`objectives()` / `const objectives()`, matching the `catalog()` pattern.
The ownership doc in `world_state.hpp` gains one line in its category
list: *"per-agent objective holdings and `ObjectiveId` issuance →
`ObjectiveManager` (SIM-019)"*. Default construction stays the empty
world at epoch — unchanged.

Why the world and not the caller (D1, restated with the contract):
WorldState is "the single authoritative owner of simulation state …
nothing else in the library holds a second copy or a global reference".
Objective holdings are simulation state; a caller-held manager would be
a second, unowned copy — the shape the access contract exists to forbid.
The per-agent-component alternative is answered in §5.

### 3.4 Storage model: `ObjectiveEntry` and `ObjectiveSet`

```cpp
inline constexpr std::size_t kObjectiveSecondarySlotCount = 2;

enum class ObjectiveSlot { kPrimary, kSecondary };

struct ObjectiveEntry {
  ObjectiveInstance instance;   ///< the held instance, by value
  float priority = 0.0f;        ///< explicit importance (D3); manager-set
  ObjectiveSlot slot = ObjectiveSlot::kPrimary; ///< where it sits (always
                                ///< set explicitly at placement)
};

struct ObjectiveSet {
  std::optional<ObjectiveEntry> primary;
  std::array<std::optional<ObjectiveEntry>, kObjectiveSecondarySlotCount>
      secondaries;

  std::size_t heldCount() const noexcept;      ///< any status
  std::size_t eligibleCount() const noexcept;  ///< status == kActive
};
```

- **By value, always** (SIM-018's trivially-copyable guarantee): a
  holding is a value; queries hand out pointers into the manager's
  storage, never copies that could drift. `ObjectiveEntry` is asserted
  trivially copyable + aggregate (the SIM-017/018 structural asserts
  continue); `ObjectiveSet` is asserted aggregate.
- **`std::optional` per slot**: an empty slot is an empty slot — no
  sentinel instance, no garbage-id placeholder to police. (A default
  `ObjectiveInstance` carries an invalid id, which every transition would
  reject — optional makes "not held" unrepresentable-as-held instead.)
- **Secondaries in insertion order**: the first empty index wins on
  insert; nothing re-sorts. Storage order is a documented deterministic
  fact (§3.12), not semantics — semantics live in `priority` (decisions)
  and `slot` (standing).
- **The holding invariant**: every instance a set holds has a valid id
  and a **non-terminal** status (`kActive`/`kSuspended`). The manager
  maintains it structurally: entries enter only via a successful
  `startObjective` (active), and terminal wrappers erase on `kApplied`.
  Terminal instances are never held — they are ended events, not state.
- **Erase-on-empty**: when an agent's last holding leaves — a terminal
  wrapper's erase or `purgeAgent` — the manager erases the agent's map
  entry, so a set exists in storage only while it holds something.
  `findSet`'s contract is one sentence as a result: **null iff the
  agent is unknown, dead, or holds nothing visible**. The insertion path
  never default-constructs an entry for a doomed operation: the capacity
  check looks up, and the entry is created only when a placement
  succeeds.

### 3.5 Priority: explicit, finite, manager-side

AC2 reads: "Objective priorities are explicit." The design:

- Every holding carries its `priority` (D2). Queries return it
  (`ObjectiveEntry::priority`); nothing derives it at query time.
- Insertion/replacement take it as a **required parameter** — there is no
  silent default. Callers that want the definition's seed pass
  `definition.priorityDefault` explicitly; callers that want a player
  order to outrank generated goals pass what they mean. The manager never
  reads `priorityDefault` itself: seeds are for the first *scorer*
  (SIM-022), and a manager-side hidden read would make the effective
  priority implicit (against AC2) and pre-empt SIM-022's input policy.
- **Non-finite priorities are rejected** (`kInvalidPriority`, D5/D6's
  check order): the auto-promotion rule (D8b) is "highest priority, tie →
  lowest id" — a total order that NaN silently breaks (every comparison
  with NaN is false; "highest" would become an implementation artefact).
  Rejecting at the boundary keeps every stored priority in a totally
  ordered set, for all consumers, forever. The finiteness discipline is
  the validity rules' own (`isFinitePoint`, the geometry checks): finite
  means finite.
- Priority is **not** compared across agents (each agent's set is
  independent — multi-agent isolation is part of AC3's "unrelated
  objectives"); cross-agent importance is a group-system question
  (SIM-034/049), not a storage one.

### 3.6 Insertion rules

`insertObjective(world, owner, definition, target, source, priority, out)`:

**Check order (fixed; first failure wins; nothing is issued, placed or
published before the checks pass):**

1. **Owner** — `findCharacter` resolves a live character, else
   `kInvalidOwner`. First because `startObjective` validates owner first
   and because a character operation never acts on an invalid, stale or
   non-character token (`interpretOrder` precedent). Checked here too so
   a doomed insert consumes no id and touches no state.
2. **Capacity** — all three slots occupied → `kSlotsFull`. Checked
   before issuance: a full-set rejection consumes no id (pinned by a
   test: the next successful insert after a `kSlotsFull` gets the id the
   rejected one *would* have taken).
3. **Priority** — non-finite → `kInvalidPriority` (D3).
4. **Issuance** — mint `ObjectiveId` from the counter (D4); exhaustion →
   `kIdExhausted` (practically unreachable; the guard keeps the sentinel
   unallocatable for every input, the AgentCatalog/Blueprint shape).
5. **Creation** — `startObjective(world, inst, owner, id, definition,
   target, source)`; its rejections pass through
   (`kTargetKindMismatch`, `kTargetInvalid`; `kInvalidOwner`/
   `kInvalidId` cannot occur here — 1 and 4 already covered them). On
   failure `out` is untouched and **nothing is published** — the instance
   layer's quiet-rejection contract, inherited whole. The issued id is
   consumed (a documented gap, D4).
6. **Placement** — primary empty → primary; else first empty secondary
   (step 2 guarantees one exists). The entry is stored with the given
   priority, `slot` set to where it landed, and `out` receives the issued
   id. `ObjectiveStarted` was already published by `startObjective` —
   the manager adds no event (D11).

**What insertion does not do**: no eviction (a full set is a rejection —
§1.4 D5), no validity re-check (step 5's semantics check is creation's,
not a policy sweep), no promotion cascade (a new secondary never displaces
a held primary — that is replacement's job, D6), no type branching (the
rules are type-blind; SIM-017's extensibility criterion).

### 3.7 Replacement rules

`replaceObjective(world, displaced, definition, target, source, priority,
out)` — one agent supersedes one of its holdings:

**Check order:**

1. **Displaced** — `find(displaced)` locates a held entry, else
   `kUnknownObjective` (nothing changed).
2. **Owner** — a scope rule, not a check: the new objective belongs to
   the displaced entry's **owner** — replacement is the agent changing
   its mind, not a transfer between agents (§5). No separate liveness
   check is needed: under D9/D12's filtering a dead owner's holdings are
   invisible (step 1's `kUnknownObjective`), so a displaced that reaches
   this step always has a live owner — `ObjectiveReplaceResult`
   accordingly carries no `kInvalidOwner`.
3. **Priority** — finite, else `kInvalidPriority` (D3; no slots check —
   the displaced slot is about to be vacated).
4. **Issuance** — mint (D4); `kIdExhausted` guard.
5. **Creation** — `startObjective` with the displaced's owner;
   rejections pass through; `out` untouched; the displaced **survives**
   (make-before-break, below).
6. **Swap** — on success: `abandonObjective` (instance layer) on the
   displaced with **`kSuperseded`** (D10) — total, because the holding
   invariant guarantees a non-terminal status, and abandon is defined
   from both non-terminals (no failure path exists after step 5; the
   implementation carries this as an invariant comment, not a rollback
   branch) — then erase it, place the new entry **in the displaced
   slot**, `out` receives the new id, and the cascade postcondition runs
   (§3.9b — it can promote the new entry when the primary slot is
   empty).

**Make-before-break, and why it is the AC3 guarantee.** The new
instance is fully created, validated and published (`ObjectiveStarted`)
*before* the displaced is ended. Every failure mode — unknown id (a
dead owner's holding included: invisible per D12's filtering), bad
priority, kind mismatch, invalid target, exhaustion — occurs while the
displaced and every other holding are still exactly as they were. There is no operation sequence in which a failed replacement
destroys anything: AC3 ("replacing one objective does not corrupt
unrelated objectives") is not a property the tests discover, it is a
property the ordering makes unreachable. The test suite pins both sides:
failure leaves the whole set byte-identical; success leaves every slot
but the displaced one byte-identical (same ids, same priorities, same
statuses, same progress).

**Event order** (deterministic, documented): `ObjectiveStarted{new}` then
`ObjectiveAbandoned{displaced, kSuperseded}` — the successor exists
before the predecessor formally ends. Subscribers (SIM-029) read the
pair as one replacement; nothing else in the system can interleave.

**Slot semantics**: the new entry takes the displaced slot (primary
replacement → new primary; secondary replacement → new secondary) —
then the cascade postcondition applies (§3.9b): if the primary slot was
empty (the sanctioned all-suspended state), the new active entry is
promoted into it. Replacement itself never *empties* the set — the set
loses exactly one holding (the displaced) and gains exactly one (the
new) — but the slot the new entry ends in is decided by the invariant,
not solely by the displaced slot.

### 3.8 Suspension rules

`suspendObjective(world, id)` / `resumeObjective(world, id)`:

1. `find(id)` → `kUnknownObjective` if not held — a dead owner's
   holdings are invisible (D12's filtering; no separate dead-owner
   rejection exists). Nothing changed.
2. Delegate to the instance-layer transition on the stored instance:
   `kApplied` → `kApplied` (status changed; the instance layer published
   `ObjectiveSuspended`/`ObjectiveResumed`; the slot keeps its occupant,
   priority and position); `kWrongStatus` → `kWrongStatus` (e.g.
   resuming an active holding, suspending… cannot happen — suspended
   holdings resume, active ones suspend; the delegate's guard is the
   spec). `kInvalidInstance` cannot occur — the holding invariant
   guarantees a valid id — an invariant comment, not a branch:
   `ObjectiveHoldResult` deliberately carries no `kInvalidInstance`, and
   the wrapper's mapping stays total.
3. On `kApplied` for **resume** only: if the primary slot is empty, run
   the auto-promotion cascade (§3.9b) — see the rule below. Suspend
   never does (suspending only deactivates).

Rules pinned here:

- **Slot-retaining**: a suspended objective still occupies its slot
  (D7) — capacity is three *held* intentions; suspension does not make
  room, and the suspended objective is not orphaned into unindexed
  storage.
- **Eligibility-excluding**: suspended ⇒ not eligible (D9) — it is set
  aside, not pursuable. SIM-021's collection and SIM-023's candidate
  views filter on it.
- **Suspend never cascades; resume enforces the invariant**: suspending
  the primary promotes nothing — the slot stays occupied; an active
  secondary waits. The alternative (suspend → promote a secondary) would
  make an interruption cycle an implicit decision; SIM-018's AC2 fear
  ("an interruption cycle is never a hidden destruction path") reads
  here too: it is never a hidden *promotion* path either. Resume is the
  mirror and it is **not** cascade-free: resuming a holding while the
  primary slot is empty (the sanctioned all-suspended state, §3.9b)
  activates an eligible holding with nothing committed, so resume runs
  the cascade as a postcondition — under the maintained invariant the
  resumed entry is the only eligible holding when the cascade fires, so
  it promotes itself, but the rule is stated as the same cascade so it
  stays total. The interruption cycle (suspend-all → primary ends →
  resume-all) therefore lands on a consistent set.
- **No world reads**: suspension never re-checks validity (SIM-018 D4 —
  resume in particular never does; the sweep composes around it).

### 3.9 Removal rules

**(a) Terminal wrappers** — `completeObjective(world, id)` and
`abandonObjective(world, id, reason)`:

1. `find(id)` → `kUnknownObjective` (a dead owner's holdings are
   invisible — D12's filtering; no separate dead-owner rejection exists,
   and `ObjectiveHoldResult` carries no `kInvalidInstance`: the holding
   invariant guarantees a valid id — an invariant comment rather than a
   branch, keeping the wrapper's mapping total).
2. Delegate the instance transition (`completeObjective` from `kActive`
   only; `abandonObjective` from both non-terminals): `kWrongStatus`
   passes through and **the holding stays** (completing a suspended
   holding is rejected — SIM-018's semantic edge, inherited; the entry
   is not erased, because a rejected transition ends nothing).
3. On `kApplied`: erase the entry from its slot — and the agent's map
   entry if that was the last holding (§3.4's erase-on-empty) — then
   run the cascade postcondition (b). The ending was published by the
   instance layer (`ObjectiveCompleted` / `ObjectiveAbandoned{reason}`);
   the manager publishes nothing itself.

**(b) Auto-promotion cascade — a postcondition, not a trigger list.**
The rule: after any state-changing operation, **if the primary slot is
empty and an eligible holding exists, the best eligible secondary is
promoted**. Promotion picks among held secondaries with `status ==
kActive` the **highest priority**; ties break to the **lowest
`ObjectiveId`** (issuance order). The winner moves to the primary slot
(`slot` field updated; every other field — priority, progress, target,
definition — untouched); its vacated secondary slot stays empty (no
index shuffling — positions are stable facts, §3.12). If no secondary
is eligible (all suspended, or none held), the primary stays empty — a
set of only-suspended secondaries does not violate the invariant *"if
any eligible holding exists, the primary slot is occupied"* (§3.13
item 3).

The predicate can only become true through three operations: a
**terminal removal that empties the primary** (the case the cascade was
designed for); a **resume** that activates a holding while the primary
is empty (the sanctioned all-suspended state above — §3.8); or a
**replacement** that activates a holding in a secondary slot while the
primary is empty. Insertion auto-places into an empty primary first, and
suspension only deactivates — neither can violate the invariant — but
the manager runs the cascade uniformly after every state-changing
operation *that can empty the primary slot* rather than enumerating
triggers, so the invariant is a postcondition of the whole API, not of a
few paths. Suspension is the one state-changing operation that does not
run it (§3.8 step 3): it retains the slot, so the cascade's predicate
("primary empty ∧ eligible exists") can never become true through a
suspend — skipping it is behaviourally identical to running it, and the
two sentences agree on the outcome.

The cascade is a **removal rule, not a selection decision**: it fires
when the primary stands empty with something pursuable in hand, never on
scoring churn, so it cannot oscillate (SIM-023's hysteresis AC is
untouched — the selector still owns every *switching* decision, and can
always replace an auto-promoted primary). It publishes no event (D11):
slot standing is queryable state, and the ending that triggered it is
already recorded.

**(c) `purgeAgent(world, owner)`.** Abandons every held objective of
`owner` with `kExplicit` (slot order: primary, secondary[0],
secondary[1] — deterministic), then erases the agent's map entry. It
takes `WorldState&` because each ending is published through the
instance-layer `abandonObjective` (the manager holds no world reference,
D1) — and it delegates to that transition **directly, not through the
manager's own wrappers**: wrapper-driven cascades would promote a
secondary into the emptying primary slot mid-purge (breaking the
documented slot order), and for a dead owner the wrappers could not find
the holdings at all (D12's filtering). No owner-liveness check —
reclaiming a dead agent's set is the primary job (D12, D8c);
`findCharacter` on a dead owner would reject the very entries the purge
exists to reclaim. Events: one `ObjectiveAbandoned{objective, owner,
kExplicit}` per held objective — the record channel stays total (SIM-068's
invariant "every terminal instance was preceded by exactly one terminal
event" holds for purged objectives too). Unknown owner → no-op.
`kExplicit` rather than a dedicated death reason: vocabulary stays
minimal until a real death consumer arrives (§1.4 D8c, §5).

### 3.10 Storage separate from scoring — the ticket's fourth detail

Three structural guarantees, not promises:

1. **No scoring surface**: the manager's API has no score, weight,
   utility or comparison-beyond-promotion concept; nothing in its
   header can name a scoring type (include list, §3.1).
2. **The manager is not a candidate pool**: it holds *accepted*
   objectives only (capacity three per agent). SIM-021's candidate set —
   "active objectives and newly generated candidates" — is assembled
   from two sources the ticket keeps apart: the manager (via `findSet` +
   eligibility) and the generator's unaccepted candidates (SIM-020's
   own structure). Scoring can therefore weigh candidates the agent does
   not hold — which insertion-into-full-sets rejection (D5) makes
   necessary rather than incidental.
3. **Priority is committed importance, not a score**: the manager's
   `priority` is an explicit number (D3) used by *its own* rules
   (auto-promotion's total order). SIM-022's scores are per-candidate
   evaluations with factor breakdowns; if SIM-023 commits a candidate,
   it converts the decision into an explicit priority at insertion.
   Neither reads the other's numbers.

### 3.11 Queries: current and eligible

The ticket's fifth detail: "Provide queries for current and eligible
objectives."

- **Current** — `findSet(owner)`: the agent's whole holding (primary +
  secondaries) — **null iff the agent is unknown, dead (D12's
  filtering) or holds nothing visible** (§3.4's erase-on-empty makes
  "holds nothing" and "no entry" the same fact). `find(id)` (const and
  mutable): one holding by id, with its `slot` and `priority`; dead-owner
  holdings are invisible (consistent with `findSet`).
- **The mutable `find`'s trust boundary is narrow and explicit.** It is
  sanctioned for writes to **consumer-owned fields on the stored
  instance** — SIM-027's `progress` writes (SIM-018 D8: plain field, no
  mutator; the manager adds none). Writes to `id`, `owner`, `status`,
  `slot` or `priority` through it, or running an instance-layer
  transition directly on a stored instance, are **out of contract**: they
  bypass the manager's rules and void §3.13's invariants (a directly-
  terminated instance left held, a non-finite priority, a moved slot) —
  SIM-068 asserts those invariants against API-driven state changes and
  records this assumption. The boundary is a documented contract, not an
  enforced one: the manager cannot detect a rogue write through a pointer
  it handed out, and adding detection machinery would be its own
  subsystem — the honest guarantee is the contract plus the tests.
- **Pointer stability**: pointers into a set remain valid until that
  holding is erased, or the agent's entry is erased (erase-on-empty makes
  the second follow the first for the last holding) — documented, and the
  reason the manager erases via the slots it owns rather than handing out
  movable containers.
- **Eligible** — held ∧ `status == kActive` (D9; SIM-018 §5.1's
  reading). `ObjectiveSet::eligibleCount()` answers the count; per-entry
  eligibility is the public status field (no predicate API — the rule is
  one comparison, and a named function would hide it). Eligibility says
  nothing about *validity*: an eligible objective can have a dead target
  until the sweep (SIM-021) ends it through the wrappers — identification
  and ending stay separate (SIM-018 D4), and queries stay pure in the
  sense that matters (no mutation, no events, no *validity* reads — a
  query that consulted target validity would be a sweep in disguise, and
  would make query results depend on world state the manager was not
  asked to read); the one world read they perform is the D12 owner-
  liveness boundary check (`findCharacter`), a safety-posture check, not
  a validity read (§7.2.1).

### 3.12 Determinism

- **Issuance**: per-world monotonic counter from 1 (D4); each
  `WorldState` owns its own manager, so issuance is per-world by
  construction; gaps after failed starts are deterministic (the check
  order is fixed) and never reused.
- **Fixed check orders** (D5, D6, §3.8, §3.9): the same invalid input
  always yields the same result value, in the same order, with the same
  (non-)effects.
- **Auto-promotion's total order**: finite priorities (D3's
  finiteness guard) × unique ids (D4's issuance) make "highest
  priority, tie → lowest id" a total order — the cascade's winner is a
  function of the stored state, never of iteration or allocation order.
- **Storage order**: secondaries in insertion order; `std::map` keyed by
  `CharacterId` (ordered — any future iteration is deterministic by
  token); purge order is slot order. Queries return storage order.
- **No randomness, no clock reads** in the manager (the only time value
  on a holding is `startedAt`, written by `startObjective` from the
  world's deterministic clock).
- **Pure functions of state**: every operation is a function of
  (manager state, world state at call time, arguments) — same inputs →
  same resulting state, bit-identical, and the same event stream (the
  manager's events are exactly the instance layer's, in the fixed orders
  above).

### 3.13 Guarantees (checkable invariants)

The properties SIM-068 will assert and the tests pin now — holding for
every state change made **through the manager's API** (the mutable
`find`'s out-of-contract writes, §3.11, void them by assumption, and
SIM-068 records that assumption):

1. Every held instance has a valid id and a non-terminal status
   (§3.4's holding invariant).
2. At most one primary and at most two secondaries per agent; held ids
   are unique within a set (issuance is monotonic and never repeats).
3. If any eligible holding exists, the primary slot is occupied (D8b's
   postcondition — the cascade runs after every state-changing
   operation, so it is a property of the whole API, not of a few paths;
   §3.9b enumerates the only three ways the predicate can become true:
   terminal removal, resume, replacement).
4. No terminal instance is ever held: every wrapper's erase follows its
   `kApplied` (a rejected transition erases nothing).
5. Every event the manager's operations cause is published by the
   instance layer, in the documented order (§3.7's pair; §3.9's
   ending-then-cascade silence); the manager publishes no event of its
   own (D11).
6. Owner liveness: no operation can act on behalf of a dead or invalid
   owner — `insertObjective` reports `kInvalidOwner`; id-addressed
   operations see dead-owner holdings as `kUnknownObjective` (D12's
   filtering); queries return null. `purgeAgent` is the documented
   exception: reclaiming a dead owner's entries is its job. Stale
   entries are inert (generational tokens — a dead agent's
   `CharacterId` can never name a live character within the registry's
   documented capacity limits, §1.4 D12).
7. `ObjectiveEntry` is trivially copyable and an aggregate; holdings are
   stored by value; query pointers do not dangle within the documented
   stability window (§3.11).

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/objective_manager.hpp` | **New**: `ObjectiveSlot`, `ObjectiveEntry`, `ObjectiveSet`, the three result enums, `ObjectiveManager` |
| `src/world/objective_manager.cpp` | **New**: implementation |
| `include/barricade/world/objective_instance.hpp` | **Modified**: append `kSuperseded` to `ObjectiveAbandonReason` (D10) + doc touch-ups (the enum's "SIM-019's replacement rule will append" becomes present tense; `abandonObjective`'s doc names `kSuperseded` for replacement) |
| `include/barricade/world/world_state.hpp` | **Modified**: `objectives_` member + `objectives()` accessors + ownership-list line (§3.3) |
| `CMakeLists.txt` | **Modified**: `src/world/objective_manager.cpp` into `barricade_core` (after `objective_instance.cpp`) |
| `tests/test_objective_manager.cpp` | **New**: the suite (§6) |
| `tests/CMakeLists.txt` | **Modified**: new test file (after `test_objective_instances.cpp`) |
| `docs/systems/objectives.md` | **Modified**: "The manager: holdings and rules" section; update "What is deliberately absent", the determinism note ("id issuance order, manager iteration" — now answered), boundaries, references |
| `CONTEXT.md` | **Modified**: extend the Objective term with one sentence on manager-side standing (primary/secondary slots, explicit priority) — the manager vocabulary SIM-018 §4 reserved for this ticket; no new glossary term |

No `events.hpp` *shape* change (D10: the appended enum value rides the
existing `ObjectiveAbandoned` payload; no new payload/trait/`AnyEvent`
alternative) — a comment-only doc update to `ObjectiveAbandoned` was
needed once `kSuperseded` landed, recorded at §7.2.4. No `objective.hpp`
change. No editor change (out of scope, §1.5).

### 4.1 New API surface at a glance

```cpp
// objective_manager.hpp
enum class ObjectiveSlot { kPrimary, kSecondary };

struct ObjectiveEntry { ObjectiveInstance instance; float priority; ObjectiveSlot slot; };
struct ObjectiveSet {
  std::optional<ObjectiveEntry> primary;
  std::array<std::optional<ObjectiveEntry>, kObjectiveSecondarySlotCount> secondaries;
  std::size_t heldCount() const noexcept;
  std::size_t eligibleCount() const noexcept;
};

enum class ObjectiveInsertResult {
  kInserted, kInvalidOwner, kSlotsFull, kInvalidPriority, kIdExhausted,
  kTargetKindMismatch, kTargetInvalid,
};
enum class ObjectiveReplaceResult {
  kReplaced, kUnknownObjective, kInvalidPriority,
  kIdExhausted, kTargetKindMismatch, kTargetInvalid,
};
enum class ObjectiveHoldResult { kApplied, kWrongStatus, kUnknownObjective };

class ObjectiveManager { /* §3.2 */ };

// world_state.hpp
ObjectiveManager &objectives() noexcept;
const ObjectiveManager &objectives() const noexcept;

// objective_instance.hpp (append)
enum class ObjectiveAbandonReason {
  kExplicit, kTargetInvalid, kSuperseded,
};
```

Result enums: closed, success-first, the `OrderResult`/`PathResult`/
`ObjectiveStartResult` pattern; every rejection class names a fixed
check-order step (§3.6, §3.7), so the same bad input always reports the
same value.

### 4.2 `docs/systems/objectives.md` extension (outline)

A "The manager: holdings and rules" section after "Instances and
lifecycle": the holding/set shapes; issuance (counter from 1, per-world,
gaps); the four rule families (insertion order + auto-placement;
make-before-break replacement + `kSuperseded`; slot-retaining
suspension; terminal wrappers + auto-promotion + `purgeAgent`); queries
(current/eligible, eligibility = `kActive`); priority as committed
importance (explicit, finite, manager-side); what the manager does
*not* do (no scoring, no candidate pool, no sweep, no per-tick, no
promote/demote yet); the determinism paragraph completed (issuance and
iteration questions answered). "What is deliberately absent" loses
storage/minting/manager and gains the deferred list (§1.5's items that
stay absent). References gain the proposal, ticket #19, the new header
and test file.

## 5. Resolved questions

- **Why not store objectives as a per-agent entt component** (the shape
  `character.hpp`'s SIM-010 note anticipates — "goals (SIM-017+) … arrive
  as their own components")? Three reasons (D1): issuance is an
  authority and authorities are world-held (EntityRegistry, Blueprint,
  AgentCatalog) — a component would need a world-level counter anyway,
  splitting the ticket's one named unit (`ObjectiveManager`) into a
  component + a counter owner; WorldState's ownership contract asks for
  world-held categories; and cross-agent views (diagnostics, editor,
  SIM-049's group systems) are natural on a world-held map. The
  component's one real advantage — automatic cleanup at agent death — is
  covered by owner validation + `purgeAgent` (D8c/D12), with the editor's
  `removeAgent` (which destroys characters inside a live session) as the
  recorded future consumer. If a future ticket genuinely needs per-agent
  component storage (e.g. SIM-049's shared tasks), the manager can
  delegate then; building it now is pre-empting a consumer that does not
  exist.
- **Why is priority manager-side and not an instance field?** The
  instance struct is final-shaped (SIM-018 §5.1 — "no field is expected
  to move"); priority is *committed* importance — a property of the
  agent's holding, not of the instance's existence — and the definition's
  seed stays a seed (SIM-017 D8: validation and real semantics land with
  the first consumer that uses them; the first *scorer* is SIM-022).
- **Why auto-promotion at all — isn't "which objective to pursue"
  SIM-023's job?** SIM-023 owns *selection among candidates* and every
  *switching* decision (hysteresis, replacement thresholds). Auto-
  promotion is narrower: it fires only when the primary stands empty
  with something pursuable in hand — a commitment **ended** (primary
  slot emptied), or a suspended holding **resumed** into an empty
  primary (§3.9b) — and it maintains the storage invariant "an agent
  holding pursuable intentions is committed to the most important one"
  — so no consumer (SIM-021's collection, SIM-025's planning, the editor's
  read-out) has to special-case "primary empty but secondaries active".
  It cannot oscillate (it fires on structural changes — removal, resume,
  replacement — never on scoring), and SIM-023 can always replace an
  auto-promoted primary. If SIM-023's design turns out to want the
  empty-primary state as a decision input, the cascade is one private
  helper to disable — a recorded, localised decision, not a discovery.
- **Why no explicit promote/demote API?** First-consumer rule (the same
  one SIM-018 applied to the progress mutator): no caller exists today,
  and SIM-023's shape (promote-with-demotion vs replace vs insert-and-
  settle) is not yet designed — a guessed operation would be a guess
  about SIM-023's internals. The seam is recorded for SIM-023 (§5.1).
- **Why does `purgeAgent` ship with no caller in scope, when
  promote/demote was deferred for exactly that reason?** The
  first-consumer rule is about not guessing a consumer's *shape*; the
  two cases differ on every axis that matters. (1) The ticket's "define
  … removal rules" plausibly covers it — a manager that defines removal
  rules but leaves "what happens to a dead agent's holdings" unaddressed
  is incomplete on its own terms. (2) A concrete destruction path exists
  in the library today: the editor's `SimSession::removeAgent` destroys
  characters inside a live session (§1.4 D12) — when the editor exposes
  objectives, that path needs the purge; it is a recorded consumer, not
  an invented one. (3) Unlike promote/demote — whose shape depends on
  SIM-023's undecided internals — `purgeAgent`'s shape has no degrees
  of freedom: abandon-with-reason + erase the entry is forced by the
  rule it implements; there is nothing to guess wrong. (4) D1's rejected
  component alternative explicitly leans on `purgeAgent` to cover the
  death-cleanup advantage components offer for free; deferring it would
  weaken the argument for the chosen design. And the cost of having it
  is ~10 tested lines that stay inert until called — while discovering
  later that dead-owner entries need a reclaim path would mean a manager
  change in a ticket that may not be about objective storage at all.
- **Why not event-driven auto-purge (subscribe to `EntityDestroyed`)?**
  `EntityDestroyed` carries an `EntityId`; the manager's storage is keyed
  by `CharacterId`, and downcasting is not supported (identity upcasts
  one way only) — the handler would scan-and-compare via upcast, for a
  delivery that arrives a resolution later (the stale window owner
  validation already covers). Explicit `purgeAgent` + validation gives
  the same correctness with none of the wiring, and keeps the manager
  event-subscription-free (it publishes, via delegation, but never
  subscribes).
- **Why `kExplicit` for purge and not a new `kOwnerDestroyed`?**
  Vocabulary discipline (SIM-018 D7's own rule): append when the first
  consumer demands it. Today's only concrete destruction path that could
  hold objectives is the editor's `removeAgent` — and when the editor
  exposes objectives, `kExplicit` ("the holder ended it deliberately")
  is honest for a system-ordered purge; a dedicated death reason can be
  appended when a true in-sim death path (SIM-039+) lands and proves
  `kExplicit` insufficient.
- **Why is replacement make-before-break (start, then abandon)?**
  Because AC3 must be unreachable-by-construction, not tested-into-
  existence: if the displaced were abandoned first, every failure mode
  after that point (there are none today — but a future validation step
  could add one) would destroy the displaced while the new objective
  does not exist. Start-first inverts the risk: failures happen while
  nothing is at stake (§3.7).
- **Why does the manager not evict the lowest-priority holding when
  full?** The ticket names insertion and replacement as separate rules;
  eviction-on-insert would hide a loss decision inside a call the caller
  believes is additive, and would pre-empt SIM-023 (the ticket that owns
  "when does something get dropped"). `kSlotsFull` is honest: the caller
  explicitly chooses replacement when it wants displacement.
- **Why must `priority` be a required parameter rather than defaulting
  to `definition.priorityDefault`?** AC2 says priorities are *explicit*;
  a defaulted parameter would make the seed the de facto priority at
  every call site that omits it — implicit again, and it would freeze
  SIM-017's "seed" billing into manager policy before SIM-022 (the
  first scorer) exists to argue about it. Callers pass what they mean;
  the seed is one identifier away when wanted.
- **Is the manager's storage order (insertion-order secondaries) a
  semantic promise?** No — it is a *determinism* fact (§3.12: queries
  return storage order; iteration is reproducible). Semantics live in
  `slot` (standing) and `priority` (importance). Consumers must not rely
  on secondary[0] vs secondary[1] meaning anything but "earlier".

### 5.1 Notes for downstream tickets

- **SIM-020 (generation)**: generated objectives enter through
  `insertObjective(..., source = kInternal, priority = <explicit>)` —
  the manager never seeds from the definition (D3). Dedup (SIM-020's
  requirement) compares against `findSet` holdings; payloads stay
  `operator==`-free until SIM-020 adds them there if dedup wants.
  Unaccepted candidates stay outside the manager (§3.10) — capacity is
  for held intentions, and a full set rejecting generation is correct
  behaviour, not a failure.
- **SIM-021 (candidates)**: the collection half is `findSet` +
  eligibility (`status == kActive`); the sweep half composes
  `checkObjectiveValidity` per held instance → `abandonObjective(id,
  kTargetInvalid)` through the manager's wrappers (erase + cascade come
  free). "Invalid candidates are excluded or explicitly marked": the
  validity enum marks, the manager's wrappers exclude.
- **SIM-022 (utility)**: scores candidates; reads `priority` only if it
  wants committed importance as an input — a SIM-022 decision (the field
  is inspectable, like SIM-018's `progress` was). Factor breakdowns stay
  in the evaluator; the manager stores no scores (§3.10).
- **SIM-023 (decision selection)**: switching = `replaceObjective`
  (make-before-break; the displaced's `kSuperseded` event is the
  switch's record). "Sufficiently important new objective can replace an
  existing one" maps 1:1. Hysteresis is selector-side state, not
  manager state. **The deferred promote/demote question lands here**: if
  selecting an already-held secondary needs a slot move without
  abandoning the current primary, SIM-023 is the first consumer — decide
  the operation's shape then (§1.5). Auto-promotion (D8b) means the
  selector rarely faces an empty primary; it can always replace an
  auto-promoted entry.
- **SIM-026/027 (plan management/execution)**: interruption suspends
  held objectives through the wrappers (slot-retaining; suspend never
  cascades — D7), and resuming through the wrappers enforces the primary
  invariant (§3.8) — the full interruption cycle (suspend-all → primary
  ends → resume-all) needs no special handling by the planner; the
  manager lands it on a consistent set. The plan-failure path for
  `kTransient` objectives ends them through `abandonObjective` with the
  reason value SIM-018 reserved for it (appended then, per D7's rule). The executor writes `progress`
  through the **mutable `find`** (SIM-018 D8's first consumer) and
  reports completion through the manager's `completeObjective` wrapper
  (erase + cascade included — the executor never erases itself).
- **SIM-028 (integration)**: **correction to SIM-018 §5.1** — with the
  manager now landed, `interpretOrder`'s body becomes
  `insertObjective(..., source = kPlayer, priority = <explicit>)`,
  *not* a bare `startObjective` (a bare start would create an instance
  nobody holds — invisible to every M2 consumer and to the editor).
  Signature untouched. SIM-028 must decide how insertion's rejections
  map onto `OrderResult`: the target validations (character exists, room
  reachable) coincide with checks the interpreter already performs, but
  `kSlotsFull` — a full set is a normal state this design creates — and
  `kIdExhausted` have no existing mapping; a new value or a documented
  collapse is SIM-028's call, recorded here so it is a decision, not a
  discovery.
- **SIM-029 (diagnostics)**: the structured record is the instance
  layer's five events (now including `kSuperseded`); slot standing is
  queryable state (`ObjectiveEntry::slot`), diffed or rendered on
  demand. No manager events exist (D11) — diagnostics read queries +
  the event stream.
- **SIM-039/043 (threats) / SIM-049 (cooperation) / SIM-061
  (scenarios)**: owner is `CharacterId`; widening is the first-consumer
  change (SIM-018 §5.1, unchanged). SIM-049's shared-task
  representations are a new concern, not a manager extension — the
  manager's per-agent sets are the individual-agency substrate it builds
  on.
- **Blueprint editor**: the exposure seam is `world.objectives()` +
  the queries (an agent's current/eligible objectives, per-slot
  standing, priority). Nothing fires today (no in-sim producer — SIM-028
  is first); the editor's turn-log subscription list would gain the
  existing objective events when that lands. Recorded so the seam is a
  plan, not a discovery.
- **SIM-068 (invariant checks)**: §3.13's seven invariants are the
  checklist; the manager keeps every one structurally or through a
  wrapper, and the test suite (§6) pins each.

## 6. Verification

Test suite `tests/test_objective_manager.cpp` (tagged `[objective]`,
the SIM-018 fixture shape: `SimHarness` + `EventRecorder`, two rooms +
door + compiled environment + two spawned characters), cases:

1. **Insertion places and publishes** — first insert → primary (event:
   one `ObjectiveStarted`); next two → secondaries in order; the fourth
   → `kSlotsFull` with nothing changed (no event, no id consumed: the
   next successful insert takes the id the rejected one would have);
   `out` receives the issued id; issued ids start at 1 and ascend.
2. **Insertion rejections, in the fixed order** — invalid/foreign/
   non-character owner → `kInvalidOwner` (also when slots are full —
   owner wins, order pinned); full set + NaN priority → `kSlotsFull`
   (capacity checked before priority — the same order pinned); NaN / ±inf
   priority → `kInvalidPriority`; kind mismatch and invalid target (dead
   follow entity, missing room, malformed geometry) pass through
   `startObjective`'s values; every rejection: `out` untouched, zero
   events, set unchanged. A rejection **after** issuance (invalid target)
   consumes its id: the next successful insert skips the gap (D4 — the
   counter advances, ids are never reused).
3. **Priority is explicit and finite-guarded** — the stored priority is
   the passed value even when it differs from `definition.priorityDefault`
   (the manager never reads the seed); a full range of finite priorities
   stores bit-identically.
4. **Replacement** — replace primary: new in primary, displaced
   abandoned with `kSuperseded`, event order `Started` → `Abandoned`;
   replace secondary: only that slot changes; replace a suspended
   holding: allowed; failure cases (unknown id — including a **dead
   owner's** holding, invisible per D12 → `kUnknownObjective`, bad
   priority, invalid target) leave the **whole set** unchanged (AC3,
   failure side); success leaves every other slot unchanged (AC3,
   success side — same ids, priorities, statuses, progress). Replace a
   suspended secondary **while the primary is empty** (the sanctioned
   all-suspended state): the new entry ends in the **primary** slot —
   the cascade postcondition (§3.9b), not the displaced slot.
5. **Suspension and resume** — suspend held → `kSuspended`, slot and
   priority retained, `eligibleCount` drops, `ObjectiveSuspended`
   published; resume → `kActive`, `ObjectiveResumed`, progress untouched
   (instance-layer contract, inherited); suspend/resume unknown id →
   `kUnknownObjective`; suspending the primary promotes nothing (an
   active secondary stays secondary). **Resume with an empty primary
   promotes** (§3.8): suspend all three → abandon the primary
   (cascade finds nothing eligible; primary stays empty, sanctioned) →
   resume one → it is promoted to the primary slot; the full
   interruption cycle (suspend-all → primary ends → resume-all) leaves
   invariant 3 holding after every step.
6. **Terminals erase and cascade** — complete the primary with two
   active secondaries → `ObjectiveCompleted`, entry erased, the
   higher-priority secondary auto-promoted (fields intact, `slot` =
   primary), no promotion event; tie → lowest id wins (pinned with equal
   priorities, including the **−0.0/0.0 sign pair** — IEEE equality puts
   them in the tie-break, so the id decides); suspended secondaries never
   promote (all-suspended → primary stays empty); complete from
   suspended → `kWrongStatus`, holding stays; abandon wrappers behave
   identically with their reason; unknown-id terminals →
   `kUnknownObjective`; after the primary's completion leaves the set
   empty, `findSet` → null (erase-on-empty, §3.4).
7. **Multi-agent isolation** — two characters hold independent sets:
   one agent's insert/replace/complete/purge never touches the other's
   holdings (ids, slots, priorities, event payloads' owner field);
   `findSet` for an agent that never held → null, and — after its last
   holding leaves — null again (the entry is erased, §3.4's
   erase-on-empty: "holds nothing" and "no entry" are one fact).
8. **`purgeAgent`** — purges all holdings with `kExplicit` (event count
   = held count, owner field correct, slot order); set gone (`findSet`
   null, `find` null); purge works on a **dead** owner (character
   destroyed first — the editor's `removeAgent` shape); purge of an
   unknown owner is a no-op (zero events).
9. **Queries** — `find` by id (const + mutable: writing `progress`
   through the mutable form is visible via the const form — the SIM-027
   path); dead-owner holdings invisible to `find`/`findSet`;
   `heldCount`/`eligibleCount` over mixed statuses; eligibility =
   held ∧ `kActive` pinned explicitly. **Pointer stability** (§3.11):
   a `find` pointer survives unrelated operations (another agent's
   insert — the std::map node-stability case) and dies when its holding
   is erased.
10. **Determinism and plain values** — the same operation sequence on
    two worlds yields bit-identical state (ids, slots, priorities,
    statuses, progress) and identical event streams; `ObjectiveEntry`
    trivially-copyable + aggregate asserts; a copied entry is
    independent; the manager default-constructs empty; ids are never
    reused after a purge (the counter does not rewind).

Verification commands (the established pattern):

```
cmake --build /tmp/barricade-build --target barricade_tests -j8 \
  && /tmp/barricade-build/tests/barricade_tests
```

plus the `[objective]` filter and an ASan/UBSan pass
(`-fsanitize=address,undefined -fno-sanitize-recover=all`, tools off)
before completion. Existing suites must stay green — the `objective_
instance.hpp` touch is an enum append (SIM-018's tests use specific
reason values, not exhaustive iteration) and the `world_state.hpp`
touch is additive.
## 7. Implementation record

Shipped as designed (§1–§6), with three implementation-level deviations
(§7.2) and review-round fixes (§7.3).

### 7.1 Files

- `include/barricade/world/objective_manager.hpp` — new; `ObjectiveSlot`,
  `ObjectiveEntry`, `ObjectiveSet` (with `heldCount`/`eligibleCount`),
  the three result enums and `ObjectiveManager`, plus the SIM-017/018
  structural asserts (`is_trivially_copyable_v`, `is_aggregate_v`, and
  the four non-copyable/non-movable asserts on the manager).
- `src/world/objective_manager.cpp` — new; the rules implementation.
  Delegated free calls are qualified (`barricade::…`): inside a member,
  the class scope hides the namespace-scope functions of the same name
  (§3.2's note).
- `include/barricade/world/objective_instance.hpp` — appended
  `kSuperseded` to `ObjectiveAbandonReason` (D10) + the two sanctioned
  doc touch-ups (§4's file table) + two stale cross-reference fixes
  (§7.2.4).
- `include/barricade/world/world_state.hpp` +
  `src/world/world_state.cpp` — the `objectives_` member (declared after
  `catalog_`, before `environment_`, §3.3), the `objectives()` accessors
  and the ownership-list line.
- `include/barricade/world/events.hpp` — **comment-only** fix to the
  `ObjectiveAbandoned` doc (the "once SIM-019/026 append" sentence now
  that `kSuperseded` has landed); no payload/trait/`AnyEvent` change —
  D10's "no events.hpp change" was about shape and stays intact.
- `CMakeLists.txt` — `src/world/objective_manager.cpp` into
  `barricade_core` (after `objective_instance.cpp`).
- `tests/test_objective_manager.cpp` — new; 10 `TEST_CASE`s tagged
  `"[objective]"` mirroring §6's ten cases, SimHarness + EventRecorder
  fixture (the instance suite's two-rooms-with-door shape, no movement
  system — the manager moves nothing).
- `tests/CMakeLists.txt` — one line after `test_objective_instances.cpp`.
- `docs/systems/objectives.md` — extended with "The manager: holdings
  and rules" (§4.2's outline shipped: holdings/slots, issuance, the four
  rule families + auto-promotion, queries, priority, storage-vs-scoring,
  the no-events ruling); "What is deliberately absent", Determinism,
  Boundaries and References reconciled; the Events section's
  abandon-reason sentence updated for `kSuperseded`.
- `CONTEXT.md` — the Objective term extended with one sentence on
  manager-side standing (§4's file table: no new glossary term).
- `include/barricade/world/objective.hpp` — **unchanged** (D1).

### 7.2 Deviations from the proposal text

1. **The queries take `const WorldState&` as their first parameter**
   (§3.2's sketch omitted it). D12's dead-owner filtering needs
   `findCharacter(world, owner)`, and the manager holds no world
   reference (D1) — so the state must arrive as a parameter, exactly as
   the access contract requires everywhere. The sketch's "const, pure,
   no world reads" claim is preserved in its intended sense: the one
   world read is the owner-liveness boundary check, never a validity
   sweep (§3.11's anti-sweep argument stands). `findSet`/`find` signatures:
   `findSet(const WorldState&, CharacterId)`, `find(const WorldState&,
   ObjectiveId)` (const + mutable).
2. **The header's include list spells `<type_traits>`** (the structural
   asserts need it) — §3.1's list had it omitted, the same gap SIM-018's
   §7.2(2) recorded for its own asserts.
3. **`ObjectiveManager() = default;` is explicit.** Deleting the four
   copy/move special members suppresses the implicit default
   constructor, and `WorldState` default-constructs its members — the
   explicit `= default` (the `EntityRegistry` precedent) keeps the empty
   state constructible. Mechanical necessity, not a design choice.
4. **Two stale cross-references fixed beyond the sanctioned doc
   touch-ups**: `objective_instance.hpp`'s "deliberately not checked"
   list pointed owner-objective compatibility at "SIM-019's insertion
   rules" — the implemented insertion rules are type-blind and check no
   such compatibility (the pointer now says so); `events.hpp`'s
   `ObjectiveAbandoned` doc said "once SIM-019/026 append their reason
   values" — `kSuperseded` has landed, so the sentence now names it
   (comment-only; see §7.1).

### 7.3 Review rounds

Two independent reviews ran against the implementation (both read-only;
neither modified the repo).

**Round 1 — code review** (verdict: **sound-with-fixes**). D1–D12
conformance verified rule-by-rule against the code (§3.6 check order,
§3.7 make-before-break + slot semantics, §3.8 suspension, §3.9
removal/cascade/purge, §3.4 storage/erase-on-empty, §3.5 priority, D9
queries, D12 dead=invisible); all seven §3.13 invariants confirmed
structurally enforced or correctly maintained (no invariant-violating
operation sequence found through the public API); `-Wall -Wextra`
clean; house style consistent with the instance layer. **No BLOCKER or
MAJOR code defect.** Findings, all fixed:

- **M1 — the binding spec contradicted the shipped query API.** D9 /
  §2 rule 5 / §3.11 said queries "read no world state", and the §3.2
  sketch omitted the `const WorldState&` parameter — but D12's
  dead-owner filtering is unimplementable without that one liveness
  read. The implementation resolved the spec contradiction correctly;
  the spec text was amended (D9, §2 rule 5, §3.11, §3.2 sketch) and the
  resolution recorded at §7.2.1. (The reviewer's own assessment: the
  deviation is "coherent, documented, and acceptable — the only viable
  resolution".)
- **M2 — a vacuous-pass hole in the replacement event-order test.**
  `firstPositionOf` returns `-1` for an absent type, so the
  `Started < Abandoned` check passed (`-1 < 0`) even if the `Started`
  publication were dropped. Fixed: the `Started` side is now hard-pinned
  (size `1`, the new id, the owner) before the order comparison.
- **M3 — the determinism case was weaker than §6 case 10.** It compared
  event streams *per type* (missing a different global interleaving) and
  its only progress write sat on a purged owner's entry (so "progress"
  bit-identity was vacuous). Fixed: a delivery-order `eventDigest`
  (variant index + objective + owner + reason, compared as one sequence)
  replaces the per-type lists, and a progress write now lands on a
  *surviving* entry (`b2`) that the final snapshot compares.
- **M4 — §6 case 2's "non-character owner" was untested.** Added the
  bare-entity case (a live non-character entity's raw bits reinterpreted
  as a `CharacterId` → `kInvalidOwner`), mirroring the instance suite's
  own pin one layer down.
- **N1–N5** (all fixed): the §4 file table's "no `events.hpp` change"
  line now notes the comment-only doc update (§7.2.4); the
  `ObjectiveSet` aggregate assert message no longer overstates ("no
  behaviour" → "the only member functions are pure slot queries"); the
  §3.9b "uniform cascade" vs §3.8 "suspend never does" tension is
  resolved in the spec text (suspend retains the slot, so it cannot
  falsify the cascade's antecedent — the two sentences agree on the
  outcome) and mirrored in the header; §3.1's include list now spells
  `<type_traits>`; the three query methods carry per-method `\param`
  tags.

**Round 2 — adversarial bug hunt** (verdict: **no real bugs**; high
confidence). A line-by-line spec diff, four hand-built probe programs
(26 edge scenarios) and a deterministic fuzzer (~400,000 randomized
operations across 400+ seeds, checking the holding invariant, slot/owner
consistency, `find`↔storage agreement, capacity, invariant 3, id
uniqueness + strict monotonicity, dead-owner invisibility, per-op event
counts, replace event order and purge event count after *every*
operation), all clean — including under ASan+UBSan. Every suspected
deviation turned out to be either already-handled or a bug in the probe.
The hunt's value was its **mutation-style gap list**: behaviours the
shipped code handles correctly but the suite would not catch if they
regressed. The three highest-value gaps are now pinned as regression
tests (tagged "bug-hunt pin"):

- **Cascade tie-break is by id, not slot order** — the lower-id eligible
  secondary in the *later* slot wins (a "first-slot-wins" or "no id
  comparison" mutant previously passed the suite).
- **Capacity counts *held*, not *eligible*** — suspending a holding
  drops `eligibleCount` but not `heldCount`, so the fourth insert is
  still refused (an "eligible-only capacity" mutant previously passed).
- **Resume into an *occupied* primary promotes nothing** — the complement
  of the empty-primary resume test (a "resume always promotes" mutant
  previously passed).

The hunt also confirmed correct (and worth recording so they are not
re-chased): the `runCascade` comparison chain incl. the `-0.0`/`0.0`
pair; `(void)abandoned` in `replaceObjective` (total from any
non-terminal, no rollback branch needed); `eraseHolding`'s
erase-on-empty-vs-cascade branch across every slot combination;
`HoldingRef` lifetime (no map mutation between locate and last use —
`publish` only enqueues); the sanctioned all-suspended/empty-primary
state; generational slot reuse after destroy+respawn; and id consumption
by a *failed replace* (consistent with D4's documented gap). Two
suggestions for future tickets: SIM-068 should assert §3.13's invariants
against API-driven sequences (the fuzzer is a prototype), and `kIdExhausted`
is testable only via an injection hook (private `nextId_`) — otherwise
leave it reasoned-unreachable (the guard is double-safed).
