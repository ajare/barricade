# Relationships

SIM-035 (M3 — Character attributes and psychology) establishes the social
layer between agents: the directed state one agent holds toward another,
its five independent dimensions, the single write path that moves them and
the queries that read them without coupling to any AI implementation. The
design proposal is
[sim-035-relationships-and-trust.md](../proposals/sim-035-relationships-and-trust.md).
See [CONTEXT.md](../../CONTEXT.md) for the Relationships term.

## The idea

Characters act in a world together, and the world is social: two agents can
be friends, rivals, dependents or strangers to each other, and those stances
differ per direction — A may trust B while B distrusts A. Relationships are
that stance, as runtime state:

- **Directed.** A relationship is what the *holder* feels toward the
  *target*. "A trusts B" lives in A's state; B's own state toward A is a
  separate entry that nothing synchronises. Asymmetry is structural, not a
  sync rule.
- **Individual.** Every agent carries its own map. Two characters spawned
  from one definition share nothing social — relationships are never
  authored data, never definition content (the SIM-010
  definition/runtime split).
- **Multi-dimensional.** Five independent axes — friendship, trust,
  loyalty, hostility and dependency — each 0–100. Hostility is its own
  axis, never the negative of friendship: an agent can be hostile toward
  someone it also depends on, and the independence holds structurally
  because each dimension is its own array slot.
