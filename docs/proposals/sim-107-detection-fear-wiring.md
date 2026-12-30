# SIM-107 — Wire threat detection into fear accumulation (implementation record)

| | |
|---|---|
| **Ticket** | [#108 — SIM-107: Wire threat detection into fear accumulation](https://github.com/ajare/barricade/issues/108) |
| **Milestone** | M4 — Threat AI |
| **Split origin** | SIM-046 (#46, complete survival encounter) — the owner's ruling of 2026-12-30 split this wiring off SIM-046 into its own ticket (#108) |
| **Depends on** | SIM-033 ✅ (#33 — the `accumulateFear` channel and the recovery rule it balances against), SIM-040 ✅ (#40 — the `ThreatDetected` emitter; D9 deferred this wiring), SIM-044 ✅ (#44 — the first production producer; the `kAttackHostilityDelta` placeholder precedent) |
| **Status** | **Implemented** — the owner ruled Q5-A (2026-12-30); §2 records the rulings |

## 0. Overview — the problem

SIM-040 shipped the recognition channel's producer side and deferred its
consumer side (D9): `ThreatDetected` fires on every threat→character
detection, every step — but the event had **no consumer**. The fear feed
stayed unwired because the magnitude policy existed nowhere: "`accumulateFear`
takes a `[0, 100]` signal; no doc rules what being spotted is worth"
(sim-040-threat-perception.md, D9). The first-consumer rule said the channel
lands with the ruling, not before — so from SIM-040's landing until this
ticket, the recognition channel ended at the event, and a character spotted
by a threat felt nothing until the threat actually landed a hit (SIM-044's
damage feed).

The deferral's stated cost was SIM-040's own: **"detection must mean
something to the character."** SIM-046 (the survival encounter) needed it —
an encounter in which being seen is inert is a chase, not a hunt — and the
owner's ruling of 2026-12-30 split the wiring off SIM-046 into this ticket:
rule the magnitude, wire the feed, close D9. SIM-040 D9 had named SIM-042 as
the natural landing (the cluster "SIM-039/040/042"); the split made SIM-107
the landing instead, with SIM-046 unblocked on this half.

## 1. What ships

- `installFearProducers(WorldState&)` — declared in
  `include/barricade/world/psychology.hpp`, defined in
  `src/world/psychology.cpp`: one world-level event-bus subscriber (the
  `installKnowledge` pattern — installed once per world, before the first
  resolve) that routes every `ThreatDetected` through `accumulateFear`.
  The handler is a silent drop: `accumulateFear`'s validate-first answers a
  destroyed or component-less observer with `kFailure` — no write, no event
  (the knowledge subscriber's drop posture).
- `kThreatDetectedFearSignal = 30` — the ruled magnitude, a flagged
  gameplay placeholder isolated in psychology.hpp (one number, editable in
  one place; the SIM-032 Q3 / SIM-044 `kAttackHostilityDelta` precedent).
- **Install sites**: the scenario runner (after `installDecisionLoop`) and
  the editor session's apply path (after `installDecisionLoop`) — both
  worlds carry the producer, so editor runs and scenario runs **agree by
  construction**. Without the session install, the recognition channel would
  end at the event again inside the editor and the two runtimes would
  silently diverge.

No new canonical system, no new event type, no new authored data, no new
write surface: the feed is one subscriber on the shipped bus, one constant,
and the channel's shipped arithmetic.

## 2. The rulings

### Q5-A — The semantics: the fear lands on the SPOTTED character

The event's `observer` field names the spotted character (the threat does
the detecting; the character is what gets spotted — SIM-040 D8's payload).
**Q5-A rules the fear rises there**: being detected by a threat is
terrifying *even before the character has perceived the threat itself* —
the character need not know what spotted it for the moment of being seen to
count. This is SIM-040 D9's deferral closed on its own terms: detection
means something to the character the moment it happens.

**The mirror direction is explicitly out of scope**: a character spotting a
threat and becoming afraid of it would need a new character-side
recognition event (`ThreatDetected` is threat→character only by D8's kind
gate). That direction stays recorded, not shipped — inventing the event
here would ship a channel with no emitter discipline behind it.

### The magnitude — a flat flagged placeholder, 30

`kThreatDetectedFearSignal = 30`, flat: no per-threat-type scaling (no
`ThreatProperties` member exists — a one-member-per-ticket extension with
its own ruling, which this ticket does not carry), no distance- or
sense-scaling (the event payload carries no geometry; inventing one would
invent policy the ticket does not carry). One number, isolated, editable in
one place — flagged for SIM-063's tuning pass like its siblings.

The channel's **existing** modulation differentiates characters for free —
no new arithmetic, the shipped accumulation rule
(`signal × (1 − braveryFraction × 0.75) × (1 − stabilityFraction × 0.5)`)
at signal 30:

| Profile | bravery | stability | effective delta |
|---|---|---|---|
| Neutral (authored midpoint, no personality) | 50 → 0.5 | 0 (fail-closed) | 30 × 0.625 × 1.0 = 18.75 → **~19** |
| Timid / reactive | 0 → 0.0 | −1 | 30 × 1.0 × 1.5 = **45** |
| Brave / composed | 100 → 1.0 | +1 | 30 × 0.25 × 0.5 = 3.75 → **~4** |

The spread is the point: the same detection is a crisis for the timid and a
startle for the brave, with the differentiation falling out of the layers
that already ship. (An unresolvable definition contributes the channel's
fail-closed neutral fractions — the signal passes through unmodulated.)

### Cadence — the accumulation-vs-recovery balance

The emitter re-fires on every detection, every step (SIM-033 Q3's
"producers falling silent" semantics — unchanged). Continuous detection
therefore holds fear at the **accumulation-vs-recovery balance**: recovery
runs phase-4 (`updateFear`), before the phase-5 resolve that delivers the
event, so the feed and the recovery rule compose on the same turn — a
steadily-spotted character's fear settles where the modulated signal and
the recovery constant balance, and silence decays it (the unconditional
recovery rule, the producer's fall-away SIM-033 Q3 shipped). No new cadence
policy: the emitter's and the channel's shipped ones compose.

### Determinism

The bus delivers in **publication order** (perception's observers-ascending
sort — the SIM-012 rule), and the write targets **the event's own observer**
— own-state-only, the module's shipped fairness posture. Token order cannot
leak an advantage: no handler reads another agent's state. Same setup + same
operation journal → identical fear states and event streams; no RNG, no
clock.

## 3. Alternatives considered

- **Per-threat-type magnitude** (an authored `ThreatProperties` member) —
  rejected: needs authored data this ticket does not carry, and the
  one-member-per-ticket doctrine makes the extension its own ruling. The
  flat placeholder is the honest intermediate; SIM-063 owns the tuning.
- **Distance- or sense-scaled magnitude** — rejected: invents policy the
  ticket does not carry; the event payload carries no geometry, and a
  scaled signal would need a derivation the payload cannot feed.
- **The mirror direction** (character spots threat → fear) — rejected as
  out of scope: it needs a new character-side recognition event
  (`ThreatDetected` is threat→character only — D8's kind gate). Recorded,
  not shipped.
- **Consuming the observation stream directly** instead of the event —
  SIM-040 D9 had recorded either; the event is the domain-level channel
  ("a domain occurrence gets its own record" — the `ThreatDetected`
  precedent) and its `observer` field names the write target exactly, with
  no re-classification in the handler.

## 4. What closes, what stays flagged

**Closes: SIM-040 D9.** The recognition channel no longer ends at the
event. The producer inventory after this ticket: **SIM-044's attacks** (the
damage feed at the resolution site), **SIM-107's detection feed**
(`installFearProducers`), and **scenario authors/tests** driving
`accumulateFear` directly. SIM-034's `updateGroupFear` remains the
**social layer** — a distinct rule (fear of the people near you) that moves
`kFear` through the shipped write path, not a third `accumulateFear` feed.

**Stays flagged: the magnitude.** `kThreatDetectedFearSignal = 30` is a
gameplay placeholder for SIM-063's tuning pass, beside its siblings
(`kAttackHostilityDelta`, the search-contest constants). The two feeds'
magnitudes may be retuned together when that pass runs.

**Untouched neighbours**: SIM-045's search-discovery fear seam ("someone is
looking for me") — a search discovery publishes no `ThreatDetected`, so the
seam stays recorded (against SIM-046), not shipped; the mirror direction
(§2) stays recorded.

## 5. Change map

| File | Change |
|---|---|
| `include/barricade/world/psychology.hpp` | `installFearProducers` declaration; `kThreatDetectedFearSignal`; the file header's producer map and boundaries updated (SIM-107's landing). |
| `src/world/psychology.cpp` | The subscriber: `ThreatDetected` → `accumulateFear(world, event.observer, kThreatDetectedFearSignal)`. |
| `include/barricade/world/events.hpp` | `ThreatDetected` doc note: the consumer exists (SIM-107), payload untouched. |
| `tools/scenario_runner/scenario_runner.cpp` | Install after `installDecisionLoop`, before the first resolve. |
| `tools/blueprint_editor/src/sim_session.cpp` | Install on the apply path, after `installDecisionLoop` — parity with the runner by construction. |
| `docs/systems/psychology.md` | The producer posture, the write-path inventory, the boundaries and the references updated to the shipped state. |
| `docs/systems/perception.md` | The `ThreatDetected` events section: the channel now feeds fear. |
| `docs/systems/blueprint-editor.md` | The session's world-level recipe lists the fear producer install. |

## 6. Follow-ups (ticket-indexed)

- **SIM-063** — the tuning pass: `kThreatDetectedFearSignal` (flagged;
  retune together with the attack feed's magnitudes if the balance demands).
- **The mirror direction** — a character-side recognition event would be
  its own ticket (new event + emitter discipline); unfiled, recorded here.
- **SIM-045's search fear seam** — stays recorded against SIM-046 (the
  encounter), untouched by this ticket.