# Sound

SIM-048 (M5 — Social and environmental systems) is the ticket where the
built environment starts talking: a door creaks, a strike lands, footsteps
carry through an open doorway (see [CONTEXT.md](../../CONTEXT.md) for the
Sound term). The ticket's purpose — *"model how sounds travel through the
environment and can be detected"* — lands as **one mechanism**: sounds are
position-based facts — a place, an intensity, a time — that propagate
through the built topology and are heard where the remaining budget is
non-negative. The owner's ruling (2026-12-31, Q-A) made the acoustic model
*the* hearing model: agent noise ships in this ticket and it **replaces**
the entity-radius rule — `detectHearing` retires and `kHearing` becomes a
module-published kind (the SIM-047 `kMessage` precedent).

## The idea: a module, not a class

Sound is **not a class** — it is an enum, two records, one write site, one
pure query and free functions over `WorldState&` (the SIM-003 access
contract; the perception pattern —
[perception.md](perception.md)). The pieces:

- `SoundCategory` — the closed vocabulary (`kDoor`, `kImpact`,
  `kFootstep`, `kVoice`, plus the `kCount` sentinel), append-only, with
  the `kAllSoundCategories` array and the completeness `static_assert`
  (the `ObservationKind`/`ContentKind` pattern). v1 ships exactly the
  categories the v1 emitters use — no dormant members (the house's stub
  rule). `kImpact` is kind-neutral, so later weapons (SIM-053) and object
  interactions (SIM-055) reuse it. Propagation and hearing are
  category-agnostic: a sound is a budget of metres whatever made it.
- `SoundEvent` — the record: `{ source, category, room, position, range,
  time }`. `source` is the emitting entity or the **invalid sentinel**
  (entity-less sounds — a supported input with no v1 producer); `room` +
  `position` are where the sound *is*; `range` is the intensity — metres
  of audibility.