- **Lazy.** An absent pair *is* the neutral relationship ("no particular
  feeling toward this agent"); the map stores nothing until a value
  actually moves. Queries answer absence as neutral without the caller
  knowing the storage rule.
- **Queried, never assumed.** No system, decision or objective reads a
  relationship automatically. SIM-036 shipped the first AI-side contact —
  the decision seam: `EvaluationContext.towardTarget`, resolved per
  candidate at the chain tier through `findRelationship` (an `EntityTarget`'s
  agent, neutral otherwise; owner ruling 13). SIM-037 wrote the
  arithmetic that reads it: `relationshipAffinityPull` modulates the
  benefit raw (the four attachment dimensions raise, hostility lowers);
  a neutral relationship pulls 0, so every fail-safe miss stays inert.
  SIM-049 (cooperation) and SIM-050 (group cohesion) consume the
  iteration surface. The data exists before its consumers, and every
  consumer is a deliberate read.

## The dimensions: a closed vocabulary

`RelationshipDimension` is a closed, append-only enum with the
[objectives](objectives.md)/[actions](actions.md)/[attributes](attributes.md)
completeness discipline: a `kCount` sentinel, `kAllRelationshipDimensions`
listing every dimension in declaration order, and `static_assert`s catching
any omission at compile time.

| Dimension | Meaning |
|---|---|
| `kFriendship` | Positive attachment: the pull toward the other's company |
| `kTrust` | Reliance: the expectation that the other acts predictably and safely |
| `kLoyalty` | Commitment: standing by the other through difficulty |
| `kHostility` | Antagonism: ill will toward the other — its own axis, never the negative of friendship |
| `kDependency` | Need: how much the agent relies on the other (support, protection, resources) |

Adding a sixth dimension later is a one-line enum change — the validation
loop, `neutral()`, `tryCreate`'s explicit parameters and the test battery
all iterate `kAllRelationshipDimensions` sized by
`kRelationshipDimensionCount`, so coverage follows automatically.

## The value: `Relationship`

One agent's directed social state toward another: five dimension values on
the unsigned 0–100 scale (`RelationshipValue`, an `int32`), validate-once
(the `PsychologyState`/`PhysicalCondition` posture):

- `Relationship::tryCreate(friendship, trust, loyalty, hostility,
  dependency)` — all-or-nothing: any value outside the range rejects the
  whole state. Out-of-range input is rejected, never repaired (clamping
  here would hide authoring bugs and invent a second scale rule).
- `Relationship::neutral()` — every dimension at 0: "no particular feeling
  toward this agent". The value an absent pair *is*.
- `Relationship::withDelta(dimension, delta)` — the clamped value rule:
  pure, overflow-safe (the comparison is against the distance to the bound,
  never against `value + delta`), the definition of the scale's only
  runtime semantics. `applyRelationshipDelta` routes through it so the
  clamping rule exists exactly once.
- `Relationship::get(dimension)` — the invariant holds by construction:
  every instance satisfies the range, no bounds check needed.

Unsigned because every dimension is a **magnitude of one feeling**, not a
disposition: there is no meaningful "zero direction" the way personality's
signed scale has one (SIM-031 D3's contrast; the same reading as
`PsychologyValue` and `ConditionValue`).

## The component: `RelationshipMap`

```cpp
struct RelationshipMap {
  std::map<EntityId, Relationship> outgoing;
};
```

One entt component per agent, attached **empty** at spawn by
`spawnCharacter` beside `CharacterState`, `KnowledgeBase`,
`PhysicalCondition` and `PsychologyState` — the runtime-state family — and
**never detached** (the SIM-010 rule: runtime state attaches at spawn and
stays for the entity's life).

- **Direction is outgoing**: what the holder feels toward the targets. The
  target's own map is a separate component the write path never touches —
  that is the whole of the asymmetry guarantee.
- **Ordered by `EntityId`** for deterministic iteration (the
  `KnowledgeBase::known` rationale — never entt's create/destroy-dependent
  order).
- **Lazy entries**: an entry exists from the first delta write that
  actually moves a value onward; a no-op write materialises nothing. The
  map never holds an entry that no operation moved.
- **Not authored data**: not a member of `CharacterProperties`/
  `CharacterDefinition` — two characters spawned from one definition share
  nothing social.

Rejected designs, recorded: a world-owned relationship manager (a second
write surface and a second lifetime to keep honest — the component form
makes every relationship resolve through the entity that holds it), and
dense pre-population (O(n²) memory and a spawn/destroy lifecycle
obligation for data the lazy form already answers).

## The write path: `applyRelationshipDelta`

```cpp
Status applyRelationshipDelta(WorldState &world, EntityId from, EntityId to,
                              RelationshipDimension dimension,
                              RelationshipValue delta);
```

The **only** mutation path — the `applyPsychologyDelta` sibling:

1. **Validate first** (all reads, nothing mutates until every check
   passes): `from` and `to` resolve to live entities; `from != to` (a
   self-relationship is a programming error); the holder carries
   `CharacterState` and the component (only characters own a
   `RelationshipMap`); the target resolves as **any live agent** through
   `findAgent` — SIM-103 widened the target guard from characters to
   agents (SIM-039's recorded extension point: authored relationships
   involving threats; the `EntityId` parameters mean the widening is a
   validation change, never a signature change); non-agent entities
   (rooms, bare entities) still fail closed. Any failure returns
   `Status::kFailure` with no state change and no event.
2. **Clamp once**: the current value (neutral when the entry is absent)
   moves through `Relationship::withDelta` — a delta over the cap lands at
   the cap, under the floor at the floor. Clamping is the semantics, never
   rejection.
3. **Write atomically**: the entry is created (or updated) only when the
   value actually moved. A no-op — a zero delta, or a delta clamped at a
   boundary the pair already sits at — returns `Status::kOk`, publishes
   nothing, and materialises **no entry**: absence stays neutral rather
   than becoming a stored zero.

## The event: `RelationshipChanged`

```cpp
struct RelationshipChanged {
  EntityId holder;              // whose map moved — the agent feeling
  EntityId target;              // toward whom the feeling is directed
  RelationshipDimension dimension;
  RelationshipValue before;     // post-clamp
  RelationshipValue after;      // post-clamp
};
```

Published by `applyRelationshipDelta` — the event's name is a promise that
something moved, so a clamped no-op publishes nothing (the
`PhysicalConditionChanged`/`PsychologyChanged` discipline). The payload is
**cause-agnostic**: a scenario author's adjustment, (SIM-044) attack-driven
hostility and (SIM-049) cooperation-driven trust are indistinguishable on
the bus — the producer knows, and diagnostics read the stream. `before`/
`after` are the in-range values straddling the change. (SIM-044's
attack-driven deltas **fire** — SIM-103 widened the write path's target
guard to accept any live agent, so a threat attacker lands; see *The
producer posture* below.)

This is the ticket's "relationships can change through simulation events",
shipped as the mechanism reading: the sole write path announces every real
change on the bus, and event handlers are the channel through which
changes happen — the shipped handler being the cleanup subscriber below.
Automatic producers (what moves a relationship without an author call) land
with their owning tickets; the bus is ready for them because every write
already announces itself.

## The queries

```cpp
const RelationshipMap *findRelationshipMap(const WorldState &world,
                                           EntityId id) noexcept;
const Relationship *findRelationship(const WorldState &world, EntityId from,
                                     EntityId to) noexcept;
```

The `findPsychologyState` shape — runtime component resolution, fail-closed
at every step (invalid, stale, foreign or garbage tokens; dead entities;
live entities without `CharacterState` or without the component): never
throws, never UB. `findRelationship` additionally answers **null for an
absent pair** — absence *is* neutral, and callers that want the neutral
value construct `Relationship::neutral()` rather than have a dangling
pointer dressed up as data.

**Target-liveness re-check** (the knowledge double-safety posture): the
target token is re-validated through `EntityRegistry::valid` before
answering, so an entry pointing at a destroyed agent is inert even where
`installRelationships` was never called. The packed generational token
makes the hazard structural: a reused slot mints a *different* token (the
entt version bits differ), so a stale entry can never alias the new
occupant.

No fraction-style resolver ships in this module (the `fearFraction`
precedent: that shipped because SIM-033's decision seam consumed it in
the same ticket). SIM-036's decision seam reads pairs directly instead —
the chain tier resolves `findRelationship(world, agent, target)` per
candidate into `EvaluationContext.towardTarget` (a `.cpp`-local helper,
the `braveryFractionOf` posture; an absent pair *is* neutral, so no
fallback value exists to name). SIM-037's call, now shipped: the
per-dimension conversion (`relationshipDimensionFraction`) and the
affinity pull (`relationshipAffinityPull`) live on the **scoring side**
(`objective_scoring.hpp`), beside the arithmetic that consumes them —
this module stays a pure data module, and the validated values need no
resolver of their own.

## Lifecycle cleanup: `installRelationships`

```cpp
void installRelationships(WorldState &world);
```

Subscribes the `EntityDestroyed` handler that erases the destroyed token
from every holder's map — a registry-integrity measure rather than
gameplay: holders would otherwise keep entries for agents that no longer
exist. Call **once per world, before the first resolve** (the bus has no
unsubscribe API — the `installKnowledge` precondition); the editor's sim
session installs it beside `installKnowledge`. No production system calls
it — like `installKnowledge`, it is a wiring obligation, not a scheduled
step.

The double safety is deliberate (the knowledge proposal D1 precedent): the
handler keeps the maps clean and the iteration surface free of dead tokens;
the liveness re-check keeps the queries honest even where the handler was
never installed. Double-install is wasteful, not wrong: the erase is
idempotent.

## The producer posture — what this is not

- **The first producer fires (SIM-044 wired it; SIM-103 resolved
  Finding 1).** Q2-A ruled "ship the fear + hostility/trust producers" at
  the attack resolution, and the code ships all three call sites: the
  executor's `resolveAttack` calls `accumulateFear` (fear — ships and
  fires; see [psychology.md](psychology.md)) plus `applyRelationshipDelta`
  for hostility (+`kAttackHostilityDelta`) and trust (−`kAttackTrustLoss`
  — isolated placeholder constants, flagged for SIM-063), on a
  **character** target, hit or miss. The hostility/trust deltas shipped
  inert under SIM-039's character-only kind guard (Finding 1 — a threat
  attacker has no `CharacterState`, so the write path rejected them);
  **SIM-103 resolved this** by widening the target guard to any live agent
  (`findAgent`), so a threat attacker now lands: the victim gains
  hostility toward the threat (+5) and loses trust (−5, clamped — a no-op
  at the 0 floor on a neutral victim). The consequence: an attacked
  character becomes AFRAID (risk-damped scoring, group propagation)
  **and** hostile/distrustful toward the threat.
