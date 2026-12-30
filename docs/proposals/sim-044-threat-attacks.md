# SIM-044 — Implement attacks (proposal)

| | |
|---|---|
| **Ticket** | [#44 — SIM-044: Implement attacks](https://github.com/ajare/barricade/issues/44) |
| **Milestone** | M4 — Threat AI |
| **Difficulty** | `hard` | **Priority** | `high` |
| **Depends on** | SIM-043 ✅ (#43 — committed (`d1deada`); this proposal builds on that surface), SIM-032 ✅ (#32, physical condition), SIM-024 ✅ (#24, action definitions) — all three blockers closed |
| **Unblocks** | SIM-046 (#46, complete survival encounter), SIM-053 (#53, weapon system) |
| **Status** | **Proposed** — owner rulings pending on Q1–Q2; §8 records it at implementation |

## 0. Overview

SIM-043 completed the acting chain's domain: threats now plan, execute and
move through the same `AgentId`-scoped chain as characters. What they still
cannot do is the point of the milestone: **harm**. SIM-044 is the ticket
that makes the simulation dangerous — threats attack characters through
explicit, testable actions.

It is the codebase's first expansion of the action vocabulary since SIM-024,
and it spends several reserved slots at once: the first new `ActionKind`
(`kAttack`), the first new `ObjectiveType` since the enum's founding
(`kAttack` — and `kRetreat` if the owner rules retreat lands here whole, Q1),
the first new `PredicateKind` pair (spending the "position/visibility
predicates (if SIM-025's lens design needs them)" reservation named in
action.hpp's file-level doc), the first new event type (`AttackResolved` —
the ticket's "record attack outcomes"), the **first production consumer of
RandomService** (the attack's hit check — the acceptance criterion
"deterministic given the same inputs and random seed" gains its first real
subject), the **first external caller of `applyConditionDelta` with a
damaging delta** (SIM-032 reserved exactly this: *"SIM-044 wants a damaging
delta — that is the negative channel this module reserves for recovery"*),
and the first automatic producers for the psychology and relationship
channels (SIM-033 and SIM-035's change maps both name "SIM-044's attacks" at
the resolution point — Q2).

No new canonical system lands (the order stays ten), and no new subsystem:
the attack rides the shipped chain end to end — generation (SIM-042's rule
machinery) → collection and scoring (SIM-021/022/037) → selection → planning
(SIM-025's goal mapping) → execution (SIM-027's per-kind contract) →
resolution (the completion point, mirroring the door kinds'
validated-transition pattern) → damage (SIM-032's single write path). The
threat's turn gains a beat: pursue → attack → (retreat — Q1) → re-engage or
search.

The ticket text names attacks only; the house record names retreat too —
SIM-043's D8 and the owner's Q2 ruling deferred retreat whole to this ticket
("trigger state + action + rule together, against a real consumer"; the
follow-up index: "retreat lands here whole"; `canRetreat`'s attribution in
threat.hpp resolves here). The two readings diverge, and the design space
between them is real (the trigger semantics, the destination policy, the
engagement oscillation) — **Q1 puts the fork to the owner** with a
recommendation to ship retreat whole per the record. Likewise SIM-033/035
promise the fear/hostility producers here while the fear-magnitude ruling
stays pending — **Q2**.

## 1. Scope

### 1.1 Ticket details and acceptance criteria

| Ticket detail | Where it lands |
|---|---|
| "Allow threats to harm characters through explicit, testable actions" | The `kAttack` action rides the shipped chain end to end (D1/D2): a committed threat objective → the plan → the execution → the resolution → the damage. Explicit: data and vocabulary, no hidden behaviour. Testable: the `[threat-attacks]` suite plus the determinism pins (§5). |
| "Define attack action data, preconditions, range/position requirements and resolution rules" | The action.hpp declarations (D1): preconditions `kKnowsAgent` + `kSameRoomAs` (the position predicate — the reserved slot spent), effect `kAttacked`; the resolution rules (D2): the completion point, the authoritative re-check, the seeded hit check, the damage. |
| "Implement attack resolution and damage application" | The executor's resolution block (D2) + `applyConditionDelta` (the single write path — the damaging delta, SIM-032's reserved negative channel; clamped; the cause-agnostic event). |
| "Support duration, interruption and relevant costs" | Timed kind (the duration estimate — a placeholder, the SIM-024 D5 posture); `kInterruptible` policy (the ticket names interruption; an interrupted swing is nothing); the cost estimate + the condition effect (the attacker's fatigue — the exertion channel). |
| "Keep attack capabilities configurable by threat definition" | `ThreatCapabilities.canAttack` (the generation gate — D3/D6) + `ThreatProperties.attack` (`ThreatAttackProperties`: damage, accuracy — the one-member-per-ticket doctrine, D6). |
| "Record attack outcomes and relevant causes" | `AttackResolved` (D10 — the outcome: hit + damage) + `ActionFailed{reason}` (D8 — the failure causes, explainable) + `PhysicalConditionChanged` (the damage's authoritative movement) + the ThreatState attack record (Q1-A). |

| Acceptance criterion | Where it lands |
|---|---|
| Threats can attack characters when conditions are satisfied | D1/D2/D3 — the `kAttack` objective (gated `canAttack`, fresh same-room belief) → the plan `[kAttack]` → the resolution → the damage. |
| Attacks require appropriate range and state | D1/D2 — the range is the same room (`kSameRoomAs` — belief at planning, truth at execution); the state is the preconditions (knows the target) + the condition gate (`actionPossibleNow`) + the completion re-check (the target live, in-room, condition-resolvable). |
| Damage modifies physical condition | D2 — `applyConditionDelta(kHealth, −damage)` — the single write path; clamped; the cause-agnostic event; no death (the clamp is the semantics — SIM-032's boundary). |
| Attack resolution is deterministic given the same inputs and random seed | D2/§4.3 — the seeded draw (the attack stream — the first production RNG consumer); the deterministic orderings (the merged walk, the resolution's fixed step order); the twin-world pin (§5.4). |
| Invalid attacks fail with an explainable reason | D2/D8 — every failure rides `ActionFailed`'s closed key (`kPreconditionFailed` / `kTargetUnavailable`); the fail bridge fires once — no silent retries. |

### 1.2 Gap analysis — what already ships

1. **The acting chain is agent-scoped** (SIM-043). Threats plan, execute
   and move through the merged walks; `kAttack` slots into the shipped
   pipeline — no widening work.
2. **The condition module is pre-wired for this ticket**: `kHealth` is
   "damaged by attacks (SIM-044)" (physical_condition.hpp); the mutation
   path is agent-scoped with clamped writes and the cause-agnostic
   `PhysicalConditionChanged`; the gate table (`kActionConditionGated`) is
   the declaration site for whether the kind is exerting; the file doc names
   SIM-044 as the first external caller and the owner of the collapse
   ruling (SIM-032 Q6 — D9 resolves it).
3. **The capability flags exist and are unread**: `canAttack` and
   `canRetreat` (threat.hpp) default false, "one per behaviour M4's tickets
   name" — the flags have been waiting for this ticket since SIM-039.
4. **The one-member-per-ticket doctrine on `ThreatProperties`** was
   exercised once (SIM-042's `objectives` member); `attack` is the next
   member (D6).
5. **ThreatState is the reserved drawer**: "future threat runtime state
   (SIM-044's attack records, SIM-045's concealment) lands here as its
   ticket demands" (threat.hpp) — the retreat trigger's landing zone
   (Q1-A).
6. **The event channels are ready and name this ticket**:
   `PhysicalConditionChanged` ("an attack's damage (SIM-044)"),
   `PsychologyChanged` ("(SIM-034/044) group influence or attack damage"),
   `RelationshipChanged` ("(SIM-044) attack-driven hostility") — all
   cause-agnostic by doctrine. SIM-033 and SIM-035's change maps both
   promise the producers at the resolution point, and the downstream
   consumers already ship: fear damps risk scoring (`kFearRiskDamping`,
   SIM-037), relationships feed the decision factors (SIM-037 —
   `kRelationshipHostilityWeight` et al.), fear propagates through the
   group (`updateGroupFear`, SIM-034). The producers are not inert.
7. **RandomService has no production consumers yet** (SIM-006). This
   ticket's hit check is the first — the stream-independence property and
   the "declare an inline constexpr key adjacent to the system that draws"
   convention apply verbatim (D2/§4.3).
8. **The planner's vocabulary reserved the position predicate**: "Missing
   on purpose: resource/item predicates (SIM-032/052 …), position/visibility
   predicates (if SIM-025's lens design needs them)" (action.hpp). The
   attack needs exactly one: same-room-as-target (D1).
9. **The generation machinery is SIM-042's shipped shape**: the rule table
   + premise dispatch + capability gates + the lowest-token tie-break —
   the attack rule mirrors `pursueTarget` (D3), including its `findCharacter`
   target gate (a threat attacking another threat is not authored).
10. **The scoring tables are indexed by `ObjectiveType`** (the per-type
    prior rows, `kExertingObjectiveTypes`, `kSocialObjectiveTypes` —
    completeness static_asserts fail the build at the add site): the new
    types need rows (D4). The scoring doc already anticipates retreat:
    "holding position and retreating from an area are not [exerting]".
11. **The docs promise the ticket**: threats.md's boundaries — "attacks
    (SIM-044), hiding (SIM-045) and retreat (SIM-044) are their own
    systems; this module ships the data they read, nothing more";
    CONTEXT.md's Health entry names SIM-044.

### 1.3 Out of scope

- **Death and the incapacitated lifecycle** — "no death at health 0 — 0
  means incapacitated" (SIM-032); the damage clamp is the semantics. The
  owner-death lifecycle bridge is SIM-068 (`purgeAgent`'s caller); the
  gap "health 0 forever, no recovery" is recorded for SIM-051 (§6).
- **Condition recovery** — SIM-051 (the health axis is the damage's
  inverse; the Q1-A freeze consequence for characters and threats alike).
- **Character attacks** — characters generate no attack objectives (no
  capability, no order produces the type) and the `kAttack` resolution
  fails closed for a non-threat attacker (D2). The vocabulary is
  kind-neutral; SIM-053's weapons bring character combat (§6).
- **Threat-versus-threat attacks** — the generation rule's target gate is
  `findCharacter` (SIM-042's liveness-gate posture extends: "a threat
  attacking another threat is not authored").
- **Hiding** — SIM-045 (`canHide` stays unread; SIM-042 D3.4's owner
  ruling stands).
- **A mid-route collapse mechanism** — D9 rules the gate is the semantics;
  no movement-system change, no new `MovementInterruptReason`.
- **Attack sounds/hearing** — SIM-048's propagation; **weapons** — SIM-053;
  **injuries/medical** — SIM-051; **archetype tuning** — SIM-063 (the
  authored config exists for it to tune).
- **Scenario/blueprint threat authoring** — SIM-046 (SIM-039 D3's "no
  threats slot" stands).

## 2. Decisions

### D1 — The attack joins the vocabulary: one action kind, one objective type, two predicates

The first vocabulary expansion since SIM-024/017, in the documented append
patterns (every table's completeness static_assert fails the build at the
add site if a step is missed):

- **`ActionKind::kAttack`** (appended before `kCount` — registry id 7).
  Parameter: `kEntity` — `EntityParameter` reused verbatim (the target);
  the struct's doc widens from "the agent to follow" to "the agent to follow
  or attack" (the SIM-017 D4 note extends — the upcast recipe is unchanged).
  The triangle's generative folds (`ActionParameterOf<kAttack>` =
  `EntityParameter`) enforce the wiring.
- **`ObjectiveType::kAttack`** (appended before `kCount`). Target kind:
  `kEntity` — `EntityTarget` reused (the kind set is unchanged; the
  bijection check holds — two types may share a target kind, the check is
  set-equality, not cardinality). Persistence: `kPersistent` (the pursuit
  family's posture — a committed intent to attack survives plan
  interruption; the persistence differential handles the rest).
- **`PredicateKind::kSameRoomAs{EntityId agent}`** — "the acting agent and
  the entity share a room". The position predicate action.hpp's file doc
  reserved. Two lenses, one declaration (the SIM-027 D6 shape): the
  planner's lens is **knowledge** (the target's believed room equals the
  simulated room — `findKnownEntity`; unknown entity → false, fail-closed —
  the information boundary is structural: the planner never reads another
  agent's authoritative position); the executor's lens is **authoritative**
  (`findAgent` on both — the rooms equal; either unresolvable → false).
  Grounds from `EntityParameter.entity` by the type-matching rule.
- **`PredicateKind::kAttacked{EntityId target}`** — "the acting agent has
  attacked the target entity". The planner-facing effect of `kAttack` (the
  goal the search reaches): `SimState` gains a struck-entity set (the doors
  map's pattern — the comparison/equality/hash updates travel with it).
  The authoritative lens answers **false, fail-closed**: no strike store
  exists (predicates are vocabulary, not truth — the file's own rule), and
  the authoritative trace of an attack is the event stream plus the
  condition state, not a predicate.
- **Declarations**: `kAttack` preconditions `{kKnowsAgent, kSameRoomAs}`,
  effects `{kAttacked, kAdd}`. The pair is explicit redundancy by design:
  `kSameRoomAs` subsumes `kKnowsAgent` in the planner's knowledge lens, but
  the executor's authoritative lens splits them (belief vs truth) —
  declaring both keeps each lens honest.
- **Estimates and policy**: duration `SimDuration{1}` (placeholder — the
  SIM-024 D5 posture; a swing takes a beat; the move-refinement obligation
  does not apply — the kind is not delegated); cost `1.0f`; interruption
  `kInterruptible` (the issue names interruption; an interrupted swing is
  *nothing* — unlike a half-opened door there is no inconsistent state to
  protect). Condition: `kActionConditionGated[kAttack] = true` (attacking
  is physical exertion — SIM-032 Q2's consistency: the exerting kinds are
  gated; a hurt or tired threat cannot attack; flagged for SIM-063) and
  `kActionConditionEffects[kAttack] = {kFatigue, +3}` (placeholder — the
  attacker tires; SIM-032's recorded split lands here: *"damage does not
  tire — fatigue is the exertion channel; that split is SIM-044's call"* —
  the target's damage is the resolution's, on a different agent and axis,
  not the effect table's).
- **`ActionFailureReason::kTargetUnavailable`** (appended — D8).

### D2 — Resolution: the completion point, re-checked, seeded

`kAttack` is a **timed kind** (the door kinds' shape): start records and
waits; completion at `elapsed ≥ duration` applies the validated effect.
The start pipeline is the shipped one verbatim — never satisfied; grounded
preconditions against authoritative state (`kKnowsAgent` — the agent's
belief; `kSameRoomAs` — the rooms equal); the condition gate
(`actionPossibleNow`); not delegated (no route); commit + `ActionStarted`.

The completion applies the **resolution block** — mirroring the door kinds'
validated-transition pattern (the start validates; the completion applies;
a completion-time rejection is the executor-precise failure — the
broken-door precedent):

1. **Re-check (authoritative)**: the target resolves as a live agent
   (`findAgent`) **with a `PhysicalCondition`** (`findPhysicalCondition`)
   and shares the attacker's room. Divergence → `finishFailed` with
   `kTargetUnavailable` — the world moved under the swing (the target left
   the room, died, or was never condition-resolvable; the component arm is
   belt-and-braces — every spawned kind carries one since SIM-043 Q1-A).
2. **Config**: `findThreatDefinition(attacker)` →
   `ThreatProperties.attack`. Unresolvable — a non-threat attacker (a
   character holds no attack objective and no order produces the type;
   hand-built only) → `finishFailed` with `kPreconditionFailed`
   (fail-closed; recorded).
3. **Hit check**: `world.random().stream(kAttackStreamKey).chance(accuracy)`
   — **the first production draw in the codebase**; the stream key is an
   `inline constexpr` adjacent to the executor (the SIM-006 convention).
   `chance()` degrades out-of-range values naturally (accuracy 0 → never
   hit; ≥ 1 → always; non-finite → miss — the fail-closed direction, the
   `RandomStream::chance` doc).
4. **Damage (hit)**: `applyConditionDelta(world, target, kHealth, -damage)`
   — the single write path (clamped; the cause-agnostic
   `PhysicalConditionChanged`, event-only-on-change — a hit on an
   incapacitated target at health 0 lands at the floor: **silent** —
   recorded: no death, the clamp is the semantics, SIM-032's boundary;
   recovery is SIM-051). The damage is clamped ≥ 0 at the arithmetic site
   (an attack never heals — the signed channel stays SIM-051's reserved
   recovery channel).
5. **Producers** (D5 — Q2-dependent): the character target only.
6. **Attack record** (D7 — Q1-dependent): the ThreatState
   pending-withdrawal record is set.
7. **`AttackResolved`** publishes (D10).
8. **`finishComplete`**: `ActionCompleted` →
   `applyActionConditionEffects[kAttack]` (the attacker's fatigue) → the
   plan bridge. The door precedent orders it: the resolution's writes
   precede `ActionCompleted` ("the completion is recorded, then its bodily
   consequence").

The resolution block is the executor's **only kind-aware site** — the
config read and the record write are threat content
(`findThreatDefinition`/`findThreat`); the rest of the executor stays
kind-neutral (SIM-043's purity, preserved outside the resolution).

### D3 — Generation: `kAttackTarget`, gated `canAttack`, priority above pursuit

- **`GenerationRuleId::kAttackTarget`** (appended — the documented pattern:
  rule value, table row, dispatch line, premise case; the completeness
  asserts fail the build at a missed step).
- **Row**: `{kAttack definition, priority 0.8f}` — above pursuit's 0.7 (a
  fresh attack target beats following — the signal-freshness ordering the
  table documents; placeholder, SIM-063 tunes).
- **Body** mirrors `pursueTarget`: the threat's own `KnowledgeBase` →
  `findCharacter` target gate (a threat attacking another threat is not
  authored — SIM-042's liveness-gate posture extends) → the fresh-belief
  gate (`kRoom`) → the same-room check → the lowest-token qualifier →
  `{kAttack definition, EntityTarget{token}, 0.8 × scale}`. Zero or one
  candidate; own knowledge only (SIM-041's consumer contract).
- **Premise** mirrors the body — with one recorded asymmetry: **the
  same-room check is in the premise** (the attack's validity is
  position-dependent — a candidate whose believed room has drifted from the
  agent's room is excluded at collection, no churn); pursuit's premise
  omits it deliberately (the pursuit goal — the believed room — stays
  meaningful across rooms; the objective drives the movement). Plus the
  `canAttack` re-check (the capability is part of the trigger).
- **Guard interaction**: none — the guard rule's negative trigger (no fresh
  belief) is unaffected (the attack requires a fresh belief).

### D4 — Scoring: the rows for the new types

The per-type tables are indexed by `ObjectiveType` (the completeness
asserts enforce the rows at the add site):

- `kDefaultEvaluationTerms.byType`: `kAttack` → `{benefit 0.8, risk 0.6,
  effort 0.5}` (valuable, risky, costly — the M2-placeholder posture,
  flagged, SIM-063 tunes); `kRetreat` → `{0.3, 0.1, 0.1}` if Q1-A (the
  safety posture — the `kAvoidArea` row's shape).
- `kExertingObjectiveTypes`: `kAttack` → `true` (exerting — consistent
  with the gate and the effect table); `kRetreat` → `false` if Q1-A (the
  safety goal — the doc's "holding position and retreating from an area are
  not" posture).
- `kSocialObjectiveTypes`: both `false`.

### D5 — The producers at the resolution point (→ owner ruling Q2)

SIM-033 and SIM-035's change maps both name this ticket: *"SIM-044 attacks
| Fear response at the attack resolution point"* and *"hostility at the
attack resolution point — the first automatic character-side producer"*.
The recorded design:

- **Fear**: `accumulateFear(world, CharacterId(target), signal)` — the
  signal is **the damage dealt** (damage-derived — the psychology scale's
  [0, 100] contract is damage's natural range; a unit conversion, no new
  constant; clamped to the channel contract at the arithmetic site —
  out-of-range signals are rejected by the channel, so the clamp protects
  the resolution, not the channel). A miss → signal 0 → the channel's
  silent no-op. The bravery/emotional-stability modulation is shipped
  (SIM-033). Downstream consumers are shipped: risk damping (SIM-037),
  group propagation (SIM-034).
- **Hostility**: `applyRelationshipDelta(holder = the attacked character,
  target = the attacker, kHostility, +kAttackHostilityDelta)` — an
  isolated placeholder constant (flagged; SIM-035's table: `kHostility` —
  "SIM-044 attacks").
- **Trust**: `applyRelationshipDelta(..., kTrust, −kAttackTrustLoss)` —
  SIM-035's table: `kTrust` — "SIM-044/045 attacks and detection" (an
  attack lowers reliance on the attacker). Isolated placeholder.
- **Fires at the resolution** (hit or miss — the attack occurred; the
  danger is perceived): fear scales with damage (silent on miss);
  hostility/trust are fixed placeholders. Recorded: the hit-only
  alternative is a SIM-063 tuning.
- **Character-guarded**: the producers are character-side
  (`PsychologyState`/`RelationshipMap` are character-family components); a
  non-character target (unreachable via generation — the rule's
  `findCharacter` gate) takes damage (the agent-scoped write path) and
  skips the producers (fail-closed degradation — the resolvers answer
  null).
- **No new events for the producers**: `PsychologyChanged` /
  `RelationshipChanged` are cause-agnostic ("the producer knows,
  diagnostics read the stream" — SIM-033/035's recorded posture; both
  name SIM-044 in their docs).
- **Recorded consequence**: the producers are not inert — an attacked
  character becomes afraid (risk-damped scoring), hostile and less trusting
  (SIM-037's relationship factors — `kRelationshipHostilityWeight` 0.40 is
  the largest weight in the table), and the fear spreads to the group
  (SIM-034). M3's psychology and relationship layers meet M4 for the
  first time.

### D6 — The attack config: `ThreatProperties.attack`

The one-member-per-ticket doctrine on `ThreatProperties` (exercised once —
SIM-042's `objectives`) lands its second member:

```cpp
struct ThreatAttackProperties {
  ConditionValue damage = 0;   ///< Health points removed per hit (0–100).
  float accuracy = 0.0f;       ///< Hit chance as a [0, 1] fraction.
};
```

- **Fail-closed defaults** (the `ThreatSenses` posture — "a threat that
  authors nothing does nothing"): damage 0 (a hit, no movement — the clamp
  makes it silent), accuracy 0 (never hits).
- `damage` is clamped ≥ 0 at the resolution's arithmetic site (an attack
  never heals; the negative delta stays SIM-051's reserved recovery
  channel).
- `accuracy` is a raw float — `chance()` degrades out-of-range and
  non-finite values naturally (fail-closed: miss). No validation factory
  (the `ThreatDefinition` precedent — plain data, fail-closed defaults).
- `ThreatCapabilities.canAttack` resolves: this ticket is its reader (the
  generation rule's gate — D3). The attribution docs update (threat.hpp +
  threats.md). `canRetreat` resolves with Q1-A.

### D7 — Retreat (→ owner ruling Q1): the recorded landing, the recommended semantics

The house record committed retreat here twice: SIM-043's Q2 ruling
("defer retreat whole to SIM-044 — trigger and action land together against
a real consumer") and the follow-up index ("retreat lands here whole";
`canRetreat`'s attribution comment resolves here). threat.hpp reserves the
landing zone: "future threat runtime state (SIM-044's attack records,
SIM-045's concealment) lands here as its ticket demands". The recommended
design, should the owner rule it in scope:

- **The record**: `ThreatState` gains a **pending-withdrawal** record —
  `{EntityId target; }`, set at each attack resolution (overwritten per
  resolution). It means "this threat owes a withdrawal for its most recent
  attack". (The drawer doc resolves.)
- **The rule**: `GenerationRuleId::kRetreatTarget` (appended) —
  `canRetreat` && the record present → the `kRetreat` objective
  (`EntityTarget` = the record's target — flee the one it attacked),
  priority 0.9 (above attack's 0.8 — hit-and-run: the threat attacks, then
  withdraws), persistence **`kTransient`** (the beat is transient: a failed
  plan abandons it — the leaf-room edge below resolves through the shipped
  kTransient dynamics rather than a stuck hold).
- **The consumption**: the record clears when the retreat objective
  commits (the selection-commit path — a kind-guarded ThreatState write,
  the decision loop's diagnostics kind-guard precedent shape). Recorded
  alternatives: window-based freshness (an isolated constant — *not*
  `kKnowledgeStaleDuration`'s 30 turns, which is the belief-retention
  window, not a withdrawal beat) or generation-time consumption (the rule
  clears it on producing the candidate — rejected: the withdrawal debt
  would be forgotten when the candidate loses selection). Commit-time
  consumption keeps the premise consistent (the record is present at
  generation and collection; consumed only at commit).
- **The goal**: the `kRetreat` goal mapping (planner-side, the exhaustive
  switch) — the destination is **the lowest-token navigation-adjacent room
  of the agent's current room that is not the target's believed room**
  (deterministic — the token order; the belief + nav reads the
  `kFollow`/`kInvestigate` mappings already make). Goal = `kInRoom` of that
  room. No destination (the leaf-room edge — the agent's only neighbour is
  the target's room) → `kNoPlan{kGoalUnsatisfiable}` (fail-closed, honest;
  the kTransient abandonment resolves the hold).
- **The execution**: `kMove` — shipped, **no new action kind**. The flight
  is one hop per objective; on arrival the objective completes.
- **Recorded consequences**: (1) the **engagement oscillation** — after
  the retreat completes, a still-fresh belief re-fires pursuit/search (the
  threat re-engages; the attack re-sets the record; the cycle repeats,
  bounded by the belief-staleness window and the priority/margin
  dynamics); (2) the destination is belief-based (the threat flees from
  where it *believes* the target is — belief-vs-truth holds structurally).
  SIM-063's archetypes and SIM-046's encounter work tune the dynamics (the
  priorities are placeholders); the oscillation is the encounter's raw
  material ("escape/hiding to interact" — SIM-046's AC).
- **If the owner rules attacks-only (Q1-B)**: retreat defers again — the
  record requires an explicit re-decision of SIM-043's Q2 ruling plus a
  ticket home (M4 has none after 044 — SIM-045 is concealment, SIM-046 is
  the encounter; SIM-046's "escape/hiding" work is the nearest landing
  spot). The `canRetreat` attribution stays open.

### D8 — The explainable-failure surface

- **`ActionFailureReason::kTargetUnavailable`** (appended — the enum has
  no sentinel or indexed table; the member appends at the end with its doc
  row).
- **The reason mapping**: start-time declared-precondition failures →
  `kPreconditionFailed` (the standard channel — stale belief, target in
  another room, ungroundable precondition); the gate refusal →
  `kPreconditionFailed` (SIM-032 Q8's posture — unchanged); the
  unresolvable config (non-threat attacker) → `kPreconditionFailed`
  (fail-closed); the completion-time re-check failure →
  `kTargetUnavailable` (the distinctive completion-time failure — the
  `kDoorTransitionRejected` precedent: a kind's completion-rejection gets
  its own reason).
- The AC "invalid attacks fail with an explainable reason": every failure
  rides `ActionFailed`'s closed key; `kTargetUnavailable` separates "the
  world moved under the swing" (the encounter fact SIM-046's trace reads)
  from body refusal and stale belief. SIM-032 Q8's "arrives only if
  diagnostics demand it" is met: the ticket's AC plus the encounter trace
  demand it.

### D9 — The mid-route collapse ruling (SIM-032 Q6 — the owner may overrule)

SIM-032 Q6 left collapse semantics to this ticket ("the first ticket that
produces mid-route degradation owns the collapse semantics"). The ruling:
**no collapse mechanism ships — the gate is the semantics.** The leg in
flight runs to completion (SIM-032 §3.7's mid-route ruling — *"finishing
the leg you are on while wounded makes sense; what fails is the next
attempt"*); the next boundary refuses exertion (health < 25 → gated kinds
refused — the rule is shipped, untouched).

- Rationale: SIM-032's own physical-coherence argument; the ownership
  boundary (the executor never cancels movement it does not provably own)
  stays intact; the movement system gains no condition awareness; no AC
  requires it.
- Recorded: health 0 = incapacitated (no death — SIM-032's boundary; the
  damage clamp is the semantics); an incapacitated character is gate-
  refused from exertion until SIM-051's recovery; the owner-death
  lifecycle bridge is SIM-068 (`purgeAgent`'s caller) — unchanged.
- The overrule path (recorded): ship collapse — a new
  `MovementInterruptReason` plus a condition-aware movement check — which
  crosses the ownership boundary SIM-032 deliberately avoided. The
  owner's call.

### D10 — `AttackResolved`: one new event type (the three-place change)

```cpp
struct AttackResolved {
  AgentId attacker;      ///< Who attacked (any agent kind; threat by
                         ///< generation — the upcast carries the kind).
  AgentId target;        ///< Who was attacked (character by generation).
  bool hit;              ///< The hit check's result.
  ConditionValue damage; ///< The resolved damage magnitude (≥ 0,
                         ///< pre-clamp — the actual health movement rides
                         ///< PhysicalConditionChanged, the authoritative
                         ///< record).
};
```

- The ticket's "record attack outcomes and relevant causes" made literal:
  the outcome (hit + damage) and the cause (failures ride
  `ActionFailed{reason}` — D8; the success intent is reconstructable via
  the plan/objective chain — the `ActionInstance` carries the objective and
  the plan events publish it).
- **Why not cause-agnostic-only**: no existing event carries the attack
  fact — `Action*` carries the actor, not the target;
  `PhysicalConditionChanged` carries the target, not the cause (its
  cause-agnosticism is doctrine). SIM-033/035's "no new event needed" was
  about the producers' *deltas* (their channels record them) — not the
  attack occurrence itself. SIM-040's `ThreatDetected` precedent: a domain
  occurrence gets its own record beside the generic channels.
- **Publish point**: after the resolution's writes (damage, producers,
  record — D2's order), before `finishComplete` (the door precedent: the
  world change precedes `ActionCompleted`). Misses publish too (`hit` =
  false, damage 0 — the attack resolved).
- The three places: the payload struct + the `AnyEvent` variant + the
  `kIsAnyEventAlternative` specialisation (fail-closed compile); the
  catalog-count pin updates. The variant grows 29 → 30.

## 3. Change map

Q1-dependent rows are marked; everything else lands under either ruling.

| File | Change |
|---|---|
| `docs/proposals/sim-044-threat-attacks.md` | **This document** — D1–D10 with the two owner rulings (Q1–Q2), the gap analysis, the change map, the test plan, the follow-up index. |
| `include/barricade/world/action.hpp` | `ActionKind::kAttack` (+ the `kAllActionKinds` row, the parameter-table row — `kEntity`, the `ActionParameterOf` specialisation, the triangle fold); the `EntityParameter` doc ("the agent to follow or attack"); `PredicateKind` `kSameRoomAs` + `kAttacked` (+ the payloads, traits, variant, folds); the `kAttack` declaration tables (preconditions/effects/estimates/cost/policy); `ActionFailureReason::kTargetUnavailable`; the file doc (the reserved-predicate note resolves; the kind counts). |
| `include/barricade/world/objective.hpp` | `ObjectiveType::kAttack` (+ `kRetreat` — Q1-A) (+ the `kAllObjectiveTypes` row, the `kObjectiveTargetKinds` row — the `kEntity` reuse, the bijection check holds). |
| `include/barricade/world/objective_generation.hpp`, `src/world/objective_generation.cpp` | `GenerationRuleId::kAttackTarget` (+ `kRetreatTarget` — Q1-A) (+ the `kAllGenerationRules` row, the `kGenerationRules` row, the premise cases — the same-room asymmetry recorded). |
| `include/barricade/world/threat_objectives.hpp`, `src/world/threat_objectives.cpp` | The `attackTarget` rule + its dispatch line (+ `retreatTarget` — Q1-A); the file doc (the rule count). |
| `include/barricade/world/goap_planner.hpp`, `src/world/goap_planner.cpp` | The goal-mapping cases `kAttack` (+ `kRetreat` — Q1-A: the destination policy); the `SimState` struck set (+ the comparison/equality/hash — the doors pattern); the `holdsSim` arms (`kSameRoomAs` — the knowledge lens; `kAttacked` — the struck set); the effect-application arm (`+kAttacked`); the lens-table doc. |
| `include/barricade/world/predicate_eval.hpp`, `src/world/predicate_eval.cpp` | The `groundPredicate` arms (EntityParameter: `kSameRoomAs`, `kAttacked`); the `holdsPredicate` arms (`kSameRoomAs` — authoritative, `findAgent` both; `kAttacked` — fail-closed false, documented); the predicate-table doc. |
| `include/barricade/world/physical_condition.hpp`, `src/world/physical_condition.cpp` | The `kActionConditionGated[kAttack]` row (true); the `kActionConditionEffects[kAttack]` row (+3 fatigue — isolated, flagged); the file doc (the damage producer — SIM-044 is the first external caller; the "SIM-044 owns" collapse note resolves per D9; the gate-table note). |
| `include/barricade/world/threat.hpp`, `src/world/threat.cpp` | `ThreatProperties.attack` (`ThreatAttackProperties` — the one-member-per-ticket doctrine, second exercise); the ThreatState pending-withdrawal record (Q1-A); the `ThreatCapabilities` doc (`canAttack`/`canRetreat` resolve); the "drawer" doc resolves (the attack records land); the `findThreatDefinition` doc (the SIM-044 consumer ships). |
| `include/barricade/world/action_executor.hpp`, `src/world/action_executor.cpp` | The per-kind contract table (the `kAttack` row — the header's D7 table and the source's); `isSatisfied` (never satisfied); the `tryCompleteTimed` resolution branch + the resolution helper (anonymous namespace: the re-check, the config, the draw, the damage, the producers, the record, the event); `kAttackStreamKey` (inline constexpr adjacent to the executor — the SIM-006 convention); the `kTargetUnavailable` failure path; the kind-aware-site doc (the resolution is the only one). |
| `include/barricade/world/events.hpp` | `AttackResolved` (+ the `AnyEvent` variant + the `kIsAnyEventAlternative` specialisation — the three places); the per-field docs (the `AgentId` kinds); the cause-agnostic notes. |
| `include/barricade/world/objective_scoring.hpp` | The `kDefaultEvaluationTerms.byType` rows (`kAttack` + `kRetreat` — Q1-A); the `kExertingObjectiveTypes` entries; the `kSocialObjectiveTypes` entries; the docs. |
| `include/barricade/world/psychology.hpp` | The producer-question doc resolves (SIM-044 wires `accumulateFear` at the resolution — no code change here; the channel is the same). |
| `include/barricade/world/relationship.hpp` | The producer-question doc resolves (hostility/trust at the resolution — no code change; the write path is the same). |
| `tests/test_threat_attacks.cpp`, `tests/CMakeLists.txt` | **New suite** `[threat-attacks]` — §5's cases, named seed. |
| Existing test files (actions, planner, predicate-eval, plan-manager, decision-loop, objectives generation/candidates/manager, scoring, physical-condition, threats, sim-session) | Mechanical pins for the enlarged tables/enum counts and the catalog-count pin; character behaviour pinned bit-identical (the full suite is the gate). |
| `tools/blueprint_editor/src/sim_session.cpp`, `tools/blueprint_editor/src/app.cpp` | Revisited only if the editor enumerates `ActionKind`/`ObjectiveType` (the labels gain the new members — mechanical; the GUI target is gated off here — correct-by-construction, the SIM-043 posture; the editor spawns characters only — attacks are unreachable). |
| `docs/systems/actions.md` | The vocabulary (+`kAttack` row), the predicates section (+`kSameRoomAs`/`kAttacked`), the "deliberately absent" section (the position-predicate reservation resolves; the resource predicates stay absent), the determinism note (the stream). |
| `docs/systems/action-execution.md` | The per-kind contract (+`kAttack`), the resolution (the completion point, the re-check, the seeded draw), the failure reasons (+`kTargetUnavailable`), the kind-aware-site note. |
| `docs/systems/objectives.md` | The rule table (+`kAttackTarget` — the priority ordering, the premise asymmetry), the goal mapping (+`kAttack` — the knowledge gate), the scoring rows, the "deliberately absent" update (the retreat/hide status per Q1). |
| `docs/systems/threats.md` | The capabilities table (`canAttack` resolves — the generation gate; `canRetreat` per Q1), the component-set note (the attack record — Q1-A), the "Planning and movement" section gains the attacks beat, the boundaries resolve ("attacks (SIM-044) … are their own systems" → they land here). |
| `docs/systems/physical-condition.md` | The mutation path (+SIM-044 — the first external caller; the damaging delta; the negative-channel reservation resolves), the gate table (+`kAttack` row), the collapse ruling (D9 — the gate is the semantics), the "SIM-044 owns" notes resolve. |
| `docs/systems/psychology.md` | The producer question resolves (attacks wire the automatic producer — the damage-derived signal; the magnitude-ruling interaction recorded). |
| `docs/systems/relationships.md` | The producer question resolves (hostility/trust at the resolution — the placeholders flagged). |
| `docs/systems/event-system.md` | The catalog (+`AttackResolved` — the three places; the count pin). |
| `docs/systems/planning.md` | The goal mapping (+`kAttack` — the knowledge gate; +`kRetreat` — Q1-A: the destination policy), the new predicates (the two lenses), the `SimState` struck set. |
| `docs/systems/decision-loop.md` | Verified no change expected (the generic chain — the attack objective rides the shipped selection/reconciliation); a docs note if the threat unit-of-work prose enumerates the behaviours. |
| `CONTEXT.md` | The **Action** entry (+attack — and +retreat if Q1-A), the **Objective** entry (+attack — +retreat), the new **Attack** term (the resolution + the damage + the record — the domain vocabulary), the **Health** entry verified (already names SIM-044). |
| `include/barricade/world/simulation.hpp` | **No new system** — the canonical order stays ten; the per-system docs note the resolution's placement (the order list's prose). |

## 4. Contracts

### 4.1 The vocabulary delta (the complete surface change)

| Surface | Before | After |
|---|---|---|
| `ActionKind` | 6 kinds (move, openDoor, closeDoor, wait, follow, stop) | 7 (+`kAttack` — registry id 7) |
| `ObjectiveType` | 5 types | 7 (+`kAttack`; +`kRetreat` — Q1-A) |
| `PredicateKind` | 6 predicates | 8 (+`kSameRoomAs`, +`kAttacked`) |
| `GenerationRuleId` | 5 rules | 7 (+`kAttackTarget`; +`kRetreatTarget` — Q1-A) |
| `ActionFailureReason` | 4 reasons | 5 (+`kTargetUnavailable`) |
| Event types (`AnyEvent`) | 29 | 30 (+`AttackResolved`) |
| `ThreatProperties` | attributes, capabilities, senses, objectives | +`attack` (`ThreatAttackProperties`) |
| `ThreatState` | kind marker + definition reference | +the pending-withdrawal record (Q1-A) |

### 4.2 A threat's attack turn (the canonical order, end to end)

1. **Perception** (shipped): the threat observes the character in its room
   (vision — the authored sense); the `ObservationMade` handler fills the
   belief (`kRoom`, fresh).
2. **Generation** (SIM-042's walk): `attackTarget` fires — fresh belief,
   same room, live character, `canAttack` → the `kAttack` candidate (0.8 ×
   scale); `pursueTarget` also fires (0.7); the guard rule stands down (a
   fresh belief exists).
3. **Collection** (SIM-021): the premises hold (the same-room premise —
   D3's asymmetry); both candidates enter the evaluation set.
4. **Scoring and selection** (SIM-022/023/037): the attack's priority
   leads; the attack commits (the hysteresis/margin dynamics are shipped);
   the pursuit candidate stays in the pool (the runner-up).
5. **Planning** (SIM-025): the `kAttack` goal mapping — the knowledge gate
   (the target is known — the mapping consulted the belief), goal
   `kAttacked{target}`; the search grounds `kAttack(target)`: the
   preconditions hold in the simulated state (`kKnowsAgent` — the belief;
   `kSameRoomAs` — the believed room equals the simulated room), the effect
   `+kAttacked` satisfies the goal → the plan `[kAttack]`.
6. **Execution** (SIM-027): the start pipeline — the grounded
   preconditions against authoritative state (the belief holds; the rooms
   are equal), the condition gate (`actionPossibleNow` — the threat's
   health/fatigue permit), the commit (`ActionStarted`), the duration
   runs; the completion applies the resolution block (D2): the re-check,
   the config, the seeded draw, the damage, the producers, the record,
   `AttackResolved`, `ActionCompleted`, the attacker's fatigue, the plan
   bridge.
7. **Reconciliation** (SIM-028): the plan completed → the objective
   completes (the progress reaches 1.0 — the shipped completion path); the
   next turn's generation re-fires what the beliefs now want (the pursuit
   runner-up, the search on a stale belief, the guard with nothing fresher,
   or — Q1-A — the retreat beat on the pending-withdrawal record).

### 4.3 Determinism

- **The attack stream** (SIM-006): one draw per resolution
  (`chance(accuracy)`), from the stream the executor's
  `kAttackStreamKey` names. The stream-independence property: the attack's
  draws never affect any other stream (today there are none — trivially
  true; the property is what makes future systems safe). The seed script:
  (master seed, the resolution order — the merged walk's token order, the
  per-resolution draw sequence).
- **The orderings**: the merged agent walks (SIM-043 — the explicit
  ascending token sort) fix the resolution order across attackers; the
  resolution block's step order is fixed (D2); the generation walk's order
  is shipped.
- **The pins**: twin worlds + the same seed → bit-identical hit/miss
  sequences, condition values, and event digests (§5.4); the golden-draw
  pin follows the SIM-006 posture (the raw `next()` stream pinned with
  golden vectors; the distributions tested by range and frequency —
  `uniform`'s implementation-definedness note).

### 4.4 Fail-safe and fail-closed

- The resolution's re-check: an invalid, stale or foreign target token, a
  destroyed target, an out-of-room target, a target without a
  `PhysicalCondition` → `kTargetUnavailable` (the world moved; the swing
  misses).
- The config: a non-threat attacker (hand-built — unreachable via
  generation) → `kPreconditionFailed` (fail-closed; recorded).
- The damage: clamped ≥ 0 at the arithmetic site (an attack never heals);
  the write path clamps to [0, 100] and publishes event-only-on-change (an
  incapacitated target: silent).
- The draw: accuracy 0/non-finite → miss (the `chance` degradation — the
  fail-closed direction).
- The producers: a non-character target skips them (the resolvers answer
  null — the degradation, not a failure); the fear signal is clamped to
  the channel's [0, 100] contract.
- The retreat (Q1-A): no destination (the leaf-room edge) →
  `kNoPlan{kGoalUnsatisfiable}` (fail-closed, honest); the kTransient
  abandonment resolves the hold.
- The vocabulary: every new table row and enum member is completeness-
  asserted at the add site (the generative folds fail the build on a
  half-wired kind); the event's three places fail closed (the trait
  specialisation).

## 5. Test plan

Suite `tests/test_threat_attacks.cpp`, tag `[threat-attacks]`, named seed
(the SIM-042/043 fixture pattern — authored definitions; door-connected
rooms for the movement cases): a **full** threat (vision + hearing,
`canAttack` (+ `canRetreat` — Q1-A), authored attributes) and **variant**
definitions for the gates; a character fixture with authored attributes
(for the producer modulation pins). Two harness shapes, as each case needs:
**end-to-end** (the full recipe — `installKnowledge` +
`installActionExecutor` + `installDecisionLoop` +
`installSimulationSystems`, `SimHarness` stepping) for the composed
behaviours, and **handler-level/unit-level** composition for the pins.

1. **End-to-end attack (AC1)** — a character perceived in the threat's room
   → the `kAttack` objective commits (0.8 beats pursuit's 0.7 — the
   selection pin) → the plan `[kAttack]` engages → `ActionStarted` → the
   duration elapses → the resolution: the target's health drops
   (`PhysicalConditionChanged`), `AttackResolved` publishes (`hit` = true),
   `ActionCompleted` → the objective completes (the plan bridge); the
   character chain is bit-identical to its pre-ticket behaviour (the
   additive regression pin, at suite level — the full suite green is the
   global form).
2. **Range and state (AC2)** — three failure shapes: (a) start-time — the
   believed room has drifted (the target moved rooms) → the declared
   `kSameRoomAs` fails authoritatively → `ActionFailed{kPreconditionFailed}`;
   (b) completion-time — the target leaves the room mid-swing → the
   re-check fails → `ActionFailed{kTargetUnavailable}`; (c) the gate — the
   threat's fatigue at/above 90 (or health below 25) →
   `actionPossibleNow` refuses → `ActionFailed{kPreconditionFailed}` (the
   mid-route bite, threat-side). The plan breaks at each boundary (the
   fail bridge — the persistence differential: the kPersistent objective is
   reconsiderable).
3. **Damage modifies condition (AC3)** — the health delta lands (clamped;
   event-only-on-change); an incapacitated target (health 0): the silent
   clamp (no event — the name is a promise that something changed); the
   attacker's fatigue rises (+3, strength-scaled — the effect table); a
   hand-built target without the component: the re-check fails closed
   (`kTargetUnavailable` — the belt-and-braces pin).
4. **Determinism (AC4)** — twin worlds + the same seed → bit-identical
   hit/miss sequences, condition values and event digests; the golden-draw
   pin (the SIM-006 posture — the raw stream; the distributions by range
   and frequency); the merged-walk order with two attackers (tokens
   interleaved — the serialisation order is the token order).
5. **Explainable failures (AC5)** — each invalid case publishes its
   closed-key reason (start-time `kPreconditionFailed` — the stale belief /
   unresolvable target; completion-time `kTargetUnavailable`; the gate; the
   non-threat attacker — hand-built: `kPreconditionFailed`, fail-closed);
   no silent retries (the fail bridge fires once).
6. **The capability gate** — `canAttack` off → no candidate, no churn (the
   premise exclusion — the collection-level pin, the SIM-042 m1 pattern);
   the `canAttack`-on/target-off matrix.
7. **The producers (Q2-A)** — the attacked character: fear rises (the
   damage-derived signal; the bravery modulation — an authored bravery pins
   the effective delta), hostility up + trust down (the placeholder
   deltas — the `RelationshipChanged` events); the miss: fear silent (0 →
   the no-op), hostility/trust still move (the recorded semantics); the
   character guard (the non-character-target degradation — pinned at the
   level reachable, recorded structurally otherwise).
8. **Retreat (Q1-A)** — the trigger: the attack resolution sets the record;
   the rule fires (`canRetreat` — 0.9 beats attack's 0.8: hit-and-run —
   attack, then withdraw); the destination determinism (the lowest-token
   adjacent room away from the believed target room — the twin-world pin);
   the flight executes (`kMove` — the shipped chain); the consumption (the
   record clears at commit — the next turn holds no retreat candidate); the
   leaf-room edge (no destination → `kNoPlan` — the kTransient abandonment
   — the hold does not stick); the oscillation pinned honestly as the
   mechanism (the belief-fresh re-engage — recorded, not tuned).
9. **The scoring-table consistency** — the new rows finite and in-range
   (the compile guard; the suite pins the actual values and the weight sum
   — the existing scoring-suite pattern).
10. **The event catalog** — `AttackResolved`'s three places (the variant +
    the trait — the compile pin); the digest includes it; the stream-order
    pin (the resolution's writes → `AttackResolved` → `ActionCompleted`).
11. **Character-chain regression** — bit-identical (the additions are
    additive — the vocabulary grows, character behaviour does not change;
    the diagnostics store records characters only — unchanged).
12. **Destroy integrity** — destroying the target mid-swing: the
    completion-time re-check fails closed (`kTargetUnavailable`);
    destroying the attacker mid-swing: the record sweeps
    (`sweepDeadRecords` — shipped), the holdings go invisible, the plan
    orphans are reclaimed (the SIM-043 §5.11 pattern, threat-side).

**Gate**: the full suite green before and after — baseline **755 cases /
272,564 assertions** (SIM-043 §8.4); this ticket adds the
`[threat-attacks]` suite.

## 6. Follow-ups (ticket-indexed)

- **SIM-045** — `canHide` unchanged (the concealment contest — SIM-042
  D3.4's owner ruling stands); the retreat/hide interaction (a retreating
  threat + concealment) is SIM-045's seam if the owner wants it.
- **SIM-046** — the encounter: the `AttackResolved` feed for the trace (the
  outcome + cause made literal); the retreat-dynamics tuning (the
  oscillation — the encounter's raw material); the fear-magnitude-ruling
  interaction (the detection side still pending — SIM-040 D9).
- **SIM-051** — recovery (the health axis — the damage's inverse; the Q1-A
  freeze consequence for characters and threats alike); the
  incapacitation/death lifecycle — **flagged**: no M4+ ticket owns "health
  0 forever" (SIM-032: no death; SIM-068: the owner-death bridge) — the
  gap is recorded for the owner.
- **SIM-053** — weapons: character combat — the attack config
  generalises (`ThreatProperties.attack` is threat-only; characters get
  their own config — the landing zone recorded); the `kAttack` vocabulary
  is kind-neutral (the resolution's kind-aware site is the extension
  point).
- **SIM-063** — the archetypes: the attack tuning (damage/accuracy/
  fatigue/placeholders — all isolated and flagged), the retreat dynamics
  (the priorities, the destination policy), the scoring rows.
- **SIM-066** — the threat diagnostics: the attack record feeds the
  why-log (the SIM-043 D5 note — the store-key generalisation stays an
  alternative).
- **SIM-068** — the owner-death lifecycle bridge (`purgeAgent`'s caller) —
  unchanged; the attack does not kill (no death — SIM-032's boundary).
- **The fear-magnitude ruling** — the detection side stays pending
  (SIM-040 §6 → the psychology-side ticket or SIM-046); the attack side
  ships damage-derived (Q2-A) — the ruling may revisit both (recorded).
- **The determinism-hardening pass** (SIM-042 m6) — the attack stream
  joins the multi-run/pool/bit-level refinements.

## 7. Open questions (for the owner)

- **Q1 (D7) — retreat scope.** **Ship retreat whole in SIM-044**
  (recommended: the house record committed to it twice — SIM-043's Q2
  ruling ("defer retreat whole to SIM-044 — trigger and action land
  together against a real consumer") and the follow-up index ("retreat
  lands here whole"); the trigger (the attack record) exists only once
  attacks land; M4 has no later ticket home — SIM-045 is concealment,
  SIM-046 is the encounter) with the recommended semantics (the
  pending-withdrawal record on `ThreatState`; the `kRetreat` objective —
  `kTransient`; the commit-time consumption; the deterministic
  destination; priority 0.9), or **attacks only** (requires an explicit
  re-decision of SIM-043's Q2 ruling plus a ticket home for retreat —
  SIM-046's "escape/hiding" work is the nearest landing spot; the
  `canRetreat` attribution stays open).
- **Q2 (D5) — the producers.** **Ship the fear + hostility/trust producers
  at the resolution point with the recorded placeholders** (recommended:
  SIM-033/035's change maps both name "SIM-044's attacks" at the
  resolution point; the downstream consumers ship — risk damping, SIM-037's
  relationship factors, SIM-034's group propagation — the producers are not
  inert; the first-consumer rule applied exactly as SIM-032 applied it to
  authored starting condition; the placeholder posture is the house pattern
  — `kMinHealthForAction` shipped as a tuning target before any ruling),
  or **defer both** (recorded — the promises stay open; the fear magnitude
  stays pending — but note hostility has no pending ruling: SIM-035 shipped
  and named SIM-044; deferring it needs its own rationale).

## 8. Implementation record

### 8.1 Files as built

The change map (§3) landed as specified, with the deviations §8.2 records and
the findings §8.3 flags for the owner. The load-bearing pieces:

- **The action vocabulary** (`action.hpp`): `ActionKind::kAttack` (registry
  id 7, appended before `kCount`), the `kSameRoomAs` + `kAttacked`
  `PredicateKind`s, `ActionFailureReason::kTargetUnavailable`, and the
  `kAttack` declaration — preconditions `{kKnowsAgent, kSameRoomAs}`, effect
  `{+kAttacked}`, duration 1, cost 1.0, `kInterruptible`. The generative
  completeness static_asserts fail the build at the add site.
- **The objective vocabulary** (`objective.hpp`): `ObjectiveType::kAttack`
  (persistent, priority 0.8) + `kRetreat` (transient, priority 0.9), the
  distinct `AttackTarget`/`RetreatTarget` payloads (both
  `ObjectiveTargetKind::kEntity`), and the target-kind bijection relaxed to
  the coverage check `kObjectiveKindsCovered` (§8.2 item 1).
- **The event** (`events.hpp`): `AttackResolved{AgentId attacker; AgentId
  target; bool hit; ConditionValue damage;}` — the 30th event, in all three
  places (the struct, the `kIsAnyEventAlternative` trait, the `AnyEvent`
  variant 29 → 30).
- **The condition tables** (`physical_condition.hpp`):
  `kActionConditionGated[kAttack] = true` (the gate IS the semantics — D9
  ruled out a collapse mechanism) and
  `kActionConditionEffects[kAttack] = {{kFatigue, 3}}`.
- **The scoring rows** (`objective_scoring.hpp`):
  `kDefaultEvaluationTerms.byType` kAttack `{0.8, 0.6, 0.5}` / kRetreat
  `{0.3, 0.1, 0.1}`; `kExertingObjectiveTypes` kAttack `true` / kRetreat
  `false`; `kSocialObjectiveTypes` both `false`.
- **The threat surface** (`threat.hpp`): `ThreatAttackProperties{damage,
  accuracy}` (fail-closed `0` / `0.0f` defaults), `ThreatProperties.attack`
  (the one-member-per-ticket doctrine's second exercise),
  `ThreatCapabilities::canAttack` / `canRetreat` resolved (readers named),
  and `ThreatState.retreatFrom` — the pending-withdrawal record.
- **The predicates** (`predicate_eval.cpp`): `kSameRoomAs` grounded (the
  knowledge lens) and authoritative (both-sides `findAgent`); `kAttacked`
  fail-closed `false` in the authoritative lens ("predicates are vocabulary,
  not truth").
- **The planner** (`goap_planner.cpp`): the `SimState.struck` set + ordering,
  the `holdsSim` knowledge-lens arms, `applyEffects` `+kAttacked`, and the
  `kAttack` / `kRetreat` goal mappings (the attack reuses the `followEntity`
  slot — §8.2 item 3; the retreat's destination is the lowest-RoomId
  nav-adjacent room ≠ the believed target room, leaf-edge `kNoPlan`).
- **The objective instances** (`objective_instance.cpp`): the
  `validityOfTarget` arms for `AttackTarget` / `RetreatTarget` (mirroring
  `EntityTarget`).
- **The generation rules** (`objective_generation.hpp` / `.cpp`,
  `threat_objectives.hpp` / `.cpp`): `GenerationRuleId::kAttackTarget`
  (priority 0.8) + `kRetreatTarget` (priority 0.9) with their premises (the
  attack: a live non-self character + `canAttack` + a fresh same-room belief;
  the retreat: `canRetreat` + the record present + a live character), and the
  `attackTarget` / `retreatTarget` producers (ascending token walk,
  lowest-token qualifier, the preference scale).
- **The attack resolution** (`action_executor.hpp` / `.cpp`): `resolveAttack`
  — the executor's kind-aware site — in the D2 fixed order (authoritative
  re-check → config → the seeded hit check → damage → producers → retreat
  record → `AttackResolved` → `ActionCompleted`). The codebase's first
  production RNG draw (`kAttackStreamKey = 0x0444A77C5`,
  `world.random().stream(key).chance(p)`); the placeholder hostility/trust
  deltas (`kAttackHostilityDelta`, `kAttackTrustLoss`) at the resolution
  (§8.3 Finding 1).
- **The retreat consumption** (`decision_loop.cpp`): the `ObjectiveStarted`
  subscription that clears `ThreatState.retreatFrom` when a `kRetreat`
  objective commits — kind-guarded, type-guarded, match-guarded, covering
  every commit path via `startObjective` (§8.2 item 2).
- **Tests**: the new `[threat-attacks]` suite (`tests/test_threat_attacks.cpp`,
  12 cases / 665 assertions, named seed `0x044E4ADED`, the golden hit-sequence
  draw `"111100011100"` pinned) + the pin updates in `test_action_definitions`,
  `test_goap_planner`, `test_objective_definitions`, `test_objective_generation`,
  `test_objective_scoring`, `test_objective_selection`, `test_world_state`
  (the enum-count pins 5 → 7, the bijection → coverage pin, the scoring
  `targetFor` switch).
- **Docs**: the §3 change map's doc rows — `actions.md`, `action-execution.md`,
  `objectives.md`, `threats.md`, `physical-condition.md`, `event-system.md`,
  `psychology.md`, `relationships.md`, `planning.md`, `decision-loop.md`,
  `CONTEXT.md` (the new **Attack** term), plus `randomness.md` (the
  per-system stream-key convention's first production consumer).

### 8.2 Deviations and ripples

1. **The target-kind bijection does not hold — the payloads are distinct
   (§3's D1 claim was wrong).** §3 predicted `EntityTarget` reuse with "the
   bijection check holds." It does not: the shipped `kObjectiveKindsBijective`
   forbids two types sharing a target kind, and `std::get<EntityTarget>` would
   be ambiguous with two types mapped to it. The implementation ships distinct
   `AttackTarget` / `RetreatTarget` payloads (both `ObjectiveTargetKind::kEntity`,
   so the kind-level contract is unchanged) and relaxes the bijection to the
   coverage check `kObjectiveKindsCovered`. This is the correct minimum; the
   ticket reviewer confirmed it.
2. **Retreat consumption is an `ObjectiveStarted` subscription, not an inline
   commit-time clear.** §3 specified "commit-time consumption." The
   implementation consumes the record via an `ObjectiveStarted` subscription in
   the decision loop — the one hook that covers every commit path (all of them
   route through `startObjective`). The handler is kind-guarded
   (`try_get<ThreatState>`), type-guarded (`kRetreat`), and match-guarded
   (clears only when `retreatFrom == retreat->entity`), so a stale record or a
   different threat's record is left untouched.
3. **The planner's entity slot is shared by `kFollow` and `kAttack`.** The
   attack goal reuses the `followEntity` / `followBelievedRoom` slots (the
   assumption record) rather than adding parallel fields. A kind the goal does
   not consume still grounds but never enters the optimal plan (its branch is
   strictly costlier with no goal progress) — the planner comments record this.
4. **The `pooled != nullptr` pin guards a normal answer, not a miss.** The
   review flagged the optional pool lookup as "a universal claim guarded by an
   optional." The literal fix (`REQUIRE(pooled != nullptr)`) fails the suite:
   `generateThreatObjectives` erases the owner's pool entry at run start and
   the commit step re-adds only on `kSlotsFull`, so `nullptr` is the normal
   post-run answer. The implementation instead hard-pins owner liveness
   (`REQUIRE(findThreat(...) != nullptr)`) so the guarded walk cannot pass on a
   wrong-reason (dead-owner) miss, and hard-pins "delivered means stored" on
   the churn check.
5. **An include comment lost its tag to stay ≤80.** The suggested
   `// applyRelationshipDelta (SIM-044)` is 81 chars at the fixed comment
   column; the tag was dropped (`// applyRelationshipDelta` — the include path
   names the API) rather than mangling the text.

### 8.3 Findings and owner decision points

Three findings emerged from the implementation and review. None was fixed
unilaterally — each is an owner decision:

1. **The hostility/trust producers are inert (Q2-A is a third delivered).**
   Q2-A ruled "ship the fear + hostility/trust producers." Fear ships and
   fires (the damage-derived signal, bravery-modulated). But the hostility and
   trust deltas (`applyRelationshipDelta`) fail closed: SIM-039's
   character-only kind guard requires BOTH endpoints to carry a
   `CharacterState`, and a threat attacker has none — so those two placeholder
   deltas can never write under the shipped domain. They are wired (the
   recorded SIM-053 landing zone for character-on-character combat) but inert
   until SIM-039 widens its guard. **Owner decision:** extend the SIM-039
   guard now, or formally defer hostility/trust with SIM-053. The docs
   (`relationships.md`, `psychology.md`) record the honest status: an attacked
   character becomes afraid, not yet hostile/distrustful.
2. **The retreat never executes under sustained attack.** The mechanism is
   whole end to end (the record is set at each resolution → the rule fires on
   `canRetreat` + the record → the deterministic destination → `kMove`
   execution → the record consumed at commit → the leaf-room `kNoPlan`). But
   the shipped six-factor scoring favors a fresh attack candidate over the
   retreat's 0.9 priority every cycle, so the "hit-and-run" (attack, then
   withdraw) does not compose while the victim is attackable; the retreat
   executes once attack candidates stop (belief staleness / the victim gone).
   The priority rows + scoring rows are flagged placeholders. **Owner
   decision:** acknowledge the SIM-046/063 tuning deferral, or retune now.
3. **The Case-1 selection margin.** §5.1's "0.8 beats 0.7 → `kAttack` commits
   as incumbent" is not what the shipped terms produce first-pass: the attack's
   utility total (0.59) beats the pursuit's (0.55), but the 0.04 advantage does
   not exceed the 0.05 switch margin (SIM-023's hysteresis) → `kRetainPrimary`
   first pass; the attack wins the next pass once the pursuit's satisfied goal
   ends it. The same SIM-046/063 tuning family.

A fourth item is deferred, not a decision: **the editor labels** (`app.cpp`'s
`ActionKind` / `ObjectiveType` formatters would gain the new members). The
`blueprint_editor` GUI target is GLFW-gated and unverifiable in this
environment; the editor spawns characters only (attacks unreachable), so the
labels are correct-by-construction — the SIM-043 posture. **Product decision**
if the editor ever surfaces attack labels.

### 8.4 Review rounds

Two independent reviews ran on the implementation:

- **Ticket conformance** — all five acceptance criteria met; the implementation
  conforms with the §8.2 deviations; mergeable once the §8.3 items are
  dispositioned.
- **Code quality / safety** — no CRITICAL or MAJOR code-quality defects;
  verified the `resolveAttack` order, the determinism (the single stream key,
  the golden draw), the `ObjectiveStarted` hook's coverage of every commit
  path, and the test suite's meaningfulness.

The reviews surfaced the items below (all applied + verified):

- **Two compiler warnings.** `threat.cpp`'s `ThreatState{definition}` was
  missing the second member (`-Wmissing-field-initializers` → explicit
  `EntityId{}`); `test_objective_scoring.cpp`'s `targetFor` switch was missing
  the `kAttack` / `kRetreat` cases (`-Wswitch` → added).
- **Comment accuracy.** The `+∞` accuracy "fail-closed: miss" claim was false
  for `+∞` (`chance(+∞)` always hits) — the comments now state the contract's
  actual degradation (NaN/negatives miss; ≥ 1 always hits; the author owns the
  `[0, 1]` range), no clamp added (D6: no validation factory). The planner's
  "non-follow goals produce no candidates" + the follow-slot docs (the slot is
  now shared with the attack); the executor's "only kind-aware site" (reworded
  to "the kind-aware site the ticket adds, the only reader of threat content");
  and the hit-and-run claims in the generation table + the retreat doc (the
  §8.3 Finding-2 tension noted, mirroring the test header).
- **The 80-column violations.** The 14 over-length lines the diff added (include
  comments, the contract-table kAttack row, the duration row, the test pins)
  rewrapped to ≤80; the rescan is empty.
- **The small test/diagnostic/comment items.** The pin strength (adapted —
  §8.2 item 4); `engageAttackPlan`'s `totalCost` set to the step sum; the
  `ObjectiveStarted` hook's delivery-timing dependency recorded in a comment.
- **The docs.** The §3 change map's doc rows (the 12 files in §8.1), with the
  §8.3 findings documented honestly.
- **The §4.1 table's arithmetic.** The `ObjectiveType` + `GenerationRuleId`
  rows claimed "5 → 6"; both enums gain two members (5 → 7). Corrected.

Noted as follow-ups, not fixed here: a miss-path record pin would complete the
resolution semantics; the `events.hpp` comment alignment; and the §8.3 findings'
tuning (SIM-039 / SIM-046 / SIM-063).

### 8.5 Verification

- `barricade_core` and `barricade_tests` build clean — the only warnings are
  the four pre-existing `-Wmissing-designated-field-initializers` in
  `test_sim_session.cpp` (an untouched file; they predate SIM-044).
- Full suite green: **767 test cases / 273,433 assertions** — up from the
  SIM-043 baseline of 755 cases / 272,564 assertions (+12 cases / +869
  assertions). The new `[threat-attacks]` suite contributes 12 cases / 665
  assertions; the character and other suites are untouched and green — no
  regressions.
- `./tests/barricade_tests "[threat-attacks]"` — 12 cases / 665 assertions,
  all green. The golden hit-sequence draw `"111100011100"` (seed
  `0x044E4ADED`, stream key `kAttackStreamKey`) is pinned, so the first
  production RNG draw is deterministic and recorded.