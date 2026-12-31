# Knowledge

SIM-014 (M1 — Core simulation) adds the belief layer: every character
carries an independent record of what its perception has observed (see
[CONTEXT.md](../../CONTEXT.md) for the Knowledge term). SIM-013 made
perception the only channel through which agents learn about the world;
this ticket is the first durable consumer of that channel — the subscriber
that converts `ObservationMade` events into what agents *know*. Before
this ticket, observations were published and evaporated: the bus keeps no
history.

## The idea

Knowledge is **not a class** — it is a component and free functions over
`WorldState&` (the SIM-003 access contract; the `perception.hpp`/
`character.hpp` pattern). The pieces:

- `KnowledgeBase` — the entt component holding one agent's knowledge.
  Attached by `spawnCharacter` (always present, never detached — the
  `Senses`/`MovementState` precedent), queried through `findKnowledge`.
  Three containers: `known` (the belief index — one `KnownEntity` slot per
  observed entity), `observations` (the append-only channel history),
  `knownRooms` (rooms ever observed, cumulative).
- `KnownEntity` — one fact-belief about one entity: last-known position,
  last-known room, the timestamp of the observation that froze them, and
  the observation's confidence. Inert data, overwritten as a whole record.
- `KnowledgeFact` — the closed policy enum (`kPosition`, `kRoom`) that
  keys the per-kind staleness window table. A policy key, not a storage
  key: facts live in typed fields, so the key→type link is structural.
- `installKnowledge(world)` — the subscriber install (once per world,
  before the first resolve). `resolveObservations(world)` — the phase-4
  belief installer: it resolves this turn's `ObservationMade` into belief
  (via the bus's `resolveType`) right after `updatePerception`, so
  generation and the decision loop read the turn's own observations.
  `updateKnowledge(world)` — the prune task, an ordinary `SimTask` beside
  `updatePerception`.
- `recentHearings(world, observer, now[, window])` — the heard-disturbance
  query (SIM-041): the observer's `kHearing`-reason observations within
  the retention window, in delivery order, copied by value. The log
  already tracked every delivery; this is the surface that makes the
  hearing half of it consumable. Since SIM-048 the query has its first
  real producer: `kHearing` records are published by the sound module's
  `emitSound`, not sampled by perception ([sound.md](sound.md)). See
  *Threat knowledge and disturbances* below.

## The update path

Agents never subscribe to the bus individually. One world-level handler,
installed by `installKnowledge`, routes every `ObservationMade` to the
component named by its `observer`:

```
kb = observer's KnowledgeBase                     // fail-safe; drop if absent
kb.observations.push_back(observation)            // log: what was delivered
if slot exists and obs.time < slot.lastObserved:  // guard: never roll back
  return
kb.known[obs.observed] = snapshot(obs)            // belief: atomic whole-record
kb.knownRooms.insert(obs.room)
```

Properties the path pins:

- **Payload only.** The handler reads no world state beyond resolving the
  observer's own component — knowledge is built from observations, never
  from direct world-state inspection (the ticket's requirement, made
  structural).
- **One observer, one component.** Every record names exactly one observer
  and updates exactly that observer's knowledge. Detection stays with its
  observer; there is no path from one agent's perception to another's
  knowledge.
- **Last-wins, atomically.** One slot per entity; the whole record is
  overwritten in one pass, so position, room, time and confidence always
  agree on the instant the observation froze. The bus delivers in
  publication order and simulation time never runs backwards, so
  most-recently-delivered is most-recent — and the monotonicity guard
  keeps a seam-injected older record from rolling back a newer belief.
- **The log records deliveries; the slot holds beliefs.** The log is
  exempt from the guard (history outlives belief); the slot is guarded.
- **Records are data, never content-filtered (R4).** The handler keys a
  slot for any record its observer names — including one naming a dead or
  never-existed entity; staleness prunes the slot later. SIM-048's sound
  records are the tolerance's first real consumers: an entity-less sound
  publishes with the invalid sentinel as `observed`, and the slot it keys
  is pruned by staleness like any other — no handler change (SIM-048 D5).

## Staleness

Staleness is **derived, never stored**. Every fact-belief carries one
timestamp — the instant its snapshot was true — and a fact is stale when
its age exceeds that fact kind's window:

| Piece | Role |
|---|---|
| `kKnowledgeStaleDuration` | the default window (30 s; the seam SIM-030 attributes reserved — **deferred** by SIM-036 D10, see below) |
| `kFactStaleDurations` | per-fact-kind windows, indexed by `KnowledgeFact` (M1: every kind defaults) |
| `staleDurationFor(fact)` | the lookup (fail-closed on the sentinel) |
| `factIsStale(entry, fact, now)` | `age > window` — stale is *strictly* past the window (an age equal to it is still fresh, deliberately the other way round from the range gate) |
| `entryIsStale(entry, now)` | every fact stale — the prune candidate rule |

`updateKnowledge` walks every `KnowledgeBase` in ascending token order and
erases the fully-stale entries; partial staleness (position aged, room
fresh) is a legitimate state consumers may act on — "knows the room, not
the position within it". The log and `knownRooms` are never pruned, and no
authoritative state is written at any point: staleness is a pure function
of `(lastObserved, window, now)`.

There is deliberately no per-record TTL on `Observation`: staleness is a
relationship between a record and *now*, not a property of the record, and
reliability policy belongs to the knowledge layer, not perception.

**The awareness seam is deferred, with a record** (SIM-036 D10).
`kKnowledgeStaleDuration` was billed among the three named-constant seams
attributes replace (SIM-030's proposal), and SIM-036 shipped the other two
(`kPerceptionRange`, `kDefaultMovementSpeed`) as neutral anchors of
attribute-scaled functions — but not this one. A fact's staleness window is
memory retention, downstream of detection, and the ticket's awareness
domain is "perception and detection calculations"; wiring it would mean
per-agent resolution inside knowledge's query and prune paths (consulted
by planner, generation and executor) for a mapping the ticket does not ask
for. Awareness → per-agent windows stays a future ruling; the deferral is
recorded here and in `knowledge.hpp`'s seam note so the reservation does
not rot silently.

## Belief versus truth

A `KnowledgeBase` is per-agent and never authoritative. "Where is B?" has
two answers that never mix through this API: `findAgent` (the world's
truth, SIM-010) and `findKnownEntity` (what one agent believes). The last-
known position can age, be pruned, or disagree with reality — none of it
changes where the entity actually is, which is the ticket's last
acceptance criterion made structural.

One documented deviation (proposal D1): the `EntityDestroyed` handler drops
entries for destroyed entities from every knowledge base. Strictly, agents
would otherwise hold current-looking beliefs about entities that no longer
exist; this is a registry-integrity measure (it also covers the common case
of the token-recycling hazard), not perception — the log keeps the raw
records.

## Threat knowledge and disturbances (SIM-041)

SIM-041 builds on this component, **not beside it** (SIM-014 §5.1's
ruling): a threat's `KnowledgeBase` rides the same spawn attach and the
same one handler, and the ticket's surface is read-side only. There is no
`ThreatKnowledge` type and no parallel store — a threat's knowledge *is*
its `KnowledgeBase`, so the non-omniscience boundary stays structural for
both agent kinds.

**Disturbances.** A *disturbance* is the domain term (CONTEXT.md) for what
a hearing observation means to the hearer: "something was heard at point
P, at time T". Since SIM-048 the records carry the sound's room and
position — *where it came from*, not where the hearer stands — and their
producer is the sound module's `emitSound`, not perception (the log
already records every `kHearing` delivery). The
query that surfaces them is `recentHearings(world, observer, now[,
window])` — every record whose `reason` is `kHearing` and whose age is at
most the window, in delivery order, **copied by value** (the log is
append-only, but `push_back` can reallocate, so pointers into it would
dangle). Freshness is the complement of the staleness rule: an age exactly
equal to the window is still recent; a future-dated record passes (the
fail-safe direction — belief held longer, never dropped early). The
production window rides `kKnowledgeStaleDuration` — **SIM-048's Q-D
ruling (2026-12-31): shared retention window, no split**; heard points age
like every other fact, and the explicit-window overload stays the seam for
the day heard points must age differently from seen ones. The query is
kind-agnostic about the observer (an `EntityId`, the component-based
shape of every knowledge query) and fail-safe: invalid, garbage, foreign,
destroyed or component-less tokens answer the empty vector.