- `SoundSpec` — the emitter's input: `{ category, source, room, position,
  range }`; `emitSound` stamps `time = world.now()`.
- `emitSound(world, spec)` — **the single write site** (the
  `accumulateFear` single-write-path pattern): validates the spec
  (fail-closed on non-finite/negative range, non-finite position or
  unknown room), runs the propagation pass, publishes the heard records.
  It changes no agent state, consumes no randomness and never throws (the
  only escape is `bad_alloc`).
- `doorAcousticPenalty(status)` / `footstepSoundRange(stealthFraction)` —
  the pure helpers as their own functions (the `doorCrossingCost`
  precedent: the whole table/term is testable, including inputs today's
  API cannot produce).

## Emission-driven: no system, no store

Sounds are **instantaneous facts, not pending state** (D2). `emitSound`
propagates and publishes at the emission call — there is no sound store,
no sweep, and **no twelfth system** (SIM-016's canonical order is
untouched; the ticket's *"SoundSystem"* is the module, not a scheduler
task). All four v1 emitters run inside the canonical order at sites that
already ship:

| Site | System | Emits |
|---|---|---|
| `updateMovement` — per moved agent per step | 1 | `kFootstep` |
| the executor's completion block — successful door transitions | 2 | `kDoor` |
| `resolveAttack` — every resolved attack, hit or miss | 2 | `kImpact` |
| the communication share pass — per sender per admitted pass | 8 | `kVoice` |

The first three publish before `resolveObservations` (system 4); the
voice emission rides the share pass's own publish + self-resolve (SIM-047
D2's cascade bound). Every record therefore installs **the same turn** and
is read by generation (system 10) in that same turn — a threat investigates
a sound in the turn it is heard.

The phase separation is what makes this uniform: every agent *acts*
(systems 1–2) before anyone *hears* (system 4, plus the pass's
self-resolve) — hearing is a phase, not a per-agent race, so no agent is
ever "too late to act" to be heard. The only thing that slips to T+1 is
the listener's own movement (system 1 has already run): **hear at T,
commit at T, walk at T+1**. The alternative — a per-turn sound system with
a pending store (the SIM-047 request-store shape) — was considered and
refused: real machinery (a bounded store, a sweep rule, an order-change to
the fairness contract) for state (in-flight sounds) that no consumer needs
(Q-C rules travel time out).

## The model: a budget of metres (D3)

A sound carries `range` metres of audibility. Every metre traversed
consumes the budget; a listener hears what is left. Position-based
throughout — source, doors, listener.

- **Within a room**, the budget is spent on Euclidean distance: the origin
  to the first door, door to door through a room's interior, the last door
  to the listener. Segments are straight lines ignoring interior geometry
  — consistent with hearing's shipped no-LOS posture (*a wall around a
  corner does not muffle a room*; the acoustic model inherits that ruling
  verbatim rather than inventing a quieter one).
- **Crossing a door** consumes its state-dependent penalty
  (`doorAcousticPenalty`, live `DoorStatus`):

  | Door status | Penalty |
  |---|---|
  | `kOpen` / `kBroken` / `kDestroyed` | `kDoorPenaltyOpen` (2 m) |
  | `kClosed` / `kLocked` | `kDoorPenaltyClosed` (8 m) |

  **A locked door is acoustically a closed door** — the lock is a
  traversal concept (navigation's infinite cost is a routing concept),
  not an acoustic one (D3's recorded ruling). A door skipped at graph
  build (ambiguous partner room) contributes no acoustic edge:
  fail-closed, matching navigation's posture.
- **Walls block**: rooms connect acoustically exactly where the
  navigation graph connects them — through doors. A shared wall without a
  doorway carries no edge, so no sound crosses it. That is the ticket's
  *"account for doors and walls"* reading: **structures are the blockers,
  openings are the attenuators.** (Wall transmission through solid
  boundaries is recorded out — Boundaries.)
- **The search**: a deterministic Dijkstra over the navigation graph,
  state = (room, entry door), value = metres consumed to reach that entry.
  Door positions come from `DoorRuntime.wallIndex`/`wallT` lerped over
  `WallRuntime.start/end` — shipped geometry, no new data. Ties resolve by
  (cost, RoomId, doorIndex); adjacency in door definition order (the
  navigation graph's own orders).
- **Arrival**: a listener in room `L` at position `P` hears via the best
  entry `e` iff `value(L, e) + dist(entry, P) ≤ range × sensitivity`
  (below). The same-room case is the same algorithm with the origin as a
  virtual entry — one code path, no special case. Multi-hop paths take the
  cheapest route: a longer open route loses to a shorter closed one where
  the budget arithmetic says so.

## Hearing: the noise model (D4 → Q-A ruling)

The owner ruled (2026-12-31): hearing **is** noise-arrival detection. The
radius rule (*"entities within my radius, no sound involved"*) and the
noise model (*"noise arrivals above my threshold"*) answer the same
question — *can I hear X?* — with different answers, and they can only
agree by being the same equation. Shipping both would yield two hearing
mechanisms contradicting each other in the same room. The consequences,
all deliberate:

- **`detectHearing` retires** (a public-API removal, recorded as the
  breaking change). `kHearing` joins `kMessage` as a **module-published
  kind**: `ruleForKind(kHearing)` answers null, and the perception loop —
  which already skips rule-less kinds silently — needs no structural
  change. The sound module is the hearing system;
  [perception.md](perception.md) documents the retired side.
- **The listener set** is exactly the entities holding `Senses` with
  `kHearing` — `Senses::has(kHearing)` is the capability gate the sound
  module reads (the observer-set discipline: *those who have senses*, not
  a kind check). Today that is threats; characters are vision-only (the
  shipped shape). The emitter never hears its own sound.
- **Fail-closed**: `rangeFor(kHearing)`'s posture (absent/zero/non-finite
  → 0) gates the listener out entirely — *no default-wide ear* (SIM-040
  D3, unchanged).
- **Sensitivity — the authored radius is redefined**: heard iff the
  remaining budget is non-negative, where the budget is scaled by the
  listener: `sensitivity = rangeFor(kHearing) / kDefaultHearingRange`
  (10 m — the neutral anchor). This is SIM-036's neutral-anchor theorem
  applied to hearing: a listener whose authored radius equals the anchor
  (sensitivity 1) hears exactly `range`; a 2×-radius listener hears 2×
  farther. `ThreatSenses`' authoring API and spawn mapping are unchanged
  — only `hearingRange`'s documented meaning shifts from *"hears entities
  up to R metres"* to *"listener sensitivity"* (SIM-040 D5's reserved
  landing).
- **Stealth → emitted noise** (SIM-036's change-map entry lands):
  footstep range is stealth-modulated through the established
  centred-multiplier shape — `footstepSoundRange(s) = kFootstepSoundRange
  × (1 − (s − 0.5) × 2 × kStealthNoiseWeight)`, the same arithmetic
  family as `effectiveRangeFrom`'s stealth term: neutral (50) is ×1.0
  exactly, stealth 100 shrinks the range 30%, stealth 0 widens it 30%.
  Threats carry no attribute set, so their fractions resolve fail-safe
  neutral (×1.0 — base range).
- **The concealment ruling** (SIM-045's audibility seam, closed by
  ruling): v1 — concealment does **not** modulate noise. Hide is
  positional concealment; its acoustic teeth come from **silence** (a
  concealed, motionless agent emits nothing), not from muffling. SIM-045's
  *"a concealed agent in hearing range is still heard"* survives in
  substance — a concealed *moving* agent's footsteps are still heard
  (stealth-modulated).
- **Producers fall silent for real** (SIM-033 Q3's semantics, which the
  shipped per-step re-emission only *matched*): a still agent emits
  nothing; discrete events emit once per occurrence. Hearing records stop
  when the source stops — a stationary target's hearing belief ages out,
  `updateKnowledge` prunes it, and past the unobserved gap SIM-045's
  `kSearchHidden` rule takes over. Hearing-driven pursuit becomes "follow
  the noise", and standing still becomes a real counter-play (the ruling's
  intended behaviour change, pinned).

## The emitters (D6)

1. **Footsteps** — `updateMovement` (system 1): one `kFootstep` per agent
   per step whose position changed, at its **post-consumption position**,
   range `kFootstepSoundRange` × the stealth term. One emission per agent
   per step even across multiple legs or a crossing — the emission hangs
   off the step's finalisation, not the per-leg `CharacterMoved`. A
   zero-distance step emits nothing (still = silent). Emission order is
   the movement walk's ascending token order.
2. **Door transitions** — the executor's completion block (system 2):
   after a successful `kOpenDoor`/`kCloseDoor` transition, before
   `finishComplete` — the world change precedes the sound, the house
   order. `kDoor` at the **actor's position/room** (the actor is the sound
   source; the record's `observed` is the actor, so a heard creak is a
   belief about the actor — exactly what `kInvestigate` consumes). A
   *rejected* transition emits nothing: no transition, no creak. The
   simulation's first acoustic source (doors.md's silent boundary stands —
   this is a consumer of door state, not a door event).
3. **Attack resolution** — `resolveAttack` (system 2), after the
   `AttackResolved` publication: `kImpact` at the attacker's position.
   **Hits and misses alike** — the swing is audible whether or not it
   lands (a hit/miss intensity split is a per-event `range` decision
   SIM-053's weapons will want to own).
4. **Voice** — the communication share pass (system 8): one `kVoice` per
   sender per pass whose gate admitted at least one item, at the sender's
   position, range `kVoiceSoundRange` (the single volume dial — D10). A
   sender whose gate withheld everything stays silent; the sender never
   hears their own voice. A conversation is audible every turn it is
   spoken (repeated shares re-emit — the same cadence truth as
   footsteps).

## Records (D5): the shipped channels

Delivery rides the shipped `ObservationMade` channel with **reason
`kHearing`** — so the whole consumer chain (`recentHearings` →
`kInvestigateDisturbance` → `kInvestigate` at the heard point → SIM-043's
movement) works with **zero threat-side code**. Field semantics for a
sound record:

| Field | Value |
|---|---|
| `observer` | the listener — one record names exactly one observer |
| `observed` | the sound's `source` — or the **invalid sentinel** for entity-less sounds (the knowledge handler's documented tolerance keys a slot for a never-existed token that staleness prunes — no handler change) |
| `room` | **the sound's room**, not the listener's — the deliberate schema extension `perception.hpp` anticipated: a disturbance is about where the sound came from. For entity-sourced sounds it is also where the entity *was*, so the belief slot ("X was in room R at position P") installs correctly cross-room |
| `position` | the sound's position — the heard point, `PointTarget`'s input |
| `time` | the emission time (instantaneous propagation, Q-C) |
| `confidence` | flat `kDefaultObservationConfidence` in v1 (D5's sanctioned fallback; arrival-strength grading is a recorded refinement) |
| `source` | the sound's source entity (invalid for entity-less) — provenance |

Two consequences: **`knownRooms` gains the sound's room** (the handler
inserts unconditionally), so plan reconciliation sees a fresh assumption
and a threat can plan a route to a heard point in a room it has never
seen; and **no new event type** — a `SoundEmitted` catalog entry would
have no consumer (the first-consumer rule), and the observation record
*is* the delivery. No `ThreatDetected` rides sound records either:
recognition is vision's event (SIM-040 D8), so sound does not frighten by
side effect in v1.

## The constants

Every value is a flagged gameplay placeholder (the SIM-032 Q3 / SIM-036
precedent): one isolated constant each, editable in one place — SIM-063's
tuning surface. None is a structural truth.

| Constant | Value | Role |
|---|---|---|
| `kDefaultHearingRange` | 10 m | the sensitivity anchor (neutral authored radius) |
| `kDoorPenaltyOpen` | 2 m | metres consumed crossing an opening |
| `kDoorPenaltyClosed` | 8 m | metres consumed crossing a sealed door (locked == closed) |
| `kDoorSoundRange` | 8 m | the `kDoor` emitter's base intensity |
| `kImpactSoundRange` | 20 m | the `kImpact` emitter's base intensity |
| `kFootstepSoundRange` | 6 m | the `kFootstep` emitter's base intensity (before stealth) |
| `kVoiceSoundRange` | 10 m | the voice emitter's base volume — the single dial (D10) |
| `kStealthNoiseWeight` | 0.3 | the centred noise weight (neutral ×1.0, 100 ×0.7, 0 ×1.3) |

## The owner rulings (2026-12-31)

- **Q-A — the noise model ships.** Agent noise is in scope and **replaces**
  the entity-radius rule (D4). `detectHearing` retires; the authored
  radius is redefined as listener sensitivity; still agents are silent
  (D9's sub-ruling); stealth → emitted noise lands. The pre-ruling design
  (discrete events only, radius retained) was refused for the coherence
  argument, not a cosmetic one.
- **Q-B — communication rides the standard noise model** (D10): *"Characters'
  communication should use the standard noise model we're proposing, we
  can just dial the volume down to make it inaudible if required."* The
  `kVoice` emitter ships from the share pass; `kVoiceSoundRange` is the
  single transmission dial. **The voice is a sound, not a channel**:
  content delivery stays SIM-047's gated semantic pass — hearing a voice
  is a *disturbance about the sender*, not the message (D10's recorded
  reading; the heard record names the sender, never C's content). Cross-room
  message receipt (*hearing = understanding*) would re-found SIM-047 D9
  and stays a recorded follow-up; the three-mode vocabulary
  (`kSpeaking`/`kShouting`/`kWhispering`) waits for the sender-intent
  surface (the stub rule).
- **Q-C — instantaneous propagation** (D7): *"why wouldn't it be
  instantaneous? we're not modelling distances where the speed of sound is
  a factor."* A sound is heard in the turn it is emitted; there is no
  sound-in-flight state. At a 1-second tick, sound travel is sub-tick
  across the whole environment — any lag is physically unobservable at the
  resolution the sim runs at. The rejected alternative (a sound-in-flight
  queue with lifetime, ordering and sweep rules) is recorded as a
  rejection, not a gap.
- **Q-D — shared retention window**: heard points ride
  `kKnowledgeStaleDuration` like every other fact — no split. The
  investigate rule treats all hearings alike, and no consumer demands the
  difference today; the explicit-window overload (`recentHearings`'
  optional window argument) stays the seam for the day heard points must
  age differently from seen ones.

## Determinism (D8)

Emission order is call order (the movement and executor walks are
ascending token order — the SIM-012 rule); listener sets are ascending
token; the arrival check uses listener positions **as they stand at the
moment of emission** (the fixed order makes this deterministic — the same
sub-tick argument that killed travel time, Q-C); the Dijkstra is
deterministic (ties by (cost, RoomId, doorIndex); adjacency in door
definition order); float arithmetic is fixed-order; no randomness is
consumed. Identical setups and operation sequences yield bit-identical
observation streams, beliefs and holdings.

## Fail-safe and fail-closed

- Garbage `SoundSpec` (non-finite or negative range, non-finite position,
  unknown room): the emission produces no arrivals and never throws (the
  spec-validation gate at the write site).
- Listeners with absent/zero/non-finite `kHearing` radius: excluded (the
  `rangeFor` posture — no default-wide ear).
- Doors skipped at graph build (ambiguous partner): no acoustic edge —
  fail-closed, matching navigation.
- Entity-less records: the invalid `observed` token keys a slot staleness
  prunes (the handler's documented tolerance); `recentHearings` carries
  the record regardless (*"the observed token is never validated here"*).
- An agent that did not move this step emits nothing; a threat's footstep
  range resolves fail-safe neutral (no attribute set); a non-finite
  stealth input sanitises to neutral through the established
  `attributeFractionNormalised` posture.

## Boundaries — deliberately out

Recorded, not silent (proposal §1.3):

- **Continuous body noise** (D9's recorded sub-ruling, owner-reversible
  via a named follow-up): still agents are **silent** — the noise sources
  are movement, doors and impacts, nothing else. There is no "faintly
  audible presence" band between silence and footsteps in v1; a future
  ambient source needs per-turn machinery (a pass, not a flag), and the
  arrival arithmetic is source-agnostic so it lands without rework.
- **Awareness → hearing sensitivity** (SIM-040 D5's deferred remainder):
  v1's sensitivity is the authored radius only; the attribute wiring stays
  a recorded seam for SIM-063's tuning pass. (Stealth → *emitted* noise
  lands — D4; awareness → *received* hearing is the other half and stays.)
- **Concealment → noise muffling**: v1 rules concealment does not muffle
  noise (D4) — hide's acoustic teeth come from silence.
- **Wall transmission without a doorway**: sound crosses rooms only
  through doors; transmission through solid boundaries is a recorded
  future seam.
- **Travel-time delay** (Q-C's rejected shape) and **a dedicated
  disturbance retention window** (Q-D's refused split).
- **Per-weapon / per-scenario intensity authoring** — SIM-053 (weapons)
  and SIM-057 (hazards) author through the per-event `range` field; v1
  ships per-category constants. Entity-less emitters are supported by the
  record shape but have no v1 producer.
- **Sound → fear**: no fear producer reads sound records (SIM-107's
  producer rides `ThreatDetected`, vision's recognition event). Recorded
  seam: SIM-057/063 territory.
- **Characters gaining hearing**: the capability shape ships unchanged
  (vision-only); who holds senses is a definition-level change.
- **Movement door-crossing sounds**: an action-driven door opening creaks;
  a movement crossing that forces a door open does not (v1 — the crossing
  is routine; recorded).
- **No new event type** (`SoundEmitted` would have no consumer), **no new
  canonical system** (no twelfth system, no store, no sweep), **no
  blueprint-editor or scenario-format change** (sounds are runtime facts;
  the authoring surface is the emitter constants; `ThreatSenses`' API is
  unchanged — only its `hearingRange` semantics are re-documented).

## References

- Ticket: [#48 — SIM-048](https://github.com/ajare/barricade/issues/48)
- Proposal and decisions (D1–D10, owner rulings Q-A–Q-D):
  `docs/proposals/sim-048-sound-propagation.md`
- Code: `include/barricade/world/sound.hpp`, `src/world/sound.cpp`, the
  emission sites (`src/world/movement.cpp`, `src/world/action_executor.cpp`,
  `src/world/communication.cpp`)
- Related: [perception.md](perception.md) (the retired `detectHearing`,
  the module-published `kHearing`), [knowledge.md](knowledge.md) (the
  install path, `recentHearings`, the retention window),
  [doors.md](doors.md) (door state as the acoustic topology),
  [movement.md](movement.md) (the footstep emission site),
  [communication.md](communication.md) (the share pass's voice emission),
  [action-execution.md](action-execution.md) (the door/attack emission
  sites), `CONTEXT.md` (the Sound and Disturbance terms)