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
(the accumulation channel), recovers over time (the recovery rule), is
modulated by the agent's own authored layers (bravery, emotional stability),
and enters decisions through one narrow seam (the evaluation context).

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
accumulation rule, the recovery rule, the write path and the decision seam's
input live in one file pair. Each consumer side holds **one contact** —
the accumulation channel for producers, the evaluation context for the
scorer — and neither side holds psychology arithmetic of its own.

## The dimension: a closed vocabulary

`PsychologyDimension` is a closed, append-only enum with the
[objectives](objectives.md)/[actions](actions.md)/[attributes](attributes.md)
completeness discipline: `kFear` today, a `kCount` sentinel, and a
`kAllPsychologyDimensions` array with a `static_assert` catching any omission
at compile time. One dimension ships; group fear (SIM-034), morale and the
rest of the emotional vocabulary append here later — the write path, the
event payload and the completeness battery all iterate the array, so
coverage follows automatically.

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
resolves. Until a production producer exists (the posture below), scenario
authors and tests drive this channel directly.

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
the write path. It is registered **sixth of the eight** canonical systems
([turn-resolution.md](turn-resolution.md)) — after `updateKnowledge`,
before generation — so the turn's knowledge state is final when fear
decays, and the decision loop downstream reads the turn's settled fear.
Each system's per-agent work touches only the processed agent's state
(own-state-only, the movement/executor precedent), and the ascending-token
walk is a determinism rule, not a fairness lever: recovery reads nothing
another agent wrote this turn.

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
scenario author's adjustment, later a threat's proximity (SIM-039+) or an
attack (SIM-044) — routes through this one path; there is no second write
surface.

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
- Diagnostics are unchanged (the proposal's Q6 disposition): fear's
  contribution is visible through the damped risk raw and its contribution
  in the existing per-factor accounting; SIM-037 owns any richer
  diagnostics recording.

## The producer posture — what this is not

SIM-033 ships the **channel**, not the producers. No perception→fear wiring
exists: threat classification does not exist until SIM-039/040 (the
`ThreatDetected` event has no production emitter — perception.md's posture
is untouched), and the first-consumer rule says the channel lands with its
first real producer, not before. Until then:

- **Scenario authors and tests drive `accumulateFear` directly** — the
  channel is the documented producer surface.
- SIM-039/040 (threats) will classify danger and feed `accumulateFear`
  with the classified magnitude; SIM-044 (attacks) raises fear through the
  same channel when an agent is hurt.
- SIM-034 (group fear) reads and writes individual fear through the shipped
  channel — it does not open a second write surface.
- SIM-036 (attribute wiring) must not double-wire bravery into the fear
  path: the bravery→fear modulation already ships here; SIM-036 owns the
  *remaining* attribute→system mappings.

## Determinism

The rules are pure functions of the fractions: single IEEE-754 multiplies
and one `std::lround` (round-half-away-from-zero) — deterministic for the
same inputs on the same platform, the same posture as the scorer's float
arithmetic (SIM-022 §3.8). The system walk is ascending-token; the write
path publishes events only on real change; the scorer's neutral-context
path is bit-identical to the shipped one. Same setup + same operation
journal → identical state and event stream. No RNG, no clock.

## Boundaries

- **SIM-034 (group fear)**: reads and writes individual fear through the
  shipped channel; owns the group-level composition.
- **SIM-036 (attribute wiring)**: the bravery→fear path already ships here
  — SIM-036 must not double-wire it; it owns the remaining mappings.
- **SIM-037 (decision diagnostics)**: extends `EvaluationContext` with
  further decision inputs and owns diagnostics recording of them; fear's
  contribution is visible through the damped risk raw meanwhile.
- **SIM-039/040 (threats)**: the first production danger classification —
  feeds `accumulateFear` with the classified magnitude; owns threat
  perception.
- **SIM-044 (attacks)**: attacks raise fear through the same channel (and
  damage through condition's).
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
  [sim-033-individual-fear.md](../proposals/sim-033-individual-fear.md)
- Ticket: [#33 — SIM-033](https://github.com/ajare/barricade/issues/33)
- Code: `include/barricade/world/psychology.hpp`,
  `src/world/psychology.cpp`, `src/world/character.cpp` (spawn attach),
  `include/barricade/world/objective_scoring.hpp` +
  `src/world/objective_scoring.cpp` (`EvaluationContext`, the damping
  site), `src/world/objective_selection.cpp` (the traced chain's context
  fill), `src/world/simulation.cpp` (the sixth-of-eight registration),
  `include/barricade/world/events.hpp` (`PsychologyChanged`)
- Tests: `tests/test_psychology.cpp` (tags `[psychology]`,
  `[fear-system]`, `[fear-scenario]`) and the seam cases in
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