- **No producers ship beyond that.** Nothing else in the simulation moves
  a relationship without an author call: no drift toward neutral, no
  automatic accumulation, no producer canonical system of its own — the
  canonical order is [turn-resolution.md](turn-resolution.md)'s to track
  (SIM-042 added `generateThreatObjectives`; relationships adds none), and
  the editor's system panel is untouched. A dynamics rule invented here
  would have to be un-invented or ratified by SIM-049/050 later.
- **No personality or attribute reads.** `kSociability` and `kLeadership`
  are definition-side data with their own billing
  ([personality.md](personality.md), [attributes.md](attributes.md));
  relationships ship the data model those consumers read, and reading one
  would require specifying a dynamics rule the ticket does not contain.
- **Arithmetic lives in the scorer, not here.** The queries are the
  contract; no decision, objective or order surface *computes* with a
  relationship. SIM-036 passed the value into the choosing path (owner
  ruling 13 — `EvaluationContext.towardTarget`, resolved per candidate);
  SIM-037 shipped the arithmetic that reads it — the affinity pull in
  `objective_scoring.hpp` (the SIM-033 `fearFraction` seam precedent);
  SIM-049 and SIM-050 consume the iteration surface.
- **No events beyond `RelationshipChanged`.** The cleanup handler consumes
  `EntityDestroyed`; nothing else subscribes.