**Losing track** is the shipped staleness lifecycle, with no new state:
detection stops → the slot ages → `factIsStale` answers true past the
window → `updateKnowledge` prunes it → `findKnownEntity` answers null. A
threat "tracks" a character exactly while its belief slot is fresh;
SIM-042's pursue-vs-search discriminator composes `findKnownEntity` +
`factIsStale` — the first-consumer rule's wait is over (SIM-041 D4: a
convenience query is refused before its consumer; SIM-042 is it).
**SIM-048 makes the producer side real**: the sound module's emitters
fall silent when their source stops (a still agent emits no footstep —
D9), so a hearing-driven belief stops refreshing on its own, ages and is
pruned — the loss-of-track lifecycle now runs from *silence*, not only
from death or distance. Hearing-driven pursuit becomes "follow the
noise", and standing still becomes a real counter-play (SIM-048 D4's
intended behaviour change, pinned); past the unobserved gap, SIM-045's
`kSearchHidden` rule owns the case it previously could not.

**Investigation is knowledge-layer** (SIM-041 D5, owner ruling): after a
loss, the remembered position stays queryable within the window and the
heard points stay queryable — the inputs `ObjectiveType::kInvestigate`'s
`PointTarget` consumes. SIM-042 generates those `kInvestigate` objectives
(the investigate and search rules); the *behaviour* — threats moving to
search — is SIM-043. Threats remain non-acting until then.

