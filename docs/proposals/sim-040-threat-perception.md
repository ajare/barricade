# Implementation Proposal — SIM-040: Implement threat perception

| | |
|---|---|
| **Ticket** | [#40 — SIM-040](https://github.com/ajare/barricade/issues/40) |
| **Milestone** | M4 — Threat AI |
| **Status** | Implemented — §7 records the implementation and both review rounds. |
| **Depends on** | The ticket's whole blocked-by list, satisfied: SIM-039 (#39, ✅ — `ThreatSenses` shipped as inert content; this ticket is the wiring SIM-039's headers named), SIM-013 (#13, ✅ — the observation pipeline this ticket reuses verbatim). Inherited seams this design consumes, none of them structurally modified: SIM-036's `effectivePerceptionRange` (refactored, not replaced — D4), SIM-014's belief channel (untouched — component-based delivery already covers threats), SIM-005's `ThreatDetected` placeholder (the event exists; SIM-040 gives it its first emitter — D8). |
| **Blocks** | SIM-041 (#41, threat knowledge — the consumer of what this ticket detects) and SIM-042 (#42, threat objectives) list this ticket as a dependency; SIM-043/044/045 consume the detection results downstream. |

## 0. At a glance

The whole ticket in six lines:

1. **Vision is not a new kind.** `kSameRoom` stays the vision kind; its base
   range becomes observer-configurable through a new `ranges` table on the
   `Senses` component. Characters keep the default (`kPerceptionRange`,
   bit-identical); threats get their authored `visionRange` (D1, D3).
2. **Hearing is the one new kind** — `kHearing`: same-room, radius-only,
   **no line-of-sight requirement** (sound does not need a sightline). The
   ticket's "hearing hook"; full sound (cross-room, attenuation, noise) is
   SIM-048's (D2).
3. **One range calculation, parameterised base.** SIM-036's
   `effectivePerceptionRange` refactors to `effectiveRangeFrom(base,
   awareness, stealth)`; the old name delegates with `kPerceptionRange` as
   the base — bit-identical, every SIM-036 pin rides on unchanged (D4).
   Hearing's radius is the pure authored value — no attribute modulation in
   this ticket (D5).
4. **Spawn maps authored senses through, fail-closed.** `vision && finite
   range > 0` → `kSameRoom` + range entry; likewise hearing → `kHearing`;
   anything else → no kind. A threat with no authored senses has an empty
   `Senses` component — attached, never detached, detects nothing (D6).
   SIM-039's fixed `{kSameRoom}` attach is replaced by this mapping — the
   handoff SIM-039's headers named.
5. **Target recognition = `ThreatDetected`.** When a stamped observation's
   observer resolves through `ThreatState` and its target through
   `CharacterState`, `updatePerception` publishes `ThreatDetected` beside
   the `ObservationMade`. The event gets its first real emitter; the kind
   checks are what justify the `EntityId` → `ThreatId`/`CharacterId`
   downcasts (only upcasts exist) (D8).
6. **Detection stays detection.** No decision-loop, movement or objective
   surface reads any of it (threats have no acting systems until SIM-043+);
   confidence stays constant; fear wiring (`accumulateFear`) is **deferred**
   with a recorded rationale (D9, D10).

## 1. Scope

### 1.1 What this proposal designs

The ticket's five implementation details, mapped:

| Ticket detail | Where it lands |
|---|---|
| "Reuse perception interfaces" | The kind enum, the rule-function shape (R4), the observables seam (R1), the stamping path (R5), the first-kind-wins dedup (R6) and the deferred event bus all stay exactly as SIM-013 shipped them. SIM-040 adds one kind, one rule, one range lookup and one emitter — no new pipeline, no new component, no new system entry point. |
| "Support vision, hearing hooks, detection range and target recognition" | Vision: authored base range on `kSameRoom` (D1). Hearing: `kHearing` (D2). Detection range: `effectiveRangeFrom` (D4) + the spawn mapping's validation (D6). Target recognition: `ThreatDetected` emission (D8). |
| "Allow threat definitions to configure sensory capabilities" | `ThreatSenses` (shipped inert by SIM-039) is read at spawn: `vision`/`visionRange`/`hearing`/`hearingRange` → the runtime `Senses` component (D6). Authoring is unchanged — the struct SIM-039 shipped is the authoring surface; no new fields. |
| "Produce observations with time and confidence" | Both kinds' observations are stamped by the single system path (R5): `time = world.now()`, `confidence = kDefaultObservationConfidence`, `reason = kind`. Pinned per kind (D10). |
| "Keep detection distinct from target selection and pursuit" | Detection produces records and the recognition event, nothing else. No planner, executor, objective or movement surface reads them; threats have no acting systems yet (SIM-043+). Pinned (test plan §5.11). |

And the four acceptance criteria:

| Criterion | Where it is pinned |
|---|---|
| "Threats detect characters according to their capabilities" | §5.3–5.5 (rule + system batteries: the authored senses are the only gate) |
| "Detection is not omniscient" | §5.7 (no-sense threat detects nothing; room barrier; range barrier; no-sightline vision still blocked) |
| "Different threat types can have different sensory capabilities" | §5.8 (two authored definitions → different observation streams from one setup) |
| "Observations are available to threat knowledge systems" | §5.9 (vision and hearing observations reach the threat's `KnowledgeBase` through the shipped belief channel, belief queries answer) |

### 1.2 What is deliberately out

1. **Fear wiring (`accumulateFear` from detection).** D9 — the signal-magnitude
   policy exists nowhere; the change map places it at cluster level.
2. **Cross-room detection of any kind.** The `Observation.room` field's
   same-room contract (perception.hpp) is untouched; cross-room sight and
   sound are SIM-048/054/055's territory (perception.md's boundary list
   names them).
3. **Sound propagation, noise, attenuation, lighting.** SIM-048/054/055.
   `kHearing` is the hook: a radius gate with no acoustic model.
4. **Graded confidence.** Constant until SIM-030+ gives it semantics
   (perception.hpp's own reservation; SIM-036 shipped attribute-driven
   range and left confidence constant — same posture here). D10.
5. **Attribute modulation of hearing.** D5 — `kStealthVisibilityWeight` is
   explicitly a visibility term; awareness→hearing is an unruled policy.
6. **Threat `PsychologyState` attachment.** SIM-033 §3.8's "threats attach
   `PsychologyState` at spawn **if authored**" — `ThreatProperties` has no
   psychology member; authoring it is a `ThreatProperties` extension (the
   one-member-per-ticket doctrine), and the fear consumer side is D9's
   deferred ruling. Neither lands here.
7. **Target-kind filtering of the rules.** D11 — the observables seam stays
   the target set; "threats detect characters" is the purpose statement, not
   an exclusivity rule.
8. **Behaviour configuration, objectives, movement of threats.** SIM-042/043.
9. **Renaming `ThreatDetected`'s `observer` field** (which names the spotted
   character — confusing, but the payload is schema; no consumer exists yet
   and positional construction in test_event_bus.cpp is name-independent).
   Recorded as a considered-and-rejected option; a rename is a schema act
   for a ticket that owns the event's consumer side.

### 1.3 Terminology

- **Detection** — a rule admitting a target: the observation record.
- **Recognition** — the domain-level classification event (`ThreatDetected`):
  *this threat detected that character*. Detection is the mechanism;
  recognition is the named signal above it. Neither selects, plans or
  pursues.
- **Authored senses** — `ThreatSenses` (definition content) vs **runtime
  senses** — the `Senses` component (capability state). SIM-040 is the
  mapping from the first to the second, at spawn, fail-closed.

## 2. Current state (verified against the tree)

- **Perception (SIM-013)** is component-based: `updatePerception` (perception.cpp:196)
  walks every `Senses` holder in ascending token order, evaluates possessed
  kinds in `kAllObservationKinds` order, dedups per observer/target
  (first kind wins, R6), stamps `time`/`confidence`/`reason` (R5) and
  publishes `ObservationMade`. One kind exists: `kSameRoom` — same room,
  within `effectivePerceptionRange(awareness, stealth)` (inclusive),
  unobstructed line of sight. Rules are pure free functions (R4); the
  observables seam (`findObservables`) already resolves characters **and**
  standalone-`AgentState` agents — threats are observable entities today.
- **The range calculation (SIM-036 D6)** is one shared function:
  `effectivePerceptionRange = kPerceptionRange × awarenessTerm ×
  stealthTerm`, bit-identical to `kPerceptionRange` at neutral/neutral,
  pinned by test_attribute_modifiers.cpp:233+.
- **`ThreatSenses`** (threat.hpp:139) ships inert: `vision`/`visionRange`/
  `hearing`/`hearingRange`, "zero/false means no such sense — the
  fail-closed direction". Its header names SIM-040 as the reader: "the
  runtime `Senses` component carries the M1 same-room capability set until
  SIM-040 adds the observation kinds and wires these values through (the
  ranges' interpretation, validation against world geometry and the
  hearing/vision distinction are SIM-040's)".
- **Spawn** (threat.cpp:91) attaches `Senses{{kSameRoom}}` to every threat —
  SIM-039's "perceptual liveness" consequence: a threat is a same-room
  observer from day one. SIM-040 replaces the fixed attach with the authored
  mapping (D6); the liveness consequence survives, authored-driven.
- **`ThreatDetected`** (events.hpp:127) exists in the catalog — payload
  `{ThreatId threat; CharacterId observer;}` — with **no emitter**
  (psychology.hpp:54, psychology.md:305, perception.md:115 all record it).
  SIM-033 §3.8's change map places "SIM-039/040/042 threat perception" as
  the landing spot for feeding `accumulateFear` "at detection", with
  `ThreatDetected` "the candidate event channel"; psychology.hpp adds:
  "the remaining automatic producers land where they belong — SIM-040/042's
  threat detection".
- **Knowledge (SIM-014)** delivers `ObservationMade` to every `KnowledgeBase`
  holder through one routing handler — threats attached theirs at spawn
  (SIM-039) and are already belief recipients; the acceptance criterion
  "observations are available to threat knowledge systems" needs no new
  code, only pins.
- **The deferred bus** (event_bus.hpp:33-41): `publish()` enqueues; delivery
  happens at `resolve()`/`resolveType<T>()`. Tests driving the pipeline
  directly call `resolveObservations` explicitly (the SIM-039 liveness-test
  precedent).

## 3. Design decisions

### D1 — Vision is not a new kind; `kSameRoom`'s base range becomes observer-configurable

The ticket's "vision ... detection range" is the existing same-room vision
model with an **authored base range**. A new `kVision` kind would duplicate
`kSameRoom`'s entire geometry (room, range gate, sightline) to differ in one
number — and kinds exist for *different detection rules* (R4), not different
range sources. So: `kSameRoom` stays the vision kind; its base range becomes
a property of the observer's `Senses` (D3), defaulting to `kPerceptionRange`
when unconfigured. Characters attach `{kSameRoom}` with no range entry →
default range → **bit-identical to today** (the SIM-036 neutral-anchor
doctrine applied to the wiring). Threats with `vision = true` attach
`{kSameRoom}` + their authored range.

The alternative — a threat-only `kVision` kind — was rejected: it would put
a second, near-duplicate rule function in the dispatch table and force every
"vision" question to ask which kind meant vision. One kind, one rule, a
parameterised base.

### D2 — Hearing is one new kind: same-room, radius-only, no line of sight

`kHearing` (appended to the enum before `kCount`, added to
`kAllObservationKinds` — the two-place change perception.hpp documents, so
the static_asserts police completeness):

- **Same room** — like every M1/M4 rule; cross-room sound is SIM-048's
  (perception.md's boundary list names SIM-048/054/055 for sound/lighting).
  The `Observation.room` field's same-room contract ("observer and observed
  always share it") is untouched — no schema extension.
- **Radius gate, inclusive** — `separation ≤ hearingRange`, the same
  inclusive boundary and non-finite fail-closed shape as the vision gate.
- **No line-of-sight test** — sound does not need a sightline; a wall around
  a corner does not muffle a 10×10 m room. This is the rule's whole
  character difference from vision, and what makes "vision, hearing hooks"
  two capabilities and not one. (No wall attenuation either — that is
  SIM-048's acoustic model, not a half-measure here.)
- **Priority (R6)**: `kSameRoom` is declared first, so vision claims a
  target first; hearing observes only what vision did not. A character both
  seen and heard produces one observation, reason `kSameRoom`. The
  declaration order is the priority order — the existing R6 rule, no new
  machinery.

The rule function `detectHearing` follows R4's shape exactly: pure,
read-only, fail-safe, candidate records with geometry fields filled; the
system stamps time/confidence/reason as always.

### D3 — `Senses` gains a range table and one lookup method

```cpp
struct Senses {
  std::vector<ObservationKind> kinds;
  std::map<ObservationKind, float> ranges;   // NEW: authored base ranges
  bool has(ObservationKind) const noexcept;  // unchanged
  float rangeFor(ObservationKind) const noexcept; // NEW
};
```

`rangeFor` is the fail-closed policy in one place:

| Lookup | Answer | Why |
|---|---|---|
| absent entry | per-kind default: `kSameRoom` → `kPerceptionRange`; any other kind → `0.0f` | Characters keep M1 behaviour bit-for-bit; a kind with no authored radius detects nothing (fail-closed — hearing with no range is not a default-wide ear) |
| present, finite | the value | The authored range, used as-is |
| present, **non-finite** | `0.0f` | **The NaN hole, closed at the lookup.** The range gate is `separation > effectiveRange → skip`; with a NaN effective range every comparison is false and the gate fails **open** — garbage senses would detect everything. `rangeFor` sanitises; the gate never sees a non-finite bound |

Aggregate-initialisation compatibility: `Senses{{kSameRoom}}` (the three
existing construction sites: character.cpp, threat.cpp, test_perception.cpp)
still compiles — a shorter aggregate initialiser list default-initialises
the remaining member (empty map). *Implementation note:* it compiles **with
a warning** under the house `-Wall -Wextra` (`-Wmissing-field-initializers`
for the uninitialised `ranges` member — a new warning class the struct
change would have introduced into an otherwise warning-free build), so all
three sites were updated to the explicit
`Senses{{ObservationKind::kSameRoom}, {}}` form — behaviour-identical,
warning-free (recorded in §7). The map is the closed-key shape the
enum already is: one entry per kind that has an authored radius; adding a
kind with a radius is a data change, not a struct change.

### D4 — `effectiveRangeFrom(base, awareness, stealth)`; the old name delegates

SIM-036 D6 made the detection range **one** calculation with two attribute
inputs. SIM-040 needs the same calculation over an authored base, so the
base becomes a parameter:

```cpp
float effectiveRangeFrom(float baseRange, float awarenessFraction,
                         float stealthFraction) noexcept;
inline float effectivePerceptionRange(float a, float s) {
  return effectiveRangeFrom(kPerceptionRange, a, s);
}
```

The arithmetic order is preserved (`base × awarenessTerm × stealthTerm`),
so `effectivePerceptionRange` stays **bit-identical** — every SIM-036 pin
(test_attribute_modifiers.cpp:233+) rides on unchanged, and the neutral/neutral
→ `kPerceptionRange` guarantee is now a theorem about `effectiveRangeFrom`
at base `kPerceptionRange`. The function stays pure and `noexcept`; the
normaliser sanitisation is untouched. One calculation, two callers: the
vision rule (authored or default base) and the legacy name.

### D5 — Hearing's radius is the pure authored value; no attribute modulation

The vision gate modulates its base through observer awareness × observed
stealth (SIM-036). Hearing does **not**, in this ticket:

- `kStealthVisibilityWeight` is documented as a **visibility** term
  (perception.hpp:144: "the observed entity's stealth shrinks the effective
  range") — stealth shrinking hearing is a semantic extension no doc rules
  on;
- awareness → hearing is equally unruled;
- inventing either would be the speculative read the codebase refuses
  (perception.hpp:150's noise-half precedent: "a recorded change-map entry
  for the ticket that introduces noise — never a speculative read here").

So `detectHearing`'s bound is the authored radius, full stop. Recorded for
the ticket that introduces the noise/audibility model (SIM-048's orbit, per
perception.md's boundary list).

### D6 — Spawn maps `ThreatSenses` → `Senses`, fail-closed at the authoring boundary

`spawnThreat` replaces the fixed `Senses{{kSameRoom}}` attach with the
mapping:

| Authored | Runtime |
|---|---|
| `vision == true` ∧ `visionRange` finite ∧ `> 0` | `kSameRoom` kind + `ranges[kSameRoom] = visionRange` |
| `vision` false, or range ≤ 0 / non-finite | **no kind** — "zero/false means no such sense" (ThreatSenses' own doctrine) |
| `hearing == true` ∧ `hearingRange` finite ∧ `> 0` | `kHearing` kind + `ranges[kHearing] = hearingRange` |
| `hearing` false, or range ≤ 0 / non-finite | **no kind** |
| both false / all zero (the neutral definition) | empty `kinds`, empty `ranges` — component still attached |

The `Senses` component stays attached **always, never detached** (the R3
invariant): an empty component is the fail-closed "has senses, can do
nothing with them" state, and keeping the attachment invariant uniform is
worth more than the one component slot. A senseless threat is in the
observer set and observes nothing — the system's `has(kind)` gates do the
rest.

Validation lives at the **authoring boundary** (spawn), not in the rules:
a definition that authors `vision = true, visionRange = 0` gets no vision
kind — the garbage never reaches the gate. D3's `rangeFor` sanitisation is
the second belt (seam-injected `Senses`), not the primary one.

**Consequence, recorded**: SIM-039's "perceptual liveness from day one"
(a neutral threat is a same-room observer through the shipped pipeline)
becomes **authored-driven** — a threat observes from spawn *iff* it authors
senses. That is exactly the handoff SIM-039's headers named ("SIM-040 wires
the authored `ThreatSenses` through"), and it is the stronger reading of
"detection is not omniscient": even a threat's perception is now authored,
never default. The SIM-039 tests that pinned the fixed attach
(test_threats.cpp spawn-component, variety and liveness cases) are updated
to the new contract in the same change.

### D7 — No geometry validation of ranges

SIM-039's `ThreatSenses` header reserved "validation against world geometry"
for SIM-040. The ruling: **none is needed, and none is added.** The rules
are same-room, so geometry bounds the detection domain anyway — a 1000 m
authored vision range in a 10×10 m room detects exactly what a 10 m range
detects there (the room's own walls and the range gate compose; neither
needs the other clamped). Validating ranges against room sizes would
invent a coupling (definitions are room-agnostic; the same definition can
be spawned anywhere) with no safety gain. The spawn validation (D6) is the
whole validation story: finite and positive, or the sense is not wired.

### D8 — Target recognition = `ThreatDetected` emission in `updatePerception`

The ticket's "target recognition" lands as the `ThreatDetected` event's
first real emitter — the placeholder every doc points at (psychology.hpp:54
"no emitter"; §3.8 "the candidate event channel"; perception.md:115 "stays
untouched for SIM-039+"). In `updatePerception`'s candidate loop, after a
candidate is stamped and its `ObservationMade` published:

- the observer resolves through `ThreatState` (kind proof — the observer is
  a threat), **and**
- the target resolves through `CharacterState` (kind proof — the spotted
  entity is a character),

then publish `ThreatDetected{ThreatId(observer token raw),
CharacterId(target token raw)}`.

Why the kind checks belong here and not elsewhere:

1. **The payload demands them.** `ThreatDetected` carries `ThreatId` and
   `CharacterId`; `EntityId → ThreatId` and `EntityId → CharacterId` do not
   compile (only upcasts exist — threat.cpp:105's comment). The kind checks
   are what justify the explicit downcasts; without them the emission would
   be an unproven cast.
2. **Classification is this ticket's.** perception.md: "threat
   classification is SIM-039/040's". The perception system stays
   component-driven (its observer set is `Senses` holders, R3); the kind
   checks are a bounded, documented exception whose only job is payload
   shaping — they gate an *extra* event, never a detection.
3. **Cadence: every detection, every step.** Repeated sightings re-emit —
   the same cadence as `ObservationMade`. This matches the fear model's
   documented semantics ahead of time: `updateFear`'s Q3 — "'danger subsides'
   is expressed by producers falling silent" — presupposes producers fire
   while the danger persists. Consumer policy (dedup, accumulation rates)
   is the consumer's, not the channel's.
4. **Order**: `ObservationMade` first, `ThreatDetected` second, per
   candidate — deterministic, and the belief channel never waits on the
   classification channel.

What it is **not**: a filter. The rules' target set is unchanged (D11);
`ThreatDetected` fires on top of detections, threat→character pairs only.
A character detecting a threat, a threat detecting a threat, a character
detecting a character — all produce ordinary observations, no
`ThreatDetected`.

### D9 — Fear wiring (`accumulateFear`) deferred; the producer side ships

SIM-033 §3.8's change map places the fear producer at the **cluster**
"SIM-039/040/042 threat perception": "the danger classification
(threat definitions/knowledge) feeds `accumulateFear` at detection;
`ThreatDetected` is the candidate event channel". psychology.md:307 adds:
"SIM-039/040 (threats) will classify danger and feed `accumulateFear` with
**the classified magnitude**".

SIM-040 ships the producer side — classification exists, `ThreatDetected`
has an emitter, the channel is live end-to-end up to the event — and
**defers the `accumulateFear` wiring**, because the magnitude policy exists
nowhere:

- `accumulateFear` takes a `[0, 100]` signal; no doc rules what being
  spotted is worth. Flat? Authored per threat type (no
  `ThreatProperties` member exists — a one-member-per-ticket extension with
  its own ruling)? Distance- or sense-scaled? Every choice invents policy
  this ticket does not carry.
- The cluster is explicitly "SIM-039/040/**042**" — SIM-042 (threat
  objectives: "approach detected character, pursue target") is the first
  ticket where detection becomes actionable, and the natural landing for
  the magnitude ruling alongside the objectives that use it.
- The house precedent is exact: perception.hpp:150 refused the noise half
  as "a recorded change-map entry for the ticket that introduces noise —
  never a speculative read here". This is the same refusal, one domain up.

Recorded follow-up (§6): the fear consumer lands with the ticket that rules
the magnitude (SIM-042 named), consuming `ThreatDetected` or the observation
stream directly. This proposal flags the deferral prominently for review —
it is the one place a reasonable reader could argue SIM-040 owes the wiring.

### D10 — Confidence stays constant; stamping is the existing path

"Produce observations with time and confidence" is satisfied by the system
path SIM-013 already shipped (R5): every published record — both kinds —
carries `time = world.now()` and `confidence =
kDefaultObservationConfidence` (1.0f), stamped in one place so rules cannot
drift. Graded confidence (vision more reliable than hearing, say) is
SIM-030+'s semantics (perception.hpp:176's reservation; SIM-036 shipped
attribute-driven range and left confidence constant — same posture). Pinned
per kind in the test plan, so the day graded semantics land, the pins name
the change.

### D11 — The rules' target set is the observables seam, unfiltered

"Threats detect characters according to their own senses" is the purpose
statement; it is not an exclusivity rule. The rules keep `findObservables`
as their target set (SIM-013 R1 — "future observable kinds extend this one
function; no rule changes"):

- a threat can detect **another threat** (a stalker stalking a stalker is
  legitimate emergent behaviour, and the seam already resolves standalone
  `AgentState`);
- a character's detection of a **threat** is unchanged M1 behaviour (the
  liveness test's symmetric arm pins it);
- filtering targets by kind inside a rule would duplicate, per rule, the
  kind logic the seam owns — and would make `ThreatDetected`'s
  threat→character gate (D8) the *only* kind-aware site, which is exactly
  where the payload shape demands it.

## 4. Change map

| File | Change |
|---|---|
| `include/barricade/world/perception.hpp` | `kHearing` enum member + `kAllObservationKinds` entry; `Senses.ranges` + `rangeFor`; `effectiveRangeFrom` declaration (+ `effectivePerceptionRange` delegates); `detectHearing` declaration; header docs (kind list, scope-boundary paragraph). |
| `src/world/perception.cpp` | `ruleForKind` case; `effectiveRangeFrom` + delegating `effectivePerceptionRange`; `detectSameRoom` reads the observer's base range through `rangeFor`; `detectHearing`; `ThreatDetected` emission in `updatePerception` (includes threat.hpp; character.hpp already included). |
| `include/barricade/world/threat.hpp` | Docs only: `ThreatSenses` is read (SIM-040); spawn component set reflects the authored mapping; behaviour paragraph updated. |
| `src/world/threat.cpp` | The spawn mapping (D6) replacing the fixed `{kSameRoom}` attach. |
| `src/world/character.cpp` | Comment (the "authoring arrives with SIM-039/040" note is now history) + one construction-site update to the explicit `Senses{{kSameRoom}, {}}` form — the short form compiles but warns under `-Wmissing-field-initializers` once `Senses` gained `ranges` (D3 implementation note; behaviour-identical). |
| `include/barricade/world/events.hpp` | `ThreatDetected` doc note: emitter exists (SIM-040), cadence, kind-gate. Payload untouched. |
| `include/barricade/world/psychology.hpp` | Docs only (missed by the original map — review finding): the producer-question and Boundaries paragraphs said "no threat classification exists / no emitter"; SIM-040 made both clauses false. Updated to the shipped state (emitter live; the fear feed deferred per D9). |
| `include/barricade/world/attribute.hpp` | Docs only (missed by the original map — review finding): `effectiveRangeFrom` joins the attribute-modifier consumer list. |
| `tests/test_threat_perception.cpp` | **New** — the ticket's battery (§5), tag `[threat-perception]`; plus three review-added pins (§7). |
| `tests/test_threats.cpp` | Updated pins: spawn-component (neutral senses → empty kinds), variety (runtime senses mirror authored), liveness (authored-vision threat observes; wording). Header comment. |
| `tests/test_perception.cpp` | One construction-site update (the same explicit `{kSameRoom}, {}` form — D3 implementation note). Every existing pin passes unmodified — the regression check on the refactor. |
| `tests/CMakeLists.txt` | One source line. |
| Docs | `perception.md` (kind, ranges, emitter, boundaries), `threats.md` (senses wired, liveness paragraph), `psychology.md` (emitter note + the Boundaries bullet), `knowledge.md` (checked — no update needed), `CONTEXT.md` (checked — the Observation entry is kind-agnostic; no update needed). |

**Not touched**: `character.hpp` (catalog/docs unchanged from SIM-039),
`knowledge.hpp/.cpp` (delivery is component-based already), `threat.hpp`
struct shapes (`ThreatSenses` fields are exactly what the ticket needs —
no new members), the scheduler/simulation order (no new system),
`test_attribute_modifiers.cpp` (the SIM-036 pins ride on the delegating
function unchanged).

## 5. Test plan

`tests/test_threat_perception.cpp`, tag `[threat-perception]` — one
`TEST_CASE` per numbered item, anonymous-namespace fixtures, CAPTURE-labelled
batteries, the house header conventions:

1. **Range lookup (`rangeFor`) unit battery** — absent → per-kind defaults
   (`kSameRoom` → `kPerceptionRange` bit-for-bit; `kHearing` → 0); present
   finite → the value; present non-finite (NaN, ±inf) → 0 (the NaN hole
   closed at the lookup).
2. **`effectiveRangeFrom`** — neutral/neutral at base `kPerceptionRange`
   → `kPerceptionRange` bit-for-bit (the delegation theorem); an authored
   base scales the terms (base 20, neutral → 20); non-finite attribute
   fractions normalise to neutral (fail-closed, the SIM-036 shape);
   `effectivePerceptionRange` == `effectiveRangeFrom(kPerceptionRange, …)`
   bit-for-bit across a sampled grid.
3. **`detectHearing` rule battery** — in range → candidate; beyond → none;
   exactly at range → detected (inclusive); **no sightline needed** (the
   U-shaped fixture: vision blocked between the arms, hearing admits —
   test_perception.cpp's concave room reused); non-finite separation fails
   closed; self excluded; cross-room excluded; observer without `Senses` →
   empty; authored range 0/absent → empty (fail-closed).
4. **Vision with an authored base** — threat `visionRange = 3` does not
   detect at 5 m; detects at 3 m (inclusive); character default unchanged
   (regression: `kPerceptionRange` gate intact); awareness widens the
   authored range through `effectiveRangeFrom` (the one calculation,
   parameterised).
5. **Spawn mapping battery** — vision+hearing → both kinds + both ranges;
   vision-only → `kSameRoom` only; neutral → empty kinds/ranges, component
   still attached; `vision = true` with range 0 / negative / NaN → no kind;
   hearing likewise; the mapping reads the catalog definition (not a copy —
   two threats, one definition, same runtime senses).
6. **`ThreatDetected` emission** — threat (authored vision) + character,
   same room → `updatePerception` + resolve → both `ObservationMade` and
   `ThreatDetected` fire, payload ids correct (threat=detector,
   `observer`=spotted character); hearing detection emits too;
   character→threat, threat→threat, character→character emit **no**
   `ThreatDetected`; no-sense threat emits nothing.
7. **Non-omniscience** — a senseless threat in the same room with full
   sightline and range produces zero observations and zero events; the room
   barrier holds for hearing (adjacent room → nothing); the range barrier
   holds for both kinds.
8. **Variety** — two authored definitions (wide vision + hearing vs narrow
   vision only) from one world setup produce different observation streams
   (different kinds, different ranges, different event sets).
9. **Knowledge availability** — `installKnowledge` + spawn + perception +
   `resolveObservations`: vision and hearing observations reach the
   threat's `KnowledgeBase` (channel history + belief slot);
   `findKnownEntity` answers with the observed position/room;
   `knownRooms` contains the room; the belief carries the stamped
   confidence and time.
10. **Stamping** — both kinds' published observations: `time == world.now()`,
    `confidence == kDefaultObservationConfidence`, `reason ==` the claiming
    kind (R6: a seen-and-heard target carries `kSameRoom`).
11. **Detection ≠ selection ≠ pursuit** — after a detection, the threat's
    `MovementState` is idle, no plan exists, no objective activity: the
    detection changed belief channels only (the acting systems stay
    character-guarded until SIM-043+).
12. **Determinism** — two identical worlds + the same operation sequence →
    bit-identical observation streams and identical event streams (the
    two-run comparison, test_perception.cpp's pattern).

## 6. Follow-ups (ticket-indexed)

- **SIM-041** — threat knowledge consumes what this ticket delivers: the
  `KnowledgeBase` already receives threat observations (D9 of SIM-039's
  spawn set); staleness/investigation policy is SIM-041's.
- **SIM-042** — the fear-magnitude ruling (D9's deferred wiring: `accumulateFear`
  from `ThreatDetected`/observations) and behaviour configuration.
- **SIM-048** — sound propagation proper: cross-room hearing, attenuation,
  noise; `kHearing` is the hook it replaces the internals of (the kind and
  its stamping survive; the radius gate becomes an acoustic model).
- **The noise/audibility ticket** — attribute modulation of hearing (D5).
- **A `ThreatDetected` consumer-side ticket** — the `observer` field naming
  (spotted character) is confusing; the rename belongs with the first
  consumer that reads the payload by name (§1.2.9).

## 7. Implementation record

### 7.1 Files as built

| File | What landed |
|---|---|
| `include/barricade/world/perception.hpp` | `kHearing` + `kAllObservationKinds` entry (`static_assert` pins completeness and order); `Senses.ranges` + `rangeFor` (inline, fail-closed per D3); `effectiveRangeFrom` declaration; `effectivePerceptionRange` doc updated; `detectHearing` declaration; `<cmath>`/`<map>` includes; header docs (kind list, scope boundaries, recognition paragraph). |
| `src/world/perception.cpp` | `ruleForKind` `kHearing` case; `effectiveRangeFrom` + delegating `effectivePerceptionRange` (arithmetic order preserved — bit-identical); `detectSameRoom` reads the observer's base via `findSenses` → `rangeFor(kSameRoom)` (no `Senses` → the `kPerceptionRange` default); `detectHearing` (radius gate, **no LOS**, fail-closed); `updatePerception` resolves `observerIsThreat` once per observer and, after each `ObservationMade`, publishes `ThreatDetected` when the target resolves `CharacterState` (D8); `threat.hpp` include. |
| `src/world/threat.cpp` | The spawn mapping (D6): reads the catalog `ThreatDefinition`; wires `kSameRoom`/`kHearing` + range entries iff flag ∧ finite ∧ > 0; `Senses` always attached (empty = detects nothing); `<cmath>`. |
| `include/barricade/world/threat.hpp` | Docs only: `ThreatSenses` is read (SIM-040); spawn component set; behaviour paragraph. |
| `include/barricade/world/events.hpp` | `ThreatDetected` doc note: emitter exists, cadence, kind-gate, fear wiring deferred (D9). Payload untouched. |
| `src/world/character.cpp` | Comment + the explicit `Senses{{kSameRoom}, {}}` form (7.2.1). |
| `tests/test_threat_perception.cpp` | **New** — 12 `TEST_CASE`s, tag `[threat-perception]`, the §5 plan, plus the three review-added pins (7.2.3). |
| `tests/test_threats.cpp` | Four pins updated to the authored-driven contract (spawn-component, variety, resolver-posture, liveness — the liveness test now spawns from an authored-vision definition). |
| `tests/test_perception.cpp` | One construction site (7.2.1). |
| `tests/CMakeLists.txt` | One source line. |
| Docs | `perception.md` (kinds, ranges, rule tables, emitter, pseudocode, boundaries), `threats.md` (senses wired, liveness paragraph, boundaries), `psychology.md` (producer-posture + Boundaries bullet), `psychology.hpp` + `attribute.hpp` header docs (7.2.2); `knowledge.md` and `CONTEXT.md` checked — no stale claims, no update needed. |

### 7.2 Deviations from the plan

1. **Construction-site updates (D3's implementation note).** The plan said
   the short `Senses{{kSameRoom}}` form "still compiles" at the three
   existing sites. True — but it warns under the house `-Wall -Wextra`
   (`-Wmissing-field-initializers` for the new `ranges` member). All three
   sites (character.cpp, threat.cpp's old attach, test_perception.cpp) were
   updated to the explicit two-member form: behaviour-identical,
   warning-free. The change map originally claimed character.cpp was
   "comment only" and test_perception.cpp "not touched"; both claims were
   corrected in §4 after the conformance review flagged them.
2. **Two header docs joined the change map during review.** The original
   map missed `psychology.hpp` (its producer-question and Boundaries
   paragraphs still claimed "no threat classification exists / no emitter"
   — made false by D8) and `attribute.hpp` (its attribute-modifier consumer
   list gained `effectiveRangeFrom`). The conformance review named the
   dilemma — fixing files outside the map is itself a scope question — and
   the ruling: a header this ticket made factually false is in scope to
   correct. Both are docs-only edits.
3. **Three review-added test pins beyond the §5 plan.**
   - **One recognition per both-senses pair** (stamping test): recognition
     must ride the dedup gate, not the per-kind loop — a per-kind double
     emit would have passed every planned pin (quality review).
   - **Cadence count** (emission test): three steps → three `ThreatDetected`
     for a continuing detection — D8's "every detection, every step" was
     exercised but not counted (conformance review).
   - **D5's no-modulation pin** (hearing test): a maximally-aware hearer
     (awareness 100) still stops at the authored 6 m radius, and a
     maximally-stealthy target (stealth 100) is still heard at 4.5 m — the
     radius is the pure authored value on both sides (conformance review).
4. **D9 held as designed.** `ThreatDetected` ships with its first emitter;
   the `accumulateFear` feed stays unwired. Both reviews independently
   stress-tested the deferral and agreed (no magnitude policy exists
   anywhere; SIM-033 §3.8 places the producer at the SIM-039/040/042
   cluster; the event payload carries no magnitude field by design).

### 7.3 Review rounds

Two parallel reviews (the SIM-039 precedent), both against the working
tree:

- **Ticket conformance — CONFORMS WITH NOTES.** All eight ticket
  implementation details and all four acceptance criteria verified
  implemented-and-pinned (detail→code→test map in the review); D1–D11 all
  honored in code; the change-map surface verified; no objection to D9.
  Six findings — the two construction-site scope nits (→ 7.2.1), the two
  implemented-but-unpinned gaps (→ 7.2.3), the psychology.hpp stale-doc
  dilemma (→ 7.2.2), and one no-action nit (the missing-`Senses` fallback
  asymmetry: vision defaults to `kPerceptionRange`, hearing to 0 — both
  documented contracts, left as-is per the reviewer's own recommendation).
- **Quality/safety — SHIP WITH NOTES.** Zero blockers, zero majors.
  Verified: gate-by-gate traces of both rules (garbage scan — NaN/±inf
  positions and ranges fail closed; `kCount` unreachable; `tokenToEntt`
  failure short-circuits the emission); bit-identity of the delegation
  (arithmetic order); determinism (sorted observers/targets, fixed kind
  order, lookup-only ranges map); the U-room no-LOS geometry (independently
  re-derived); non-vacuity of every battery. Six findings — the two stale
  doc claims (→ 7.2.2), the construction-site plan-vs-ship deviation (→
  7.2.1), the one-emission-per-pair gap (→ 7.2.3), the `attribute.hpp`
  list (→ 7.2.2), and the unused `<cmath>` include in the new test file
  (removed).

Every finding is resolved above; nothing was dismissed without a recorded
reason.

### 7.4 Verification

- **Full build (all targets)**: clean — the only warnings are the four
  pre-existing `-Wmissing-designated-field-initializers` in
  `tests/test_sim_session.cpp` (out of this ticket's scope).
- **`[threat-perception]`**: 12 cases / 424 assertions, all passing.
- **`[threat]`**: 13 cases / 437 assertions; **`[perception]`**: 19 cases /
  275 assertions — the SIM-036/SIM-013 regression surfaces ride the
  delegating function and the unchanged pipeline.
- **Full suite**: **717 cases / 271,180 assertions, all passing** — the
  SIM-039 baseline was 705 cases; the +12 are this ticket's new suite, and
  every pre-existing case passes (the four SIM-039 pins updated to the
  authored-driven contract, 7.2.1).