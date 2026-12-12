# Implementation Proposal — SIM-014: Implement character knowledge base

| | |
|---|---|
| **Ticket** | [#14 — SIM-014](https://github.com/ajare/barricade/issues/14) |
| **Milestone** | M1 — Core simulation |
| **Status** | Implemented (decisions R1–R7 on record from design discussion; D1–D4 adopted as recommended during implementation — D1 destroy-invalidation, D2 30 s default window, D3 install-once semantics, D4 unbounded log — pending final sign-off). See docs/systems/knowledge.md. |
| **Depends on** | SIM-013 (#13, basic perception) ✅, SIM-010 (#10, character runtime state) ✅ |
| **Blocks** | #15 (SIM-015, basic player movement orders), #16 (SIM-016, turn and time resolution), and every downstream ticket that consumes agent knowledge: #20, #25, #33, #41 (threat knowledge), #47 (communication) |

## 1. Scope

Ticket purpose, verbatim:

> Give every character an independent record of what they have observed.

Ticket implementation details, verbatim:

> - Implement `KnowledgeBase` and initial `Observation` storage.
> - Track known room information, known entities and last-known positions.
> - Update knowledge from observations, not direct world-state inspection.
> - Establish timestamps and a basic method for ageing or invalidating
>   stale information.
> - Keep the distinction between authoritative world truth and an agent's
>   knowledge explicit.

Acceptance criteria, verbatim:

> - Characters maintain independent knowledge.
> - Observations update only the observing character's knowledge.
> - Characters do not automatically know about undetected entities.
> - Last-known positions can become stale without changing authoritative
>   entity positions.

### 1.1 Terminology used in this proposal

- **Knowledge** (new `CONTEXT.md` term, §4.1): an agent's own record of
  what its perception has observed — known entities, last-known positions
  and known rooms. Knowledge is per-agent belief, never authoritative
  truth; every entry carries the time of the observation that produced it
  and can become stale.
- **KnowledgeBase** (this proposal, implementation term): the runtime
  component holding one agent's knowledge. Not a domain term; the domain
  term is *Knowledge*.
- **KnownEntity** (this proposal, implementation term): one fact-belief
  about one entity — the latest snapshot observation of it. Not a domain
  term.
- **KnowledgeFact** (this proposal, implementation term): the closed enum
  of fact kinds an agent holds about another entity (`kPosition`,
  `kRoom`). It is a **policy key**, not a storage key (§3.2). Not a domain
  term.
- **Staleness window** (this proposal, implementation term): the duration
  after which a fact kind's knowledge counts as stale. Windows are
  per-fact-kind constants defaulting to `kKnowledgeStaleDuration`;
  staleness itself is derived, never stored (§3.3).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| `KnowledgeBase` + initial `Observation` storage | `KnowledgeBase` component with the append-only `observations` log (R7) — §3.1 |
| Known room information, known entities, last-known positions | `knownRooms` set + `known` map + `KnownEntity` fields — §3.1 |
| Update knowledge from observations, not world-state inspection | The handler is a pure payload→component transform; it never reads authoritative state (R4) — §3.4 |
| Timestamps + basic ageing/invalidation | `lastObserved` + per-fact-kind window table + `factIsStale`/`entryIsStale` + the `updateKnowledge` prune task (R5) — §3.3, §3.6 |
| Authoritative truth vs agent knowledge, explicit | Component separation from `AgentState`; no query ever falls back to world state — §3.1, §3.5 |
| AC: independent knowledge | One component per agent; isolation pinned by test — §6 |
| AC: observations update only the observer | The handler routes by `observation.observer`, writes one component — §3.4 |
| AC: no automatic knowledge of undetected entities | Only `ObservationMade` creates entries; tested via room and line-of-sight gates — §6 |
| AC: stale last-known positions, authoritative positions unchanged | Staleness is derived from the entry's own timestamp; nothing in the path writes `AgentState` — §3.3 |

### 1.3 Decisions on record (design discussion)

- **R1 — Knowledge lives on a per-agent runtime component, attached at
  spawn.** `KnowledgeBase` is an entt component alongside `CharacterState`,
  `MovementState` and `Senses`, attached by `spawnCharacter`, always
  present, never detached — the SIM-013 R3 precedent. Knowledge is
  agent-level from day one: the component is keyed by `EntityId` inside,
  so SIM-039 threats attach their own without any schema change. The
  component is structurally separate from `AgentState`: belief versus
  authoritative truth, made physical (architectural principle 5).
- **R2 — One world-level subscriber; agents never subscribe to the bus.**
  `installKnowledge(world)` registers a single `ObservationMade` handler
  that routes each record to the component named by its `observer`. Not
  per-agent subscriptions, for four reasons: (a) agents are inert data —
  there is no agent object with a lifecycle that could own a subscription
  (principle 4: state is inert, behaviour lives in systems); (b) the bus
  has no unsubscribe API (event_bus.hpp), so per-agent handlers would
  dangle after the agent's destruction; (c) delivery is by type — N agent
  handlers would each filter the same stream, O(N) dispatch for the same
  selectivity; (d) it keeps the non-omniscience boundary structural: one
  code path converts events into belief, and only into the component the
  record names.
- **R3 — Typed last-known-state records; one slot per entity; atomic
  whole-record overwrite (last-wins).** `KnownEntity` is a struct with
  named fields (`lastKnownPosition`, `lastKnownRoom`, `lastObserved`,
  `confidence`), held in a `std::map<EntityId, KnownEntity>`. An update
  overwrites the whole record in one assignment. Rejected alternative: a
  per-entity map from fact name (string or enum) to value. The map shape
  only pays for itself with independent per-key updates — and that is
  exactly the case that breaks snapshot consistency (torn state: a fresh
  position under an old timestamp, a belief that never existed). The
  observation pipeline always delivers complete records (SIM-013 R5), so
  there is no partial-update case to serve; string keys additionally
  reintroduce runtime key typos into a codebase whose id domains exist so
  mix-ups "cannot compile", and enum-keyed variants leave the key→type
  link as convention. There is deliberately **no contradiction
  detection**: one slot per entity plus time-ordered delivery (the bus is
  a single append-only queue; simulation time never runs backwards) makes
  last-delivered == most-recent, so conflicting beliefs can never coexist.
- **R4 — Updates are payload-only and monotonicity-guarded.** The handler
  is a pure payload→component transform: it reads nothing from the world
  state — every field it writes comes from the `Observation` record. This
  is the ticket's "from observations, not direct world-state inspection"
  made structural. The belief slot is written only when
  `obs.time >= existing.lastObserved` (or the slot is empty): the real
  pipeline cannot produce out-of-order records, but the guard makes the
  component fail-safe against seam-injected older records (the posture
  SIM-013 took on non-finite positions) and idempotent for re-emitted
  duplicates (equal timestamps are admitted; the slot's value does not
  change). The append-only log is exempt from the guard — it records what
  the channel delivered, not what the agent believes.
- **R5 — Staleness is derived, never stored.** Each entry carries one
  timestamp (`lastObserved`: the instant the snapshot was true). A fact is
  stale when `now − lastObserved` exceeds that fact kind's **staleness
  window** — a per-fact-kind constant from `kFactStaleDurations`, every
  entry defaulting to `kKnowledgeStaleDuration`. Windows are customisable
  per fact kind; the table is the seam. Staleness is computed at query and
  prune time and never fed back into the record. Per-record TTL fields on
  `Observation` were rejected: staleness is a relationship between a
  record and *now*, not a property of the record; perception/knowledge
  separation says reliability policy is knowledge's business; and derived
  windows let consumers compare age against whatever threshold fits.
  Per-fact timestamps were rejected with the same atomicity argument as
  R3: facts in one entry were jointly true at one instant; per-fact
  windows over a shared timestamp give custom ageing without torn state.
- **R6 — `KnowledgeFact` is a closed enum serving as the policy key.**
  `{ kPosition, kRoom }` + `kCount` sentinel, with `kAllKnowledgeFacts`
  and `kFactStaleDurations` completeness-checked by `static_assert` — the
  `kAllObservationKinds` pattern (SIM-013 R2). A new fact kind without a
  window entry is a compile error, never a silent default. The enum is a
  *policy* key (what to look a window up by), not a storage key (R3
  rejected the enum-keyed value map). `staleDurationFor` is a fail-closed
  switch: the sentinel answers the default window, never UB.
- **R7 — Initial `Observation` storage is an append-only log.**
  `KnowledgeBase::observations` holds every `Observation` delivered to
  the component, in delivery order — the raw channel history. The log is
  never pruned in M1 (D4): it is bounded by detection rate, it is the
  evidence behind any belief, and SIM-065 (replay) will want exactly this
  by-value record. The `known` map is the *belief index* over the same
  data; pruning (§3.6) touches beliefs, never history.

### 1.4 Decisions proposed (flagged for review)

- **D1 — `EntityDestroyed` invalidates knowledge entries.** Recommended:
  a second handler drops the destroyed token's entry from every
  `KnowledgeBase` it appears in (the log keeps the raw records). Rationale:
  prevents zombie facts — entries that look current for entities that no
  longer exist — and covers the common case of the SIM-013 §5.1 token-
  recycling warning (a slot reused within 4096 times mints a *different*
  token version, so the stale entry simply never matches again; the
  version-wrap case remains a documented limit the registry deliberately
  does not distinguish). Caveat on record: strictly, agents would "know"
  of destructions they never witnessed — this is a registry-integrity
  measure, not perception, and says so in the header docs. Rejected
  alternative: ignore destruction and let windows expire entries (purer
  non-omniscience, but leaves dangling beliefs for up to one window per
  fact kind, and the ticket's "invalidating stale information" invites an
  explicit invalidation path).
- **D2 — `kKnowledgeStaleDuration = 30 s`.** A placeholder value for M1:
  long enough that same-step re-observations and short harness runs never
  age by accident, short enough that staleness is observable within a few
  steps of movement. A named constant — the seam SIM-030 attributes
  replace, exactly like `kPerceptionRange` and `kDefaultMovementSpeed`.
- **D3 — Install-once semantics for `installKnowledge`.** The bus has no
  unsubscribe API (deliberate, per event_bus.hpp), so the function
  documents itself as *call once per world, before the first resolve*.
  Double-install is not crash-safe-but-wrong, it is merely wasteful: the
  upsert and guard (R3/R4) make belief updates idempotent, so the only
  degradation is duplicate entries in the log. Pinned by a test that
  documents the behaviour rather than pretending to prevent it.
- **D4 — The observation log is unbounded in M1.** Growth is bounded by
  detection rate (one record per observer/target pair per step at most —
  SIM-013 R6), and no M1 consumer prunes or truncates it. A cap or
  ring-buffer policy waits for a ticket that actually feels the growth
  (SIM-065 replay is the first candidate); when it comes, it is a
  one-function change behind the same API.

### 1.5 Out of scope

- Update ordering and snapshot fairness between perception, knowledge and
  decision systems — SIM-016 (this proposal only fixes where knowledge
  updates *land*: phase 5).
- Threat knowledge as a feature, definition-authored senses — SIM-039/040
  (#41 builds on this component; the shape is ready for it).
- Cross-agent knowledge sharing, merging or reconciliation — SIM-047
  (communication). Two agents may hold contradictory beliefs about a third
  entity; nothing in SIM-014 reconciles them, and that is the point.
- Confidence decay, belief revision beyond last-wins, graded confidence —
  SIM-030+ (the `confidence` field exists now so records never change
  shape; graded semantics arrive with attribute-driven perception).
- Ageing of `knownRooms` — a cumulative record in M1, not a per-entity
  belief; no fact kind, no window. Ageing it is a future decision.
- Per-entity staleness overrides ("this agent's position memory is more
  volatile") — windows are per fact *kind*, global; per-entity override
  would need a field on `KnownEntity` and is not proposed.
- Knowledge serialisation/replay tooling — SIM-065.

## 2. Ground rules inherited

- **SIM-003 access contract**: knowledge entry points are free functions
  taking `WorldState&`; no globals, no state ownership. `KnowledgeBase`
  is component state reached through the `enttRegistry()` seam.
- **SIM-005 event posture**: publish enqueues, never dispatches; delivery
  happens exclusively in phase 5; the bus keeps no history — an
  `ObservationMade` that resolves with no subscriber evaporates, which is
  precisely why `installKnowledge` must run before the first resolve.
  Subscriber lists are snapshotted at drain start; there is no
  unsubscribe API (D3).
- **SIM-010 invariants**: identity is the entity token, never a component
  field; the definition/runtime split. Knowledge stores `EntityId` tokens
  as *data* (snapshots), exactly like event payloads.
- **SIM-012 determinism precedent**: explicit ascending-token iteration
  (never entt's create/destroy-dependent order); ordered containers
  (`std::map`, `std::set`) for deterministic iteration; no randomness —
  knowledge state is a pure function of setup + operation sequence.
- **SIM-013 contracts**: `Observation` is a snapshot, never a live
  reference; `ObservationMade` is the only channel through which agents
  learn about the world; perception stores nothing and mutates no agent
  state. This ticket stores on the *agent* side, and touches nothing
  perception does.
- **Token-recycling limit** (SIM-013 §5.1): registry tokens are 20-bit
  index + 12-bit version; after ~4096 reuses of one slot a recycled token
  aliases the new occupant, and the registry offers no stale-vs-invalid
  distinction. D1 covers the common case; the wrap case stays a documented
  limit.

## 3. Design

### 3.1 `KnownEntity` and `KnowledgeBase`: the records

```cpp
/// One fact-belief about one entity: the latest snapshot observation of it.
struct KnownEntity {
  Vec2 lastKnownPosition;   // world-space snapshot from the observation
  RoomId lastKnownRoom;     // the room the observation placed them in
  SimTimePoint lastObserved;// when: the observation's time (R5: derived staleness)
  float confidence;         // from the latest observation (1.0f in M1)
};

/// One agent's knowledge: entt component, attached at spawn, never detached.
struct KnowledgeBase {
  std::map<EntityId, KnownEntity> known;    // belief index, one slot per entity
  std::vector<Observation> observations;    // append-only channel history (R7)
  std::set<RoomId> knownRooms;              // rooms ever observed; cumulative
};
```

The component is inert data; every mutation goes through the §3.4 handler
or the §3.6 prune task. It is structurally separate from `AgentState`:
there is no code path that reads one to answer a question about the other,
and no query in this API falls back to world state (the ticket's
"authoritative truth vs agent knowledge, explicit" — architectural
principle 5). `knownRooms` is cumulative in M1: it records *rooms the
agent has observed through*, not beliefs about rooms, so it has no window
and is never pruned.

### 3.2 `KnowledgeFact`: the policy enum

```cpp
enum class KnowledgeFact {
  kPosition, // last-known position
  kRoom,     // last-known room
  kCount,    // sentinel: never a real fact
};

inline constexpr KnowledgeFact kAllKnowledgeFacts[] = {
    KnowledgeFact::kPosition, KnowledgeFact::kRoom};

/// Staleness window per fact kind, indexed by enum (R5). M1: every fact
/// defaults to the global window; customising a fact is a one-entry change.
inline constexpr SimDuration kFactStaleDurations[] = {
    kKnowledgeStaleDuration,  // kPosition
    kKnowledgeStaleDuration}; // kRoom
```

Two `static_assert`s on array size against `kCount` — the
`kAllObservationKinds` pattern: a fact kind added without a window entry
fails the build, never silently inherits the default. The enum exists
because staleness is per-fact-kind policy (R5): something must key the
window table. It deliberately does **not** key storage (R3).

### 3.3 Staleness: derived windows

```cpp
constexpr SimDuration staleDurationFor(KnowledgeFact fact) noexcept;
// fail-closed switch; kCount answers kKnowledgeStaleDuration.

bool factIsStale(const KnownEntity &entry, KnowledgeFact fact,
                 SimTimePoint now) noexcept;
// now − entry.lastObserved > staleDurationFor(fact)

bool factIsStale(const KnownEntity &entry, KnowledgeFact fact,
                 SimTimePoint now, SimDuration window) noexcept;
// same comparison against an explicit window — the test seam: M1 windows
// are constexpr, so mechanism tests vary the window here instead of
// editing constants.

bool entryIsStale(const KnownEntity &entry, SimTimePoint now) noexcept;
// every fact in kAllKnowledgeFacts is stale — the prune candidate rule
```

Semantics pinned here:

- **Staleness is derived, never stored** (R5). The record carries one
  timestamp; windows are constants; the comparison happens at query and
  prune time. Nothing in this ticket adds a field to `Observation`.
- **Partial staleness is a legitimate state.** With different windows, an
  entry can be position-stale while room-fresh: the agent "knows B is in
  room R but not where in it". Consumers ask `factIsStale` per fact they
  care about; the knowledge layer does not interpret.
- **Prune deletes only when every fact is stale.** An entry with one
  fresh fact is still useful knowledge (§3.6).
- Staleness never writes: `factIsStale`/`entryIsStale` are pure functions
  of `(entry, now[, window])`. The authoritative `AgentState` is untouched
  by the whole mechanism — the ticket's last acceptance criterion, made
  structural.

### 3.4 The update path: `installKnowledge` and the handler

```cpp
void installKnowledge(WorldState &world);
// Call once per world, before the first resolve (D3). Subscribes the
// ObservationMade handler (and, per D1, the EntityDestroyed handler) on
// the world's bus.
```

The handler, per delivered `ObservationMade`:

```text
kb = findKnowledge(world, obs.observation.observer)      // fail-safe
if kb == nullptr: return                                 // destroyed / no component
kb->observations.push_back(obs.observation)              // log: what the channel delivered
if slot exists and obs.time < slot.lastObserved: return  // guard: older record (R4)
known[obs.observed] = KnownEntity::from(observation)     // belief: atomic whole-record write
knownRooms.insert(obs.observation.room)
```

Properties: pure payload→component (R4) — the handler reads no world
state, so knowledge cannot leak from omniscient inspection; routes by
`observer` and writes exactly one component, so observations update only
the observing character's knowledge (AC); publishes nothing (a handler
that published would land next step — the recursion guard's drip — and
knowledge has nothing to announce); fail-safe throughout (invalid or
component-less observers drop silently, never throw). The guard exempts
the log by design: the log is the channel's history, the slot is the
agent's belief; a late-injected older record must not roll back a belief,
but the fact that it was delivered is still recorded.

The D1 companion handler (if accepted): on `EntityDestroyed`, walk
`view<KnowledgeBase>` in ascending token order and erase the destroyed
token's entry from each `known` map. The log keeps the raw records —
history outlives belief. (Cost note: the walk is O(K) per destroy, K =
knowledge holders — fine at M1 scale; on record for SIM-039's
threat-scale churn.)

Records are treated as **data, never content-filtered** (the R4
payload-only posture, confirmed during implementation review):

- A record naming its own observer as observed — which the perception
  rules never produce (`detectSameRoom` excludes self) — creates a
  self-belief slot. Pinned by test.
- The `observed` token is a map key, never validated against the
  registry: a record naming a dead or never-existed entity creates a slot
  keyed by that token. The §3.9 guarantee holds through the pipeline
  (perception never names destroyed or invalid targets), and such slots
  self-heal — staleness prunes them after one window. Target validation
  is a future ticket's hardening option, not an M1 deliverable.
- A future-dated record (seam-injected `time` past `now`) yields a
  negative age and is never stale until `now` catches up — the fail-safe
  direction: belief is held longer, never dropped early.

### 3.5 Queries

```cpp
const KnowledgeBase *findKnowledge(const WorldState &world,
                                   EntityId observer) noexcept;
const KnownEntity *findKnownEntity(const WorldState &world, EntityId observer,
                                   EntityId target) noexcept;
bool knowsRoom(const WorldState &world, EntityId observer, RoomId room) noexcept;
```

Fail-safe posture throughout: null/false for invalid, stale, foreign or
garbage tokens and for live entities without the component (the
`findSenses` pattern). No query falls back to world state — asking where a
character *is* authoritatively is `findAgent`'s job, in another ticket's
component; the two questions never mix through this API.

### 3.6 The prune task: `updateKnowledge`

```cpp
void updateKnowledge(WorldState &world);
// A SimTask beside updatePerception: walk view<KnowledgeBase> in ascending
// token order; erase entries where entryIsStale(entry, world.now()).
```

Caller-registered like every system; its ordering beside perception and
movement is SIM-016's. Pruning is the ticket's "invalidating stale
information" made active; query-time staleness (§3.3) is the passive half.
Deterministic by construction: token order, ordered containers, no
randomness. `knownRooms` and the log are untouched.

### 3.7 Step lifecycle: where knowledge updates land

```text
phase 1  snapshot prep      (no-op today)
phase 2  time advance
phase 3  scheduled tasks
phase 4  systems            updatePerception publishes ObservationMade (enqueued)
phase 5  event resolution   the knowledge handler updates observers' components
```

Within one step, detection (phase 4) and the knowledge update (phase 5)
complete in the same step. The consequence worth stating: at the start of
step N's phase 4, an agent's knowledge holds everything observed as of
step N−1's phase 5 — mid-step observations are not visible to that step's
systems. That one-round lag is deliberate (processing order must not grant
information advantages) and its full fairness guarantees are SIM-016's,
not this ticket's.

### 3.8 Determinism

Handler execution order is publication order (the bus's single queue);
perception publishes in ascending observer-token order (SIM-013). Prune
walks tokens in ascending order. `std::map`/`std::set` iterate in id
order. No randomness is consumed. Same setup + same operation sequence ⇒
bit-identical knowledge state — pinned by a two-run comparison test.

### 3.9 Guarantees

- An entry for entity X exists under observer A's `KnowledgeBase` only if
  A has observed X at least once (and the entry has not since been pruned
  or invalidated per D1) — undetected entities are unknown, structurally.
- No path carries one agent's observation into another agent's component.
- Knowledge updates never write `AgentState` or any other authoritative
  state; staleness never writes anything.
- Every query is fail-safe: invalid/stale/foreign/garbage tokens answer
  null/false; never throws (the only escape is `bad_alloc`, as everywhere).
- Knowledge state is deterministic: identical setups and operation
  sequences yield identical components.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/knowledge.hpp` | **new** — `KnowledgeFact`, `kAllKnowledgeFacts`, `kFactStaleDurations`, `kKnowledgeStaleDuration`, `KnownEntity`, `KnowledgeBase`, `installKnowledge`, `updateKnowledge`, queries, staleness functions |
| `src/world/knowledge.cpp` | **new** — implementation |
| `src/world/character.cpp` | `spawnCharacter` attaches `KnowledgeBase` (mirrors the `Senses` attach) |
| `include/barricade/world/character.hpp` | doc touch: the spawn contract mentions the `KnowledgeBase` attach |
| `CMakeLists.txt` | add `src/world/knowledge.cpp` to `barricade_core` (explicit list, no globbing) |
| `tests/test_knowledge.cpp` | **new** — the §6 suite; registered in `tests/CMakeLists.txt` |
| `docs/systems/knowledge.md` | **new** — system doc (convention: perception.md, movement.md) |
| `CONTEXT.md` | add the **Knowledge** term (§4.1) |
| `docs/systems/perception.md` | optional one-line cross-reference: `KnowledgeBase` now exists |

### 4.1 `CONTEXT.md` addition (draft)

> **Knowledge**:
> An agent's own record of what its perception has observed — known
> entities, last-known positions and known rooms. Knowledge is per-agent
> belief, never authoritative truth; every entry carries the time of the
> observation that produced it and can become stale.
> _Avoid_: memory, intel, awareness

### 4.2 New API surface at a glance

```cpp
namespace barricade {

enum class KnowledgeFact { kPosition, kRoom, kCount };
inline constexpr KnowledgeFact kAllKnowledgeFacts[] = {kPosition, kRoom};

inline constexpr SimDuration kKnowledgeStaleDuration = ...;   // D2
inline constexpr SimDuration kFactStaleDurations[] = {        // per kind, default
    kKnowledgeStaleDuration, kKnowledgeStaleDuration};

struct KnownEntity {
  Vec2 lastKnownPosition; RoomId lastKnownRoom;
  SimTimePoint lastObserved; float confidence;
};

struct KnowledgeBase {
  std::map<EntityId, KnownEntity> known;
  std::vector<Observation> observations;
  std::set<RoomId> knownRooms;
};

void installKnowledge(WorldState &world);   // once per world, before first resolve
void updateKnowledge(WorldState &world);    // SimTask: prune fully-stale entries

const KnowledgeBase *findKnowledge(const WorldState &, EntityId) noexcept;
const KnownEntity *findKnownEntity(const WorldState &, EntityId, EntityId) noexcept;
bool knowsRoom(const WorldState &, EntityId, RoomId) noexcept;

constexpr SimDuration staleDurationFor(KnowledgeFact) noexcept;
bool factIsStale(const KnownEntity &, KnowledgeFact, SimTimePoint) noexcept;
bool factIsStale(const KnownEntity &, KnowledgeFact, SimTimePoint,
                 SimDuration) noexcept;                     // test seam
bool entryIsStale(const KnownEntity &, SimTimePoint) noexcept;

} // namespace barricade
```

## 5. Resolved questions

- **Why don't agents subscribe to the bus individually?** Four reasons
  (R2): agents are inert data with no lifecycle to own a subscription;
  the bus has no unsubscribe API, so per-agent handlers would dangle;
  delivery is by type, so N handlers would filter the same stream with no
  extra selectivity; and one routing handler keeps the non-omniscience
  boundary structural — events become belief through exactly one code
  path.
- **Why a typed struct instead of a fact-name→value map?** The map shape
  earns its keep only with independent per-key updates, and that is
  exactly what breaks snapshot consistency (R3). The pipeline always
  delivers complete records, overwriting is one assignment either way,
  and the field set is small and named by the ticket itself. For genuinely
  unknown future content the repo's precedent is the empty typed
  placeholder (`CharacterProperties {}`), not a dynamic bag. The enum's
  real job here is policy, not storage (R6).
- **How is a "contradiction" defined — and does one ever arise?** It
  doesn't, by construction (R3): one slot per entity, time-ordered
  delivery, last-wins, no content comparison. Note also that a claim like
  "X is in the kitchen" is not expressible in the data model: room
  identity is the `RoomId`; `RoomDefinition::name` is a diagnostic label,
  not an identity, duplicates allowed. Label-based reasoning would be an
  authoring/UI concern above this layer.
- **Why not give `Observation` a per-record staleness/TTL field?** Stale
  is a relationship between a record and *now*, not a property of the
  record; a TTL field would be `time + ttl` in disguise. Perception/
  knowledge separation says reliability policy lives in the knowledge
  layer, and derived windows let consumers pick thresholds while
  `confidence` remains the record's "how reliable" axis (graded semantics
  arrive with SIM-030). Per-kind lifetimes, if a future kind needs them
  (e.g. sound), would hang off the `ObservationKind`, not the record.
- **Prune-only, query-time-only, or both?** Both (R5, §3.6). Absence-only
  staleness makes the freshness guarantee depend on "did someone remember
  to run the task", and deletes aged-but-usable memory ("last seen there,
  though it may have moved" is a different decision from "no idea").
  Query-time flags plus a prune task give consumers the timestamp and cap
  memory without it.

### 5.1 Notes for downstream tickets (from review)

- **SIM-016 (update ordering).** Knowledge updates land in phase 5; phase-4
  systems see the previous round's knowledge. `updateKnowledge` is an
  ordinary `SimTask`; where it runs beside perception and movement is
  SIM-016's decision, and the snapshot-fairness guarantees around it are
  SIM-016's deliverable.
- **SIM-039/040 (threats).** The component is agent-level: threats attach
  their own `KnowledgeBase` at their spawn path; `EntityId`-keyed storage
  and the payload-only handler need no change. #41 (threat knowledge)
  builds on this component, not beside it.
- **SIM-030+ (attributes).** `kKnowledgeStaleDuration`, the
  `kFactStaleDurations` table and `confidence` are the named seams
  attribute-driven perception replaces — the role `kPerceptionRange`
  already plays.
- **SIM-047 (communication).** The ticket where agents first exchange
  knowledge is also where contradictory beliefs between agents first
  matter. This component is the substrate: per-agent, `EntityId`-keyed,
  timestamped — mergeable without a schema change.
- **SIM-065 (replay).** The `observations` log is append-only, by-value,
  delivery-ordered data — replay-friendly as-is. Pruning never touches it.
- **Token recycling.** D1's destroy-invalidation covers the common
  aliasing hazard (SIM-013 §5.1); the 4096-reuse version-wrap case remains
  a documented registry limit knowledge inherits, not one it can fix.

## 6. Verification

`tests/test_knowledge.cpp`, on the `SimHarness` + `EventRecorder` pattern
(named seed, explicit seeds per suite), with the perception suite's shape
helpers in spirit (programmatic rooms; the concave U-room fixture for the
line-of-sight gate). Three levels: unit (queries, staleness functions on
hand-built records), handler-level (direct `publish` + `resolve`), and
system-level (harness steps through `updatePerception` + installed
knowledge).

**Unit (`KnownEntity`, staleness functions, queries)**

1. Fresh spawn: `KnowledgeBase` attached, empty; `findKnowledge` resolves
   it; queries fail-safe on invalid/stale/foreign tokens and on entities
   without the component.
2. `staleDurationFor` answers the table per fact kind and the default for
   `kCount` (fail-closed, never UB); both `static_assert`s hold by
   construction (compile-checked).
3. Per-fact mechanism via the test-seam overload: position-window entry
   stale while room-window entry fresh; `entryIsStale` false until every
   fact is stale; exact-window boundary pinned on both sides. Boundary
   semantics: stale is strictly *past* the window (`age > window`), so an
   age exactly equal to the window is still fresh — deliberately the other
   way round from the perception range gate (distance == range is
   detected), and documented as such at the comparison site.

**Handler-level (publish + resolve)**

4. AC "only the observer": `ObservationMade{A→B}` resolved → only A's
   component changes (B's and a third party's untouched); the log gains
   the record; `knownRooms` gains the room.
5. Monotonicity guard (R4): an older-timestamp record delivered after a
   newer one does not roll back the belief; an equal-timestamp duplicate
   is admitted and the slot's value is unchanged.
6. Fail-safe handler: observer destroyed before resolve, or lacking
   `KnowledgeBase` → silent drop, no throw/UB (run under the **asan**
   preset).
7. D1 (if accepted): destroying an observed entity drops its entry from
   every `KnowledgeBase`; the log keeps the raw records; a payload naming
   a non-entity is harmless.
8. D3: double-install is documented, not catastrophic — belief idempotent,
   log records deliveries twice; the test pins the behaviour.

**System-level (harness steps)**

9. End-to-end: two characters in one room, `updatePerception` registered,
   knowledge installed; one step ⇒ the observer's `known` holds the target
   with the observed position/room/time, `knownRooms` updated, log holds
   the stamped record; `findAgent` (authoritative) and `findKnownEntity`
   (belief) answer independently.
10. AC independence: two observers of one target hold separate beliefs;
    moving one observer's knowledge path never touches the other.
11. AC "undetected ⇒ unknown": target in another room, and target
    same-room but sight-blocked (U-room fixture) ⇒ null entry, `knowsRoom`
    false for never-observed rooms.
12. AC staleness: observe B → `setLocation(B, …)` → advance past the
    window: `findKnownEntity` still reports the old position (belief aged,
    authoritative unchanged — `findAgent` shows the new one);
    `updateKnowledge` prunes the fully-stale entry; `findAgent` untouched
    throughout.
13. Determinism: two identical runs produce bit-identical knowledge state.

**Existing-suite regression**: the full `barricade_tests` target must stay
green — `spawnCharacter` gains one component attach (no event, no
observable behaviour change for existing tests; any suite asserting exact
component sets on spawned characters gains one line). The event catalog
gains no new alternative, so `EventRecorder` syncs by construction.