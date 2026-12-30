# Psychology

SIM-033 (M3 — Character attributes and psychology) establishes the emotional
state layer of an agent: the current **fear**, the two rules that shape how
the authored layers modulate its rise and fall, and the single mutation path
that moves them. The design proposal is
[sim-033-individual-fear.md](../proposals/sim-033-individual-fear.md). See
[CONTEXT.md](../../CONTEXT.md) for the Psychology and Fear terms.

## The idea

**Psychology** is how an agent *currently feels*: one number today — **fear**
(0–100, 0 calm, 100 maximally afraid) — and the rule-set that turns the
authored layers into modulation of it. Fear responds to perceived danger
(the accumulation channel), recovers over time (the recovery rule), spreads
and recedes through the group (SIM-034's `updateGroupFear`), is modulated by
the agent's own authored layers (bravery, emotional stability), and enters
decisions through one narrow seam (the evaluation context).

Psychology is distinct from its neighbours by construction:
**attributes** ([attributes.md](attributes.md)) say what an agent *can do*
well; **personality** ([personality.md](personality.md)) says how it *tends
to behave*; **physical condition**
([physical-condition.md](physical-condition.md)) says what the body *currently
permits*. Psychology says how the agent currently *feels* — and the layers
never derive from one another. The rules read the authored layers as
**fractions** (attribute/personality values normalised to [0, 1] or [−1, 1]),
so psychology is the first place the M3 data layers meet runtime state —
through the fail-closed query path, never by copying values.

Psychology is the fourth M3 content type and, like condition, **runtime
state**: authored definition data (attributes, personality) is immutable and
shared by every instance; fear is attached as an entt component at spawn —
beside `PhysicalCondition`, in the `CharacterState` family, always present,
never detached — and drifts over the scenario through the mutation path.

The module (`psychology.hpp`/`.cpp`) is the **single home** of all
psychology logic, by design: the value type, the dimension vocabulary, the
accumulation rule, the recovery rule, the group-influence rules, the write
path and the decision seam's input live in one file pair. Each consumer side holds **one contact** —
the accumulation channel for producers, the evaluation context for the
scorer — and neither side holds psychology arithmetic of its own.

## The dimension: a closed vocabulary

`PsychologyDimension` is a closed, append-only enum with the
[objectives](objectives.md)/[actions](actions.md)/[attributes](attributes.md)
completeness discipline: `kFear` today, a `kCount` sentinel, and a
`kAllPsychologyDimensions` array with a `static_assert` catching any omission
at compile time. One dimension ships; group fear (SIM-034) moves `kFear`
rather than appending an axis, and morale and the rest of the emotional
vocabulary would append here later — the write path, the event payload and
the completeness battery all iterate the array, so coverage follows
automatically.

`PsychologyValue` is `std::int32_t` over [0, 100] — the same unsigned scale
as physical condition, deliberately: the two runtime state layers share a
scale convention, and a fear of −5 or 105 cannot exist (the validate-once
posture: `PsychologyState::tryCreate` is the only constructor that accepts
arithmetic; every in-code construction goes through it or through `calm()`).
`withDelta` is overflow-safe (it clamps through the validated range rather
than wrapping), and the component is a pure aggregate — data, not behaviour.

## The accumulation channel: `accumulateFear`

The producer-side entry point:

```cpp
Status accumulateFear(WorldState &world, CharacterId agent,
                      PsychologyValue signal);
```

`signal` is the danger's magnitude in [0, 100] — a negative signal is
rejected (`kFailure`): fear rises from danger, it does not fall through
this channel (the fall is the recovery rule's work). The channel resolves
the agent's authored layers fail-closed (a definition that cannot be
resolved contributes fraction 0.0f — the neutral modulation), applies the
accumulation rule, and routes the result through the write path:

```verbatim
effective = round(signal
    × (1 − braveryFraction   × kBraveryAccumulationResistance)   // 0.75
    × (1 − stabilityFraction × kStabilityAccumulationWeight))    // 0.5
```

Both factors are positive across the whole authored range, so a
non-negative signal stays non-negative:

- **Bravery damps, never immunises.** `kBraveryAccumulationResistance` is
  0.75, so even the bravest agent (bravery 100) feels 25% of every signal —
  resistance is a dial, not a shield.
- **Emotional stability is signed.** `tendencyFraction` spans [−1, 1], so
  stability *damps* accumulation when positive (up to 50%) and *amplifies*
  it when negative (up to 1.5×): composure under emotional load cuts both
  ways, which is what "composure" means here.

The rule is a pure function of the fractions (`accumulateFearDelta`); the
channel is the only `WorldState`-touching part, and it validates before it
resolves. The automatic producers are SIM-044's attacks (the damage feed at
the resolution site, below — Q2-A) and SIM-107's detection feed
(`installFearProducers` — `ThreatDetected` → this channel on the spotted
character, below); scenario authors and tests still drive the channel
directly.

