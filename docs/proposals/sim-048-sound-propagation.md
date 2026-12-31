# Implementation Proposal — SIM-048: Implement sound propagation

| | |
|---|---|
| **Ticket** | [#48 — SIM-048: Implement sound propagation](https://github.com/ajare/barricade/issues/48) |
| **Milestone** | M5 — Social and environmental systems |
| **Difficulty** | `hard` | **Priority** | `high` |
| **Depends on** | SIM-008 ✅ (#8 — room definitions), SIM-009 ✅ (#9 — world objects and doors), SIM-005 ✅ (#5 — event system), SIM-013 ✅ (#13 — basic perception) — the ticket's whole blocked-by list, all satisfied. The design additionally reads shipped surfaces the plan's dependency line does not name: SIM-011 (the navigation graph — the propagation topology), SIM-012 (movement — the footstep emission site; `CharacterMoved` already fires per leg and per crossing), SIM-014 (the knowledge handler and `recentHearings`), SIM-030/036 (the stealth attribute and the centred-multiplier arithmetic the noise modulation reuses), SIM-039/040 (threat senses — the listener capability; the radius-rule retirement is SIM-040 D5's reserved landing), SIM-041 (disturbances, the retention seam), SIM-042/043 (the investigate consumer and the threat decision chain), SIM-044 (the attack resolution — an emission site), SIM-024/027 (the executor's completion block — the other emission site). SIM-047's surface is read **only if** §7 Q-B ships the audible share emission; that work is in the tree (uncommitted). |
| **Unblocks** | SIM-058 (#58, integrated encounter tests — a direct dependency; encounters gain acoustic texture); #47's struck acceptance criteria — the audible-signal criterion discharged, the mode-differentiation criterion partially (the volume dial ships; named modes wait for sender intent — §7 Q-B); SIM-063 (#63) gets the acoustic constants to tune |
| **Status** | **Proposed, revised after the Q-A and Q-B rulings** (2026-12-31) — the owner ruled **Q-A: the noise model ships** — agent noise is in scope, and it *replaces* the entity-radius hearing rule (perception.md's foreshadowing — *"`kHearing` is the hook the acoustic model replaces internals of"* — lands). **Q-B ruled: communication rides the standard noise model** — the `kVoice` emitter ships, volume is the single dial (D10). **Q-C ruled: instantaneous propagation** (D7 — the sim does not model distances where the speed of sound is a factor). **Q-D ruled: shared retention window** — heard points age like every other fact; the explicit-window seam stays. All four questions ruled (2026-12-31) — the proposal is fully ratified; nothing is implemented; §8 is the implementation-record placeholder |

## 0. Overview

M4 made the encounter **uncertain**; SIM-047 made it **social**. SIM-048 is
the ticket where the built environment starts talking: a door creaks, a
strike lands, footsteps carry through an open doorway — and sound travels
through connected spaces to whoever is capable of hearing it. The ticket's
purpose is *"model how sounds travel through the environment and can be
detected"*, and this proposal's position is that the model is **one
mechanism**: sounds are position-based facts — a place, an intensity, a
time — that propagate through the built topology and are heard where the
remaining budget is non-negative.

The owner ruled the shape (2026-12-31, Q-A): **the noise model is the
hearing model.** Agent noise ships in this ticket, and it does not sit
beside the shipped entity-radius rule — it replaces it. `detectHearing`
retires; `kHearing` becomes a module-published kind (the SIM-047 `kMessage`
precedent); hearing becomes *"noise arrivals above my threshold"*. Still
agents are silent; stealth finally has its noise half (SIM-036's
change-map entry lands); concealment's acoustic meaning is settled by a
recorded ruling rather than by the absence of a model. The same ruling week
settled Q-B: **communication becomes audible** — the share pass emits a
voice event through the standard noise model (D10), with volume as the
single transmission dial.

The alternative — discrete sound events only, radius hearing retained —
was the pre-ruling design. It was refused for a structural reason, not a
cosmetic one: the radius rule (*"entities within my radius, no sound
involved"*) and the noise model (*"noise arrivals above my threshold"*)
answer the same question — *can I hear X?* — with different answers, and
they can only agree by being the same equation. Shipping both yields two
hearing mechanisms contradicting each other in the same room; shipping the
noise model alone means retiring the radius rule and its pins deliberately.
The owner ruled for the coherent model.

SIM-048 is the convergence point of every acoustic deferral the codebase
has recorded — and with this ruling, the last of the big ones lands here:

- **perception.md**: *"`kHearing` is the hook the acoustic model replaces
  internals of"*; cross-room sound is named SIM-048's in every perception
  boundary list. **Lands: the hook is replaced wholesale.**
- **SIM-036/SIM-045**: stealth's noise half has no model — the change-map
  entry waited for *"the ticket that introduces noise"*; the
  concealment→hearing audibility policy was SIM-048's ruling. **Lands:
  stealth modulates footstep range (D4); the concealment ruling is
  recorded (D4).**
- **SIM-040 D5**: the hearing radius is the pure authored value; its
  acoustic meaning is SIM-048's orbit. **Lands: the radius is redefined as
  listener sensitivity (D4).**
- **SIM-041 §6**: entity-less disturbances — *"sounds with no detected
  source are SIM-048's acoustic model, and the record-shape revisit is
  recorded there"*; the retention window is *"SIM-048's ruling"* (D3 →
  §7 Q-D). **The record shape ships (D5); the window ruling stays open.**
- **SIM-042**: the `kInvestigateDisturbance` rule already reads
  `recentHearings` — the ticket's *"sound events can attract threats"*
  criterion is a test, not a feature; the *"sound-investigating threat"*
  preference knob exists (SIM-042 D4).
- **SIM-044 §1**: *"Attack sounds/hearing — SIM-048's propagation."*
  **Lands (D6).**
- **SIM-047 §6/§7 Q-C**: the delivery-mode vocabulary, sound-event emission
  for audible modes, cross-room "can receive" and the audibility policy
  were reattributed to SIM-048. **Lands: sound-event emission for
  communication (the `kVoice` emitter, D10); the mode vocabulary waits for
  sender intent; cross-room message receipt stays recorded (§7 Q-B).**
- **doors.md**: *"No door events"* — door transitions are silent today.
  **The door-sound emitter is the simulation's first acoustic source.**
- **perception.hpp**: `Observation.room` — *"cross-room detection, if it
  ever arrives, needs a deliberate schema extension."* **SIM-048 is that
  deliberate act (D5).**

What ships: one new module (`sound.hpp` — records, one write site, free
functions; the perception pattern), four emission calls at sites that
already ship (movement, door transitions, attack resolution, the
communication share pass), the `kHearing` rule retirement, and doc
updates. No new canonical system (the
fairness contract is untouched), no new event type (the first-consumer
rule), no threat-side code: the investigate rule consumes what the sound
module publishes through the channels that already exist.

All four questions are ruled (2026-12-31): the noise model replaces the
radius rule (Q-A); communication rides the noise model (Q-B); propagation
is instantaneous (Q-C — the simulation does not model distances where the
speed of sound is a factor); and heard points age on the shared retention
window (Q-D — no split yet). Two
sub-rulings were taken inside the ruled questions, recorded for reversal:
D9 (no continuous body noise in v1 — still agents are silent; the honesty
costs are stated there) and D10's recorded reading (hearing a voice is a
disturbance, not the message — if the ruling meant hearing delivers content
cross-room, that is a re-founding of SIM-047 D9 and needs an explicit
ruling).

## 1. Scope

### 1.1 Ticket details and acceptance criteria

| Ticket line | Where it lands |
|---|---|
| "Implement `SoundSystem` and sound event definitions" | The sound module (D1): the `SoundEvent` record, the `SoundCategory` vocabulary, the `emitSound` write site and the propagation pass. *"SoundSystem"* is answered in the house's own terms — perception is not a class, and neither is sound: an enum, a record, one write site and free functions over `WorldState&` (perception.md's pattern). |
| "Calculate attenuation by distance and connected spaces" | D3: the budget model — a sound carries metres of audibility; distance within a room and door-to-door traversal through connected spaces consume the budget. Position-based throughout: source position, door positions, listener positions. |
| "Account for doors and walls using the available environmental topology" | D3: door state (live `DoorStatus`) sets the crossing penalty over the navigation graph — doors are the single source of connectivity, so they are also the single source of acoustic connection; walls block (a shared wall without a doorway carries no acoustic edge). Door positions are computable from shipped geometry (`DoorRuntime.wallIndex`/`wallT` over `WallRuntime.start/end`). |
| "Deliver sound observations to agents with appropriate hearing capability" | D4/D5: the listener set is exactly the entities holding the `kHearing` sense (fail-closed — no default-wide ear); delivery rides the shipped `ObservationMade` channel with reason `kHearing`. Under the noise ruling, the capability *is* the hearing model: what a `kHearing` holder detects is noise arrivals, and nothing else. |
| "Keep sound propagation separate from the decision to investigate a sound" | Structural: propagation publishes records; investigation is SIM-042's rule reading `recentHearings`. The sound module never reads objectives, plans or holdings — the include list makes it so (the `threat_objectives.hpp` pattern). |
| "Support configurable sound intensity and event categories" | Intensity is the event's `range` (metres of audibility — one knob): per-category base constants in v1 (doors, impacts, footsteps), stealth-modulated for footsteps (D4), per-event values on the record for future emitters (SIM-053's weapons author per-shot intensity through the same field). Categories are the closed `SoundCategory` enum. |

| Acceptance criterion | Where it is met |
|---|---|
| "Sounds propagate through connected spaces" | Door-connected rooms carry sound (open or closed); multi-hop paths take the cheapest route (§5 tests 5–6). |
| "Doors and structures affect attenuation" | The door-state penalty table (open/broken/destroyed vs closed/locked — §5 test 4); walls block outright (§5 test 5's no-doorway case). |
| "Agents detect sounds according to hearing rules" | The hearing rule *is* the noise-arrival arithmetic: capability gate × listener sensitivity × propagated budget (§5 tests 1–3, 8–10, and the new footstep/stealth cases). |
| "Sound events can attract threats through their objective-generation rules" | End to end through the harness with **zero threat-side code**: sound record → `recentHearings` → `kInvestigateDisturbance` → `kInvestigate` at the heard point → SIM-043's chain moves the threat (§5 test 12). |
| "Propagation is deterministic for fixed inputs" | Emission order is call order, listener sets are ascending-token, the search is a deterministic Dijkstra, no randomness is consumed (§4.3, §5 test 14). |

### 1.2 Gap analysis — what already ships

The ticket needs no new subsystems — it needs the shipped ones connected,
plus one deliberate retirement:

- **The topology** (SIM-008/009/011): walls (segments), rooms (validated
  rings), doors (five statuses, live state), and the navigation graph —
  rooms as vertices, one edge pair per door, weights resolved live. The
  graph is *the* connectivity store ("doors are the single source of
  connectivity" — SIM-011), which makes it the acoustic topology for free.
  Door positions are derivable: `DoorRuntime` carries the wall index and
  `wallT`; `WallRuntime` is two endpoints.
- **The movement signal** (SIM-012): `updateMovement` already publishes
  `CharacterMoved{id, from, to}` per consumed leg (movement.cpp:477) and at
  every room crossing (:563) — the footstep emitter's hook exists; the
  emission site is the per-step movement finalisation (D6), one footstep
  per agent per step whose position changed, at its post-consumption
  position.
- **The hearing capability** (SIM-040): `kHearing` in `Senses`, the
  authored per-kind radius table (`rangeFor`, fail-closed: absent → 0.0f —
  "no default-wide ear"), and the no-LOS posture (*"a wall around a corner
  does not muffle a room"*). Two structural facts: **characters spawn with
  `{kSameRoom}` only** (character.cpp:84) — hearing today belongs to
  threats alone; and the perception loop **already skips kinds whose rule
  is null** (perception.cpp:351–353), with `kMessage` as the documented
  module-published precedent (perception.cpp:53–57) — retiring
  `detectHearing` is a dispatch-case change, not a loop restructure.
- **The disturbance consumer** (SIM-041/042/043): `recentHearings`
  surfaces every `kHearing`-reason record in the log (no content
  filtering — *"the observed token is never validated here"*);
  `kInvestigateDisturbance` turns the most recent heard point into a
  `kInvestigate` objective at 0.6 priority (× the authored
  `kInvestigate` preference scale); SIM-043's chain makes committed threat
  objectives move. `PointTarget` was designed for exactly this (*"the
  target is not necessarily an entity (a sound, a light — M5 territory)"*).
- **The knowledge handler's tolerance** (SIM-014): the install path keys
  slots for records naming *"a dead or never-existed entity"* that
  staleness later prunes (knowledge.cpp's R4 comment) — the entity-less
  record shape is already structurally supported, with **no handler
  change**, and R4's *"records are data, never content-filtered"* holds.
  `knownRooms.insert(obs.room)` runs unconditionally — the sound's room
  enters the listener's known rooms, which is what makes plan
  reconciliation (plan_manager.cpp:454's `knowsRoom` check) see a fresh
  assumption for a route to a heard point in a room the listener has never
  seen.
- **The emission sites** (SIM-012/024/027, SIM-044): the executor's
  completion block resolves door transitions (a rejected transition fails
  closed) and attack resolutions (hits **and** misses publish
  `AttackResolved`). Both were explicitly reserved for this ticket
  (*"Attack sounds/hearing — SIM-048's propagation"*; doors.md's silent
  boundary). Mid-turn `ObservationMade` publication is established (the
  executor's search discovery; SIM-047's `kMessage` records).
- **The schema note** (perception.hpp): `Observation.room`'s docs already
  anticipate the cross-room record as a *deliberate schema extension* —
  this proposal is that act, defined in D5.

### 1.3 What is deliberately out

Recorded, not silent:

- **Continuous body noise** (a still agent's breathing/rustle — the
  "faintly audible" refinement): out of v1, by ruling D9. Still agents are
  **silent**. The honesty costs of that choice are stated in D9; it is
  owner-reversible via a named follow-up.
- **Awareness → hearing sensitivity** (attribute-modulated hearing,
  SIM-040 D5's deferred remainder): v1's sensitivity is the authored
  radius only; the attribute wiring stays a recorded seam for SIM-063's
  tuning pass. (Stealth → *emitted* noise lands — D4 — that is SIM-036's
  entry; awareness → *received* hearing is the other half and stays.)
- **The delivery-mode vocabulary** (Q-B ruled 2026-12-31 — audible
  communication ships, the three named modes do not): `kSpeaking`/
  `kShouting`/`kWhispering` and the sender-intent surface that would select
  one wait for a mode-selection consumer (the stub rule; the volume dial is
  v1's transmission characteristic — D10). **Cross-room message receipt**
  (hearing = understanding) also stays recorded: the propagation query
  ships; delivery through it would re-found SIM-047 D9 (D10's recorded
  reading).
- **Travel-time delay** (Q-C ruled 2026-12-31 — instantaneous, D7): sound
  is heard in the turn it is emitted; there is no sound-in-flight state.
  The simulation does not model distances where the speed of sound is a
  factor.
- **A dedicated disturbance retention window** (Q-D ruled 2026-12-31 —
  no split): heard points ride `kKnowledgeStaleDuration` (SIM-041 D3's
  seam stays open through the explicit-window overload).
- **Wall transmission without a doorway**: sound crosses rooms only
  through doors. Transmission through solid boundaries (attenuated by wall
  length/material) is a recorded future seam.
- **Per-weapon / per-scenario intensity authoring** — SIM-053 (weapons)
  and SIM-057 (hazards) author through the per-event `range` field; v1
  ships per-category constants. Entity-less emitters (hazards,
  environment) are supported by the record shape (D5) but have no v1
  producer.
- **Sound → fear**: no fear producer reads sound records (SIM-107's
  producer rides `ThreatDetected`, which is vision's recognition event;
  the sound module does not publish it). Recorded seam: SIM-057/063
  territory.
- **Characters gaining hearing**: the capability shape ships unchanged
  (vision-only); who holds senses is a definition-level change, not this
  ticket's.
- **Concealment → noise modulation**: v1 rules concealment does **not**
  muffle noise (D4's recorded ruling) — hide's acoustic teeth come from
  silence (a concealed, motionless agent emits nothing), not from muffling.
- **Movement door-crossing sounds**: an action-driven door opening creaks;
  a movement crossing that forces a door open does not (v1 — the crossing
  is routine, the restoration semantics stay untouched; recorded).
- **No new event type** (`SoundEmitted` would have no consumer — the
  first-consumer rule), **no new canonical system** (no 12th system, no
  store, no sweep), **no blueprint-editor or scenario-format change**
  (sounds are runtime facts; the authoring surface is the emitter
  constants; `ThreatSenses`' API is unchanged — only its `hearingRange`
  semantics are re-documented, D4).

## 2. Design decisions

### D1 — The acoustic model is a module, not a class

`sound.hpp`: a closed category enum, two records, one write site, one pure
query, and the constants — the perception pattern (an enum, a record set
and free functions over `WorldState&`; the `movement.hpp`/`character.hpp`
access contract). The pieces:

- `SoundCategory` — the closed vocabulary, append-only, with the
  `kAllSoundCategories` array and the completeness `static_assert` (the
  `ObservationKind`/`ContentKind` pattern): v1 ships exactly
  `{ kDoor, kImpact, kFootstep, kCount }` — the categories the v1 emitters
  use, no dormant members (the house's stub rule; the SIM-045 Q3
  precedent). `kImpact` is kind-neutral, so SIM-053's weapons and SIM-055's
  object interactions reuse it.
- `SoundEvent` — the record: `{ source (EntityId — the invalid sentinel
  means entity-less), category, room, position, range, time }`. `room` +
  `position` are where the sound *is* (world-space, the origin's frame);
  `range` is the intensity — metres of audibility (D3).
- `SoundSpec` — the emitter's input: `{ category, source, room, position,
  range }`; `emitSound` stamps `time = world.now()`.
- `emitSound(WorldState&, const SoundSpec&)` — **the single write site**
  (the `accumulateFear`/condition-module single-write-path pattern):
  validates the spec (fail-closed on non-finite range/position), runs the
  propagation pass, publishes the heard records. It changes no agent
  state, consumes no randomness and never throws (the only escape is
  `bad_alloc`, as everywhere).
- `doorAcousticPenalty(DoorStatus) -> float` — the pure penalty table as
  its own function (the `doorCrossingCost` precedent: the whole table is
  testable, including statuses today's API cannot produce).

### D2 — Emission-driven propagation: no new canonical system

Sounds are **instantaneous facts, not pending state**. `emitSound`
propagates and publishes at the emission call — there is no sound store,
no sweep, no 12th system, and SIM-016's canonical order is untouched. The
ticket's *"SoundSystem"* is the module (D1), not a scheduler task.

All four v1 emitters are emission-driven at sites that already run inside
the canonical order: footsteps in `updateMovement` (system 1), door
transitions and attack resolutions in `updateActions` (system 2), and the
voice emission in the communication share pass (system 8 — riding the
pass's own publish + self-resolve, SIM-047's D2 cascade bound; the first
three publish before `resolveObservations`, system 4). The records
therefore install **the same turn** and are read by
`generateThreatObjectives` (system 10) in that same turn — a threat
investigates a sound in the turn it is heard.

The phase separation is what makes this uniform: every agent *acts*
(systems 1–2) before anyone *hears* (system 4, plus the pass's
self-resolve) — hearing is a phase, not a per-agent race, so no agent is
ever "too late to act" to be heard. The only thing that slips to T+1 is
the listener's movement (system 1 has already run): hear at T, commit at
T, walk at T+1. (No v1 emitter lives in system 11 — the decision loop; a
future emitter there would inherit the rule: the record installs, the
reaction waits.) The precedents are shipped: the executor already publishes
`ObservationMade` mid-turn (SIM-045's search discovery), and SIM-047's
communication pass publishes `kMessage` records mid-phase. The alternative
— a per-turn sound system with a pending store (the SIM-047 request-store
shape) — was considered and refused: it adds a bounded store, a sweep rule
and an order-change to the fairness contract for state (in-flight sounds)
that no consumer needs (Q-C rules travel time out).

`simulation.hpp` gains doc lines (updateMovement's and updateActions'
responsibilities name the acoustic emissions); the registration list is
unchanged.

### D3 — Propagation: acoustic Dijkstra over the navigation graph

The model is a **budget of metres**: a sound carries `range` metres of
audibility; every metre traversed consumes the budget; a listener hears
what is left. Position-based throughout — source, doors, listener.

- **Within a room**, the budget is spent on Euclidean distance: the origin
  to the first door, door to door through a room's interior, the last door
  to the listener. Segments are straight lines ignoring interior geometry —
  consistent with hearing's shipped no-LOS posture (a wall around a corner
  does not muffle a room; the acoustic model inherits that ruling verbatim
  rather than inventing a quieter one).
- **Crossing a door** consumes its state-dependent penalty
  (`doorAcousticPenalty`, live `DoorStatus`):
  `kOpen`/`kBroken`/`kDestroyed` → `kDoorPenaltyOpen` (2 m placeholder);
  `kClosed`/`kLocked` → `kDoorPenaltyClosed` (8 m placeholder). **A locked
  door is acoustically a closed door** — the lock is a traversal concept
  (navigation's infinite cost is a routing concept), not an acoustic one;
  recording the ruling so the parity is deliberate, not an oversight. A
  door skipped at graph build (ambiguous partner room — navigation.hpp's
  defensive skip) contributes no acoustic edge: fail-closed, matching
  navigation's posture.
- **Walls block**: rooms connect acoustically exactly where the navigation
  graph connects them — through doors. A shared wall without a doorway
  carries no edge, so no sound crosses it. That is the ticket's *"account
  for doors and walls"* reading: **structures are the blockers, openings
  are the attenuators.** Wall transmission (sound leaking through solid
  boundaries, attenuated by wall length) is recorded out (§1.3).
- **The search**: state = (room, entry door) — the door the sound entered
  the room through; the origin room carries a virtual entry (the origin
  point). `value(room, entry)` = metres consumed to reach that entry.
  Crossing door `d` of room `R` into partner `P`:
  `value(P, d) = value(R, e) + dist(pos(e) or origin, pos(d)) +
  penalty(d)`. Door positions come from `DoorRuntime.wallIndex`/`wallT`
  lerped over `WallRuntime.start/end` — shipped geometry, no new data.
  Deterministic Dijkstra: ties resolve by (cost, RoomId, doorIndex),
  adjacency in door definition order (the navigation graph's own orders);
  the state space is tiny (rooms × their doors + the origin).
- **Arrival**: a listener in room `L` at position `P` hears via the best
  entry `e` iff `value(L, e) + dist(pos(e) or origin, P) ≤ range ×
  sensitivity` (D4). The same-room case is the same algorithm with the
  virtual entry — one code path, no special case.

### D4 — Hearing: the noise model replaces the radius rule (→ Q-A ruling)

The owner ruled (2026-12-31): hearing **is** noise-arrival detection. The
consequences, all deliberate:

- **`detectHearing` retires.** The `kHearing` rule function is removed from
  `perception.hpp` (a public-API retirement — recorded as a breaking
  change; its only direct callers are `test_hiding.cpp`'s pins, rewritten
  in §5). `kHearing` joins `kMessage` as a **module-published kind**:
  `ruleForKind(kHearing)` answers null with the SIM-047 `kMessage` comment
  as its template (perception.cpp:53–57), and the perception loop — which
  already skips null rules silently (perception.cpp:351–353) — needs no
  structural change, only the "unreachable for the wired enum" comment
  corrected. The sound module is the hearing system; `Senses::has(kHearing)`
  is its capability gate.
- **Listener set**: exactly the entities holding `Senses` with `kHearing`
  (the observer-set discipline — "those who have senses", not a kind
  check). Today that is threats; characters are vision-only (the shipped
  shape — §1.3).
- **Fail-closed**: `rangeFor(kHearing)`'s existing answer (absent/zero/
  non-finite → 0.0f) gates the listener out entirely — a listener with no
  usable radius hears nothing (*"no default-wide ear"*, SIM-040 D3's
  posture, unchanged).
- **Sensitivity — the radius is redefined**: heard iff the remaining
  budget is non-negative, where the budget is scaled by the listener:
  `sensitivity = listenerRadius / kDefaultHearingRange`, with
  `kDefaultHearingRange` a new neutral-anchor constant (10 m placeholder,
  flagged for SIM-063). This is the SIM-036 neutral-anchor theorem applied
  to hearing: a neutral listener (authored radius == the anchor) hears
  exactly `range`; a 2×-radius threat hears 2× farther. `ThreatSenses`'
  authoring API and spawn mapping (SIM-040 D6's fail-closed mapping) are
  **unchanged** — only `hearingRange`'s documented meaning shifts from
  "hears entities up to R metres" to "listener sensitivity"
  (threat.hpp's doc updated; the SIM-105/106 authoring surface rides on).
- **Stealth → emitted noise (SIM-036's change-map entry lands)**:
  footstep range is stealth-modulated through the established
  centred-multiplier shape —
  `footstepRange = kFootstepSoundRange × (1 − (s − 0.5) × 2 ×
  kStealthNoiseWeight)`, `s` the stealth fraction, the same arithmetic
  family as `effectiveRangeFrom`'s stealth term (weight 0.3 → neutral 50
  is ×1.0 exactly, stealth 100 is ×0.7, stealth 0 is ×1.3). `kStealthNoiseWeight`
  is its own isolated constant (SIM-063 may diverge it from the visibility
  weight). **Threats emit footsteps at base range** — they carry no
  attribute set, so the fractions resolve fail-safe to neutral (×1.0);
  authored threat noise is recorded for SIM-063.
- **The concealment ruling (SIM-045's audibility seam, closed by ruling)**:
  v1 — concealment does **not** modulate noise. Hide is positional
  concealment; its acoustic teeth come from **silence** (a concealed,
  motionless agent emits nothing), not from muffling. SIM-045's *"a
  concealed agent in hearing range is still heard"* survives in substance —
  a concealed *moving* agent's footsteps are still heard (stealth-modulated)
  — rewritten in mechanism (§5's churn list). A concealment→noise-muffling
  policy stays a recorded future refinement.
- **Cadence: producers now actually fall silent.** Footsteps emit once per
  agent per step whose position changed that step (D6); a still agent emits
  nothing; discrete events emit once per occurrence. The "producers falling
  silent" semantics (SIM-033 Q3, which the shipped per-step re-emission
  only *matched*) become real: hearing records stop when the source stops.
- **The belief consequence (intended, pinned)**: a stationary target's
  hearing belief stops refreshing → it ages → `updateKnowledge` prunes →
  the target is *lost* → SIM-045's `kSearchHidden` rule (the
  unobserved-gap discriminator) owns the case it previously could not.
  Hearing-driven pursuit becomes "follow the noise", and standing still
  becomes a real counter-play. This is the behaviour change the ruling
  accepted; §5 pins it.
- **R6 narrows**: the first-kind-wins dedup is scoped to the perception
  loop's run; sound records publish outside it. A vision record and a sound
  record for the same (observer, observed) pair can coexist in one step —
  harmless (same belief slot, last-wins by time; `recentHearings` filters
  by reason), recorded rather than deduped cross-module.
- **No `ThreatDetected` rides sound records**: recognition is vision's
  event (SIM-040 D8's gate is the perception system's), and SIM-107's fear
  producer rides `ThreatDetected` — so sound does not frighten by side
  effect in v1. Recorded seam: SIM-057/063 territory.

### D5 — Records: the shipped channels, the deliberate schema extension

Delivery is `ObservationMade` with **reason `kHearing`** — so the whole
consumer chain (`recentHearings` → `kInvestigateDisturbance` →
`kInvestigate` → SIM-043's movement) works with zero threat-side code. The
ticket's criterion 4 is thereby a test, not a feature.

Field semantics for a sound record:

| Field | Value | Why |
|---|---|---|
| `observer` | the listener | one record names exactly one observer (the channel's rule) |
| `observed` | the sound's `source` — or the **invalid sentinel** for entity-less sounds | the handler's documented tolerance keys a slot for a never-existed token that staleness prunes (knowledge.cpp's R4 comment) — no handler change, and R4's "records are data, never content-filtered" holds. All four v1 emitters are entity-sourced; entity-less stays a supported input for future emitters (SIM-057's hazards), exercised through the write site in tests |
| `room` | **the sound's room** (not the listener's) | the deliberate schema extension perception.hpp anticipated: a disturbance is about where the sound came from. For entity-sourced sounds it is also where the entity *was* — the belief slot ("X was in room R at position P") installs correctly cross-room. For entity-less sounds the record answers *"I heard something at point P in room R"* — the CONTEXT.md *Disturbance* term's wider sense, now shipped |
| `position` | the sound's position | the heard point — `PointTarget`'s input |
| `time` | the emission time (`world.now()`) | instantaneous propagation (Q-C) |
| `confidence` | arrival strength, clamped to (0, 1] — the remaining budget over the budget at emission | the field's second grader after SIM-045's search contest (flagged, minor — v1 could hold it flat at 1.0 at zero structural cost; the recommendation is grading, because the field exists "so records never change shape" and arrival strength is its natural meaning) |
| `source` | the sound's source entity (invalid for entity-less) | provenance — the SIM-047 field, now carrying the acoustic producer |

Two consequences recorded:

- **`knownRooms` gains the sound's room** (the handler inserts
  unconditionally): the listener learns the room is relevant — and plan
  reconciliation (`plan_manager.cpp:454`'s `knowsRoom` staleness check)
  sees a fresh assumption, so a threat can plan a route to a heard point
  in a room it has never seen. This is the handler's shipped behaviour
  doing real work, not a new rule.
- **No new event type** either: a `SoundEmitted` catalog entry would have
  no consumer (the first-consumer rule), and the observation record *is*
  the delivery.

### D6 — The v1 emitters: four write sites, all reserved

1. **Footsteps** — `updateMovement` (system 1): one `kFootstep` per agent
   per step whose position changed during that step, at its
   post-consumption position, range = `kFootstepSoundRange ×` the stealth
   term (D4). One emission per agent per step even across multiple legs or
   a crossing (the leg loop consumes budget per step; the emission hangs
   off the step's finalisation, not the per-leg `CharacterMoved`). A
   zero-distance step emits nothing (still = silent). Emission order is the
   movement walk's ascending token order (D8).
2. **Door open/close success** — the executor's completion block
   (action_executor.cpp's `kOpenDoor`/`kCloseDoor` branch, :908–928):
   after a successful transition, before `finishComplete` — the world
   change precedes the sound, the house order. `kDoor` at the **actor's
   position/room** (the actor is the sound source; the record's `observed`
   is the actor, so a heard creak is a belief about the actor — exactly
   what `kInvestigate` consumes). A *rejected* transition
   (`finishFailed`) emits nothing: no transition, no creak. The door
   position (wall lerp) was considered and refused for v1 — it adds
   geometry work no consumer reads (the investigated point is the actor
   either way).
3. **Attack resolution** — `resolveAttack`, after the `AttackResolved`
   publication (:445), before the caller's completion: `kImpact` at the
   attacker's position. **Hits and misses alike** — the swing is audible
   whether or not it lands (recorded; a hit/miss intensity split is a
   per-event `range` decision SIM-053's weapons will want to own).

4. **Voice** — the communication share pass (SIM-047's `updateCommunication`,
   system 8): one `kVoice` per sender per pass whose gate admitted at least
   one item, at the sender's position, range = `kVoiceSoundRange` (the
   dial — D10). Emission rides *admitted* content: a sender whose gate
   withheld everything stays silent. The sender never hears their own voice
   (D4's self-exclusion). Cadence: a conversation is audible every turn it
   is spoken (repeated shares re-emit — the same cadence truth as
   footsteps); sender-state volume dialing waits for the sender-intent
   surface (D10).

Sites 2 and 3 were explicitly reserved by earlier tickets (*"Attack sounds/
hearing — SIM-048's propagation"* — SIM-044 §1; doors.md's silent
boundary). All four run inside the canonical order, and every record
installs the same turn (D2), so the cadence holds throughout.

### D7 — Instantaneous propagation (→ Q-C ruling)

The owner ruled (2026-12-31): **instantaneous** — a sound is heard in the
turn it is emitted; the record's time is the emission time. The rationale
is the simulation's own scale: **the sim does not model distances where the
speed of sound is a factor** — at a 1-second tick, sound crosses the whole
environment in a fraction of a tick, so any lag is physically unobservable
at the resolution the sim runs at. Travel-time delay — a sound in flight
arriving turns later — would need a pending-sound queue with its own
lifetime, ordering and sweep rules: real machinery for a distinction the
clock cannot see, demanded by no consumer (the investigate rule acts on the
most recent heard point either way). Recorded as a rejection, not an
oversight.

### D8 — Determinism

Emission order is call order (the movement and executor walks are ascending
token order — the SIM-012 rule); listener sets are ascending token; the
arrival check uses listener positions **as they stand at the moment of
emission** (the fixed order makes this deterministic; within a 1-second
turn it is sub-tick precision — the same argument that killed travel time,
Q-C); the Dijkstra is deterministic (ties by (cost, RoomId, doorIndex);
adjacency in door definition order); float arithmetic is fixed-order; no
randomness is consumed. Identical setups and operation sequences yield
bit-identical observation streams, beliefs and holdings — pinned by a
two-run comparison test (§5 test 17).

### D9 — No continuous body noise in v1 (sub-ruling inside Q-A — owner-reversible)

Still agents are **silent**: the noise sources are movement, doors and
impacts — nothing else. The choice, with its honest costs:

- **What it buys**: the emission model stays fully event-driven (no
  per-step ambient machinery — no 12th system, no rule-side evaluation of
  every agent's presence); the behaviour is crisp (moving = audible,
  still = hidden), which gives hide (SIM-045) real acoustic teeth and
  keeps SIM-058's encounter authoring predictable.
- **What it costs**: a motionless character next to a threat is genuinely
  inaudible — there is no "faintly audible presence" band between silence
  and footsteps. If that band is wanted later, it is **not** a constant:
  continuous ambient noise needs a per-turn ambient path (a sound-system
  pass or rule-side evaluation) — a named follow-up, not a flag. The
  arrival arithmetic is source-agnostic, so an ambient source lands without
  rework; the machinery around it is what costs.
- Recorded here so the reversal path is concrete: a future ticket adds the
  ambient source + its cadence + its tuning; nothing in this design blocks
  it.

### D10 — The voice is a sound, not a channel (→ Q-B ruling)

The owner ruled (2026-12-31): communication rides the standard noise model,
with volume as the dial. Concretely — and one recorded reading:

- **What ships**: `kVoice` — the share pass emits one voice event per
  sender per pass whose gate admitted content (D6.4), through the same
  write site, propagation and hearing as every other sound. Others hear
  *commotion* at the sender's position — a disturbance they can investigate
  (`recentHearings` → `kInvestigate` rides it, free). `kVoiceSoundRange`
  is the single volume dial: loud enough to carry, and *"dialled down to
  make it inaudible"* is a constant edit (the per-emission seam exists —
  `SoundSpec.range` — for the day sender state chooses volume).
- **What does not ride the sound — the recorded reading**: content
  delivery stays SIM-047's gated semantic pass (same-room beliefs install
  as shipped). Hearing a voice is a *physical fact about the sender*, not
  the message: the heard record names the sender ("C was at P"), never C's
  content. The two channels keep SIM-047's split — sound carries the act,
  the semantic channel carries the content. Cross-room message receipt
  (*hearing = understanding*) would re-found SIM-047 D9 (the gate's
  receiver set becomes the acoustic listener set; belief installs from
  heard messages) — a real redesign, recorded as a follow-up; the
  propagation query it would read already ships. **If the ruling meant
  hearing delivers content cross-room, this is the point to say so** — the
  scope sections are written for the additive reading.
- **What waits**: the three-mode vocabulary (`kSpeaking`/`kShouting`/
  `kWhispering`) — nothing selects a mode in v1 (no sender-intent surface),
  and two of three unused members would be dormant stubs (the house rule).
  The volume dial is v1's transmission characteristic; named modes land
  with the selection surface (SIM-049's asks / SIM-058's encounters). #47's
  *"speaking modes have different transmission characteristics"* is thereby
  partially discharged — the #47 reattribution-note update is a follow-up
  action, not yet taken.
- **Stealth does not damp voice in v1**: SIM-036's noise entry landed on
  footsteps (D4); sender-state volume (fear → shouting, stealth → quieter
  speech) waits with the sender-intent surface.

## 3. Change map

| File | Change |
|---|---|
| `include/barricade/world/sound.hpp` | **New** — `SoundCategory` (+ `kAllSoundCategories`, `static_assert`), `SoundEvent`, `SoundSpec`, `emitSound`, `doorAcousticPenalty`, the constants (`kDefaultHearingRange`, `kDoorPenaltyOpen`, `kDoorPenaltyClosed`, `kDoorSoundRange`, `kImpactSoundRange`, `kFootstepSoundRange`, `kVoiceSoundRange`, `kStealthNoiseWeight` — all flagged gameplay placeholders, one edit point each, SIM-063's tuning surface) |
| `src/world/sound.cpp` | **New** — the write site, the propagation pass (the Dijkstra + arrival check), the record publication |
| `src/world/movement.cpp` | The footstep emission site (D6.1): one `kFootstep` per moved agent per step at the post-consumption position |
| `src/world/action_executor.cpp` | Two emission calls (D6.2/D6.3: door transitions, attack resolution) + comments; no other change |
| `src/world/communication.cpp` | The share pass emits `kVoice` (D6.4/D10): one voice event per sender per admitted pass, riding the pass's own publish + self-resolve (SIM-047's D2 cascade bound); no other change |
| `src/world/perception.cpp` | `ruleForKind`: `kHearing` → null with the module-published comment (the `kMessage` template); the loop's "unreachable for the wired enum" comment corrected. No structural change — the null-skip already ships |
| `include/barricade/world/perception.hpp` | `kHearing` doc rewritten (module-published, no rule); **`detectHearing`'s declaration removed** (the public-API retirement, D4); the `Observation.room` doc note (the deliberate extension, D5) |
| `include/barricade/world/threat.hpp` | `ThreatSenses` doc: `hearingRange`'s meaning re-documented (listener sensitivity — D4); API unchanged |
| `include/barricade/world/simulation.hpp` | Doc lines — updateMovement's and updateActions' responsibilities name the acoustic emissions; the registration list is unchanged |
| `tests/test_sound.cpp` | **New** — tag `[sound]`, seed `0x51C048ULL` (the §5 plan) |
| `CMakeLists.txt` (core + tests) | The new source/test registration |
| `docs/systems/sound.md` | **New** — the system doc (the model, the tables, the boundaries) |
| `docs/systems/perception.md` | The hearing section rewritten: the noise model, the rule retirement, the cadence and belief consequences; the boundary list's "SIM-048/054/055" line resolved for the sound half |
| `docs/systems/knowledge.md` | Entity-less disturbances ship (the wider *Disturbance* sense); the handler-tolerance note gains its first real consumers; the cadence/loss-of-track note updated (producers fall silent); the retention-window seam re-points per the Q-D ruling |
| `docs/systems/doors.md` | The "No door events" boundary: door transitions remain event-bus-silent, but the executor's completion now emits `kDoor` sound (a consumer of door state, not a door event) |
| `docs/systems/movement.md` | The footstep emission noted (a movement outcome with an acoustic consequence; the crossing-silence quirk recorded) |
| `CONTEXT.md` | New **Sound** term (an acoustic section beside Perception); the *Disturbance* entry — the wider sense ships; the *Concealment* entry's "hearing is untouched — no noise model exists" note replaced by the D4 ruling; *Perception*'s Observation entry notes the hearing-record semantics |
| **Deliberately unchanged** | `knowledge.cpp` (the handler — its tolerance is the mechanism), `threat_objectives.cpp`, `events.hpp` (no new event), `perception.cpp`'s loop structure, `detectSameRoom`, `navigation.*`, `environment.*`, the blueprint editor, the scenario format, `ThreatSenses`' API |

## 4. Contracts

### 4.1 The vocabulary delta (the complete surface change)

```
SoundCategory  { kDoor, kImpact, kFootstep, kVoice, kCount }   // closed, append-only
SoundSpec      { category, source, room, position, range }
SoundEvent     { source, category, room, position, range, time }
emitSound(WorldState&, const SoundSpec&) -> void      // the single write site
doorAcousticPenalty(DoorStatus) -> float              // the pure table

kDefaultHearingRange  = 10.0f  // the sensitivity anchor (placeholder)
kDoorPenaltyOpen      =  2.0f  // metres consumed crossing an opening (placeholder)
kDoorPenaltyClosed    =  8.0f  // metres consumed crossing a sealed door (placeholder; locked == closed)
kDoorSoundRange       =  8.0f  // the kDoor emitter's base intensity (placeholder)
kImpactSoundRange     = 20.0f  // the kImpact emitter's base intensity (placeholder)
kFootstepSoundRange   =  6.0f  // the kFootstep emitter's base intensity (placeholder)
kVoiceSoundRange      = 10.0f  // the voice emitter's base volume — the single dial (placeholder)
kStealthNoiseWeight   =  0.3f  // the centred noise weight — neutral ×1.0, 100 ×0.7, 0 ×1.3 (placeholder)

RETIRED: detectHearing (the kHearing rule function — D4's retirement)
```

No shipped type gains a field: `Observation`'s shape is the shipped one
(the schema extension is semantic, D5), `Senses` gains no kind, no event
joins `AnyEvent`, no system joins the scheduler. One public function is
removed (`detectHearing`) — the breaking change D4 records.

### 4.2 One encounter — noise in a two-room house (canonical, end to end)

Fixture: room 1 and room 2 (10×10 m each) joined by door D; character C in
room 1; threat T in room 2 with authored hearing (15 m → sensitivity 1.5);
all positions authored exactly.

1. **The creaking door.** C performs `kOpenDoor` against D. The transition
   succeeds; the executor emits `kDoor` at C's position (range 8 m).
   Propagation: C → door D (≈0.5 m) + open penalty (2 m) + door D → T
   (≈5 m across room 2) ≈ 7.5 m of budget; T's capacity is 8 × 1.5 = 12 m
   → **T hears it**. (Through a *closed* D the penalty is 8 m → ≈13.5 m >
   12 → T does not hear it: the door state is the attenuation, visibly.)
   The record — `ObservationMade{observer: T, observed: C, room: 1,
   position: C's, reason: kHearing, source: C}` — installs in T's
   `KnowledgeBase` in system 4 of the same turn; generation (system 10)
   fires `kInvestigateDisturbance` (0.6 × T's `kInvestigate` preference
   scale); SIM-043's chain routes T through D toward room 1. **The sound
   attracted the threat with zero threat-side code.**
2. **Footsteps.** C walks across room 1. Each step C moves, `updateMovement`
   emits `kFootstep` at C's position (range 6 m × the stealth term). T
   hears the steps through the open door (7.5 m ≤ 6 × 1.5 = 9 m) and keeps
   investigating the moving point. **C stops moving: the footsteps stop.**
   T's belief ages, `updateKnowledge` prunes it, and — past the
   unobserved gap — `kSearchHidden` takes over. Standing still is now a
   counter-play (D4's intended behaviour change, pinned in §5).
3. **Stealth.** C's definition carries stealth 100: the footstep range
   drops to 6 × 0.7 = 4.2 m → capacity 4.2 × 1.5 = 6.3 m < 7.5 m → **T no
   longer hears the steps from the same distance**. SIM-036's change-map
   entry, visible in the encounter.
4. **The overheard conversation** (fixture gains C2 — a character in room
   1, C's share partner). C shares (the gate admits C2): the semantic
   channel installs C's belief in C2 exactly as SIM-047 shipped it, and the
   pass emits one `kVoice` at C (range 10 m). T hears the commotion through
   the open door (≈7.5 m ≤ 10 × 1.5) — and investigates *the location*,
   because the heard record names C, not C's message: T's knowledge base
   gains a `kHearing` record about C and **no** `kMessage` record (the
   content did not ride the sound — D10's recorded reading, pinned in §5).

C hears nothing throughout — C has no `kHearing` (the capability shape,
recorded). An attack episode rides the same shape: T striking C emits
`kImpact` (range 20 m) after `AttackResolved`, heard through the open door
by any other threat in range.

### 4.3 Determinism

As D8. The two-run test compares the `ObservationMade` streams
(bit-identical fields, including confidence), the belief state and the
committed objectives.

### 4.4 Fail-safe and fail-closed

- Garbage `SoundSpec` (non-finite range/position, unknown room): the
  emission produces no arrivals and never throws (the spec-validation
  gate at the write site).
- Listeners with absent/zero/non-finite `kHearing` radius: excluded (the
  `rangeFor` posture).
- Doors skipped at graph build (ambiguous partner): no acoustic edge —
  fail-closed, matching navigation.
- Entity-less records: the invalid `observed` token keys a slot staleness
  prunes (the handler's documented tolerance); `recentHearings` carries
  the record regardless (*"the observed token is never validated here"*).
- An agent that did not move this step emits nothing; an emitter whose own
  state is unresolvable emits nothing (the write site fails closed —
  unreachable for the shipped sites, which resolve the actor first).
- A threat's footstep range resolves fail-safe neutral (no attribute set —
  D4); a non-finite stealth input sanitises to neutral through the
  established `attributeFractionNormalised` posture.

## 5. Test plan

Tag `[sound]`, seed `0x51C048ULL`, the `SimHarness`/`EventRecorder`
fixtures (the SIM-047 test shape). Fixtures author exact positions so the
arithmetic is pinned, not approximate.

1. **Same-room arithmetic**: heard at distance ≤ capacity, not beyond;
   the boundary is inclusive (the range gate's shipped posture).
2. **The neutral anchor**: a listener whose radius == `kDefaultHearingRange`
   hears exactly `range` — the anchor theorem, bit-exact.
3. **Sensitivity scaling**: a 2× radius doubles the reach; radius 0 /
   absent / non-finite → hears nothing (fail-closed).
4. **The penalty table** (the pure function): all five statuses —
   open/broken/destroyed == `kDoorPenaltyOpen`; closed/locked ==
   `kDoorPenaltyClosed` — including the statuses with no transitions
   (the `doorCrossingCost` precedent).
5. **Cross-room through a door**: open door → heard; closed door → the
   reach shrinks (not heard where open would be heard); **no doorway
   between the rooms → never heard** (the shared wall carries nothing).
6. **Multi-hop**: A—B—C rooms — the sound takes the cheapest route; a
   longer open route loses to a shorter closed one where the budget
   arithmetic says so (positions authored to pin it).
7. **Entity-less delivery**: `observed` invalid; the log and
   `recentHearings` carry the record; the belief slot is pruned by
   staleness (`advanceBy` past the window); `knownRooms` gains the sound's
   room.
8. **The capability gate**: a listener without `kHearing` (a character's
   `{kSameRoom}` attach) hears nothing; the perception loop skips the
   rule-less kind without warning or crash.
9. **Self-exclusion**: the emitter does not hear its own sound.
10. **Footstep emission**: one `kFootstep` per moved agent per step at the
    post-consumption position; one emission across multiple legs and a
    crossing (dedup); a still step emits nothing; emission order follows
    the movement walk.
11. **Stealth modulation**: neutral (50) → ×1.0 exactly (anchor); stealth
    100 → ×0.7 (reach shrinks — §4.2 episode 3's arithmetic); stealth 0 →
    ×1.3; threats emit at base range (fail-safe neutral).
12. **Door emission**: open and close each emit one `kDoor` at the actor;
    a rejected transition (already-open door, unknown coordinates) emits
    nothing.
13. **Attack emission**: a hit and a miss each emit one `kImpact` at the
    attacker after `AttackResolved` (the resolveAttack fixture).
14. **Threat attraction, end to end** (harness): the §4.2 encounter —
    sound → the threat's belief → `kInvestigate` committed at the heard
    point (priority 0.6 × scale) → movement toward the point over
    following turns. Criterion 4's proof.
15. **Silence and loss of track** (the intended behaviour change): a
    motionless character's hearing belief stops refreshing → ages →
    prunes → the threat loses track → `kSearchHidden` engages past the
    unobserved gap (D4's cadence consequence, pinned).
16. **Same-turn cadence**: a sound emitted in updateMovement/updateActions
    installs as belief before generation reads it (the harness ordering
    assertion — D2's contract).
17. **Determinism**: two runs, bit-comparison of the observation streams,
    beliefs and holdings (D8).
18. **Fail-safe**: NaN/garbage specs → no arrivals, no throw; unknown room
    → nothing; a component-less emitter emits nothing.
19. **Voice emission**: the share pass emits one `kVoice` per sender per
    admitted pass (multiple admitted items → one event); a pass whose gate
    withheld everything emits nothing; the sender self-excludes; the record
    rides the pass's self-resolve (the belief installs before generation —
    D2's cadence for system-8 emissions).
20. **Cross-room voice**: a voice event carries through an open door; the
    listener's `recentHearings` yields it; `kInvestigateDisturbance` fires
    on it (the threat investigates the sender's position).
21. **Content does not ride** (D10's pin): the listener's knowledge base
    holds the `kHearing` record about the sender and **no** `kMessage`
    record; the message-derived belief installs only in the semantic
    channel's admitted same-room receiver.

### The retirement churn (deliberate, itemised)

`detectHearing`'s retirement (D4) touches the shipped pins — classified
honestly:

- **`tests/test_hiding.cpp`** — the direct `detectHearing` calls (:819,
  :850) and the "concealment is not hearing protection" pin are rewritten:
  the pin survives in substance (a concealed *moving* agent's footstep is
  still heard, stealth-modulated) plus the new mechanism (concealed +
  motionless = silent).
- **`tests/test_threat_perception.cpp`** (19 `kHearing` references) and
  **`tests/test_threat_knowledge.cpp`** (8) — the entity-radius pins are
  rewritten to noise sources: tests whose target *moves* survive with
  arithmetic retuning (sensitivity vs radius); tests that relied on a
  *stationary* audible target are re-authored (movement, or a different
  scenario). This is the ruling's behaviour change made explicit, not
  incidental churn.
- **`tests/test_threat_objectives.cpp`** (:591–616, the hearing-only
  threat) — survives with retuning: the character moves (footsteps), the
  heard position is the candidate's target (the test's own comment
  anticipates the point-belief semantics).
- **`tests/test_threat_planning.cpp`** (1 reference), **`tests/test_threats.cpp`**,
  **`tests/test_scenario_format.cpp`**, **`tests/test_sim_session.cpp`** —
  `ThreatSenses` authoring surface: **unchanged** (the same API; only the
  documented meaning of `hearingRange` shifts — D4).
- **`tests/test_perception.cpp`** — no `kHearing` references: **unaffected**.

Plus the regression posture: full suite green; tools build green; every
rewrite above is an explicit test-plan entry, never a silent expectation
edit.

## 6. Follow-ups (ticket-indexed)

- **A named follow-up — continuous body noise** (D9's reversal path, if
  the owner wants the "faintly audible presence" band): the ambient
  source + its per-turn machinery + cadence + tuning. The arrival
  arithmetic is source-agnostic; the machinery around it is the ticket.
- **SIM-049 / SIM-058** — the sender-intent surface: the three-mode
  vocabulary (`kSpeaking`/`kShouting`/`kWhispering` — the volume dial ships
  now, D10), sender-state volume (fear → shouting, stealth → quieter
  speech), and the selection surface the modes hang on. Recorded there (or
  unindexed): **cross-room message receipt** (hearing = understanding — the
  re-founding of SIM-047 D9 that the shipped propagation query already
  serves; D10's recorded reading keeps it out of v1).
- **SIM-053** — per-weapon intensity authoring: weapons emit `kImpact`
  (or append a category) with per-shot `range`; the field ships.
- **SIM-057** — hazards as sound producers (environmental, likely
  entity-less `SoundEvent`s — the record shape ships); the sound→fear
  producer (the recorded seam D4/D5 leave).
- **SIM-063** — the acoustic constants' tuning pass (`kDefaultHearingRange`,
  both penalties, the three emitter ranges, `kStealthNoiseWeight`) **plus**
  the two recorded attribute seams: awareness → sensitivity (SIM-040 D5's
  remainder) and authored threat noise.
- **Unindexed (recorded)** — wall transmission without a doorway;
  travel-time delay (Q-C's rejected shape); hit/miss intensity splits;
  concealment → noise muffling (D4's future refinement); movement
  door-crossing sounds; sound records in decision diagnostics (none needed
  in v1 — sounds carry no decision; the investigate rule's diagnostics
  already explain the threat's work).

## 7. Open questions (owner ratification)

Four forks were raised; all four are ruled (2026-12-31, see below) — the
proposal is fully ratified.

- **Q-A — agent-side noise — RULED (2026-12-31): the noise model ships.**
  The owner ruled the acoustic model is position-based propagation with
  noise-based hearing: agent noise is in scope and **replaces** the
  entity-radius rule (D4). Consequences recorded there: `detectHearing`
  retires (a public-API removal), the authored radius is redefined as
  listener sensitivity, still agents are silent (D9 — the body-noise
  sub-ruling, owner-reversible via a named follow-up), stealth → emitted
  noise lands (SIM-036's change-map entry), and the retirement churn is
  itemised in §5. The pre-ruling design (discrete events only, radius
  retained) was refused for the coherence argument: the two models answer
  the same question differently and can only agree by being one model.
- **Q-B — audible communication — RULED (2026-12-31): communication rides
  the standard noise model.** The owner's ruling: *"Characters' communication
  should use the standard noise model we're proposing, we can just dial the
  volume down to make it inaudible if required."* Lands as D10: the `kVoice`
  emitter from the share pass (D6.4), `kVoiceSoundRange` as the single
  volume dial; content delivery stays SIM-047's gated semantic pass (D10's
  recorded reading — hearing a voice is a disturbance, not the message;
  cross-room message receipt stays a recorded follow-up, with the
  correction path noted); the three-mode vocabulary waits for sender intent
  (the stub rule). #47's audible-signal criterion is discharged; the
  mode-differentiation criterion is partially discharged (the dial ships;
  named modes wait) — the #47 reattribution-note update is a follow-up
  action, not yet taken.
- **Q-C — travel time — RULED (2026-12-31): instantaneous.** The owner's
  ruling: *"why wouldn't it be instantaneous? we're not modelling distances
  where the speed of sound if a factor"*. Lands as D7: a sound is heard in
  its emission turn; there is no sound-in-flight state. The rationale is
  the simulation's own scale — at a 1-second tick, sound travel is sub-tick
  across the whole environment, so any lag is physically unobservable at
  the resolution the sim runs at. The rejected alternative (delayed arrival
  — a sound-in-flight queue with lifetime, ordering and sweep rules) is
  recorded as a rejection, not a gap.
- **Q-D — disturbance retention — RULED (2026-12-31): shared window.**
  The owner agreed the recommendation: heard points ride
  `kKnowledgeStaleDuration` like every other fact — no split. The
  investigate rule treats all hearings alike, and no consumer demands the
  difference today; the explicit-window overload (`recentHearings`'
  optional window argument) stays the seam for the day heard points must
  age differently from seen ones.

## 8. Implementation record

*Filled 2026-12-31 at implementation time (files as built, deviations and
ripples, review rounds, verification) per the SIM-045/SIM-047 template. All
§7 questions were ruled (2026-12-31) before implementation; the scope was
ratified and built as ratified.*

### 8.1 Files as built

The change map (§3) held, with the ripples below added. New files:
`include/barricade/world/sound.hpp`, `src/world/sound.cpp`,
`tests/test_sound.cpp`, `docs/systems/sound.md`.

| Surface | As built |
|---|---|
| Vocabulary (§4.1) | `SoundCategory{kDoor, kImpact, kFootstep, kVoice}` + `kAllSoundCategories` + the completeness `static_assert` (the `ObservationKind` pattern); `SoundEvent{source, category, room, position, range, time}`; `SoundSpec{category, source, room, position, range}` (the emission input — `emitSound` stamps the time). |
| Constants | `kDefaultHearingRange = 10`, `kDoorPenaltyOpen = 2`, `kDoorPenaltyClosed = 8`, `kDoorSoundRange = 8`, `kImpactSoundRange = 20`, `kFootstepSoundRange = 6`, `kVoiceSoundRange = 10`, `kStealthNoiseWeight = 0.3` — all isolated gameplay-placeholder constants (the SIM-032 Q3 / SIM-036 posture; SIM-063's tuning surface). |
| The write site | `emitSound(WorldState&, const SoundSpec&)` — the single publication point: validates the spec fail-closed (non-finite/negative range, non-finite position, invalid/unknown room → no arrivals), collects the listener set, runs the acoustic Dijkstra, publishes one `ObservationMade{reason kHearing}` per heard listener. No event type added (the shipped channel), no store, no twelfth system (D2). |
| Propagation | `acousticDistances` — deterministic Dijkstra over the navigation graph, state = (room, entry door) with a `kOriginDoor` sentinel for the source's virtual entry; within-room Euclidean to each door (no LOS test — hearing's shipped no-LOS posture inherited verbatim), door crossing at the live `DoorStatus` penalty. Ties by (cost, RoomId, doorIndex). `arrivalBudget` — the min over the listener room's states (origin if same-room) + entry-to-listener distance. Door positions from `DoorRuntime.wallIndex`/`wallT` lerped over `WallRuntime.start/end` (shipped geometry). |
| Pure helpers | `doorAcousticPenalty(DoorStatus)` (open/broken/destroyed → 2, closed/locked → 8 — the lock is a traversal concept, not an acoustic one, D3's recorded ruling); `footstepSoundRange(stealthFraction)` (the centred term through `attributeFractionNormalised`, neutral anchor bit-exact). |
| The retirement | `detectHearing` removed (a public-API removal — the breaking change, recorded); `ruleForKind(kHearing)` answers null (the SIM-047 `kMessage` precedent, generalised); the perception loop's rule-less skip is unchanged (it already `continue`s on null). `Senses::has(kHearing)` is the capability gate the sound module reads. |
| The emitters | Footstep: `updateMovement`'s walk, one `kFootstep` per moved agent at the post-consumption position, stealth-modulated range (a still agent is silent — D9). Door: the executor's completion block, one `kDoor` at the actor on a successful transition (a rejected transition emits nothing). Attack: `resolveAttack` after `AttackResolved`, one `kImpact` at the attacker, hit or miss. Voice: the share pass, one `kVoice` per sender per admitted pass, riding the pass's self-resolve. |
| Records | The shipped `Observation`/`ObservationMade` channel: `observer` = the listener, `observed` = the source (invalid sentinel for entity-less), `room`/`position` = the **sound's** (the deliberate schema extension `perception.hpp` anticipated), `time` = the emission time (Q-C instantaneous), `confidence` flat `kDefaultObservationConfidence` (D5's fallback — 8.2 (1)), `source` = the sound's source. |
| Authoring | `ThreatSenses`' fields and spawn mapping unchanged; `hearingRange`'s documented meaning shifts from "hears entities up to R metres" to "listener sensitivity" (SIM-040 D5's reserved landing). |

Untouched, as promised: the navigation graph, the door runtime, the knowledge
handler (the entity-less tolerance it already documented), the objective
generation/selection rules (`kInvestigate`/`kSearchHidden` consume the hearing
log unchanged), and the semantic share channel (SIM-047's `kMessage` — voice is
a sound, not a channel, D10).

### 8.2 Deviations, limitations and decisions made during implementation

1. **Confidence held flat at `kDefaultObservationConfidence` (1.0) in v1.**
   §D5 sanctioned arrival-strength grading as the ideal but named a floor
   constant that is not in the ratified vocabulary, and the boundary case
   (`budget == capacity`) would grade to 0 — an unruled edge. v1 ships the
   sanctioned fallback (flat 1.0, the same stamp every other kind uses) and
   records grading as a one-line follow-up (a floor constant + the ratio).
   Documented at `sound.hpp`'s record site and flagged to the owner.
2. **D10's recorded reading (owner-correctable): hearing a voice is a
   disturbance, not the message.** The voice emitter publishes a `kHearing`
   record about the **sender** (a `PointTarget` at the sender's position —
   "where did I hear something?"), never the message's **content**; the
   content rides SIM-047's semantic channel (the admitted same-room
   receiver's `kMessage`). Cross-room message receipt is therefore unchanged
   (still the semantic channel's scope). If the owner meant hearing to
   deliver content cross-room, that re-founds SIM-047 D9 and needs an
   explicit ruling — recorded, not assumed.
3. **D9's sub-ruling (owner-reversible): no continuous body noise in v1.**
   Agents are silent except through the four reserved emitters; a motionless
   agent emits nothing (the producers-fall-silent semantics that make
   standing still a real counter-play and let a stationary target's hearing
   belief age out).
4. **Movement-forced door crossings emit no `kDoor`.** Only the executor's
   explicit door action emits the creak; an agent whose plan walks through an
   open door is silent (the crossing is a movement fact, not an action). A
   recorded v1 quirk, not an oversight — the emitter is reserved for the
   deliberate act.
5. **No `ThreatDetected` from sound.** Recognition is vision's event
   (SIM-040 D8); a heard sound publishes the `kHearing` record and nothing
   else — the threat's `kInvestigate`/`kSearchHidden` response is generation
   reading the hearing log, with zero threat-side code (the §4.2 encounter,
   pinned end to end).
6. **The retirement churn is the ruling's behaviour change made explicit.**
   `detectHearing`'s pins (entity-radius, same-room-only) were rewritten to
   the noise model across `test_threat_perception.cpp`, `test_hiding.cpp`,
   `test_threat_knowledge.cpp`, `test_threat_objectives.cpp` (§5's itemised
   churn list); `test_threat_planning.cpp` and `test_threats.cpp` compile and
   pass unchanged (hand-crafted records / authoring-surface assertions). No
   expectation was silently edited.

### 8.3 Review rounds

- **Round 0 (design):** the proposal was ratified in full — all four §7
  questions ruled by the owner (Q-A noise model replaces the radius rule;
  Q-B communication rides the model, volume the single dial; Q-C
  instantaneous; Q-D shared retention window) before any code was written.
- **Round 1 (implementation):** the module, the four emitters and the
  retirement were built against the ratified design; the core compiled green
  before any test was touched.
- **Round 2 (parallel verification):** three workstreams ran concurrently —
  the documentation (a new `sound.md` + the perception/knowledge/doors/
  movement updates + `CONTEXT.md`), the retirement churn (the four hearing
  test files rewritten to the noise model), and the new `test_sound.cpp`
  (the 21 §5 cases). Each was verified against the shipped source.
- **Round 3 (integration):** the full diff was reviewed (the retirement is a
  clean removal; the emitters are pure additions), the tools build was
  re-verified for regressions, and the full suite was rebuilt and run
  independently of the workstreams.

### 8.4 Verification

- **Builds:** core + tests (`/tmp/bb-sim047`, clang-19, no warnings) and the
  full tools build (`BARRICADE_BUILD_TOOLS=ON` at `/tmp/bb-tools`:
  `editor_lib`, `barricade_scenario`, `barricade_test_support`) — no
  regressions from the retirement or the new module.
- **Tests:** `tests/test_sound.cpp` — 21 `[sound]` cases (629 assertions)
  covering §5's obligations: the same-room arithmetic to the ulp, the
  neutral-anchor theorem (bit-exact), sensitivity scaling + fail-closed, the
  five-status penalty table, cross-room through open/closed/absent doorways,
  multi-hop cheapest-route, entity-less delivery (staleness prune +
  `knownRooms`), the capability gate, self-exclusion, footstep emission
  (dedup across legs/crossings, still-silent, walk order), stealth
  modulation (×1.0/×0.7/×1.3 + threat fail-safe), door emission (open/close,
  reject-silent), attack emission (hit and miss), the §4.2 encounter end to
  end (sound → belief → `kInvestigate` at the heard point, criterion 4, zero
  threat-side code), silence/loss-of-track (`kSearchHidden` + the stale
  prune), same-turn cadence, two-run determinism, fail-safe (garbage specs
  never throw), voice emission (per-sender dedup, withheld-silent,
  self-resolve), cross-room voice (`kInvestigateDisturbance`), and the D10
  pin (content does not ride).
- **Full suite:** 689 test cases / 272749 assertions — all green (the 668
  pre-existing cases, with the churn rewrites, plus the 21 new `[sound]`
  cases). Nothing broken.
- **Determinism:** the two-run bit-comparison case (observation streams,
  beliefs, holdings) plus the ascending-order walks in the emission sites and
  the Dijkstra's (cost, RoomId, doorIndex) tie order; the full suite's
  determinism tests unchanged and green.