**Uncertainty = staleness + absence** (SIM-041 D6, owner ruling): a
belief is uncertain exactly when it is old or absent. Confidence stays
`1.0f` for every perception-path fact (SIM-045 amended: search-discovery
observations ride the same channel with a graded confidence — the field's
first grader, stored and queried like any other; the *uncertainty rule*
itself is untouched — it is staleness and absence, not the confidence
field). There are no per-definition memory windows — memory depth
and retention are uniform until a ticket rules otherwise.

## Determinism

Handler execution follows publication order; the prune task and the
destroy-invalidation walk holders in ascending token order (the SIM-012
rule — explicit sort, never entt's create/destroy-dependent iteration);
`std::map`/`std::set` iterate in id order; no randomness is consumed.
Identical setups and operation sequences yield bit-identical knowledge
state — pinned by a two-run comparison test.

## Boundaries

M1 knowledge is deliberately small:

- Last-wins belief only — no revision, no source weighting, no merging.
  Contradictory beliefs between agents simply coexist (reconciliation is
  SIM-047's territory, communication).
- Two fact kinds (`kPosition`, `kRoom`), both on the default window;
  per-entity staleness overrides are not proposed.
- Confidence is **no longer constant, but only for one producer**: SIM-045
  gave the field its first grader — a search-discovery observation carries
  the clamped contest probability (the executor publishes it; this layer
  installs it unchanged). The vision path and the sound module's hearing
  records keep stamping 1.0 in v1 (SIM-048 D5's sanctioned fallback —
  arrival-strength grading is a recorded refinement); attribute-driven
  grading of *those* paths stays SIM-030+'s reserved territory.
- No attribute-modulated staleness — the deferral above (SIM-036 D10);
  awareness → per-agent windows is a future ruling, not a silent gap.
- `knownRooms` cumulative and never aged; the observation log unbounded.
- The destroy-invalidation walk is O(K) per destroyed entity (K =
  knowledge holders at that moment) — fine at M1 scale; a note on record
  for SIM-039's threat-scale entity churn.
- Threats attach their own `KnowledgeBase` from SIM-039 (the component is
  agent-level, `EntityId`-keyed — no schema change); SIM-041 builds on it,
  read-side only (*Threat knowledge and disturbances* above).
- Entity-less disturbances **ship with SIM-048**: the sound module
  publishes `kHearing` records whose `observed` may be the invalid
  sentinel — a sound whose source was not detected — and the handler's
  documented tolerance (R4, above) keys the slot that staleness prunes;
  `recentHearings` carries the record regardless (*"the observed token
  is never validated here"*). All four v1 emitters are entity-sourced;
  the entity-less input stays supported for future producers (SIM-057's
  hazards). The wider *Disturbance* sense (CONTEXT.md) is now shipped
  (SIM-041 §6's record-shape revisit, resolved).
- No per-definition memory policy (SIM-041 D6, owner ruling): retention
  and depth are uniform until a ticket rules otherwise.
- The threat-AI consumer contract (SIM-041 D6): decision surfaces read
  belief queries — `findKnownEntity`, `factIsStale`, `recentHearings` —
  for every fact about a **target**; a target's authoritative location
  (`findAgent`) is never threat-AI input. **SIM-042 is now the consumer** —
  the threat generation rules read exactly these belief queries for target
  information. `findAgent` appears only for the generating threat's **own**
  state (its room) and as a liveness/kind gate — never as a target's
  location (SIM-042 D3.3). SIM-043's action systems inherit the contract.
  **SIM-045 extends it by usage, not by change**: the `kSearchHidden`
  rule's unobserved-gap gate reads the belief entry's `lastObserved`
  through the shipped queries (an entry whose most recent observation is
  older than `kSearchSightGap` is the hidden case) — belief-only, the same
  contract; the search discovery that ends the gap rides back in through
  the one observation channel (`ObservationMade` → `installKnowledge`
  unchanged, now with a graded confidence — above).
- The update ordering beside perception, movement and decisions — and the
  snapshot-fairness guarantees around it — is SIM-016's, not this ticket's
  (resolved: [turn-resolution.md](turn-resolution.md)).

## References

- Proposal and decisions: `docs/proposals/sim-014-character-knowledge.md`,
  `docs/proposals/sim-036-attribute-modifiers.md` (the deferred staleness
  seam, D10), `docs/proposals/sim-045-hiding-and-detection.md` (the
  graded-confidence observation — the field's first grader),
  `docs/proposals/sim-048-sound-propagation.md` (the sound records, the
  entity-less delivery — D5, the shared retention window — Q-D)
- Tests: `tests/test_knowledge.cpp`
- Related: `docs/systems/perception.md` (the observation channel this
  subscribes to), `docs/systems/sound.md` (the first real producer of
  `kHearing` records), `docs/systems/characters.md` (the authoritative location
  state belief is kept against), `docs/systems/objectives.md` (SIM-042 —
  the threat generation rules that consume this component's belief queries),
  `docs/systems/event-system.md` (the delivery model)
- Verification surface: the blueprint editor's observation view shows the
  selected agent's knowledge base — the session installs this subscriber at
  apply time (`docs/systems/blueprint-editor.md`)