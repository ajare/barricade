# Perception

SIM-013 (M1 — Core simulation) adds basic perception: the simulation's
first non-omniscient information channel (see [CONTEXT.md](../../CONTEXT.md)
for the Observation term). Everything before this ticket read the world
from a god's-eye view — `WorldState` was the one truth and any system could
read any of it. Perception replaces *reading the world* with *receiving
records*: an agent detects another entity only when its senses admit it,
and what arrives is an `Observation` — a timestamped snapshot, never a
live reference and never world-state access.

## The idea

Perception is **not a class** — it is an enum, a component and free
functions over `WorldState&` (the SIM-003 access contract; the
`movement.hpp`/`character.hpp` pattern). The pieces:

- `ObservationKind` — the closed capability enum. One kind serves three
  roles: the capability an agent possesses, the detection rule that
  implements it, and the `reason` stamped into the observation it produces.
  M1 ships one: `kSameRoom` (same-room vision). SIM-040 adds `kHearing`:
  same-room acoustic detection by radius, **no line-of-sight requirement**
  — sound does not need a sightline. Declaration order is priority order
  (R6): vision claims a target before hearing does.
- `Senses` — the entt component holding an agent's kinds **and** the
  authored base range per kind (`ranges`, SIM-040). Attached by
  `spawnCharacter` with `{ kSameRoom }` and no range entries (the
  `MovementState` precedent: always present, never detached), and by
  `spawnThreat` with the senses mapped from the definition's authored
  `ThreatSenses` (fail-closed per sense — SIM-040; a threat that authors
  nothing gets the empty component and detects nothing). Queried through
  `findSenses`; ranges through `Senses::rangeFor` (the fail-closed
  lookup: absent → per-kind default, non-finite → 0). The system's
  observer set is *exactly* "entities that have `Senses`" — observers are
  those who have senses, not characters by type check.
- `Observation` — the record: observer, observed (both `EntityId`, so the
  shape survives threats and world objects without change), the room, the
  observed entity's position, the time, a confidence and the reason. A
  snapshot: if the target moves or dies afterwards, the record still says
  where it *was* — which is what makes SIM-014's staleness meaningful.
- `updatePerception(world)` — the per-step system (the ticket's
  "PerceptionSystem"), an ordinary `SimTask` beside `updateMovement`.

## The detection rules

Each kind is one free function taking the world state and the observer
(`detectSameRoom`, `detectHearing`), read-only, fail-safe, deterministic.
The `kSameRoom` chain, cheapest-first:

| Step | Rule |
|---|---|
| Existence | observer and target resolve through `findAgent`; null anywhere → no detection, never throws |
| Not self | rule-level exclusion |
| Same room | one `RoomId` compare — detection never crosses rooms |
| Range | Euclidean distance ≤ `effectiveRangeFrom(visionBase, observerAwareness, targetStealth)` (inclusive; `visionBase` is the observer's `Senses::rangeFor(kSameRoom)` — the authored range, defaulting to `kPerceptionRange`; SIM-036/SIM-040) |
| Line of sight | the observer→target segment against every wall of the room's boundary (`hasLineOfSight`, via `segmentsIntersect`); any intersection blocks |

The `kHearing` chain (SIM-040) is the same minus the sightline, with the
radius as the pure authored value:

| Step | Rule |
|---|---|
| Existence | observer resolves through `findAgent`; its radius is `Senses::rangeFor(kHearing)` — absent/zero/non-finite → empty result (no default-wide ear) |
| Not self | rule-level exclusion |
| Same room | one `RoomId` compare — cross-room sound is SIM-048's |
| Radius | Euclidean distance ≤ the authored radius (inclusive; non-finite separation fails closed) |
| *(no line-of-sight test)* | sound does not need a sightline — a wall around a corner does not muffle a room |

The range bound is the **one shared detection calculation** (SIM-036 D6,
parameterised by SIM-040):
`effectiveRangeFrom(base, awareness, stealth) = base × (1 +
(a − 0.5) × 2 × 0.3) × (1 − (s − 0.5) × 2 × 0.3)` — one base, two
attribute inputs, one function, never a stack of per-attribute bonuses.
`effectivePerceptionRange(a, s)` delegates with `kPerceptionRange` as the
base, bit-identical to the pre-SIM-040 function. The observer's awareness
resolves once per observer, the target's stealth per target, both through
`attributeFractionsOf` (fail-closed to the neutral set — exactly the
pre-SIM-036 behaviour); both fractions pass through
`attributeFractionNormalised` so a non-finite input can never fail the
gate open. At neutral/neutral the function returns the base bit-for-bit.
Hearing's radius is **not** attribute-modulated (no audibility policy
exists yet — SIM-048's orbit).

Same-room does not imply visible: rooms may be concave, and in a U-shaped
room a wall corner stands between occupants. The LOS test closes that gap —
both endpoints are strictly interior (the SIM-010 invariant), so a segment
between them can only leave the room by crossing its boundary, and any wall
intersection means exactly that. Doors play no part: detection never crosses
rooms, so no rule ever asks whether a door is open.

Targets come from the **observables seam** (`findObservables`), the single
place detection learns what exists to be seen — ascending token order,
deduplicated. M1 resolves it through the same two paths `findAgent` reads
(`CharacterState`-composed agents, standalone `AgentState`); later kinds
extend the seam without touching rules.

## The system loop

```
observers = entities with Senses, ascending token order   // explicit sort
for each observer:
  observerIsThreat = observer has ThreatState          // recognition gate, SIM-040
  observedThisStep = []                            // per-step dedup, R6
  for each kind in kAllObservationKinds:           // enum order = priority
    if observer lacks the kind: continue
    for each candidate of the kind's rule not already claimed:
      stamp time / confidence / reason             // one record path
      publish ObservationMade{candidate}
      if observerIsThreat and target has CharacterState:
        publish ThreatDetected{threat, spotted}    // recognition, SIM-040 D8
```

Properties the loop pins:

- **First kind wins (R6).** Per step, at most one observation per
  (observer, target) pair, claimed by the earliest kind in enum
  declaration order. Priority is implicit in enum order — appending a kind
  gives it the lowest priority; reordering is a priority change, a
  deliberate act.
- **The system stamps; rules return candidates (R5).** Rules fill the
  geometry fields; time, confidence and reason are stamped at publication,
  so published records are always fully stamped and rules cannot drift.
- **Perception stores nothing.** Its only output is published events; the
  bus keeps no history (SIM-005). SIM-014's `KnowledgeBase` is the first
  durable consumer — detection rules stay separate from knowledge storage
  by construction.
- **No mutation, no sharing.** The system reads world state and publishes;
  it changes no agent state and never routes one agent's detection to
  another. Every record names exactly one observer.
- **Sampling, not consuming (D4).** Perception consumes no simulation
  time and runs on every invocation — calling it twice without advancing
  time emits the same observations twice.

## Events

`ObservationMade` carries the whole `Observation` by value (the catalog's
three-place change: payload + `AnyEvent` + trait). Generated in the system
phase, enqueued, and resolved by type into belief by `resolveObservations`
(system 4, via the bus's `resolveType`) in the same step — right after
perception — then discarded. An agent that is not listening at resolution
time loses the observation forever — the bus is a notification channel, not
a store.

`ThreatDetected` (SIM-040) has its emitter: beside each published
`ObservationMade`, when the observer resolves through `ThreatState` and
the target through `CharacterState`, the system also publishes
`ThreatDetected` — the recognition channel for "this threat spotted that
character". The kind checks are the payload's proof for the `EntityId`
downcasts; they gate the extra event, never a detection. Cadence: every
detection, every step (repeated sightings re-emit — the fear model's
"producers falling silent" semantics, SIM-033 Q3). The fear accumulation
channel (SIM-033, [psychology.md](psychology.md)) still does not consume
it: the signal-magnitude policy is ruled nowhere, and the wiring lands
with the ticket that rules it (SIM-040 proposal D9 — SIM-042 named).

## Determinism

Observers and targets in ascending token order (explicit sort — never
entt's create/destroy-dependent iteration order, the SIM-012 rule); kinds
in enum declaration order; fixed float order; no randomness. Identical
setups and operation sequences yield bit-identical observation streams —
pinned by a two-run comparison test.

## Boundaries

Perception is deliberately small — M1's list, updated by SIM-040:

- No knowledge storage, ageing or staleness — SIM-014 (delivered).
- Threats and definition-authored senses — SIM-039/040 (delivered: the
  `ThreatSenses` mapping, `kHearing`, the range table; the observables
  seam and the kind-enum shape were the interfaces they reused).
- No cross-room detection of any kind — sight and sound both stop at the
  room boundary; cross-room sight, sound propagation, attenuation and
  noise are SIM-048/054/055 (`kHearing` is the hook the acoustic model
  replaces internals of). No lighting, no object occlusion.
- No attribute modulation of hearing — no audibility policy exists yet
  (SIM-040 D5).
- No target selection or pursuit — SIM-015+ (SIM-041/042/043 for threats).
- Constant confidence (`1.0f`) — SIM-036 gave perception its attribute
  half (the detection range) but confidence stays flat until a ticket
  gives the field graded semantics.
- No noise model — M1 detection is visual and same-room only; stealth's
  noise half waits for the ticket that introduces sound (SIM-036's
  change-map entry).

The update ordering of perception beside movement and knowledge updates —
and the snapshot-fairness guarantees around it — is SIM-016's, not this
ticket's (resolved: [turn-resolution.md](turn-resolution.md)).

## References

- Proposal and decisions: `docs/proposals/sim-013-basic-perception.md`,
  `docs/proposals/sim-036-attribute-modifiers.md` (the detection range,
  D6)
- Tests: `tests/test_perception.cpp`,
  `tests/test_attribute_modifiers.cpp` (the range arithmetic and gate)
- Related: `docs/systems/movement.md` (the precedent system),
  `docs/systems/characters.md` (the observables `findAgent` resolves),
  `docs/systems/event-system.md` (the delivery model),
  `docs/systems/doors.md` (why doors are absent from M1 detection),
  `docs/systems/knowledge.md` (the first durable consumer of
  `ObservationMade`).