- **No group-level state.** Cohesion and group sentiment are SIM-050's,
  computed from individual relationships — never stored alongside them.

## Determinism

The map is ordered by token; the cleanup handler's holder walk sorts
explicitly (the SIM-012 rule — entt's iteration order depends on the
create/destroy history). Writes are deterministic functions of
(world, from, to, dimension, delta): the same operation sequence on two
worlds yields identical maps and identical event streams (pinned by the
journal test in `tests/test_relationships.cpp`). The event stream is the
deterministic record: two worlds that agree on the stream agree on every
map.

## Boundaries

- No relationship *changes* without `applyRelationshipDelta` — no direct
  map writes from outside the module.
- No relationship with a non-agent entity (rooms, bare entities) — the
  write path's guards are holder-character + target-any-live-agent.
  SIM-103 resolved SIM-044's Finding 1 from the producer side: the target
  guard widened to any live agent (`findAgent` — SIM-039's recorded
  extension point: authored relationships involving threats; the
  `EntityId` parameters meant no signature change), so the attack's
  hostility/trust deltas fire for a threat attacker (*The producer
  posture* above). Threats still hold no `RelationshipMap` — the holder
  guard stays `CharacterState`-only.
- No authored relationships: a blueprint cannot pre-seed a map. Initial
  social state, if a scenario ever wants one, is a spawn-time write
  through the same path.
- No relationship-driven behaviour ships: the data exists; SIM-036 passed
  it into the decision context (score-inert), and the arithmetic and the
  other consumers are SIM-037/049/050's.
- No persistence: relationships live and die with the world.

## References

- Proposal:
  [sim-035-relationships-and-trust.md](../proposals/sim-035-relationships-and-trust.md),
  [sim-036-attribute-modifiers.md](../proposals/sim-036-attribute-modifiers.md)
  (the decision seam's plumbing, D5/ruling 13),
  [sim-044-threat-attacks.md](../proposals/sim-044-threat-attacks.md)
  (the producers at the attack resolution, D5/Q2-A — Finding 1, resolved
  by SIM-103)
- Ticket: [#35 — SIM-035](https://github.com/ajare/barricade/issues/35)
- Tests: `tests/test_relationships.cpp` (tag `[relationships]`; the
  scenario cases carry `[relationship-scenario]`)
- Related: [characters.md](characters.md) (the definition/runtime split and
  the spawn attach family),
  [physical-condition.md](physical-condition.md) +
  [psychology.md](psychology.md) (the runtime-state module shape this
  module follows: validate-once value, single write path,
  event-only-on-change),
  [knowledge.md](knowledge.md) (the ordered-map component and the
  `EntityDestroyed` cleanup-handler precedent),
  [attributes.md](attributes.md) +
  [personality.md](personality.md) (the definition-side data whose billing
  this ticket corrects — SIM-035 reads neither),
  [turn-resolution.md](turn-resolution.md) (the canonical order — unchanged:
  relationships add no system),
  [attribute-modifiers.md](attribute-modifiers.md) (the seam's first
documentation — resolution, inertness, the mirror-shape loop)
- Precedents: [psychology.md](psychology.md) (the mutation path and the
  cause-agnostic event), [knowledge.md](knowledge.md) (the map component,
  the fail-closed queries and the cleanup handler),
  [physical-condition.md](physical-condition.md) (the validate-once value
  and the clamped-no-op-publishes-nothing rule)