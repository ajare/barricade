# Implementation Proposal — SIM-034: Implement group fear influence

| | |
|---|---|
| **Ticket** | [#34 — SIM-034](https://github.com/ajare/barricade/issues/34) |
| **Milestone** | M3 — Character attributes and psychology |
| **Status** | Implemented. |
| **Depends on** | SIM-033 (#33, committed `73f1a64`, individual fear) ✅, SIM-030 (#30, committed `57d285b`, character attributes) ✅, SIM-010 (#10, character runtime state) ✅ — the ticket's whole blocked-by list, all satisfied. |
| **Blocks** | SIM-037 (#37, psychological decision modifiers) lists this ticket as a direct dependency. |

## 0. At a glance

The whole ticket in five lines:

1. **One new system** — `updateGroupFear` (the `GroupPsychologySystem`), the seventh canonical system (bringing the list to nine), registered immediately after `updateFear`: every live character influences nearby characters' fear, and brave characters reassure them.
2. **One proximity rule**: same room **and** Euclidean distance ≤ `kGroupInfluenceRadius`, with influence strength decaying linearly to zero at the radius (the ticket's "decay").
3. **One snapshot pass** — collect every character's fear/bravery/stability/position, compute every pairwise influence from that **frozen** snapshot, then apply **one aggregated, clamped write per agent**: the result is independent of token order and a turn's influence never cascades through a chain (A→B→C) — the acceptance criterion on update order, made structural.
4. **Two effects, one axis**: a frightened neighbour's fear raises the receiver's fear through the **same damping rule** `accumulateFear` applies (the receiver's bravery and emotional stability modulate it — no duplicated arithmetic); a brave neighbour's presence lowers it through the raw signed write path. Both move `kFear`; no new dimension, no new event (`PsychologyChanged` is cause-agnostic by construction — SIM-033 anticipated exactly this).
5. **Evaluative, never directive**: the system's only write surface is `PsychologyState`'s fear via `applyPsychologyDelta`. It never touches objectives, plans, actions or orders — "group influence does not imply automatic obedience" holds structurally, and it reads no leadership and no relationship data (SIM-035/036/050's territory).

Everything lands in the **existing psychology module** (`psychology.hpp/.cpp` — SIM-033's single-home ruling and §3.8's change map: "no new module, no new dimension"). Shipped files get a bounded edit set: the system registration, the doc-count claims, the billing table.

## 1. Scope

The ticket's purpose, verbatim:

> Allow nearby characters to influence one another's emotional state.

Its implementation details, verbatim:

> - Implement `GroupPsychologySystem`.
> - Determine which agents are close enough to influence one another.
> - Model fear propagation and reassurance.
> - Allow brave characters to reduce fear in others.
> - Define influence strength, decay and update ordering.
> - Keep this system distinct from leadership and relationship-based cooperation.

Acceptance criteria, verbatim:

> - Fear can spread between nearby characters.
> - Brave characters can reassure others.
> - Proximity affects influence.
> - Group influence does not imply automatic obedience.
> - Update order does not produce unintended cascading advantages.

### 1.1 Terminology used in this proposal

- **Group influence** — the mutual emotional effect between characters close enough to affect one another; the ticket's subject. Lives in the psychology module as the group section (§3.1).
- **Fear propagation** — the rise in a receiver's fear caused by a nearby frightened source (§3.4).
- **Reassurance** — the fall in a receiver's fear caused by a nearby brave source (§3.5). Takes the reassurance half of `kBravery`'s billing (`docs/systems/attributes.md`: "SIM-033/034: fear response and resistance; group reassurance").
- **The proximity rule** — same room and within `kGroupInfluenceRadius`, strength decaying linearly with distance (§3.3).
- **The snapshot pass** — collect-then-apply lockstep: all influence is computed from values frozen at system start, applied once per agent (§3.6). The cascade-freedom mechanism.
- **The write path** — `applyPsychologyDelta`, unchanged: the only writes, clamped, `PsychologyChanged`-only-on-change (SIM-033 D4, inherited ruling 5).

### 1.2 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Implement `GroupPsychologySystem` | §3.2 — `updateGroupFear`, the seventh canonical system, in the psychology module (SIM-033's single-home ruling; §3.8 change map) |
| Determine which agents are close enough | §3.3 — the proximity rule: same room + radius, fail-closed resolution |
| Model fear propagation | §3.4 — source fear scaled by proximity and `kFearPropagationWeight`, damped by the **receiver's** bravery/stability through `accumulateFearDelta` (the one arithmetic site) |
| Allow brave characters to reduce fear in others | §3.5 — reassurance: `kReassuranceWeight` scaled by the **source's** bravery and proximity, signed negative through the raw write path |
| Define influence strength, decay | §3.3/§3.4/§3.5 — strength = the two weight constants × proximity factor; decay = linear falloff to zero at the radius (plus SIM-033's per-turn recovery as the temporal decay) |
| Define update ordering | §3.2/§3.6 — placement after `updateFear` (recovery first, then the social layer, both before every consumer); snapshot lockstep makes the result token-order-invariant |
| Keep distinct from leadership and relationships | §3.7 — reads fear, location, bravery, stability and nothing else; leadership is billed to SIM-035/050, `RelationshipMap` does not exist until SIM-035 |
| AC: fear spreads between nearby characters | §3.4 + tests T1/T2 |
| AC: brave characters can reassure others | §3.5 + tests T5/T6 |
| AC: proximity affects influence | §3.3 — linear falloff pinned by tests T2/T3 |
| AC: group influence does not imply automatic obedience | §3.7 guarantee — the only write surface is psychology; test T8 pins holdings/plans/actions unchanged |
| AC: update order produces no cascading advantages | §3.6 — frozen snapshot, one aggregated write per agent; tests T7 (chain) and T7b (permutation invariance) |

### 1.3 Decisions on record (inherited rulings that bind this design)

1. **Psychology is one module, the single home of all psychology logic** (SIM-033 D1; `psychology.hpp` header). Group influence joins it as a section — SIM-033's change map states the ruling for this ticket explicitly: "Reads neighbours via `findPsychologyState`; writes via `accumulateFear`/`applyPsychologyDelta`; no new module, no new dimension (it moves `kFear`); the update-order fairness question is SIM-034's."
2. **One write path, event-only-on-change** (SIM-033 D4): every fear change routes through `applyPsychologyDelta`; `PsychologyChanged` is cause-agnostic on the bus — SIM-033 names group influence as an indistinguishable producer, so **no new event type** is added.
3. **The accumulation rule exists once** (SIM-033 D5): `accumulateFearDelta` is the pure, header-side rule (bravery damps, never to immunity; stability signs the damping). Group propagation reuses the pure function; it does not reimplement the damping.
4. **Calming goes through the raw write path** (SIM-033 §3.3): `accumulateFear` rejects negative signals by contract; reassurance is signed and routes through `applyPsychologyDelta`.
5. **Attributes and personality resolve through the centralised access paths, fail-closed** (`findAttributeSet`/`attributeFraction`, `findPersonalityDefinition`/`tendencyFraction` — SIM-030/031 contracts; the `psychology.cpp` helpers `braveryFractionOf`/`stabilityFractionOf` already ship for exactly this).
6. **Ascending token order, deterministic walks** (the SIM-012 rule; the `liveCharacters` helper ships in `psychology.cpp`).
7. **Runtime state attached at spawn, never detached; threats lack it today** — the walk is character-scoped via the `CharacterState` marker; `findPsychologyState` is already `EntityId`-typed for SIM-039's threats.
8. **Evaluative, never directive** (SIM-033 guarantee 5): no planner, executor, manager or generation surface reads group fear; fear's only decision-side contact remains the scorer's risk damping (SIM-037 composes further).
9. **Named gameplay-placeholder constants, isolated and test-pinned** (SIM-032 Q3, SIM-033 Q4).
10. **First-consumer rule** (SIM-017, SIM-021 D7): no wiring ahead of consumers — this ticket ships the social producer; threat-driven accumulation stays SIM-039/040/044's.
11. **The system is policy over shipped surfaces**: `updateGroupFear` calls the psychology module's own rules and write path and reads other layers' fractions as values — no layer derives another (SIM-033 guarantee 6).
12. **No runtime asserts in `src/`/`include/`** — fail-closed resolution, skip-on-null, `static_assert` over authored tables.

### 1.4 Decisions proposed (flagged for review)

| # | Decision | Detail |
|---|---|---|
| D1 | One new system in the existing psychology module | `updateGroupFear(WorldState&)` — the `GroupPsychologySystem`; no new module (inherited ruling 1), no new event, no new dimension |
| D2 | **The proximity rule**: same room AND `distance ≤ kGroupInfluenceRadius` | Positions are world-space (`AgentState.position`), so a radius alone would let characters influence each other through walls; the same-room gate is the structural answer. Strength decays linearly: `factor = 1 − distance/radius` (0 at the boundary — continuous, no cliff) |
| D3 | **Frozen-snapshot lockstep** | Phase A collects `(fear, bravery, stability, room, position)` for every live character; phase B computes all pairwise influences from the frozen values; phase C applies one aggregated write per agent. Result is token-order-invariant and cascade-free by construction (the AC on update order) |
| D4 | **Propagation** rides the receiver's own damping | Raw signal per ordered pair = `lround(100 × sourceFearFraction × kFearPropagationWeight × proximityFactor)`, summed per receiver and capped at the scale's cap, then damped once through `accumulateFearDelta(signal, receiverBravery, receiverStability)` — the one arithmetic site, no duplicated rule |
| D5 | **Reassurance** is constant-emission, source-bravery-scaled | Per ordered pair: `100 × kReassuranceWeight × sourceBraveryFraction × proximityFactor`, summed per receiver, one `lround`, applied as a negative delta. A calm brave neighbour's reassurance lands at the floor and is silent (event-only-on-change) — harmless by construction |
| D6 | **One aggregated write per agent per turn** | Propagation (damped) and reassurance (signed) sum to one integer delta applied through a single `applyPsychologyDelta` call: at most one `PsychologyChanged` per agent per turn, no clamp-order sensitivity between the two effects (Q1 records the alternative) |
| D7 | **Placement**: seventh system, immediately after `updateFear` | Recovery first (baseline decay), then the social layer; both after the belief prune and before generation and the decision loop, so every consumer reads fear that is both recovered and socially updated. The snapshot makes intra-system order irrelevant; the inter-system order is fixed |
| D8 | **Influence reads this turn's fear, frozen at system start** | Answers SIM-033's note to this ticket ("consider whether influence reads this turn's or last turn's values"): this turn's — positions and post-recovery fear are finalised facts — but frozen, so a turn's writes never feed the same turn's influences |
| D9 | Constants as named gameplay placeholders | `kGroupInfluenceRadiusMetres = 5.0f`, `kFearPropagationWeight = 0.25f`, `kReassuranceWeight = 0.25f` (Q3) |

### 1.5 Out of scope

1. **Leadership-scaled influence** — `kLeadership` is billed to SIM-035/050 (`docs/systems/attributes.md`); this ticket reads bravery only. The ticket's "keep this system distinct from leadership" is honoured by not reading it at all.
2. **Relationship-modulated influence** — `RelationshipMap` does not exist (SIM-035); influence is unweighted across pairs.
3. **Threats as sources or receivers** — threats carry no `PsychologyState` today (SIM-039's authoring decision); the fail-closed resolution skips them, and the `EntityId`-typed queries already cover them when they arrive.
4. **A second emotion axis** — group influence moves `kFear`; a new axis is a future one-line enum change (SIM-033 D3's machinery covers it).
5. **Obedience, compliance or any objective/plan/action effect** — structural (D1's write surface); SIM-037 composes fear into decisions, never this ticket.
6. **Perception-gated influence** — "nearby" is positional, not perceived; the knowledge/perception seam is untouched (an agent's influence on another needs no belief, the same way a shout needs no belief to be heard — recorded as Q5).
7. **Randomised influence** — every rule stays deterministic; no `RandomService` contact (SIM-033's posture).

## 2. Ground rules inherited

- Determinism: integer state, pure rules, fixed order, ascending token walks — same setup + same journal ⇒ identical state and event stream (the SIM-012/016/033 lineage).
- Fail-closed everywhere: unresolvable component ⇒ skip the agent, never a throw, never an invented value.
- The glossary's vocabulary: **psychology**, **fear**, **attribute**, **bravery** — never "mood", "morale" (a concept no ticket authors), "panic".

## 3. Design

### 3.1 Module placement — the psychology module gains a group section (D1)

`psychology.hpp` is, by its own header, "the single home of all psychology logic", and SIM-033's change map pre-ruled this ticket's shape: neighbours read via `findPsychologyState`, writes via the existing paths, no new module, no new dimension. The group section appends to the same two files:

- **Constants**: `kGroupInfluenceRadiusMetres`, `kFearPropagationWeight`, `kReassuranceWeight` — the tuning surface, isolated and flagged (Q3).
- **Pure rules** (header-side, `constexpr`/`noexcept` where the lineage allows): `groupInfluenceProximityFactor`, `fearPropagationSignal`, `reassuranceAmount` — pure functions of their value inputs, exactly like `accumulateFearDelta`/`fearRecoveryPerTurn`.
- **The system**: `updateGroupFear(WorldState&)`.
- **No new API on `PsychologyState`**, no new event type, no spawn changes — the component, the write path and the event all ship and are reused as-is.

### 3.2 The system — `updateGroupFear` (D1, D7)

The `GroupPsychologySystem`: one walk of the live characters (the `liveCharacters` helper — `CharacterState` marker, ascending token order), executed as the snapshot pass of §3.6. Registered seventh in `installSimulationSystems`, immediately after `updateFear`:

- **After the belief prune and after `updateFear`**: positions are finalised (movement and actions done), belief settled, and recovery has already applied its baseline decay — the influence pass reads post-recovery fear, the state the turn's consumers will see.
- **Before generation and the decision loop**: both read fear today or in SIM-037; the social layer is current for them.
- **Writes**: only the processed agent's own `PsychologyState` (phase C), through `applyPsychologyDelta` — the fairness argument extends: no other system's state is touched, and within the pass the snapshot removes even the processed agent's *reads* from being order-sensitive (D3).

The count change (nine systems in total) ripples into the bounded doc edits of §3.8: `psychology.hpp`'s "sixth of eight", `decision_loop.hpp`/`CONTEXT.md`'s "eighth canonical system", `simulation.hpp`'s "all eight systems", and `docs/systems/turn-resolution.md`.

### 3.3 The proximity rule (D2)

Two characters influence one another when **both** hold:

1. **Same room** — `AgentState.room` equality. Positions are global world-space (`AgentState`), so two characters in adjacent rooms can stand centimetres apart across a wall; the room gate is what makes "nearby" mean *nearby through no more than a wall-free space*. It is structural, needs no geometry query and costs one comparison.
2. **Within the radius** — `distance(a.position, b.position) ≤ kGroupInfluenceRadiusMetres` (the shipped `Vec2::distance`).

Strength decays **linearly**: `proximityFactor = 1 − distance / radius`, so influence is full at zero separation and zero at the boundary — continuous (no cliff at the radius), deterministic (one divide and a subtract), and the ticket's "decay" in the strength sense. The ticket's other decay — over time — is SIM-033's unconditional recovery, already shipped; the two compose (a silent group cools back to calm).

Resolution is fail-closed: an agent without `CharacterState`, `AgentState` or `PsychologyState` is skipped (unreachable for spawned characters; the SIM-039 threat posture).

### 3.4 Fear propagation (D4)

For each ordered pair (source *s*, receiver *r*), *s* ≠ *r*, passing the proximity rule:

\verbatim
rawSignal(s→r) = lround(100 × fearFraction(s) × kFearPropagationWeight × proximityFactor(s,r))
\endverbatim

where `fearFraction(s)` is the **frozen snapshot's** fear over the scale's cap (the shipped `fearFraction` posture, resolved into the snapshot at phase A). Per receiver the raw signals **sum** (a roomful of frightened neighbours is more frightening than one) and the sum is **capped at `kMaxPsychologyValue`** before damping — the channel's input range is the scale, and the cap keeps the sum inside it without arbitrariness.

The capped signal then rides the receiver's **own** authored layers through the shipped pure rule:

\verbatim
propagationDelta(r) = lround(accumulateFearDelta(cappedSignal, braveryFraction(r), stabilityFraction(r)))
\endverbatim

— `accumulateFearDelta` is *the* accumulation arithmetic (SIM-033 D5), reused unmodified: bravery damps the spread but never to immunity, emotional stability signs the damping. The receiver's bravery is thus load-bearing on the receiving side exactly as SIM-033 wired it; no second damping implementation exists to drift.

A source at fear 0 contributes nothing (propagation needs a frightened source — calm does not spread). This is the propagation half of the AC "fear can spread between nearby characters".

### 3.5 Reassurance (D5)

For each ordered pair passing the proximity rule:

\verbatim
reassurance(s→r) = 100 × kReassuranceWeight × braveryFraction(s) × proximityFactor(s,r)
\endverbatim

summed per receiver over sources, one `lround` at the end, applied as the **negative** of the sum (the raw signed write path — `accumulateFear` rejects negatives by contract, SIM-033 §3.3). This takes the reassurance half of `kBravery`'s billing (`docs/systems/attributes.md`): **the source's bravery drives emission** — brave characters reassure; a coward's presence emits nothing.

Design notes:

- **Constant emission, not fear-proportional**: a brave neighbour reassures at a fixed rate regardless of how frightened the receiver is; the floor clamp (`withDelta`) makes over-reassurance a silent no-op, and a calm brave neighbour's emission lands at 0 and publishes nothing (event-only-on-change). Q2 records the fear-proportional alternative.
- **No source-fear gate**: a brave character who is themselves frightened still reassures — bravery is the source's authored tendency, not its current state (the independence ruling; SIM-031 D3's posture). Flagged in Q2 should a reviewer want the gate.
- **Reassurance never crosses the room gate or the radius** — the same proximity rule binds both effects.

### 3.6 The snapshot pass — collect, compute, apply (D3, D6, D8)

The update-ordering machinery, in three phases over the ascending-token walk:

- **Phase A — collect.** For every live character, freeze `(id, fear, braveryFraction, stabilityFraction, room, position)` into a per-pass vector. Nothing is written.
- **Phase B — compute.** For every ordered pair of snapshot entries, apply the proximity rule and accumulate per receiver: `propagationSignal[r]` (capped at the scale's cap) and `reassuranceAmount[r]`. All arithmetic reads frozen values only.
- **Phase C — apply.** For each receiver in ascending token order:

\verbatim
netDelta = lround(accumulateFearDelta(propagationSignal[r], receiverBravery, receiverStability))
         − lround(reassuranceAmount[r])
applyPsychologyDelta(world, r, kFear, netDelta)   // the one write
\endverbatim

Why each piece is there:

- **Frozen snapshot ⇒ no cascade.** B's influence on C is computed from B's *start-of-pass* fear, never from B's post-influence value: a chain A→B→C moves C only through A's frozen contribution this turn, and the full social effect arrives one turn late at each hop — propagation across a group is a per-turn diffusion, which is also what makes the strength constants tunable without oscillation risk.
- **Snapshot ⇒ token-order invariance.** The sums are commutative and read frozen values; processing order cannot change any outcome. The ascending walk remains the determinism rule for the *writes* (event ordering), not a fairness lever. This is the AC "update order does not produce unintended cascading advantages" made structural rather than argued.
- **One aggregated write ⇒ one event per agent per turn**, and no clamp-order sensitivity between the propagation and reassurance effects (Q1's alternative — two sequential writes — is clamp-order-sensitive at boundaries: fear 5, +10, −8 lands at 7, but −8-then-+10 lands at 10; aggregating first removes the question).
- **This turn's values, frozen at start** (D8): positions and post-recovery fear are the turn's finalised facts; freezing them is what keeps the same-turn writes out of the same-turn reads.

### 3.7 What the system does not touch — the distinctness guarantee

The ticket: "Keep this system distinct from leadership and relationship-based cooperation", and the AC "group influence does not imply automatic obedience". Both hold structurally:

- **The only write surface** is `PsychologyState::kFear` through `applyPsychologyDelta`. No objective, plan, action, order, knowledge or movement surface is read or written. Obedience would require writing the decision state — this ticket has no such code path to test against.
- **No leadership read**: `kLeadership` is billed to SIM-035/050 in `docs/systems/attributes.md`; the system resolves bravery and stability only.
- **No relationship read**: `RelationshipMap` is SIM-035's; influence is unweighted across pairs today, and the pair loop is where a relationship weight would multiply in if a later ticket rules for one (recorded in the change map, §3.9).
- **Fear's decision-side contact is unchanged**: the scorer's risk damping (SIM-033) already consumes whatever fear level this system produces; no new seam is added.

### 3.8 Wiring — the edits to shipped files

| File | Edit |
|---|---|
| `include/barricade/world/psychology.hpp` | The group section: three constants, three pure rules, `updateGroupFear` declaration; header doc's producer question updated (the group producer now exists) and "sixth of eight" → "sixth of nine" |
| `src/world/psychology.cpp` | `updateGroupFear` implementation (the three-phase pass); the `braveryFractionOf`/`stabilityFractionOf` helpers reused as-is |
| `include/barricade/world/simulation.hpp` + `src/world/simulation.cpp` | `scheduler.addSystem(updateGroupFear)` after `updateFear`; the canonical-order doc grows system 7 (generation/decision renumbered 8/9); "all eight systems" → nine |
| `docs/systems/psychology.md` | The group-influence section: rules, snapshot argument, the diffusion posture |
| `docs/systems/turn-resolution.md` | The system count and the seventh-slot rationale |
| `docs/systems/attributes.md` | `kBravery` billing: SIM-034 half shipped |
| `CONTEXT.md` | The **Fear** entry gains the group clause (SIM-034's cross-reference already exists: "group influence (SIM-034) acts on the same state"); the **Decision loop** entry's "eighth canonical system" → ninth |
| `tests/CMakeLists.txt` | The new test file |
| `include/barricade/world/decision_loop.hpp` | The "eighth canonical system" count claims (doc comments only) |

No event-catalog edit (no new event), no spawn edit (no new component), no scoring edit (no seam change).

### 3.9 The change map — where future changes land

| Future change | Lands at |
|---|---|
| SIM-035 relationships modulating influence | Multiply the pair contribution in phase B by a relationship weight (the pair loop is the single site); the snapshot and write path are untouched |
| SIM-036 leadership-scaled influence | A source-side multiplier in phase B where `kLeadership`'s billing lands; distinct from the bravery reassurance term |
| SIM-037 decision composition | Consumes the fear level this system produces through the existing `EvaluationContext`/risk-damping seam — no new seam |
| SIM-039/040/042 threat fear | Threats join the walk when they carry `PsychologyState` (authoring decision); the queries are already `EntityId`-typed; a threat's fear would propagate/reassure like any character's |
| Perception-gated influence ("only what an agent perceives") | Would gate phase B's pairs on knowledge — a **new ruling** against D2's positional posture (Q5); the pair loop is the single site |
| A second emotion axis | One enum member; the group rules generalise over `kAllPsychologyDimensions` if the review rules for it |
| Diffusion vs instantaneous spread tuning | The three constants (§3.1) + the per-hop freeze (D3) are the whole tuning surface |

### 3.10 Guarantees

1. **Determinism**: integer state, frozen snapshot, ascending-token writes, fixed float arithmetic with one rounding per term — same setup + same journal ⇒ identical state and event stream; **token-order permutation invariance** is a tested property, not just an argument.
2. **No cascades within a turn**: influence reads start-of-pass values only; group fear is a per-turn diffusion.
3. **One write per agent per turn**, through the single write path: at most one `PsychologyChanged` per agent; event-only-on-change holds; clamping is `withDelta`'s, defined once.
4. **Fail-closed everywhere**: missing components ⇒ skipped agent; unresolvable definitions ⇒ neutral 0.0f fractions (the shipped helpers' posture).
5. **Evaluative, never directive**: no decision, plan, action or order surface is read or written; obedience has no code path.
6. **Distinct from leadership and relationships**: neither is read; the pair loop is where either would multiply in, and nowhere else.
7. **The damping arithmetic exists once**: propagation reuses `accumulateFearDelta`; reassurance introduces no new damping.
8. **Neutral compatibility**: a world with no qualifying pairs produces zero deltas — bit-identical to the pre-SIM-034 state and event stream (a fear-0 calm neighbour contributes nothing; the no-op write publishes nothing).

## 4. Files

### 4.1 Files

**New:**

| File | Contents |
|---|---|
| `tests/test_group_psychology.cpp` | The test plan below — tags `[group-psychology]` |
| `docs/proposals/sim-034-group-fear-influence.md` | This proposal |

**Modified:** the bounded edit set of §3.8 — `psychology.hpp/.cpp`, `simulation.hpp/.cpp`, `decision_loop.hpp` (doc counts), `CONTEXT.md`, `docs/systems/{psychology,turn-resolution,attributes}.md`, `tests/CMakeLists.txt`.

No new source file (the psychology module is the home), no new event, no new component.

### 4.2 New API surface at a glance

```cpp
// psychology.hpp — the group section
inline constexpr float   kGroupInfluenceRadiusMetres = 5.0f;   // placeholder
inline constexpr float   kFearPropagationWeight      = 0.25f;  // placeholder
inline constexpr float   kReassuranceWeight          = 0.25f;  // placeholder

constexpr float groupInfluenceProximityFactor(float distanceMetres) noexcept;
constexpr float fearPropagationSignal(float sourceFearFraction,
                                      float proximityFactor) noexcept;
constexpr float reassuranceAmount(float sourceBraveryFraction,
                                  float proximityFactor) noexcept;

void updateGroupFear(WorldState &);   // the GroupPsychologySystem
```

```cpp
// simulation.cpp — the seventh registration
scheduler.addSystem(updateFear);       // 6. recovery (SIM-033)
scheduler.addSystem(updateGroupFear);  // 7. group influence (SIM-034)
```

### 4.3 `CONTEXT.md` — draft changes

(At implementation, the SIM-032/033 precedent.) The **Fear** entry's existing cross-reference ("group influence (SIM-034)") gains its substance — one sentence appended:

> …and spreads and recedes through the group: nearby characters' fear propagates between them and bravery reassures, one snapshot pass per turn, without any of it commanding an objective.

No new glossary entry: group influence is a mechanism of **fear**, not a new domain concept (the glossary's Psychology/Fear entries already carry the SIM-034 cross-reference). If a reviewer wants a **Group influence** entry, say so before implementation (Q6).

## 5. Questions flagged for review

- **Q1 — One aggregated write vs two channel writes.** D6 aggregates propagation and reassurance into a single `applyPsychologyDelta` call per agent (one event, no clamp-order sensitivity), routing propagation through the pure `accumulateFearDelta` rule rather than calling `accumulateFear` per neighbour. The alternative — `accumulateFear(aggregatedSignal)` then `applyPsychologyDelta(−reassurance)` — uses the shipped channel functions literally (SIM-033's change map names both) but writes twice per agent per turn and is clamp-order-sensitive at boundaries (§3.6). **Recommended: aggregated single write.** Reviewers wanting the literal channel calls should say so.
- **Q2 — Reassurance shape.** Constant emission scaled by source bravery and proximity (D5) vs fear-proportional (a frightened receiver gets calmed more) vs source-bravery-gated-on-source's-own-calm. **Recommended: constant × bravery × proximity** — the simplest rule that satisfies the AC, with the floor clamp making over-reassurance silent. The source-fear gate would couple the source's runtime state to its emission, which the independence posture resists.
- **Q3 — Tuning constants.** `kGroupInfluenceRadiusMetres = 5.0`, `kFearPropagationWeight = 0.25`, `kReassuranceWeight = 0.25` — gameplay placeholders in the SIM-032 Q3/SIM-033 Q4 spirit: named, isolated, one-number-editable, ranges pinned by tests. Chosen so one frightened neighbour at close range moves a neutral receiver a few points per turn against SIM-033's recovery range [3, 11] — visible, not overwhelming.
- **Q4 — System placement.** Ninth system after `updateFear` (D7) vs folding group influence into `updateFear` as one psychology system. **Recommended: separate system** — the ticket names `GroupPsychologySystem`, the snapshot pass has a different shape from the per-agent recovery tick, and the registration order documents the recovery-then-influence reading. Folding is available if reviewers prefer eight systems.
- **Q5 — Positional vs perceived proximity.** D2 gates on room + radius, not on perception: influence is a positional rule (a crowd frightens you whether or not you have modelled it). The alternative — gate pairs on the receiver's knowledge of the source (SIM-014) — is a real design fork with a strong case (non-omniscience consistency) but drags the knowledge seam into psychology and has no consumer demanding it today. **Recommended: positional; the perception gate is a recorded change-map entry** (§3.9) should SIM-037+ rule otherwise.
- **Q6 — Glossary entry.** No new entry (group influence is a mechanism of Fear); draft above. **Recommended: as drafted.**

## 6. Verification

### 6.1 New tests — `tests/test_group_psychology.cpp`

Fixtures: programmatic rooms and characters (the `test_psychology.cpp` shapes), authored definitions varying bravery/stability, explicit named seed, `EventRecorder` for events.

**Rules (unit, pure):**

- T1 — `groupInfluenceProximityFactor`: 1.0 at zero distance, 0.0 at the radius, linear between; negative and over-radius clamp/fail per the rule's contract.
- T2 — `fearPropagationSignal`/`reassuranceAmount`: the arithmetic over the full authored fraction ranges, monotonicity, zero-signal facts (fear 0 spreads nothing; bravery 0 reassures nothing).

**System behaviour (scenarios):**

- T3 — **Propagation**: a frightened character (fear pinned via `applyPsychologyDelta`) beside a calm one raises the calm one's fear over turns; `PsychologyChanged` published for the receiver; the source's own fear unaffected by the pairing (recovery aside).
- T4 — **Distance decay**: two receivers at different distances within the radius gain differentially (closer more); the differential is pinned over a turn.
- T5 — **Radius and room gates**: beyond the radius ⇒ no influence; same world-space proximity but different rooms ⇒ no influence (the through-wall case).
- T6 — **Reassurance**: a brave source (bravery 100) beside a frightened receiver lowers its fear toward the floor; a bravery-0 source emits nothing (the AC's differential).
- T7 — **Receiver damping**: the same source-fear spreads less to a brave/stable receiver than to a reactive one (the propagation half rides the receiver's authored layers — the SIM-033 no-immunity posture on the group path).
- T8 — **No cascade / chain freeze**: A (frightened) → B → C in a line; after one influence turn, C's gain equals what A's frozen contribution to C would be directly (via A–C proximity if in range) and *not* B's post-influence value; a two-hop chain moves C by less than the one-hop A→C case.
- T8b — **Permutation invariance**: the same scenario spawned in permuted orders (token order) produces bit-identical fear states and event payloads.
- T9 — **No obedience**: across influence turns, holdings, plans, in-flight actions and orders are unchanged; the event stream carries only `PsychologyChanged` (no decision-side event appears).
- T10 — **Neutral compatibility**: no qualifying pairs ⇒ fear states and the event stream bit-identical to the same run without `updateGroupFear` registered (the pre-SIM-034 behaviour).
- T11 — **Aggregation cap**: several frightened neighbours ⇒ the receiver's gain stays within the scale (the cap at `kMaxPsychologyValue` before damping; the post-damping delta pinned).
- T12 — **Recovery composes**: a silent group cools to calm (recovery + no producers); a continuously frightened source holds the group at an equilibrium above calm (the diffusion-vs-recovery balance).
- T13 — **Determinism pins**: journal reproduction (the SIM-033 T13 shape) — same seed + journal ⇒ identical states and events across two runs.

**System registration:**

- T14 — `updateGroupFear` runs after `updateFear` and before generation/decision (a scenario pinning the ordering: recovery-then-influence equilibrium differs from influence-then-recovery by a pinned amount, or a direct registration-order assertion via the harness journal).

### 6.2 Regression

- The full existing battery — `test_psychology.cpp` especially (the write path and rules are unchanged; the "sixth of eight" doc claims are the only edits touching shipped behaviour's description).
- `test_simulation.cpp` / `test_sim_session.cpp` / the decision-loop tests: the group system changes nothing when no pair qualifies (T10's neutral compatibility is the guarantee they ride on).

### 6.3 Commands

```sh
cmake --preset debug && cmake --build build
ctest --test-dir build --output-on-failure   # or the repo's build.sh/test invocation
```

## 7. Implementation record

### 7.1 What shipped

**New:**

| File | Contents |
|---|---|
| `tests/test_group_psychology.cpp` | 17 test cases (tag `[group-psychology]`): pure rules (T1/T2), propagation (T3), distance decay (T4), radius + room gates (T5), reassurance differential (T6), receiver damping (T7), chain freeze / no cascade (T8), permutation invariance (T8b), no-obedience (T9), neutral compatibility (T10), aggregation cap (T11), recovery composition (T12), determinism (T13), fail-safe skip (T14), canonical registration (T15) |
| `docs/proposals/sim-034-group-fear-influence.md` | This proposal |

**Modified:**

| File | Changes |
|---|---|
| `include/barricade/world/psychology.hpp` | The group section: `kGroupInfluenceRadiusMetres`, `kFearPropagationWeight`, `kReassuranceWeight`, `groupInfluenceProximityFactor`, `fearPropagationSignal`, `reassuranceAmount`, `updateGroupFear`. File header updated (producer question, boundaries, determinism, references); "sixth of eight" → "sixth of nine" |
| `src/world/psychology.cpp` | `updateGroupFear` (the three-phase snapshot pass) + the `GroupSnapshot` struct; a `vec2.hpp` include |
| `include/barricade/world/simulation.hpp` + `src/world/simulation.cpp` | `scheduler.addSystem(updateGroupFear)` seventh; generation → eighth, decision loop → ninth renumbered; the canonical-order doc and the determinism paragraph ("all eight" → "all nine") |
| `include/barricade/world/decision_loop.hpp` | "eighth canonical system" → "ninth" (three doc comments) |
| `CONTEXT.md` | The **Fear** entry gains the group clause; the **Decision loop** entry "eighth" → "ninth" |
| `docs/systems/psychology.md` | A new "Group influence and `updateGroupFear`" section; the dimension, producer-posture, boundary, idea, single-home and reference updates |
| `docs/systems/turn-resolution.md` | The system count (eight → nine), the table row, fairness point 9, "candidates considered and dismissed", the installer count, the decision-loop ordinal |
| `docs/systems/attributes.md` | `kBravery` billing: SIM-034 shipped |
| `docs/systems/decision-loop.md`, `decision-diagnostics.md`, `blueprint-editor.md` | The stale system-count claims normalised to nine |
| `tests/CMakeLists.txt` | `test_group_psychology.cpp` added |
| `tools/blueprint_editor/src/app.cpp` | Editor resync: the hardcoded phase-4 system list (`kSystemLabel`/`kSystemDesc` 7 → 9, adding Fear + Group fear) and `kSystemIndexObjectives` 5 → 7, back in step with `installSimulationSystems` |
| `tests/test_editor_turns.cpp` | Editor resync: the stale `walkSystemCount() == 7` canary → 9; the phase-sequence walk now reads the count from the session |

No new event (`PsychologyChanged` reused), no new component, no spawn change,
no scoring-seam change.

### 7.2 Deviations and refinements

1. **Ordinal correction.** The proposal draft labelled the new system "the
   ninth canonical system"; it is in fact the **seventh** (registered
   immediately after `updateFear`, the sixth), bringing the list to nine. The
   draft's §0/§1.2/§1.4/§3.2/§3.8/§4.2/§6.2 wording was corrected during
   implementation. No design change.
2. **Q1 shipped as recommended** — one aggregated write per agent through
   `applyPsychologyDelta`, propagation riding the pure `accumulateFearDelta`
   rule (not per-neighbour `accumulateFear` calls). This avoids clamp-order
   sensitivity and keeps the event count at most one per agent per turn.
3. **Float-summation caveat (documented).** Each receiver's propagation and
   reassurance totals are float sums accumulated in snapshot (token) order.
   Float addition is commutative but not associative, so with many neighbours
   the summation order could in principle vary the result by a last bit; the
   cap and the single rounding step absorb it in practice. The doxygen
   determinism paragraph notes it, and the permutation-invariance test (T8b)
   pins the property on a scenario whose sums are exact.
4. **Reassurance is uncapped (per the proposal).** Only the propagation signal
   is capped at the scale's cap; reassurance sums unbounded across sources and
   `applyPsychologyDelta`'s clamp makes over-reassurance a silent no-op at the
   floor. The intermediate `reassuranceDelta` is an `int32`, so a pathological
   group of ~85 million mutually reassuring characters would overflow —
   unreachable at any realistic agent count and deliberately not clamped (a cap
   would change the semantics the proposal specifies). Recorded for
   completeness.
5. **Test-side corrections during development** (not implementation bugs): the
   reassurance differential first asserted the source stayed calm, overlooking
   that the receiver's fear propagates back (+10); the permutation helper first
   indexed defs/positions by slot rather than by character; the
   neutral-compatibility test first reused a fixture whose frightened character
   lingered in range. All three were test bugs, corrected before the suite was
   committed; the implementation was unchanged.
6. **Editor resync (latent pre-existing staleness fixed).** The blueprint
   editor hardcodes the phase-4 system list (`kSystemLabel`/`kSystemDesc`) and
   the Objectives-system index (`kSystemIndexObjectives`), and
   `test_editor_turns.cpp` pins the system count. These were last in step
   before SIM-033 added `updateFear` (one behind), and SIM-034's
   `updateGroupFear` put them two behind. The `[editor]` suite is only built
   with `BARRICADE_BUILD_TOOLS=ON`, so the drift was latent — the default
   build never ran it. Both the editor's lists and the test's canary are
   resynced to nine here; the phase-sequence test now reads the count from the
   session instead of hardcoding it, so only the dedicated count canary needs
   a touch when a system is added again.

### 7.3 Verification

- `cmake --build build --target barricade_core` — clean.
- `cmake --build build --target barricade_tests` — clean (no new warnings).
- `./build/tests/barricade_tests "[group-psychology]"` — **17 test cases,
  463 assertions, all pass**.
- `./build/tests/barricade_tests` (default, `BARRICADE_BUILD_TOOLS=OFF`) —
  **488 test cases, 265,294 assertions, all pass**; no regressions.
- Tools build (`BARRICADE_BUILD_TOOLS=ON`): `./build/tools/tests/barricade_tests`
  — **570 test cases, 266,318 assertions, all pass** (the core suite plus the
  `[editor]` suite, which the default build does not compile).
- ASan/UBSan (`-fsanitize=address,undefined`, `-fno-sanitize-recover=all`):
  the full default suite — **488 test cases, 265,294 assertions, all pass**,
  no memory or undefined-behaviour reports.

### 7.4 Review dispositions

- **Q1 (aggregated write)** — shipped as recommended (single write, pure-rule
  reuse).
- **Q2 (reassurance shape)** — shipped as recommended (constant × source
  bravery × proximity; no source-fear gate, no fear-proportional scaling).
- **Q3 (constants)** — shipped as proposed: radius 5.0 m, propagation weight
  0.25, reassurance weight 0.25; flagged as gameplay placeholders in the
  header.
- **Q4 (separate system)** — shipped as recommended (the seventh system, not
  folded into `updateFear`).
- **Q5 (positional proximity)** — shipped as recommended (the positional gate,
  not perception-gated); the perception gate remains a change-map entry for
  SIM-037+.
- **Q6 (glossary)** — shipped as recommended (no new entry; the **Fear** entry
  gained the group clause).

No reviewer objections were recorded before implementation; the above
dispositions stand as recommended.