## The recovery rule and `updateFear`

Recovery is unconditional and constant per turn — no fear-level dependence,
no producer dependence (the proposal's Q3 posture: a producer that falls
silent sees fear decay to calm, always):

```verbatim
recovery = round(kBaseRecoveryPerTurn                          // 5
    × (1 + stabilityFraction × kStabilityRecoveryWeight)       // 0.5
    × (1 + braveryFraction   × kBraveryRecoveryWeight))        // 0.5
```

The constant ranges guarantee **recovery ∈ [3, 11] for every authored
bravery/stability** (worst case — stability −1, bravery 0:
5 × 0.5 × 1.0 = 2.5 → 3; best case — stability +1, bravery 1:
5 × 1.5 × 1.5 = 11.25 → 11). Eventual recovery is therefore *structural*:
a constant ≥ 3 against any bounded accumulation carries fear to 0 in
finitely many turns, and the test battery pins the envelope over a dense
sweep of the full input space.

`updateFear(WorldState&)` is the canonical system that applies it: over
each live character in ascending token order (the SIM-012 rule), it
resolves the agent's fractions fail-closed and routes `−recovery` through
the write path. It is registered **sixth of the nine** canonical systems
([turn-resolution.md](turn-resolution.md)) — after `updateKnowledge`,
before the group system — so the turn's knowledge state is final when fear
decays, and the decision loop downstream reads the turn's settled fear.
Each system's per-agent work touches only the processed agent's state
(own-state-only, the movement/executor precedent), and the ascending-token
walk is a determinism rule, not a fairness lever: recovery reads nothing
another agent wrote this turn.

## Group influence and `updateGroupFear`

SIM-034 extends psychology from the individual to the group: characters who
are **nearby** influence one another's fear. A frightened neighbour's fear
**propagates**; a brave neighbour **reassures**. Both effects move the same
`kFear` axis through the same write path — no new dimension, no new event
(`PsychologyChanged` is cause-agnostic by construction).

### The proximity rule

Two characters influence one another when they share a **room** and lie within
`kGroupInfluenceRadiusMetres` of each other:

- **The room gate** is structural. Positions are global world-space, so a
  radius alone would let characters influence each other *through walls*; the
  room gate is what makes "nearby" mean nearby with no wall in between.
- **The radius** sets the reach; strength decays **linearly** with distance
  (`groupInfluenceProximityFactor` is 1.0 at zero separation and 0.0 at the
  radius), so influence fades continuously rather than cutting off at a cliff.

The temporal decay is SIM-033's unconditional recovery; the two compose — a
silent group cools back toward calm.

### The two effects

```verbatim
propagation(s→r) = 100 × sourceFearFraction    × kFearPropagationWeight × proximity
reassurance(s→r) = 100 × sourceBraveryFraction × kReassuranceWeight     × proximity
```

- **Propagation** needs a frightened source (calm does not spread). The
  receiver's aggregated signal is capped at the scale's cap and then damped by
  the **receiver's** own bravery and emotional stability through
  `accumulateFearDelta` — the one accumulation arithmetic site, reused
  unmodified.
- **Reassurance** needs a brave source; the **source's** bravery drives
  emission (a calm brave neighbour still reassures). It is applied as a signed
  negative delta through the raw write path (`accumulateFear` rejects negative
  signals by contract). This takes the reassurance half of `kBravery`'s
  billing ([attributes.md](attributes.md)).

