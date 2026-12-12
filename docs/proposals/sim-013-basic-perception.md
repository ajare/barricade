# Implementation Proposal — SIM-013: Implement basic perception

| | |
|---|---|
| **Ticket** | [#13 — SIM-013](https://github.com/ajare/barricade/issues/13) |
| **Milestone** | M1 — Core simulation |
| **Status** | Proposed (decisions R1–R6 on record from design review; D1–D5 flagged for review) |
| **Depends on** | SIM-010 (#10, character runtime state) ✅, SIM-008 (#8, room definitions) ✅, SIM-003 (#3, world state) ✅ |
| **Blocks** | #14 (SIM-014, character knowledge base), #16 (SIM-016, turn and time resolution), #40 (SIM-040, threat perception), and every downstream ticket that consumes observations |

## 1. Scope

Ticket purpose, verbatim:

> Establish a non-omniscient observation pipeline.

Ticket implementation details, verbatim:

> - Implement `PerceptionSystem` and basic vision checks.
> - Begin with same-room detection and simple visibility/range rules.
> - Generate `Observation` records rather than directly giving the agent
>   unrestricted world state.
> - Include observer, observed entity, observation time and
>   confidence/quality fields where useful.
> - Keep detection rules separate from knowledge storage.

Acceptance criteria, verbatim:

> - Characters detect entities only when basic perception rules allow it.
> - Detection produces observations.
> - Perception does not automatically share information with other
>   characters.
> - Tests verify both successful and unsuccessful detection.

### 1.1 Terminology used in this proposal

- **Observation** (new `CONTEXT.md` term, §4.1): the record an agent's
  perception produces when it detects another entity — who observed whom,
  where, when, and under which capability. It is a snapshot, never a live
  reference: like event payloads (events.hpp), every field is data frozen
  at the moment of detection.
- **Observation kind** (this proposal, implementation term): a named
  detection capability. An observation kind is simultaneously (a) a
  capability an agent can possess, (b) the identity of the detection rule
  that implements it, and (c) the `reason` recorded in the observation it
  produces. M1 ships exactly one: `kSameRoom`. Not a domain term; the
  domain term is *Observation*.
- **Senses** (this proposal, implementation term): the runtime component
  holding an agent's observation-kind capabilities. Not a domain term.
- **Observables seam** (this proposal, implementation term): the
  `findObservables` function that answers "which entities are observable
  right now, and where are they". Detection rules consume the seam, never
  a component type directly (R1).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| First `PerceptionSystem` + basic vision checks | `updatePerception` (the system) + `detectSameRoom` (the first rule) — §3.4–§3.6 |
| Same-room detection, simple visibility/range rules | `detectSameRoom`: same room ∧ distance ≤ `kPerceptionRange` ∧ line of sight — §3.4 |
| Generate `Observation` records, not world-state access | `Observation` value type; the system's only output is published `ObservationMade` events — §3.2, §3.7 |
| Observer, observed, time, confidence/quality fields | `Observation` carries all of them, plus room, position and reason — §3.2 |
| Detection separate from knowledge storage | Perception stores nothing; SIM-014's `KnowledgeBase` is the first consumer of the events — §3.7 |
| AC: detect only when rules allow | Capability-gated per-kind rules; tests pin each rule's boundary — §6 |
| AC: detection produces observations | `ObservationMade` published per detection — §3.7 |
| AC: no automatic sharing | Observations address exactly one observer; per-observer isolation tested — §6 |
| AC: tests for success and failure | `tests/test_perception.cpp`, rule-level and system-level — §6 |

### 1.3 Decisions on record (design review)

- **R1 — All entities are observable in principle.** `Observation::observer`
  and `Observation::observed` are `EntityId`, not `CharacterId`: the record
  shape never needs a change when threats (SIM-039) or world objects arrive.
  Target resolution goes through an **observables seam** (`findObservables`)
  rather than hard-coding a component type; in M1 the seam resolves to
  exactly the `AgentState`-carrying entities (characters), and later kinds
  join by extending the seam. The seam is future-proofing, not functionality:
  M1's observable set is the same set `findAgent` would answer.
- **R2 — Observation kinds are capabilities.** `ObservationKind` is one enum
  serving three roles: the capability an agent possesses, the detection rule
  that implements it, and the observation's `reason` field. M1 ships
  `{ kSameRoom }`. One concept, no parallel vocabularies: a future kind
  (doorway sight, sound) brings its capability, rule and reason label
  together.
- **R3 — Senses live on a runtime component, attached at spawn.** Every
  character is spawned with a `Senses` component holding `{ kSameRoom }` —
  the `MovementState` R1 precedent (always present, never detached, attached
  by `spawnCharacter`). Definition-level authoring of senses is deferred to
  SIM-039/040, which is where the plan locates it ("threat definitions
  configure sensory capabilities"); the component is the stable runtime
  interface either way, and leaves room for runtime *limitations* (SIM-032)
  to subtract capabilities without re-authoring definitions.
- **R4 — One rule function per kind.** Each `ObservationKind` is implemented
  as its own free function taking the world state (`const WorldState&`) and
  the observer, public in `perception.hpp`. Contract: read-only (never
  mutates, never publishes), fail-safe (invalid/stale tokens → empty result,
  never throws), deterministic target order (ascending token), skips self.
  Dispatch is a fail-closed `switch` over the closed enum — the codebase's
  pattern for closed sets (`kIsAnyEventAlternative`, `statusAllowsPassage`) —
  so a new kind unwired to a function fails loudly rather than silently
  observing nothing.
- **R5 — The system stamps and publishes; rules return candidates.** A rule
  fills the geometry fields (observer, observed, room, position); the system
  stamps `time = world.now()`, `confidence = kDefaultObservationConfidence`
  and `reason = kind`, then publishes. One record-construction path: rules
  cannot drift on timestamps or forget the reason tag.
- **R6 — First kind wins; no merging.** Per step, at most one observation per
  (observer, target) pair, produced by the earliest kind in enum declaration
  order whose rule admits the target. Dedup lives in the system loop (a
  cross-kind policy), never inside rules (which stay independent). Two
  consequences pinned here: (a) *priority is implicit in enum order* —
  appending a kind gives it the lowest priority, and reordering the enum is
  a priority change, a deliberate act; (b) the dedup is a **per-step
  snapshot** semantic, not a lifetime one — a later step can still produce a
  new observation for the same pair under a different kind.

### 1.4 Decisions proposed (flagged for review)

- **D1 — Line of sight is part of M1.** Same-room does not imply visible:
  rooms may be concave (CONTEXT.md explicitly permits it), and in a
  U-shaped room a wall corner can stand between two occupants. The rule
  therefore tests the observer→target segment against every wall of the
  room's boundary, reusing `segmentsIntersect`. Both endpoints are
  strictly-interior (SIM-010 invariant), so any wall intersection means the
  sightline leaves the room — exactly "not visible". Recommended: keep; it
  is ~20 lines on already-tested geometry and closes the concave-visibility
  gap. Rejected alternative: ship strictly same-room + range and leave the
  gap to a later ticket.
- **D2 — `kPerceptionRange = 10.0f`.** Room-scale vision: the fixture rooms
  are 10×10 m, so the default sees across a room but not its full diagonal
  (~14.1 m). A named constant — the seam SIM-030 attributes replace, exactly
  like `kDefaultMovementSpeed`.
- **D3 — `confidence` is constant `1.0f` in M1.** The field exists (the
  ticket asks for it "where useful"); the graded semantics arrive with
  attribute-driven perception. Distance falloff now would invent a quality
  model nothing consumes yet.
- **D4 — Perception samples every step, regardless of time advancement.**
  Unlike movement, perception consumes no simulation time — it is a sampling
  system, so `updatePerception` produces observations on every run.
  Accepted consequence: calling it twice without advancing time emits the
  same observations twice.
- **D5 — New event `ObservationMade`; `ThreatDetected` stays a placeholder.**
  The catalog already reserves `ThreatDetected` for SIM-039+; perception's
  generic output is a new payload carrying the whole `Observation`.

### 1.5 Out of scope

- Knowledge storage, ageing, staleness — SIM-014.
- Threat perception, threat-defined senses — SIM-039/040 (this ticket builds
  the interface they reuse).
- Sight through doorways, sound, lighting, object occlusion — later tickets
  (SIM-048/054/055). Doors play no part in M1 detection: detection never
  crosses rooms, so a sightline never needs to ask whether a door is open.
- Target selection, pursuit, AI use of observations — SIM-015+.
- Per-definition authoring of senses — SIM-039/040 (R3).
- Multi-kind observation merging — decided by R6 (first wins) for M1's
  needs; richer policies are a future decision.

## 2. Ground rules inherited

- **SIM-003 access contract**: systems are free functions taking
  `WorldState&`; no globals, no state ownership.
- **SIM-002 scope rule**: rooms and doors are data, never entities; only
  registry-backed entities are observable targets.
- **SIM-005 event posture**: publish enqueues, never dispatches; events are
  notifications, not stores. The catalog extension is the documented
  three-place change (payload + `AnyEvent` + trait specialisation).
- **SIM-010 invariants**: positions are strictly interior to their room;
  identity is the entity token, never a component field; the definition /
  runtime split.
- **SIM-012 determinism precedent**: explicit ascending-token iteration
  (never entt's create/destroy-dependent order), fixed float order, no
  randomness — bit-identical runs from identical setups.
- **Geometry trust**: `RoomDefinition` rings are validated simple polygons
  (validate-once); perception may consume them without re-validating.

## 3. Design

### 3.1 ObservationKind: the capability enum

```cpp
enum class ObservationKind {
  kSameRoom, // M1's only kind: same-room vision (room + range + LOS).
};
```

Closed enum, appended to only, with a `kCount` sentinel. `kAllObservationKinds`
is a `constexpr` array listing every real kind in declaration order — the
iteration order of the system (R6: declaration order *is* priority order).
Adding a kind is a three-place change (enum member before `kCount`, array
entry, rule function), enforced at compile time: a missing array entry fails
a `static_assert` on array size, and a missing rule warns at the dispatch
switch — no kind can be added silently.

### 3.2 Observation: the record

```cpp
struct Observation {
  EntityId observer;       // who detected (EntityId: all entities, R1)
  EntityId observed;       // what was detected
  RoomId room;             // the room the detection happened in
  Vec2 position;           // the observed entity's position (snapshot)
  SimTimePoint time;       // when: world.now() at generation (R5)
  float confidence;        // quality: 1.0f in M1 (D3)
  ObservationKind reason;  // which capability admitted it (R2)
};
```

A snapshot, never a live reference: if the observed entity moves or is
destroyed afterwards, the record still says where it *was* — which is what
makes SIM-014's staleness meaningful. `room` is well-defined because M1
detection is same-room-only: observer and observed always share it (§3.4).
Cross-room detection, if it ever arrives, will need a deliberate schema
extension (e.g. a distinct `observedRoom`), not a reinterpretation of this
field.

### 3.3 Senses: the capability component

```cpp
struct Senses {
  std::vector<ObservationKind> kinds; // the agent's capabilities
  bool has(ObservationKind) const noexcept;
};
```

Attached by `spawnCharacter` with `{ kSameRoom }` (R3), alongside
`CharacterState` and `MovementState`; never detached. `findSenses(world,
id)` answers it fail-safe (null for invalid/stale/foreign tokens and
non-agents). The perception system's observer set is exactly
`view<Senses>` — observers are *those who have senses*, not "characters"
by type check, which is the capability framing made structural.

### 3.4 The detection rule: `detectSameRoom`

The chain, cheapest-first; every step must pass:

1. **Existence (fail-safe).** The observer resolves through `findAgent`;
   so does every candidate target from the observables seam. Null anywhere →
   no detection, never throws.
2. **Not self.** Rule-level concern; lives inside the rule.
3. **Same room.** `observer.room == target.room` — one `RoomId` compare.
4. **Range.** `distance(observer.position, target.position) ≤
   kPerceptionRange` — inclusive boundary, so "exactly at maximum range"
   is detectable (pinned by tests).
5. **Line of sight (D1).** The segment observer→target is tested against
   every wall of the room's boundary (`RoomRuntime` wall indices →
   `WallRuntime` segments, via `segmentsIntersect`). Any intersection →
   blocked. Why the room's own ring suffices: both endpoints are strictly
   interior and the room is a simple polygon, so a segment between them can
   only leave the interior by crossing that room's boundary. Strict-interior
   also means no endpoint ever sits on a wall, so the touching cases
   `segmentsIntersect` handles are pure geometry, not epsilon edge cases.
   A room with no compiled runtime answers *blocked* — the fail-safe
   posture ("no door, no passage").

Exposed as `hasLineOfSight(world, room, from, to)` for reuse by future
kinds and for direct unit testing.

### 3.5 The observables seam: `findObservables`

```cpp
std::vector<EntityId> findObservables(const WorldState &world);
```

Ascending token order, deduplicated. M1 implementation: entities with a
`CharacterState` (characters compose `AgentState` inside it; the standalone
`AgentState` view covers future kinds that attach it directly — the same two
paths `findAgent` resolves). This is the single place detection learns *what
exists to be seen*; R1's future kinds extend it without touching rules.

### 3.6 The system: `updatePerception`

```cpp
void updatePerception(WorldState &world);
```

A `SimTask` beside `updateMovement`; the update sequence across systems is
SIM-016's. Per run:

```
observers = entities with Senses, ascending token order   // explicit sort
for each observer:
  observedThisStep = []                                   // R6 dedup, per step
  for each kind in kAllObservationKinds (enum order):    // priority order
    if !observer.senses.has(kind): continue
    candidates = ruleFor(kind)(world, observer)          // fail-closed switch
    for each candidate not already in observedThisStep:  // first kind wins
      stamp time/confidence/reason                       // R5
      publish ObservationMade{candidate}
      record in observedThisStep
```

The system **only reads** world state and publishes; it stores nothing
(ticket: detection separate from knowledge) and mutates no agent state —
which also keeps SIM-016's snapshot-fairness concerns clean.

### 3.7 Events: `ObservationMade`

The catalog's documented three-place change: payload struct + `AnyEvent`
alternative + `kIsAnyEventAlternative` specialisation.

```cpp
struct ObservationMade {
  Observation observation; // the whole record, by value
};
```

Lifecycle: generated in the system phase (phase 4) → enqueued → delivered by
type in phase 5 of the same step → consumed by subscribers → discarded. The
bus keeps no history (SIM-005); persistence is SIM-014's `KnowledgeBase`,
the first real subscriber. Perception never stores knowledge, and no agent
gains world-state access through perception — the observation records are
the only channel, which is the ticket's non-omniscience requirement made
structural.

### 3.8 Determinism

- Observers in ascending token order (explicit sort — the SIM-012 rule;
  entt's iteration order is create/destroy-dependent).
- Targets within a rule: ascending token order via the seam.
- Kinds in enum declaration order (R6).
- Fixed float arithmetic (one subtraction, one squared length, one sqrt per
  pair; segment tests in wall order); no randomness from the `RandomService`.
- Same setup + same operation sequence ⇒ bit-identical observation streams —
  pinned by a two-run comparison test.

### 3.9 Guarantees

- An entity is observed **iff** some capability of its observer admits it
  under that capability's rule (capability-gating tested by emptying a
  `Senses` component).
- No observation exists for a pair that fails any rule step — including
  destroyed, invalid or foreign tokens (fail-safe, never throws, never UB).
- Perception never mutates world state and never shares information between
  agents: every record names exactly one observer; there is no path from one
  agent's perception to another's knowledge in this ticket.
- An agent without the component observes nothing; an agent with an emptied
  capability set observes nothing.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/perception.hpp` | **new** — `ObservationKind`, `kAllObservationKinds`, `Observation`, `Senses`, constants, `findSenses`, `findObservables`, `hasLineOfSight`, `detectSameRoom`, `updatePerception` |
| `src/world/perception.cpp` | **new** — implementation |
| `include/barricade/world/events.hpp` | add `ObservationMade` (three places: payload, variant, trait) |
| `src/world/character.cpp` | `spawnCharacter` attaches `Senses{{kSameRoom}}` (R3) |
| `include/barricade/world/character.hpp` | doc touch: spawn contract mentions the `Senses` attach |
| `CMakeLists.txt` | add `src/world/perception.cpp` to `barricade_core` |
| `tests/test_perception.cpp` | **new** — the §6 suite; registered in `tests/CMakeLists.txt` |
| `docs/systems/perception.md` | **new** — system doc (convention: movement.md, characters.md) |
| `CONTEXT.md` | add the **Observation** term (§4.1) |

### 4.1 `CONTEXT.md` addition (draft)

> **Observation**:
> A record that an agent's perception has detected an entity: who observed
> whom, where, when, and under which capability. Observations are generated
> by perception and are the only channel through which agents learn about
> the world; they grant no access to authoritative world state.
> _Avoid_: sensor reading, sighting, detection report

### 4.2 New API surface at a glance

```cpp
namespace barricade {

enum class ObservationKind { kSameRoom };
inline constexpr ObservationKind kAllObservationKinds[] = {
    ObservationKind::kSameRoom};

inline constexpr float kPerceptionRange = 10.0f;          // D2
inline constexpr float kDefaultObservationConfidence = 1.0f; // D3

struct Observation { EntityId observer; EntityId observed; RoomId room;
                     Vec2 position; SimTimePoint time; float confidence;
                     ObservationKind reason; };

struct Senses { std::vector<ObservationKind> kinds;
                bool has(ObservationKind) const noexcept; };

const Senses *findSenses(const WorldState &world, EntityId id) noexcept;
std::vector<EntityId> findObservables(const WorldState &world);
bool hasLineOfSight(const WorldState &world, RoomId room,
                    const Vec2 &from, const Vec2 &to) noexcept;
std::vector<Observation> detectSameRoom(const WorldState &world,
                                        EntityId observer);
void updatePerception(WorldState &world);

} // namespace barricade
```

## 5. Resolved questions

- **Why events and not a per-character observation buffer?** The ticket's
  "keep detection rules separate from knowledge storage" reads most
  literally as: perception outputs notifications and stores nothing;
  SIM-014 implements "initial Observation storage" as its own deliverable.
  A buffer here would pre-empt that ticket's design and duplicate the bus's
  delivery role.
- **Why `EntityId` and not `CharacterId`?** R1: the record must not need a
  schema change when threats arrive; `findAgent` already treats agents
  kind-generically for exactly this ticket.
- **Why is `reason` an enum and not a string/bitmask?** Reasons are a known,
  finite set of detection rules; a closed enum keeps "which rule fired?"
  compile-time checkable and matches `DoorStatus`/`MovementInterruptReason`.
- **Why does `detectSameRoom` skip self, but the system doesn't?** Self-
  exclusion is a property of the detection semantics (a rule), not of the
  evaluation order (the system); keeping it in the rule means every future
  kind decides for itself, consistently.
- **What if multiple kinds observe the same target?** R6: first kind in enum
  order wins, one record per pair per step, no merging.

### 5.1 Notes for downstream tickets (from review)

- **SIM-014 (staleness design).** An `Observation`'s ids are snapshots, and
  the registry's identity guarantee has a documented limit: after ~4096
  reuses of one slot, a recycled token aliases the new occupant (the
  version-wrap behaviour pinned by tests/test_characters.cpp). Long-lived
  knowledge records built on observation tokens should account for this —
  the registry deliberately offers no stale-vs-invalid distinction.
- **SIM-016 (update ordering).** "Ascending token order" is a total,
  deterministic order, but it is **version-major, not creation order**:
  after slot churn a resurrected entity sorts by its (wrapped) version.
  Ordering guarantees that rely on chronology must not assume token order
  equals spawn order.
- **Seam-injected non-finite positions.** Every public write path rejects
  them, but the entt seam does not; the range gate is explicitly fail-closed
  on non-finite separation (pinned by test), so detection neither fails open
  nor carries NaN into published records.

## 6. Verification

`tests/test_perception.cpp`, on the `SimHarness` + `EventRecorder` pattern
(named seed, explicit seeds per suite), with the movement suite's shape
helpers reused in spirit (programmatic rooms; a concave U-room fixture for
LOS). Two levels: rule-level (pure functions, direct calls) and system-level
(harness steps through `updatePerception`).

**Rule-level (`detectSameRoom`, `hasLineOfSight`)**

1. Same room, in range, clear LOS → one candidate per direction, geometry
   fields correct (observer/observed/room/position).
2. Different rooms → no candidates (the room gate). Pinned twice: by the
   two-room fixture *and* by an overlapping-room case (room B authored
   inside room A's interior) that isolates the gate from LOS — there, the
   pair is in range with an unobstructed sightline, so only the room
   comparison can block it.
3. Same room, distance > `kPerceptionRange` → none; distance exactly ==
   range → detected (inclusive boundary pinned both sides).
4. Self never appears as own target.
5. Concave U-room: occupants with a wall corner between them → none;
   clear-line occupants in the same room → detected. `hasLineOfSight`
   agrees with `detectSameRoom` in both configurations.
6. Invalid/stale/destroyed observer or target tokens → empty result, never
   throws; a plain (non-agent) entity is not observable and observes
   nothing.

**System-level (`updatePerception`)**

7. Spawn attaches `Senses` with `kSameRoom` (R3); `findSenses` resolves it;
   non-character entities answer null.
8. Two characters in one room, stepped → `ObservationMade` delivered for
   both directions, each with `time == world.now()`, `confidence == 1.0f`,
   `reason == kSameRoom`, correct ids/room/position.
9. AC "no automatic sharing": characters in different rooms produce no
   observations for each other; an observer's detection never appears under
   another observer.
10. Capability gating: emptying a character's `Senses` (through the entt
    seam) makes it observe nothing while it remains observable — detection
    is capability-driven, not hard-coded.
11. Destroying a target mid-run: no further observations, no crash; a
    destroyed observer is silent.
12. No agents / no senses → no events, no failure.
13. Determinism: two identical runs produce bit-identical recorder output.
14. Integration: the system registered via `harness.addSystem` runs beside
    movement over a stepped world without interference (perception mutates
    no agent state).

**Existing-suite regression**: the full `barricade_tests` target must stay
green — `spawnCharacter` gains one component attach (no event, no observable
behaviour change for existing tests), and the event catalog gains one
alternative (the `EventRecorder` auto-syncs by construction).