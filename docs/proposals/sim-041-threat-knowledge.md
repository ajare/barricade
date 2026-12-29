# Implementation Proposal — SIM-041: Implement threat knowledge

| | |
|---|---|
| **Ticket** | [#41 — SIM-041](https://github.com/ajare/barricade/issues/41) |
| **Milestone** | M4 — Threat AI |
| **Status** | Implemented — §7 records the implementation and both review rounds. |
| **Depends on** | The ticket's whole blocked-by list, satisfied: SIM-040 (#40, ✅ — the detection stream threats now produce; its §6 names this ticket as the consumer), SIM-014 (#14, ✅ — the `KnowledgeBase` component and belief pipeline; its §5.1 rules "#41 builds on this component, **not beside it**"). Inherited seams this design consumes, none of them structurally modified: the append-only observation log (the disturbance query reads it — D2), the per-fact staleness policy (the retention window rides `kKnowledgeStaleDuration` — D3), the belief-vs-truth split (the no-leak boundary is structural — D6). |
| **Blocks** | SIM-042 (#42, threat objectives) lists this ticket as a dependency and consumes exactly what it ships (the disturbance query and the last-known-position answer are the inputs its `kInvestigate`/search rules read); SIM-043 (#43, threat planning and movement) consumes the same vocabulary for search/investigate actions. |

## 0. At a glance

The whole ticket in six lines:

1. **The machinery is mostly already shipped.** SIM-013/014 built the belief
   pipeline and SIM-039/040 made threats perceptually live: a threat spawns
   with an attached `KnowledgeBase`, the `ObservationMade` handler fills it,
   and staleness ages and prunes it. This ticket is the **integration,
   vocabulary and policy layer** on top — not a new system (§2 maps every
   ticket detail to what exists and what is missing).
2. **Heard disturbances get their first query surface**: `recentHearings`
   — the observer's `kHearing`-reason observations within a retention
   window, read from the append-only log. No new storage, no new container
   (D2): nothing produces entity-less disturbances until SIM-048's acoustic
   model, and the first-consumer rule refuses speculative containers.
3. **Investigation is knowledge-layer here** (owner ruling, Q1): after
   losing a target, `findKnownEntity` still answers the last-known position
   within the window and `recentHearings` answers "heard something at
   point P" — exactly the inputs `kInvestigate`/`PointTarget` consume.
   Threats do not *act* on any of it: objectives are SIM-042, movement is
   SIM-043, and SIM-040's detection≠selection≠pursuit posture holds.
4. **Losing track is the shipped staleness lifecycle**, pinned at threat
   level (D4): detection stops → the slot ages → `updateKnowledge` prunes
   it → `findKnownEntity` answers null. No new "tracked" state; SIM-042
   composes `findKnownEntity` + `factIsStale` for its pursue-vs-search
   discriminator (first-consumer rule again).
5. **Uncertainty = staleness + absence** (D6, owner ruling Q3): confidence
   stays constant (`kDefaultObservationConfidence`; SIM-040 D10's pin
   rides), there are no per-definition memory windows, and the
   awareness→windows wiring stays SIM-036 D10's recorded deferral.
6. **The no-leak boundary is structural and re-pinned** (D6): knowledge is
   payload-only (SIM-014's handler), belief queries never read `findAgent`,
   and the threat-level batteries pin that a character's post-loss movement
   never appears in any belief.

## 1. Scope

### 1.1 What this proposal designs

The ticket's five implementation details, mapped:

| Ticket detail | Where it lands |
|---|---|
| "Give each threat a `KnowledgeBase`" | **Already shipped**: `spawnThreat` attaches the empty component (SIM-039's spawn set; threat.hpp's "SIM-041 fills it" note) and the component-based `installKnowledge` handler fills it from spawn (threats.md's "Perceptually live from spawn"). This ticket **pins** it at threat level (§5.1) and resolves the placeholder comments; no new attach path. |
| "Track detected characters, last-known positions and heard disturbances" | Detected characters and last-known positions: the shipped `KnownEntity` slots (whole-record last-wins). Heard disturbances: the shipped append-only log already records every `kHearing` delivery with its `reason`; the **gap is the query surface** — `recentHearings` (D2) is the new code. |
| "Support stale information and uncertainty" | Staleness is shipped and derived, never stored (SIM-014). This ticket pins the lifecycle at threat level (§5.3–5.4) and records the uncertainty ruling (D6): confidence stays constant; uncertainty is staleness plus slot absence. |
| "Allow threats to investigate remembered locations after losing a target" | Knowledge-layer support (owner ruling, Q1 — §3 D5): after a loss, the last-known position remains queryable within the window (`findKnownEntity`) and heard points remain queryable (`recentHearings`) — the inputs `ObjectiveType::kInvestigate`/`PointTarget` already ship waiting for. The *behaviour* (threats moving to search) is SIM-042/043; threats have no acting systems until then (SIM-040's posture, pinned here too — §5.7). |
| "Do not expose authoritative character locations directly to threat AI" | Structural: the handler is payload-only (SIM-014 R4), `findKnownEntity` answers belief and `findAgent` answers truth, and no code path mixes them (knowledge.md's "Belief versus truth"). This ticket re-pins the split at threat level (§5.4, §5.7) and records the consumer contract for SIM-042/043: threat decision surfaces read belief queries only. |

And the four acceptance criteria:

| Criterion | Where it is pinned |
|---|---|
| "Threats can lose track of characters" | §5.3 (detection stops on room exit; the slot ages past the window; `updateKnowledge` prunes; the belief answers null) |
| "Threats can investigate last-known positions" | §5.4 (knowledge layer per Q1: the lost target's last-known position stays queryable within the window and never reveals the post-loss truth; past the window there is nothing to investigate — the honest answer) |
| "Threats cannot act on information they have not acquired" | §5.7 (undetected characters hold no slot; the no-sense threat's knowledge stays empty; belief never equals unobserved truth; nothing acts at all — the acting systems stay character-guarded until SIM-043) |
| "Knowledge updates are testable independently" | §5.8 (handler-level drive: `publish` + `resolveObservations` with threat tokens, no full turn — test_knowledge.cpp's three-level pattern, threat-scaled) |

### 1.2 What already exists (the gap analysis)

Written before M4's infrastructure landed, several of the ticket's details
are now structurally satisfied. This table is the ticket's honest scope:

| Piece | State | This ticket's work |
|---|---|---|
| Threat `KnowledgeBase` attach | ✅ SIM-039 spawn set | Pin (§5.1); resolve the two "SIM-041 fills it" comments |
| Observation → belief delivery for threats | ✅ SIM-014 handler is component-based; SIM-040 wired the threat senses | Pin (§5.1–5.2) |
| Last-known position/room slots | ✅ `KnownEntity`, whole-record last-wins | Pin at threat level |
| Heard-disturbance tracking | ⚠️ The log records every `kHearing` delivery; **no query surface** | **`recentHearings` — the new code** (D2) |
| Staleness + prune | ✅ SIM-014, derived never stored | Pin the lifecycle at threat level (§5.3) |
| Loss of track | ⚠️ Falls out of the staleness lifecycle; unpinned for threats | Pin (§5.3–5.4); no new state (D4) |
| Investigation of remembered locations | ⚠️ Knowledge inputs exist once the query ships; behaviour is SIM-042/043 | Q1 ruling (D5); pin the knowledge layer (§5.4) |
| No authoritative leak | ✅ Belief/truth split is structural | Re-pin at threat level (§5.4, §5.7) |
| Independently testable updates | ✅ `installKnowledge`/`resolveObservations`/`updateKnowledge` are standalone entry points | Threat-scaled handler-level battery (§5.8) |

### 1.3 What is deliberately out

1. **Threat behaviour of any kind.** Objectives (SIM-042), planning and
   movement (SIM-043), the `canSearch` capability's consumer (SIM-042/043
   read the flag), attack (SIM-044), hiding (SIM-045). Threats remain
   non-acting; SIM-040's detection≠selection≠pursuit posture holds, and
   §5.7 pins it.
2. **Entity-less disturbances.** `Observation.observed` is an `EntityId`:
   every disturbance today names a detected entity. Sounds with no source
   entity (footsteps in the dark, distant gunshots) are SIM-048's acoustic
   model, and the record-shape revisit is recorded there (§6). D2's
   log-scan query is the seam that survives it: SIM-048 may extend the
   record or add a sibling channel; either way the query's shape (window +
   delivery order + by-value) is the consumer contract SIM-042 codes
   against.
3. **New `KnowledgeBase` storage.** No `disturbances` container, no new
   `KnowledgeFact` kind: `KnowledgeFact` is entity-fact policy
   ("a kind of fact an agent holds **about another entity**") and a
   disturbance is a point belief, not an entity fact. The first-consumer
   rule (SIM-021's deferred-sweep precedent) refuses the container until a
   producer needs it.
4. **Per-definition memory policy.** No threat-authored memory windows or
   depths (owner ruling, Q3): the ticket does not ask for them, and the
   fail-closed generic window is the honest default. `ThreatProperties`
   gains no member.
5. **Awareness-modulated staleness.** SIM-036 D10's recorded deferral
   stands unchanged; `kKnowledgeStaleDuration` remains the seam.
6. **Graded confidence.** Constant `1.0f` until a ticket gives the field
   semantics (SIM-040 D10's pin rides; hearing does **not** get lower
   confidence here — that would be a perception-side stamping change the
   ticket does not ask for, and it would break SIM-040's stamping pins).
7. **The `ThreatDetected` rename** (SIM-040 §6's follow-up — the `observer`
   field naming) stays where SIM-040 left it: with its first payload
   consumer, which is SIM-042.
8. **Cross-agent knowledge sharing/merging** (SIM-047) and **scenario
   authoring of threats** (SIM-046).

## 2. Design decisions

### D1 — Reuse `KnowledgeBase` as-is; no threat-specific knowledge type

SIM-014 §5.1's ruling, honoured literally: "#41 builds on this component,
not beside it." There is no `ThreatKnowledge` struct, no parallel store, no
new component. A threat's knowledge **is** its `KnowledgeBase`, filled by
the same one handler every agent shares — so the non-omniscience boundary
stays structural: events become belief through exactly one code path, and
only into the component the record names. The ticket's "give each threat a
`KnowledgeBase`" is satisfied by the shipped spawn set plus this ticket's
pins and content queries.

### D2 — Heard disturbances: a read-side query over the log; no new storage

The new surface, and the ticket's only new production code:

```cpp
/// The observer's hearing observations within the window (delivery order).
std::vector<Observation> recentHearings(const WorldState &world,
                                        EntityId observer,
                                        SimTimePoint now) noexcept;

/// The explicit-window variant: the test seam (the factIsStale pair's
/// pattern).
std::vector<Observation> recentHearings(const WorldState &world,
                                        EntityId observer,
                                        SimTimePoint now,
                                        SimDuration window) noexcept;
```

Contract details:

- **Filter**: `obs.reason == ObservationKind::kHearing`, nothing else. No
  content filtering (R4 posture — records are data; the `observed` token is
  never validated against the registry here, exactly as in the handler).
- **Freshness**: a record is returned iff its age (`now - obs.time`) is
  **≤ window** — the complement of the staleness rule (stale is strictly
  *past* the window; an age exactly equal to the window is still recent,
  the same boundary knowledge.md pins for facts). Future-dated records
  (negative age) are returned: the fail-safe direction staleness already
  takes — belief is held longer, never dropped early.
- **Order**: delivery order (log order). The log is append-only and the
  bus delivers in publication order, so the result is deterministic.
- **By value, never by reference**: the log is append-only, but
  `push_back` can reallocate its storage, so pointers into it would dangle
  after the next delivery. `Observation` is a small value type; copies are
  the safe shape. (The KB itself stays reachable through `findKnowledge`
  for callers that want the live containers.)
- **Fail-safe**: invalid, stale, foreign or garbage observer tokens, a
  destroyed observer, or a component-less observer answer the empty vector
  — the `findKnowledge` posture, never throws, never UB.
- **Kind-agnostic observer**: the parameter is an `EntityId` (the
  component-based shape of every knowledge query). Threats are the ticket's
  subject; the query works for any `KnowledgeBase` holder, because the
  knowledge layer does not know kinds (D1).
- **Naming ruling**: `recentHearings`, not `recentDisturbances` — the name
  says what the records *are* today (hearing observations), while
  "disturbance" is the domain term the docs attach to them (CONTEXT.md's
  new entry; SIM-017 D5's "disturbances are not necessarily entities" is
  recorded as SIM-048's revisit). A query named after a richer type that
  does not exist yet would over-promise.

Why not a `KnowledgeBase` container (§1.3.3): the log already tracks every
delivery — "track heard disturbances" is satisfied by storage that exists
plus the query that surfaces it. A parallel container would double-write
every hearing, need its own prune policy, and serve no producer that needs
it before SIM-048. First-consumer rule.

### D3 — Retention rides `kKnowledgeStaleDuration`; no new constant

The production overload's window is `kKnowledgeStaleDuration` — the same
default every entity fact carries. A disturbance's retention window
coinciding with a fact's staleness window is a real alignment (both answer
"how long does this memory stay usable?"), and inventing
`kDisturbanceMemoryDuration` now would split one policy in two with no
consumer demanding the split. The explicit-window overload is the seam:
when SIM-048's acoustic model rules that heard points age differently from
seen ones, the change is one constant (or one table), not a signature.
The awareness→per-agent-window wiring stays SIM-036 D10's deferral — the
query reads the policy table's default, never an attribute.

### D4 — Losing track is the staleness lifecycle; no new "tracked" state

A threat "tracks" a character exactly while its belief slot is fresh:
detection publishes observations, the handler refreshes the slot, and when
detection stops (room exit, range exit, stealth) the slot ages — `age >
window` answers `factIsStale`, and `updateKnowledge` erases the fully-stale
entry. Every piece of that lifecycle ships; this ticket pins it at threat
level (§5.3). There is no `TargetLost` event, no tracked-set component:
SIM-042's pursue-vs-search discriminator composes the two shipped queries
(`findKnownEntity` for the belief, `factIsStale` for its age) — the
first-consumer rule refuses a convenience query before its consumer, and
the composition is two calls, not a policy.

### D5 — Investigation is knowledge-layer in this ticket (owner ruling, Q1)

AC2's "threats can investigate last-known positions" is delivered as the
**knowledge-side enabler**, not behaviour: after a loss, the remembered
position and the heard points remain queryable within their windows — the
exact inputs `ObjectiveType::kInvestigate`'s `PointTarget { Vec2 point }`
(objective.hpp, shipped waiting since SIM-017) consumes. The alternative
reading — pulling minimal investigate *behaviour* forward — would breach
the posture SIM-040 pinned and SIM-039's headers named: threats have no
decision loop, no planner wiring and no movement until SIM-042/043, and
`canSearch` has no consumer before them. The owner ruled Q1 as recommended;
the ruling is recorded here so the boundary is a decision, not an omission.

### D6 — Uncertainty = staleness + absence; the no-leak boundary re-pinned

Uncertainty gets no new machinery: a belief is uncertain exactly when it
is **old** (the staleness window ages it — D3) or **absent** (the agent
never observed the entity — `findKnownEntity` answers null). Confidence
stays `1.0f` (§1.3.6). Owner ruling Q3 adds no per-definition memory
policy: memory depth and retention are uniform until a ticket rules
otherwise, and the fail-closed generic default is the honest shape.

The no-leak boundary is structural and gets threat-level pins: the handler
is payload-only (SIM-014 R4 — it reads no world state beyond the observer's
own component), belief queries never consult `findAgent`, and §5.4/§5.7
pin the observable consequence: a character's post-loss movement never
appears in any belief, bit-identically. The consumer contract for SIM-042/043
is recorded in knowledge.md's boundaries: threat decision surfaces read
belief queries only; authoritative locations are not threat-AI input.

## 3. Change map

| File | Change |
|---|---|
| `docs/proposals/sim-041-threat-knowledge.md` | **This document.** |
| `include/barricade/world/knowledge.hpp` | The `recentHearings` pair (declarations + contract docs); header doc updates: the disturbance-vocabulary paragraph, the query-surface list, the scope-boundaries note. No struct, enum or constant changes. |
| `src/world/knowledge.cpp` | The two query definitions (a log scan over `findKnowledge`'s result; the production overload delegates to the explicit-window one — the `effectivePerceptionRange` delegation pattern). |
| `tests/test_threat_knowledge.cpp` | **New** — the §5 plan, tag `[threat-knowledge]`, named seed, `SimHarness` + `EventRecorder` pattern. |
| `tests/CMakeLists.txt` | Register the new suite. |
| `docs/systems/knowledge.md` | The threat-content section, the disturbance vocabulary, the query-surface table row, boundaries update. |
| `docs/systems/threats.md` | The `KnowledgeBase` spawn-table row and the boundaries list: SIM-041's content lands; the `canSearch` attribution fix (above). |
| `CONTEXT.md` | The **Disturbance** term (Beliefs section) — the glossary's first concrete form of the concept SIM-017 D5 named. |
| `include/barricade/world/threat.hpp`, `src/world/threat.cpp` | Comment-only: the two "SIM-041 fills it / gives it content" placeholders resolve to what shipped, and the `canSearch` attribution moves from "SIM-041/043" to its actual consumers "SIM-042/043" (SIM-041 ships the knowledge inputs the search reads, not the flag's reader — §1.3.1; recorded post-review, §7.2). |

No changes to perception, the event bus, objectives, the decision loop,
threat spawn behaviour, or any character surface. The full suite is green
before and after (the house regression rule; baseline 717 cases).

## 4. The query contract (summary)

`recentHearings(world, observer, now[, window]) → std::vector<Observation>`:

1. Resolve the observer's `KnowledgeBase` through `findKnowledge`'s
   fail-safe path (invalid/stale/foreign/garbage/destroyed/component-less
   → empty result).
2. Scan the log in delivery order; copy every record whose `reason` is
   `kHearing` and whose age is ≤ the window (negative ages pass — the
   fail-safe direction).
3. Never write; never read authoritative state; never consume randomness.

Determinism: the log order is the bus's publication order; two identical
runs produce bit-identical results (§5.11).

## 5. Test plan

`tests/test_threat_knowledge.cpp`, tag `[threat-knowledge]`, named seed
(`kThreatKnowledgeSeed`), the `SimHarness` + `EventRecorder` pattern, the
shape helpers in the test_threat_perception.cpp spirit (programmatic
rooms; the U-room fixture for the heard-through-walls contrast). Levels:
unit (query on hand-built records), handler-level (direct `publish` +
`resolveObservations`), system-level (harness steps through
`updatePerception` + the installed knowledge path).

1. **Spawn & divergence** — a threat spawns with an attached, empty
   `KnowledgeBase` (no slots, no log, no rooms); after one stepped run, a
   vision-only threat, a hearing-only threat and a no-sense threat share
   one setup and end with **different** knowledge: the vision threat holds
   the slot and no hearing records; the hearing threat holds the slot and
   the hearing records; the no-sense threat holds nothing at all.
2. **Detected characters are tracked** — one detection: the slot carries
   the observation's position, room, time and confidence bit-identically;
   `knownRooms` gains the room; `ThreatDetected` co-fires; at the
   detection instant the belief equals the truth (`findAgent` agrees) —
   the two questions coincide only here, by observation.
3. **Losing track (AC1)** — the target exits to the adjacent room (no
   door): subsequent runs publish nothing for it; the slot stays fresh
   within the window (`factIsStale` false), goes stale past it (true at
   age > 30 s, the strict-past boundary pinned: age == window is fresh),
   and `updateKnowledge` erases it — `findKnownEntity` answers null
   afterwards.
4. **Last-known positions survive the loss (AC2, knowledge layer; the
   no-leak pin)** — after the target leaves: within the window
   `findKnownEntity` still answers the **old** position, bit-identical to
   the last observation; the character's actual post-loss position
   (readable only through `findAgent`) never appears in the belief; past
   the window there is nothing to investigate (null) — the honest answer,
   not a silently refreshed one.
5. **Heard disturbances (D2/D3)** — the U-room, sightline blocked, hearing
   radius covering the arms: the hearing threat's log carries the
   `kHearing` records; `recentHearings` returns them (position and room
   equal the character's, `reason == kHearing`, delivery order); the
   vision-only threat in the same setup observes nothing (the walls block)
   and its query answers empty. Window semantics pinned on the
   explicit-window overload: age == window included, age > window excluded,
   future-dated records included; past the retention window the query is
   empty **while the log keeps the record** (history outlives belief).
6. **Senses are independent channels** — a hearing-only threat hears at
   4 m but not at 8 m (the radius is the pure authored value — SIM-040
   D5 rides); a vision-only threat sees at 8 m with clear LOS and never
   hears; a **both-senses** threat records a visible character as
   `kSameRoom` only (R6 first-kind-wins: enum order is priority) — so its
   `recentHearings` stays empty for seen characters — while a character
   heard around the corner (no sightline) produces the `kHearing` record.
7. **No unacquired information (AC3)** — undetected characters (other
   room, out of range) hold no slot for the threat; the no-sense threat's
   `KnowledgeBase` stays empty through stepped runs; the belief-vs-truth
   split holds under movement (§5.4's pin, threat-scaled); and nothing
   acts: after detections the threat's `MovementState` is idle and no
   objective/plan surface moved (SIM-040's separation, re-pinned).
8. **Knowledge updates are independently testable (AC4)** — handler-level
   drive, no full turn: `installKnowledge`, `publish` a seam-injected
   `ObservationMade` naming the threat as observer (`reason == kHearing`),
   `resolveObservations` → the slot and log update for the threat only; a
   non-observation event stays queued (test_knowledge.cpp's pattern,
   threat-scaled); the second observer's knowledge is untouched.
9. **Destroy integrity** — destroying the observed character drops its
   slot from every `KnowledgeBase` (the shipped `EntityDestroyed`
   handler); the log keeps the raw record — and the query still surfaces
   the dead entity's record (the R4 posture, pinned post-review); a
   destroyed observer's query answers empty (no dangling).
10. **Query fail-safe battery** — invalid, foreign (a character
    token), garbage and destroyed observer tokens → empty; a component-less
    observer → empty; an empty log → empty; the production overload's
    window equals `kKnowledgeStaleDuration` (the delegation pinned by
    comparing against the explicit-window call at that window). (The
    plan's "stale" token case rides the destroy test's destroyed-observer
    pin: a token's staleness is `findKnowledge`'s shipped `valid()`/
    `tokenToEntt` gate, which SIM-014's own battery pins — no separately
    constructed version-stale token.)
11. **Determinism** — two identical worlds + the same operation sequence →
    bit-identical `KnowledgeBase` state and bit-identical `recentHearings`
    output (the two-run comparison, test_knowledge.cpp's pattern).

Gate: the full suite green before and after (baseline 717 cases; this
ticket adds the `[threat-knowledge]` suite).

## 6. Follow-ups (ticket-indexed)

- **SIM-042** — the first consumers: `kInvestigate`/`PointTarget` candidate
  generation reads `recentHearings`; search-last-known-location reads
  `findKnownEntity` + `factIsStale` (the pursue-vs-search discriminator,
  D4's composition); the `canSearch` capability flag's first reader; the
  knowledge-based urgency SIM-022 billed here ("a belief about to go go
  stale") becomes readable through the shipped staleness queries; the
  `ThreatDetected` rename decision (SIM-040 §6) lands with this ticket's
  first payload-by-name consumer.
- **SIM-043** — search/investigate behaviour: how a threat's movement
  reaches a remembered location (the knowledge inputs ship; the acting
  surface does not).
- **SIM-048** — the acoustic model behind `kHearing` and **entity-less
  disturbances**: `Observation.observed` is an `EntityId`, so a sound with
  no source entity needs a record-shape ruling (extend the record, add a
  sibling channel, or author a disturbance event); D2's query shape is the
  seam SIM-042 codes against either way. A dedicated disturbance retention
  window (D3's seam) is ruled here if the acoustic model needs it.
- **The noise/audibility ticket** — attribute modulation of hearing
  (SIM-040 D5's deferred half); the knowledge layer is unaffected (it
  reads whatever perception stamps).
- **Awareness → per-agent staleness windows** — SIM-036 D10's deferral,
  unchanged; `recentHearings`'s production window rides the same seam.

## 7. Implementation record

### 7.1 Files as built

| File | What landed |
|---|---|
| `docs/proposals/sim-041-threat-knowledge.md` | **This document** — D1–D6 with the three owner rulings (Q1–Q3), the §1.2 gap analysis, the change map, the 11-case test plan, the follow-up index. |
| `include/barricade/world/knowledge.hpp` | The `recentHearings` pair (declarations + full contract docs: window semantics, by-value rationale, fail-safe posture, naming ruling); the file-header SIM-041 paragraph. No struct, enum or constant changes. |
| `src/world/knowledge.cpp` | The two query definitions: the production overload delegates to the explicit-window one with `kKnowledgeStaleDuration`; the scan filters `reason == kHearing`, admits `age <= window` (negative ages pass), copies by value in delivery order. |
| `tests/test_threat_knowledge.cpp` | **New** — 11 `TEST_CASE`s, tag `[threat-knowledge]`, named seed `0x0411DEA75`, the §5 plan as built (including the two post-review pins: the dead-record query consequence in the destroy test, and the one-way-channel character-side assertion in the divergence test that replaced an unused variable). |
| `tests/CMakeLists.txt` | Suite registration. |
| `docs/systems/knowledge.md` | The `recentHearings` bullet in "The idea"; the new "Threat knowledge and disturbances (SIM-041)" section; three boundaries bullets (SIM-041 read-side, entity-less disturbances deferred, no per-definition policy) + the threat-AI consumer contract bullet (post-review). |
| `docs/systems/threats.md` | The `KnowledgeBase` spawn-table row (SIM-041's content is read-side); the boundaries list (knowledge content landed on the knowledge layer); the `canSearch` attribution fix (SIM-042/043). |
| `CONTEXT.md` | The **Disturbance** term (Beliefs section) — the glossary's first concrete form, with the entity-less sense explicitly deferred to SIM-048. |
| `include/barricade/world/threat.hpp`, `src/world/threat.cpp` | Comment/doc-only: the two "SIM-041 fills it / gives it content" placeholders resolve to what shipped; the `canSearch` attribution moves to SIM-042/043 (both the capability list and the struct member comment). |

### 7.2 Deviations from the plan

1. **The `canSearch` re-attribution** (post-review, ticket finding 2): the
   change map originally described threat.hpp/cpp as carrying only the two
   placeholder resolutions; the diff also moves `canSearch`'s attribution
   from "SIM-041/043" to "SIM-042/043" (threat.hpp's capability list and
   member comment, threats.md's capabilities bullet). In-scope — the Q1
   ruling makes SIM-041 the shipper of the knowledge inputs, not the
   flag's reader — and consistent with sim-039 §6's indexing; recorded in
   §3 post-review.
2. **The dead-record query pin** (post-review, quality finding 5): the
   destroy test gained one assertion — after the observed character is
   destroyed, `recentHearings` still surfaces the dead entity's hearing
   record — pinning the R4 consequence explicitly instead of leaving it
   to documentation.
3. **The one-way-channel assertion** (build warning, pre-review): the
   divergence test's `guardC` was initially unused; it became an
   assertion that the character observes the no-sense threat while the
   threat never learns the character exists — the channel's one-wayness,
   pinned from the character side.
4. **Two comment corrections** (post-review, quality findings 1–2): the
   AC1 test's age comment (time advances before systems run, so the age
   is 2 s, not 3 s) and the determinism test's left-arm comment (R6
   supersedes the hearing claim — no `kHearing` record exists for the
   seen pair).
5. Everything else is exactly the §3 change map. The plan's §5.10
   "stale token" case is noted there as riding the destroy test's
   destroyed-observer pin (both reviewers independently observed the
   reuse; no separately constructed version-stale token).

### 7.3 Review rounds

**Round 1 — ticket conformance (`review-ticket-041`): CONFORMS WITH
NOTES.** Zero blockers/majors. Verified with evidence: every §1.2 gap
analysis claim true (spawn attach, handler delivery, slot upsert,
payload-only handler all confirmed in code, not aspirational); all four
ACs pinned by non-vacuous tests (the stream-purity allowlist and the
`REQUIRE_FALSE(belief == truth)` leak pin called out as strong
non-vacuity); D1–D6 honored exactly; the change map matches `git diff`
precisely; docs make no overclaims; follow-up indexing consistent with
sim-039/sim-040 §6 and objectives.md. Findings and dispositions:

1. *Minor* — D6 claimed the SIM-042/043 consumer contract was recorded
   verbatim in knowledge.md's boundaries; it was not. **Resolved:** the
   contract sentence added to the boundaries list.
2. *Minor* — §3 under-enumerated the `canSearch` re-attribution.
   **Resolved:** §3 rows updated (7.2.1).
3. *Nit* — §5.10's "stale" token case rides the destroy test's pin.
   **Resolved:** noted in §5.10 (7.2.5).
4. *Nit* — Status line/§7 pending. **Resolved:** this section.

**Round 2 — quality/safety (`review-quality-041`): SHIP WITH NOTES.**
Zero blockers/majors. Traced and clean: the window arithmetic (signed
chrono subtraction, exact complement of `factIsStale`, negative ages
pass); by-value copies with the reallocation rationale; fail-safe via
`findKnowledge`; mutation-reasoning non-vacuity for all 11 cases (a
dropped filter, a `<` instead of `<=`, rejected negative ages, or a wrong
default window each fail a named test); U-room geometry and distances
verified; no aliasing/dangling hazards; docs match code; the pair mirrors
the `factIsStale` production/test-seam precedent; first-consumer rule
honoured. Findings and dispositions:

1. *Nit* — the AC1 test's age comment was off by one (clock order).
   **Resolved:** comment corrected (7.2.4).
2. *Nit* — the determinism test's left-arm comment implied a hearing
   record R6 supersedes. **Resolved:** comment corrected (7.2.4).
3. *Nit/observation* — stale-token coverage (same observation as round
   1, finding 3). **Resolved:** noted in §5.10.
4. *Observation* — `recentHearings` is the first `noexcept` query that
   can allocate (OOM-terminate is the house-consistent outcome). No
   change; recorded here so the note exists.
5. *Observation* — optionally pin the query's answer on destroyed-
   entity records. **Resolved:** the pin added (7.2.2).

Build hygiene note (round 2): the all-targets build emits the 4 known
pre-existing `-Wmissing-designated-field-initializers` warnings in
`tests/test_sim_session.cpp` plus 2 pre-existing toolchain-origin
`-Wdeprecated-declarations` warnings (libstdc++ `get_temporary_buffer`
via `std::stable_sort`, instantiated from files byte-identical to HEAD).
None are producible by this change surface.

### 7.4 Verification

- New suite `[threat-knowledge]`: **11 cases / 308 assertions**, green.
- `[threat]` 13 cases / 437 assertions; `[threat-perception]` 12 / 424;
  `[knowledge]` 14 / 205; `*perception*` 36 / 771 — all green.
- **Full suite: 728 cases / 271,488 assertions, all passing** (baseline
  717 cases pre-ticket; +11, zero regressions). All-targets build clean
  (only the pre-existing warnings recorded in §7.3).
- 80-column check (char-aware) on every touched code file: all new lines
  ≤ 80 (the only >80 lines in the surface are pre-existing SIM-014
  declarations and markdown table rows in the house's existing style).