### The snapshot pass — why update order grants no advantage

`updateGroupFear` runs in three phases over the ascending-token walk:

1. **Collect** — freeze every live character's fear, bravery, stability, room
   and position.
2. **Compute** — accumulate each ordered pair's influence into the receiver's
   totals, reading the frozen values only.
3. **Apply** — route **one aggregated, clamped delta per agent** through
   `applyPsychologyDelta`.

Because every influence is computed from the frozen snapshot, a turn's writes
can never feed the same turn's reads: fear diffuses **one hop per turn**
through a group, and the outcome is invariant to the order agents are
processed in. The ascending walk is a determinism rule for the writes, not a
fairness lever. This is the ticket's "update order does not produce unintended
cascading advantages", made structural.

`updateGroupFear` is registered **seventh of the nine** canonical systems
([turn-resolution.md](turn-resolution.md)) — right after `updateFear`, so the
social layer acts on post-recovery fear and every consumer later in the turn
reads fear that is both recovered and socially updated.

### Distinct from leadership and relationships

The system's only write surface is `PsychologyState`'s fear. It reads fear,
location, bravery and stability, and nothing else: leadership (`kLeadership`
— attribute data with no consumer yet) and relationships (`RelationshipMap`,
SIM-035 — shipped as data, but group influence reads no relationship data)
are never read, and no objective, plan, action or order surface is touched —
"group influence does not imply automatic obedience" holds structurally.

## The write path: `applyPsychologyDelta`

The single mutation path, the physical-condition mutation path's sibling:

```cpp
Status applyPsychologyDelta(WorldState &world, CharacterId agent,
                            PsychologyDimension dimension,
                            PsychologyValue delta);
```

