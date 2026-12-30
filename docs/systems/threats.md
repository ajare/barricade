# Threats

SIM-039 (M4 — Threat AI) introduces the first agent kind beside characters:
the authored threat *type* and its runtime state — where threats are, what
kind they are, and the controlled operations that move them (see
[CONTEXT.md](../../CONTEXT.md) for the Agent term: "an entity that acts in
the built environment: a character or a threat"). Threats are agents
**without duplication**: they ride the infrastructure SIM-010 built for
characters ([characters.md](characters.md)) — the same catalog, the same id
domain, the same location component, the same resolver signatures. The
design proposal is
[sim-039-threat-definitions.md](../proposals/sim-039-threat-definitions.md).

## The idea

A **threat** is an entity (SIM-002 scope rule: characters, threats and
world objects are entt entities). Its runtime state is inert data — the
kind pair is two components (the spawn carries more: the M1
infrastructure set plus the per-ticket additions, tabulated below):

- **`AgentState`** — the shared location state of every agent: the room it
  occupies (`RoomId`) and its world-space position (`Vec2`). For threats
  this component is **standalone** — attached directly to the entity — the
  shape `findAgent`'s contract reserved for future agent kinds ("for future
  agent kinds that carry a standalone `AgentState` component, that component
  directly"). Characters compose it inside `CharacterState`; threats carry
  it beside `ThreatState`. Kind-agnostic systems read every agent's
  location through `findAgent` with no kind check.
- **`ThreatState`** — the threat-specific part: the reference to the
  immutable definition (`AgentDefinitionId`), plus (SIM-044) the
  **pending-withdrawal record** (`retreatFrom` — the entity this threat owes
  a withdrawal for; set at each attack resolution, consumed when a
  `kRetreat` objective commits; invalid = no withdrawal owed). The
  component's *presence* is
  the kind marker (`try_get<ThreatState>` answers "is a threat") — the
  codebase's replacement for type hierarchies. The drawer's reservation
  note ("future threat runtime state — SIM-045's concealment — lands
  here") is **spent elsewhere**: SIM-045's symmetry ruling (Q2-A) made
  concealment agent-family state, so it landed in its own shared
  component (`ConcealmentState` —
  [perception.md](perception.md)'s gate reads it kind-agnostically), not
  in the drawer. `ThreatState` stays the threat-specific drawer (the
  retreat record's shape).

Identity is **not** a field: the entity token minted by `EntityRegistry` is
the identity. There is deliberately **no threat class hierarchy** — the
ticket's "avoid one hard-coded subclass per monster archetype": variety is
authored data, and the systems that read it (SIM-040…045) branch on the
data, never on a type.

## Definitions: the AgentCatalog

Threat *types* are authored data, never entities, and they live in the
**same catalog** as character types:

- **`ThreatDefinition`** — immutable value: a diagnostic `name` (describes
  the type, not the instance; duplicates allowed) and `ThreatProperties`:
  - `attributes` — the SIM-030 `AttributeSet`, reused verbatim
    ([attributes.md](attributes.md)): validate-once, neutral-until-authored.
    This is what lets `findAttributeSet`/`attributeFractionsOf` resolve
    both agent kinds through one signature — fear, modifiers and every
    other attribute consumer treat threats and characters alike with no
    threat-specific branch.
  - `capabilities` — `ThreatCapabilities`: five explicit `bool`s, all
    default-false, one per behaviour M4's tickets name — `canAttack`
    (SIM-044 — resolved there: the `kAttackTarget` generation rule is the
    reader), `canHide` (SIM-045 — resolved there: the `kHideSelf` lurk
    rule is the reader, the last dormant flag retired), `canRetreat`
    (SIM-044 — resolved there,
    Q1-A: the `kRetreatTarget` generation rule is the reader; the trigger
    is the pending-withdrawal record the attack resolution sets;
    SIM-042 declined the retreat rule — no knowledge input exists yet — and
    SIM-043's Q2 ruling deferred the whole behaviour to SIM-044, both
    spent),
    `canSearch` (SIM-042/043 — SIM-042 ships the generation rule's
    reader), `canGuard` (SIM-042 — the generation rule's reader; the
    action side is SIM-043). Default-false is the fail-closed direction
    (a threat that can do nothing until authored); the flags are
    *permissions, never obligations* — a system reading an unset flag
    degrades, it does not fail.
  - `senses` — `ThreatSenses`: vision/hearing booleans + ranges. **Read by
    `spawnThreat` since SIM-040** (proposal D6): a sense is wired into the
    runtime `Senses` component iff its flag is true and its range is finite
    and positive — the mapping is fail-closed at the authoring boundary,
    and a threat that authors nothing detects nothing. Vision feeds the
    `kSameRoom` rule's base range; hearing is the `kHearing` kind's radius
    (same-room, no sightline). No geometry validation is needed: the
    same-room rules bound the domain (SIM-040 D7).
  - `objectives` — `ThreatObjectivePreferences` (SIM-042): the
    behaviour-configuration member the one-member-per-ticket doctrine (the
    `CharacterProperties` precedent: the struct gains exactly one member per
    content type, when its ticket lands) deferred until SIM-042 made the
    preference shape known. One multiplicative priority scale per objective
    type (default: neutral `1.0`), read by the threat generation rules
    (threat_objectives.cpp) — the knob SIM-063's archetypes tune.
  - `attack` — `ThreatAttackProperties` (SIM-044): the one-member-per-ticket
    doctrine's **second exercise** (after SIM-042's `objectives`):
    `damage` (health points removed per hit, 0–100; default 0) and
    `accuracy` (hit chance as a [0, 1] fraction; default 0.0) — the
    fail-closed defaults of the `ThreatSenses` posture ("a threat that
    authors nothing does nothing": a hit, no movement; never hits). Read at
    the attack resolution through `findThreatDefinition`
    ([action-execution.md](action-execution.md)); `damage` is clamped ≥ 0
    at the resolution's arithmetic site (an attack never heals — the signed
    channel stays SIM-051's reserved recovery channel); `accuracy` degrades
    through `RandomStream::chance`'s contract (non-finite and negative
    values miss; ≥ 1 always hits — authors own the [0, 1] range). Plain
    data, no validation factory (the `ThreatDefinition` precedent).
- **`AgentCatalog`** — shared with characters
  ([characters.md](characters.md)): `add<Def>` issues an
  `AgentDefinitionId` from 1 across **both** definition types (one id
  space, sequential issuance); `get<Def>` answers `nullptr` on unknown id
  **or type mismatch**. The variant gained `ThreatDefinition` with the
  one-line change SIM-010 promised — and the type safety pays for itself:
  `spawnThreat` on a character definition id (and vice versa) is a rejected
  `get`, structural, not coded.

There is no validation factory on `ThreatDefinition` (the
`CharacterDefinition` doctrine): its only fallible content — the attribute
set — is validate-once itself; capabilities and senses are plain data with
fail-closed defaults.

## The definition/runtime split

Identical to characters: `ThreatDefinition` is immutable authored data that
lives only in the catalog; runtime state stores an `AgentDefinitionId`
**by value** — never definition data, never a pointer into the catalog. Two
threats spawned from the same definition share one catalog entry; mutating
runtime state can never touch the definition, and the invariant is
structural. Definitions outlive instances: destroying a threat removes its
components, the catalog entry is untouched.

## Controlled operations

Free functions taking `WorldState&` (SIM-003 access contract), mirroring
the character set operation-for-operation:

- **`spawnThreat(world, definition, room, position, out)`** — validate-first
  (the definition must exist **as a `ThreatDefinition`**; the room must be
  registered; the position must lie **strictly inside** the room ring — the
  same `pointInPolygon` invariant, applied as a module-private rule per the
  movement.cpp precedent). A failed validation changes nothing: no entity
  minted, no `EntityCreated` event, no slot leaked. On success the spawn
  component set attaches through the `enttRegistry()` seam.
- **`findThreat(world, id)`** — the `ThreatState`, or `nullptr` for invalid,
  stale, foreign or garbage tokens and for live entities without a
  `ThreatState` (never throws, never UB — the `findCharacter` safety
  posture). The threat's **location** is not here: `findAgent` resolves it.
- **`setThreatLocation(world, id, room, position)`** — the `setLocation`
  analogue: the only mutation path for a threat's `AgentState`; validates
  exactly as `spawnThreat` (definition irrelevant), swaps room and position
  **atomically**, preserves the strict-interior invariant. The kind guard
  runs both ways: a token whose entity lacks a `ThreatState` is rejected —
  including a raw `ThreatId` value pointing at a character entity (a
  character moves through `setLocation`).

## The spawn component set

A threat spawns with the agent infrastructure M4 consumes, following the
always-present-never-detached discipline of the character spawn:

| Component | At spawn | Purpose |
|---|---|---|
| `ThreatState` | ✅ | kind marker + definition reference + the pending-withdrawal record (`retreatFrom`, SIM-044 — invalid at spawn; set at each attack resolution) |
| `AgentState` | ✅ | standalone location (the `findAgent` reserved shape) |
| `MovementState` | ✅ | idle (SIM-012 R1); **SIM-043 drives threat movement** (the merged movement walk reaches it through the agent-scoped `findMovement`/`startMovement`) |
| `Senses` | ✅ | mapped from the authored `ThreatSenses` at spawn (SIM-040 D6 — fail-closed per sense; empty when nothing is authored; always attached, never detached) |
| `ConcealmentState` | ✅ | **SIM-045** — binary hidden state, default NOT hidden (spawning is not hiding); attached at spawn, never detached (the `Senses`/`MovementState` precedent — threat.cpp:123); kind-agnostic like every component in the family (characters attach it too — character.cpp:91). Moved only by the documented write sites: the `kHide` completion sets it; the three reveal paths clear it (movement's crossing, a landed attack, a successful search) |
| `KnowledgeBase` | ✅ | empty at spawn (SIM-014); the shipped M1 pipeline fills it as the threat observes (*Perceptually live from spawn*, below); SIM-041's content is read-side — `recentHearings` surfaces the threat's heard disturbances from the log, with no new storage (SIM-041 D1/D2) |
| `PhysicalCondition` | ✅ | **healthy at spawn (SIM-043 Q1-A)** — the condition gate's landing: `spawnThreat` attaches `PhysicalCondition::healthy()`, and the agent-scoped `applyConditionDelta`/`applyActionConditionEffects` (widened `CharacterId`→`AgentId`) now reach it, so a threat tires from moving (+fatigue per `kMove`/`kFollow`, strength-scaled) and the gate refuses gated kinds at fatigue ≥ 90. SIM-044 extends the exertion set with the strike (+3 fatigue per `kAttack`; a hurt body is gate-refused from attacking). No recovery until SIM-051. |

The remaining character-family runtime components are **deliberately absent**:

- **`PsychologyState`** — fear is character-side (SIM-033); threat retreat
  is behaviour (SIM-044), not emotion. The fail-closed resolver answers null.
- **`RelationshipMap`** — `applyRelationshipDelta`'s holder guard is
  `CharacterState`-only; unreachable for threats without a module change no
  M4 ticket asks for. The fail-closed resolver answers null.
- **`PersonalityState`** — threats carry no personality; `findPersonalityDefinition`
  answers null (the correct answer, not a gap).

`PhysicalCondition` was the exception that SIM-043 closed: SIM-039 left it
absent (the module's write path was character-kind-guarded and no M4 ticket
then required a condition-carrying threat — the named revisit was SIM-044).
Q1-A ruled the other way — the condition gate is one rule, and widening the
acting chain to `AgentId` (SIM-043's whole point) makes the threat's fatigue
fall out of the existing effect path rather than a threat-specific branch.

**Perceptually live from spawn.** The shipped M1 perception and knowledge
systems are component-based, not kind-based: `updatePerception` collects
every `Senses` holder, and the `ObservationMade` handler writes every
`KnowledgeBase` holder. A threat whose authored senses wired a capability
(SIM-040) is therefore an observer through the existing pipeline from
spawn — observations flow into its `KnowledgeBase`, and a threat that
detects a character also emits `ThreatDetected` (the recognition channel;
SIM-040 D8). The `Observation` record shape was built with threats in
mind: its observer/observed are `EntityId`s that "survive threats and
world objects without change". Detection remains detection on its own — what
SIM-043 added is the *acting* half: the decision loop, movement and the
action executor now walk every agent kind, so a threat's generated
objectives are selected, planned and executed (see *Planning and movement
(SIM-043)*, below). SIM-039's original "same-room observer from day one"
consequence is now authored-driven: a threat that authors no senses observes
nothing (the fail-closed half of the mapping).

## Resolvers: one signature, both kinds

The SIM-010 resolver contracts promised "SIM-039's threats resolve through
the same signature — no signature change", and SIM-039 delivered exactly
that:

| Resolver | Threat resolution | Change |
|---|---|---|
| `findAgent` | the standalone `AgentState` | **none** — the reserved arm was already live |
| `findAttributeSet` / `attributeFractionsOf` | `ThreatState` → catalog → `properties.attributes` | the promised state arm |
| `findSenses` | the component | none (component-based) |
| `findThreatDefinition` | `ThreatState` → catalog → the `ThreatDefinition` (SIM-042 — the `findPersonalityDefinition` precedent, resolving the definition the generation rules read) | the SIM-042 addition |
| `findPersonalityDefinition` | `nullptr` — threats carry no personality | none — the correct answer, not a gap |
| `findPhysicalCondition` | the **healthy** condition (SIM-043 Q1-A — `spawnThreat` attaches it; the resolver guard widened `CharacterState`→`findAgent`) | the SIM-043 change |
| psychology / relationship | `nullptr` — fail-closed | none |

## Objective generation (SIM-042; extended by SIM-044 and SIM-045)

SIM-042 makes threats the first agent kind beside characters to *generate*
objectives. The generation module (`threat_objectives.cpp`) reads this
module's authored data — the capability gates (`canSearch`, `canGuard`,
since SIM-044 `canAttack`/`canRetreat`, since SIM-045 `canHide`) and the
`ThreatObjectivePreferences` priority scales — through
`findThreatDefinition`, plus the threat's own `AgentState`,
`KnowledgeBase`, (since SIM-044) its own `ThreatState` (the
pending-withdrawal record) and (since SIM-045) its own
`ConcealmentState` (the lurk rule's own-state gate); it produces `kFollow`
(pursue), `kInvestigate` (investigate a heard disturbance, or search a
last-known position), `kStay` (guard), `kAttack` (strike), `kRetreat`
(withdraw), `kSearchArea` (search a hidden character believed here) and
`kHide` (lurk) candidates that commit through the shared objective manager
(owner domain `AgentId`). The full rule table, the pursue-vs-search room discriminator,
the retreat trigger and the preference arithmetic live in
[objectives.md](objectives.md); this module
ships the **data** they read and the **resolver** that reaches it. (SIM-042
left committed threat objectives inert — no consumer read a threat holding
yet; SIM-043 wires the threat decision chain, below.)

## Planning and movement (SIM-043)

SIM-043 is a **domain completion**, not new behaviour: the acting chain —
objective selection, GOAP planning, action execution and movement — was
widened from `CharacterId` to `AgentId`, so threats run the *same* decision
pipeline as characters through the *same* systems. No new canonical system
(the order stays ten), no new `ActionKind`, no new event type. `CharacterId`
and `ThreatId` call sites compile unchanged by implicit upcast to `AgentId`
/ `EntityId` (SIM-001 static polymorphism; no downcast exists).

What ships, in terms of this module's data:

- **The merged walk.** The systems that used to walk `liveCharacters`
  (movement, the action executor, the decision loop) now collect **both**
  `registry.view<CharacterState>()` and `registry.view<ThreatState>()` into
  one `std::vector<AgentId>`, `std::sort`ed into global ascending token order
  — door crossings serialise across kinds, and the determinism argument is
  unchanged (the token order is the total order).
- **The behaviours, zero new machinery.** Each is a data-driven
  composition of the existing rules and actions:
  - *pursuit* — `kPursueTarget` → `kFollow` on a character believed in the
    threat's room. The planner's `kFollow` goal is the believed room, so a
    same-room pursuit is already satisfied → an **empty plan that completes
    immediately** (the threat is already with the target); real movement is
    the search case below.
  - *search* — `kSearchLastKnown` (gated `canSearch`) → `kInvestigate` at
    the believed `lastKnownPosition`; the planner resolves the containing
    room and plans a `kMove`, so the threat **walks to the room it believes
    the character was in**. Belief-vs-truth holds structurally: the plan
    targets the believed room, never the authoritative position.
  - *investigate* — `kInvestigateDisturbance` → `kInvestigate` at a heard
    point (the hearing rule), same `kMove` composition.
  - *guard* — `kGuardLocation` (gated `canGuard`) → `kStay` → an empty plan
    (the two-turn commit-then-complete cycle).
  - **Retreat landed with SIM-044** (Q1-A — `canRetreat` resolved there;
    the no-stub doctrine's wait is over: the trigger is the attack
    resolution's pending-withdrawal record, which only exists once attacks
    exist).
  - **Hide landed with SIM-045** — the deferral this list once carried
    ("`canHide` stays unread") is spent: the `kHideSelf` lurk rule is its
    consumer (below), and the concealment state landed in its own shared
    component, not the `ThreatState` drawer (Q2-A's symmetry — above).
- **The condition gate (Q1-A).** Because `spawnThreat` attaches a healthy
  `PhysicalCondition` and the effect path is agent-scoped, a threat tires
  from moving (+3 fatigue per `kMove`/`kFollow`, strength-scaled) and the
  single gate rule refuses gated kinds at fatigue ≥ 90 (~30 move actions).
  No recovery until SIM-051. This is the existing rule and the existing
  thresholds — the ticket widened the guard, it did not touch the rule.
- **Diagnostics stay character-keyed.** SIM-042 D6 stands (the first-consumer
  rule): a threat's unit of work runs selection + reconciliation **unrecorded**
  in the decision diagnostics store. SIM-066 is the named ticket if a threat
  why-log demand lands.

The proposal is
[sim-043-threat-planning-and-movement.md](../proposals/sim-043-threat-planning-and-movement.md)
(decisions D1–D8, the change map, the §8 implementation record).

## Attacks (SIM-044; scoring retuned by SIM-104)

SIM-044 is the ticket that makes the simulation dangerous: threats attack
characters through explicit, testable actions. Like SIM-043 it ships **no
new canonical system** (the order stays ten) and no new subsystem — the
attack rides the shipped chain end to end: generation (`kAttackTarget`,
gated `canAttack`) → scoring/selection → planning (the `kAttack`/
`kRetreat` goal mappings) → execution (`kAttack`, the executor's timed
kind) → resolution (the executor's kind-aware completion site) → damage
(SIM-032's single write path). What ships, in terms of this module's data:

- **The attack config** — `ThreatProperties.attack`
  (`ThreatAttackProperties`: damage, accuracy — the one-member-per-ticket
  doctrine's second exercise; fail-closed defaults: a threat that authors
  nothing deals no damage and never hits). The resolution reads it through
  `findThreatDefinition` — this module's resolver, now with a second
  reader beside the generation rules.
- **The capabilities resolved** — `canAttack` (the `kAttackTarget`
  generation rule's gate) and `canRetreat` (the `kRetreatTarget` rule's
  gate, Q1-A). Both had been waiting since SIM-039; both default false, so
  an unauthored threat still does nothing.
- **The retreat record** — `ThreatState.retreatFrom`, the drawer's first
  landing: set at each attack resolution (overwritten per resolution — the
  most recent attack wins), consumed when a `kRetreat` objective commits
  (the decision loop's `ObjectiveStarted` subscription —
  [decision-loop.md](decision-loop.md)). The flight itself is `kMove` —
  shipped, no new action kind.
- **The resolution** — the executor's fixed-order block (re-check →
  config → the seeded hit check, the codebase's first production RNG draw
  → damage → the producers → the retreat record → `AttackResolved` →
  `ActionCompleted`); the full contract lives in
  [action-execution.md](action-execution.md). A non-threat attacker fails
  closed (`kPreconditionFailed` — unreachable via generation; the
  generation rule's `findCharacter` target gate means a threat attacking
  another threat is not authored).

**The composition tension — RESOLVED by SIM-104 (SIM-044 Finding 2).**
The retreat mechanism is whole end to end — record set at resolution →
the rule fires on `canRetreat` + the record → the deterministic
destination (the lowest-`RoomId` navigation-adjacent room of the agent's
current room that is not the believed target's room — belief-vs-truth
holds) → `kMove` execution → the record consumed at commit → the leaf-room
edge (`kNoPlan`; the `kTransient` abandonment resolves the hold) — but
SIM-044's shipped scoring favored a fresh attack candidate over the
retreat every cycle, so the "hit-and-run" (attack, then withdraw) did not
compose while the victim is attackable. **SIM-104 retunes the arithmetic**
— the `kAttackTarget` priority to 0.9, the `kRetreatTarget` priority to
1.0, and the `kRetreat` scoring row to `{1.0, 0.9, 0.7}` — **and it now
composes**: at the turn after an attack resolves the retreat candidate
(utility 0.755, secondary slot) clears the re-committed attack primary
(0.67) + the 0.05 margin, so selection promotes the retreat and the
threat withdraws; re-engagement still cycles (after the withdrawal the
same-room premise dies; a re-acquired victim regrows an attack candidate).
The retune is safe by gating — a `kRetreat` candidate exists ONLY after
an attack resolution sets the record, so no attack means no retreat at
any table values — and it is arithmetic on existing factors (no new RNG
draws, no new stream keys). The row is high-valued because every factor
contributes positively: under attack, withdrawal is the highest-stakes,
most valuable goal. SIM-063 still owns the final tuning pass; the rows
and priorities remain tunable. (The same family owned the attack-vs-
pursuit selection margin — Finding 3 — which the same retune fixes: the
fresh attack's 0.62 clears the pursuit primary's 0.55 + margin,
committing first-pass. Full story: [objectives.md](objectives.md),
*Threat generation*.)

**The producers (Q2-A).** The resolution fires the psychology/relationship
producers on a character target: fear (damage-derived signal,
bravery-modulated) **ships and fires**; the hostility/trust deltas **fire
too** — SIM-103 widened `applyRelationshipDelta`'s target guard to any
live agent (`findAgent`), resolving Finding 1's inertness (see
[psychology.md](psychology.md) and
[relationships.md](relationships.md)). An attacked character becomes
AFRAID (risk-damped scoring, group propagation) **and**
hostile/distrustful toward the threat (hostility +5, trust −5 clamped —
a no-op at the 0 floor on a neutral victim).

The proposal is
[sim-044-threat-attacks.md](../proposals/sim-044-threat-attacks.md)
(decisions D1–D10, the owner rulings Q1-A/Q2-A, the change map, the test
plan, the follow-up index).

## Hiding and detection (SIM-045)

SIM-045 is the ticket that makes the simulation **uncertain**: threats and
characters contest concealment and searching. Like SIM-043/044 it ships
**no new canonical system** (the order stays ten) — the contest rides the
shipped chain: perception's vision gate skips the concealed
([perception.md](perception.md)), generation produces the search and lurk
beats, and the executor's `kSearch` completion runs the seeded detection
contest ([action-execution.md](action-execution.md)). What ships, in terms
of this module's data:

- **The lurk rule** — `kHideSelf` (threat_objectives.cpp:437): `kHide`
  when nothing fresher wants the threat. Trigger: `canHide` (the reserved
  capability's consumer, SIM-039 — "The threat may conceal itself
  (SIM-045)") + **no fresh character belief** (the guard rule's negative
  trigger mirrored — pursue/investigate/search/attack own every fresher
  case) + the threat's **own** concealment not hidden (`findConcealment`
  — already-hidden threats produce nothing; no churn). Priority **0.35**
  (above guard's 0.3 — the ambush posture: a canHide threat with nothing
  fresher lurks instead of standing); the objective is `kHide` with
  `HideTarget{}`, **transient** (the `kRetreat` precedent — a failed plan
  abandons the beat). This is Q2-A's enabled consumer — SIM-063's ambush
  archetype.
- **The search-hidden rule** — `kSearchHidden` (threat_objectives.cpp:373):
  `kSearchArea` at the believed position when the character is believed
  **here** but has gone **unseen**. Trigger: `canSearch` + a fresh `kRoom`
  belief about a live character + the believed room == the threat's own
  room + the target's `lastObserved` (knowledge.hpp) **older than
  `kSearchSightGap`** (`SimDuration{2}` — threat_objectives.hpp:132; the
  isolated placeholder SIM-063 tunes). The unobserved-gap gate is
  **load-bearing**: it is what keeps pursue/attack owning the visible case
  — the rule fires only when the character has been present-but-unseen
  long enough to be worth combing the room for. Priority **0.8** (above
  pursue's 0.7 — searching beats pursuing churn; below attack's 0.9 — the
  blind swing owns the fresh-belief case); the objective is `kSearchArea`
  with `SearchAreaTarget{lastKnownPosition}`, **persistent** (the
  `kSearchLastKnown` precedent — a committed search intent survives plan
  interruption). **Belief-only** (the knowledge consumer contract —
  [knowledge.md](knowledge.md): the rule reads the threat's own
  `KnowledgeBase`; `findAgent` never as a target's location).
- **The search-vs-hidden contest** — the `kSearch` completion's
  resolution block (`resolveSearch` — the `resolveAttack` template, the
  executor's second kind-aware site): the contenders are the **concealed
  agents in the searcher's room** (authoritative re-reads — resolution-time
  truth, not AI detection), **one per resolution** (the lowest token — a
  success reveals it, so later searches contest the next); the contest
  chance is the searcher's awareness × the contender's stealth × the
  contender's agility (centred multipliers on `kSearchBaseChance` 0.5,
  weight 0.3 each — all flagged placeholders, SIM-063 tunes); **one seeded
  draw** on `kSearchStreamKey` (the codebase's second production RNG
  consumer — drawn **only when a concealed contender exists**); success
  reveals the contender and publishes an `ObservationMade` with
  **graded confidence** (= the clamped contest probability — the field's
  first grader; the field was flat 1.0 since SIM-013); every outcome
  publishes `SearchResolved` with a closed reason key
  (`kFound`/`kNoConcealed`/`kMissed` — the explainability AC made
  literal). **No `ThreatDetected` rides out** (recognition stays
  perception's — SIM-040 D8); the fear-wiring seam ("someone is looking
  for me") is recorded for SIM-046, not shipped. The full contract lives
  in [action-execution.md](action-execution.md).
- **The retreat/hide seam (SIM-044 left it open) — what shipped.** A
  landed attack **reveals the victim** (the hit's concealment clears at
  the damage write — action_executor.cpp:379-391); a miss leaves
  concealment intact. The reveal is **victim-only**: attacking *while*
  hidden does **not** reveal the attacker — the **stealthy strike**
  (documented asymmetry: an attack is a noise/visibility event and the
  noise half has no model — SIM-048's orbit; inventing attacker-reveal
  now would ship a speculative noise consequence the ticket refuses).
  Concealment is **symmetric** (Q2-A): one `ConcealmentState`, kind-agnostic
  — threats hide through the same component and the same vision gate as
  characters; a search contest can run threat-on-character by generation,
  and the gate itself makes no kind check.
- **The composition arithmetic** — search's 0.8 is the
  composition-verification value (the proposal's 0.75 placeholder lost the
  uncommitted frame by 0.01 — the six-factor arithmetic does not carry a
  0.05 priority gap: pursue's higher risk/effort row out-scores search's
  lower row; 0.8 clears it — 0.455 vs 0.450). The honest margin finding:
  in the **committed** frame search cannot *switch* from a held pursuit
  primary at any priority; the pipeline composes via **promote-after-churn**
  (pursuit's 1 s `kFollow` completes → search promotes → the contest
  resolves within ~2 turns). SIM-063 owns the final tuning. Full story:
  [objectives.md](objectives.md), *Threat generation*.

The proposal is
[sim-045-hiding-and-detection.md](../proposals/sim-045-hiding-and-detection.md)
(decisions D1–D12, the owner rulings Q1–Q5, the change map, the follow-up
index).

## Determinism

The catalog is shared and ordered: one id space, ascending issuance, ordered
iteration (no hash order, no pointer values). Spawning is a pure function of
(catalog, blueprint, arguments): the same operation sequence on two worlds
produces the same tokens, components and events. The kind guards and the
validate-first battery are order-independent reads.

## Boundaries

- **Behaviour is not here.** Perception ships as the module's data +
  SIM-040's system-side wiring (authored `ThreatSenses` → runtime
  `Senses`, `kHearing`, the `ThreatDetected` emitter —
  [perception.md](perception.md)); knowledge content landed with SIM-041
  on the knowledge layer — `recentHearings` and the staleness lifecycle,
  no new threat-side storage ([knowledge.md](knowledge.md)); objective
  generation landed with SIM-042 on the **generation** layer
  ([objectives.md](objectives.md)) — this module ships the data it reads
  (capabilities, preference scales) and the resolver (`findThreatDefinition`);
  planning and movement driving landed with SIM-043 as a **domain
  completion** of the acting chain (above — no new threat-side system, the
  shared systems widened to `AgentId`); attacks and retreat landed with
  SIM-044 on the shared chain (above — no new threat-side system; this
  module ships the data the shipped readers consume: `canAttack`/
  `canRetreat` read by the generation rules, `ThreatProperties.attack`
  read by the executor's resolution, `ThreatState.retreatFrom` set and
  consumed across the resolution/commit); hiding and detection landed
  with SIM-045 the same way (above — no new threat-side system; this
  module ships `canHide`'s consumer — the `kHideSelf` lurk rule — and
  the spawn attach of the shared `ConcealmentState`; the contest itself
  is perception's gate and the executor's resolution block).
- **No scenario/blueprint authoring yet.** SIM-038's D3 ("No threats slot")
  reserved nothing for threats in the scenario format — they enter as new
  executable constructs, and the fail-closed loader covers the interim.
  Authoring arrives with SIM-046's encounter (or a format-extension ticket).
- **Movement is generalised, location mutation is not.** SIM-043 made the
  movement *system* agent-scoped (the merged walk drives `startMovement` /
  `findMovement` for both kinds, dispatching the position write to
  `setLocation` or `setThreatLocation` by kind). But `setLocation` and
  `setThreatLocation` remain the two kind-guarded mutation paths — the
  generalisation is in the walk and the query, not a single kind-agnostic
  setter.
- **State types are inert data.** No method runs the simulation; spawning,
  location mutation and queries are free functions taking `WorldState&`.

## References

- Proposal: [sim-039-threat-definitions.md](../proposals/sim-039-threat-definitions.md)
  (decisions D1–D10, the change map, the follow-up index).
- Proposal (SIM-042 — threat objectives): [sim-042-threat-objectives.md](../proposals/sim-042-threat-objectives.md).
- Proposal (SIM-043 — threat planning & movement): [sim-043-threat-planning-and-movement.md](../proposals/sim-043-threat-planning-and-movement.md).
- Proposal (SIM-044 — attacks): [sim-044-threat-attacks.md](../proposals/sim-044-threat-attacks.md).
- Proposal (SIM-045 — hiding & detection): [sim-045-hiding-and-detection.md](../proposals/sim-045-hiding-and-detection.md).
- Shared infrastructure: [characters.md](characters.md),
  [attributes.md](attributes.md), [entity-system.md](entity-system.md),
  [movement.md](movement.md), [perception.md](perception.md),
  [knowledge.md](knowledge.md), [objectives.md](objectives.md),
  [action-execution.md](action-execution.md).
- Code: `include/barricade/world/threat.hpp` (the contracts),
  `src/world/threat.cpp`, `src/world/character.cpp` (the resolver arms),
  `include/barricade/world/threat_objectives.hpp`,
  `src/world/threat_objectives.cpp`,
  `include/barricade/world/concealment.hpp` + `src/world/concealment.cpp`
  (the SIM-045 component), `tests/test_threats.cpp`,
  `tests/test_threat_objectives.cpp`, `tests/test_threat_planning.cpp`,
  `tests/test_threat_attacks.cpp`.