Validate-first (the agent token must resolve to a live entity carrying
`CharacterState` — the kind guard rejects a bare spawn's handle), resolve
the component, compute the clamped target through `withDelta`, and write
**only on a real change**. The event is the promise that something moved:
a clamped no-op at the cap or floor publishes nothing, so
`PsychologyChanged{agent, dimension, before, after}` is emitted exactly
once per real change, straddling it (`before`/`after` are the in-range
values). Every rise and fall in the module — accumulation, recovery, a
scenario author's adjustment, threat proximity (SIM-039+), an
attack (SIM-044 — shipped) and a detection (SIM-107 — shipped) — routes
through this one path; there is no second write surface.

## The queries: `findPsychologyState` and `fearFraction`

Two read paths, both fail-closed:

- `findPsychologyState(world, agent)` — the component pointer, `nullptr`
  for an invalid/stale token, a dead entity, or a live entity without the
  component (the sweep posture — the same answer at every step where the
  component cannot be resolved).
- `fearFraction(world, agent)` — the [0, 1] normalisation the decision seam
  consumes: exact `fear / 100` over the scale, **0.0f at every step where
  the component cannot be resolved** — an agent without psychology
  modulates nothing, which is the neutral element of every downstream
  consumer.

## The decision seam: `EvaluationContext` and risk damping

Fear's entry into decisions is one narrow, pure seam. The scorer's entry
points gained a third parameter — an `EvaluationContext` aggregate whose
only field today is `float fearFraction` (defaulted to `{}`, so every
existing call site is untouched):

```cpp
UtilityScore scoreObjective(const ObjectiveEntry &entry,
                            const EvaluationTerms &terms = kDefaultEvaluationTerms,
                            const EvaluationContext &context = {});
```

Inside `scoreFromFactors`, the context modulates exactly one site — the
**risk factor's raw**:

```verbatim
riskRaw = kUnitClamp(kUnitClamp(row.risk) × (1 − fearFraction × kFearRiskDamping))  // 0.75
```

The semantics are the shipped ones: under the scorer's positive-contribution
arithmetic, a higher risk raw *raises* the total — the M2 priors read risk
as appetite (investigate 0.6, stay 0.1: agents are drawn toward uncertain
outcomes). Fear damps that pull: a frightened agent weighs risk-attractive
goals more lightly. Fear 0 multiplies by exactly 1.0f, so **every score
computed at neutral context is bit-identical to its pre-SIM-033 value**
(the compatibility guarantee, pinned at the test level: the neutral context
equals no context at all, bit-for-bit).

The seam is structural, not incidental:

- The scorer stays **pure** — no `WorldState`, no agent, no clock; the
  context is caller-supplied data, the SIM-021 §5.1 contract verbatim.
  The traced selection chain (`runDecisionSelectionTraced`) is the only
  production caller that fills the context, and it fills it from
  `fearFraction(world, agent)` — one contact, one read.
- **The other five factors are invariant** at any fear level — the context
  touches risk only (pinned at the test level: varying the context moves
  the risk raw and nothing else, bit-exactly).
- A seventh "fear" factor was considered and rejected: a constant raw
  across a candidate set changes no ranking and no margin — decision-inert.
  Damping the risk factor is the only arithmetic that moves decisions.
- Diagnostics (the proposal's Q6 disposition): fear's contribution is
  visible through the damped risk raw and its contribution in the existing
  per-factor accounting; SIM-037 shipped the richer recording — the
  pipeline record carries the resolved `EvaluationContext` (the fear
  level itself included), so the trace answers "why was risk damped?"
  from the record alone ([decision-diagnostics.md](decision-diagnostics.md)).

**SIM-037's extension** (shipped): fear still modulates risk only — but
the risk raw's composition grew beside it. SIM-037 added the personality
and condition fields to the context and wrote the benefit/effort
arithmetic, and the risk site now composes fear → bravery → risk
preference → caution → clamp (pinned order; see
[objectives.md](objectives.md)'s seam section). The fear damping itself
is untouched: `1 − fear × kFearRiskDamping`, first in the chain, neutral
at `× 1.0f` exactly.

## The producer posture — what this is not

SIM-033 ships the **channel**, not the producers — and the automatic
producers have since landed: SIM-044's attacks (the damage feed at the
resolution site) and SIM-107's detection feed (`installFearProducers` —
`ThreatDetected` → `accumulateFear`). The perception→fear wiring **ships**:
SIM-107 (split off SIM-046, issue #108) closed SIM-040 D9's deferral with
the ruling the first-consumer rule waited for — the magnitude is ruled
(`kThreatDetectedFearSignal`, a flagged placeholder) and the channel landed
with the ruling, not before. Status since:

- **SIM-107 (detection) ships the second production producer** (owner
  ruling Q5-A, 2026-12-30): one world-level event-bus subscriber —
  `installFearProducers(WorldState&)`, the `installKnowledge` pattern
  (installed once per world, before the first resolve; declared in
  psychology.hpp) — routes every `ThreatDetected` through
  `accumulateFear`. **The semantics**: the fear lands on the **spotted**
  character — the event's `observer`. Being detected by a threat is
  terrifying even before the character has perceived the threat itself
  ("detection must mean something to the character" — SIM-040 D9's
  deferral, closed). The mirror direction (character spots threat → fear)
  would need a new character-side recognition event — out of scope.
  **The magnitude**: `kThreatDetectedFearSignal = 30`, a flat flagged
  gameplay placeholder (the SIM-032 Q3 / SIM-044 `kAttackHostilityDelta`
  precedent — one number, isolated, editable in one place), flagged for
  SIM-063's tuning pass; no new authored data, no cross-layer derivation.
  The channel's existing modulation differentiates characters for free: at
  signal 30 a neutral character takes ~19 fear per detection turn, a
  timid/reactive one ~45, a brave/composed one ~4. **Cadence**: the
  emitter re-fires on every detection, every step (SIM-033 Q3's "producers
  falling silent" semantics) — continuous detection holds fear at the
  accumulation-vs-recovery balance (recovery runs phase-4, before the
  phase-5 resolve); silence decays it. **Determinism**: the bus delivers in
  publication order (perception's observers-ascending sort) and the write
  targets the event's own observer — own-state-only. **Install sites**:
  the scenario runner (after `installDecisionLoop`) and the editor
  session's apply path (after `installDecisionLoop`) — editor runs and
  scenario runs agree by construction. The decision record:
  [sim-107-detection-fear-wiring.md](../proposals/sim-107-detection-fear-wiring.md).
- **SIM-044 (attacks) ships the first production producer** (owner ruling
  Q2-A): the attack resolution calls `accumulateFear` on the attacked
  **character** with a **damage-derived signal** (the psychology scale's
  [0, 100] contract is damage's natural range — a unit conversion, no new
  constant; clamped to the channel contract at the arithmetic site). The
  bravery/emotional-stability modulation is this module's shipped one; a
  miss → signal 0 → the channel's silent no-op. The producers fire at the
  resolution, hit or miss (the attack occurred; the danger is perceived).
  The detection-side ruling landed with SIM-107 (above). Downstream
  consumers ship: risk damping (SIM-037), group propagation (SIM-034).
- **Scenario authors and tests still drive `accumulateFear` directly** —
  the channel is the documented producer surface.
- SIM-040 (threats) **shipped the producer side**: danger is classified
  (`ThreatState` × `CharacterState` at detection) and the event fires; the
  magnitude ruling and the `accumulateFear` feed it deferred landed with
  SIM-107 (SIM-040 D9 had named SIM-042 as the natural landing; the owner's
  2026-12-30 ruling split the wiring off SIM-046 into SIM-107/#108 instead
  — the decision record carries the story).
- SIM-034 (group fear) **ships**: `updateGroupFear` propagates and reassures
  nearby characters' fear through the shipped rules and write path — it does
  not open a second write surface. It remains the **social layer**: a
  distinct rule (fear of *people near you*), not a third feed — the
  automatic producers of fear are the two feeds above, with scenario
  authors and tests still driving the channel directly.
- SIM-036 (attribute wiring) **shipped without double-wiring**: the
  bravery→fear modulation stays this module's alone; SIM-036 owned the
  *remaining* attribute→system mappings
  ([attribute-modifiers.md](attribute-modifiers.md)) — bravery's decision
  side (the risk pull) lives in the scorer, not here.

**Resolved (Finding 1 → SIM-103):** an attacked character becomes
**AFRAID** — risk-damped scoring (SIM-037) and group propagation (SIM-034)
— and the attack's hostility/trust deltas toward the attacker **fire**:
SIM-103 widened `applyRelationshipDelta`'s target guard to any live agent
(`findAgent`), so a threat attacker lands — the victim gains hostility
(+5) and loses trust (−5, clamped; a no-op at the 0 floor on a neutral
victim). See [relationships.md](relationships.md).

## Determinism

The rules are pure functions of the fractions: single IEEE-754 multiplies
and one `std::lround` (round-half-away-from-zero) — deterministic for the
same inputs on the same platform, the same posture as the scorer's float
arithmetic (SIM-022 §3.8). The system walk is ascending-token; the write
path publishes events only on real change; the scorer's neutral-context
path is bit-identical to the shipped one. Same setup + same operation
journal → identical state and event stream. No RNG, no clock.

## Boundaries

- **SIM-034 (group fear)**: **shipped** — `updateGroupFear` owns the
  group-level composition (propagation and reassurance), reading and writing
  individual fear through the shipped rules and write path.
- **SIM-036 (attribute wiring)**: **shipped** — the bravery→fear path
  stays this module's alone (SIM-036 did not double-wire it); the
  remaining mappings live in the responsible systems
  ([attribute-modifiers.md](attribute-modifiers.md)).
- **SIM-037 (decision diagnostics)**: **shipped** — the context gained
  the personality and condition fields, the relationship arithmetic reads
  `towardTarget` (the affinity pull modulates benefit), and the pipeline
  record carries the resolved context and the per-candidate relationship
  values. Fear's contribution stays visible through the damped risk raw —
  and now through the record's context field as well.
- **SIM-039/040 (threats)**: **shipped** — the first production danger
  classification: SIM-040 gave `ThreatDetected` its emitter (every
  threat-to-character detection fires it, every step) and owns threat
  perception; the `accumulateFear` feed it deferred landed with SIM-107
  (below — SIM-040 D9 closed).
- **SIM-107 (detection→fear wiring)**: **shipped** — `installFearProducers`
  routes `ThreatDetected` through `accumulateFear` on the spotted character
  at `kThreatDetectedFearSignal` (Q5-A; SIM-063 tunes the magnitude). The
  mirror direction (character spots threat → fear) stays out of scope — it
  would need a new character-side recognition event.
- **SIM-044 (attacks)**: **shipped** — attacks raise fear through the same
  channel (the damage-derived signal, bravery-modulated; a miss is silent)
  and damage through condition's; the attack's hostility/trust deltas fire
  (SIM-103 widened the relationship write path's target guard — Finding 1
  resolved; [relationships.md](relationships.md)). An attacked character
  becomes afraid and hostile/distrustful toward the threat.
- **SIM-069 (#72 — condition-driven objective selection)**: the decision
  side consumes condition to choose objectives worth having. Issue #72
  records that whichever ticket lands first owns the decision-context
  seam — SIM-033 takes first ownership of `EvaluationContext` here (the
  proposal's Q5 disposition, recorded in §7); SIM-069 extends the same
  aggregate rather than opening a parallel seam.
- **No definition serialisation** — the codebase has none; fear is runtime
  state and never was definition data.

## References

- Proposal:
  [sim-033-individual-fear.md](../proposals/sim-033-individual-fear.md);
  group influence:
  [sim-034-group-fear-influence.md](../proposals/sim-034-group-fear-influence.md);
  the first production producer:
  [sim-044-threat-attacks.md](../proposals/sim-044-threat-attacks.md)
  (D5/Q2-A — the damage-derived signal at the attack resolution); the
  detection feed:
  [sim-107-detection-fear-wiring.md](../proposals/sim-107-detection-fear-wiring.md)
  (Q5-A — `ThreatDetected` → `accumulateFear` on the spotted character)
- Ticket: [#33 — SIM-033](https://github.com/ajare/barricade/issues/33);
  [#34 — SIM-034](https://github.com/ajare/barricade/issues/34);
  [#108 — SIM-107](https://github.com/ajare/barricade/issues/108)
- Code: `include/barricade/world/psychology.hpp` (`kThreatDetectedFearSignal`,
  `installFearProducers`), `src/world/psychology.cpp`,
  `src/world/character.cpp` (spawn attach),
  the install sites (`tools/scenario_runner/scenario_runner.cpp`,
  `tools/blueprint_editor/src/sim_session.cpp` — SIM-107),
  `include/barricade/world/objective_scoring.hpp` +
  `src/world/objective_scoring.cpp` (`EvaluationContext`, the damping
  site), `src/world/objective_selection.cpp` (the traced chain's context
  fill), `src/world/simulation.cpp` (the sixth-of-nine recovery and the
  seventh-of-nine group registrations),
  `include/barricade/world/events.hpp` (`PsychologyChanged`)
- Tests: `tests/test_psychology.cpp` (tags `[psychology]`,
  `[fear-system]`, `[fear-scenario]`), `tests/test_group_psychology.cpp`
  (tag `[group-psychology]`) and the seam cases in
  `tests/test_objective_scoring.cpp` (tag `[scoring]`)
- Related: [characters.md](characters.md) (the definition/runtime split and
  the spawn attach family), [attributes.md](attributes.md) (SIM-030's
  capability layer — bravery's first consumer is here),
  [personality.md](personality.md) (SIM-031's tendency layer — emotional
  stability's first consumer is here),
  [physical-condition.md](physical-condition.md) (the runtime-state
  sibling: the validate-once component, the mutation path, the
  event-only-on-change precedent),
  [objectives.md](objectives.md) (the evaluation set and the six-factor
  scoring this seam feeds),
  [turn-resolution.md](turn-resolution.md) (the canonical order)
- Precedents: [physical-condition.md](physical-condition.md) (the
  runtime-state module shape and the single write path),
  [objectives.md](objectives.md) (the pure scorer and the terms
  aggregate), [attributes.md](attributes.md) +
  [personality.md](personality.md) (the validate-once data modules the
  rules read as fractions)