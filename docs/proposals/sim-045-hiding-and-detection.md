# SIM-045 — Implement hiding and detection interactions (proposal)

| | |
|---|---|
| **Ticket** | [#45 — SIM-045: Implement hiding and detection interactions](https://github.com/ajare/barricade/issues/45) |
| **Milestone** | M4 — Threat AI |
| **Difficulty** | `hard` | **Priority** | `medium` |
| **Depends on** | SIM-040 ✅ (#40 — committed (`399d4da`), threat perception), SIM-043 ✅ (#43 — committed (`d1deada`), threat planning and movement), SIM-036 ✅ (#36 — committed (`7b88b20`), attribute modifiers) — all three blockers closed |
| **Unblocks** | SIM-046 (#46, complete survival encounter — the M4 deliverable), SIM-063 (#63, threat archetypes) |
| **Status** | **Implemented** — owner agreed Q1–Q5 as recommended (2026-12-30); §8 records it |

## 0. Overview

SIM-044 made the simulation dangerous; SIM-045 makes it **uncertain**. The
ticket's purpose is a contest: *"Support concealment and searching as a
contest between agent capabilities and perception."* Threats that see
everything in their room and characters who cannot leave are a chase, not a
survival encounter — and the survival encounter (SIM-046, the M4
deliverable) is built on this ticket's surface.

The house record has been pointing here for three tickets. SIM-039 reserved
`canHide` ("The threat may conceal itself (SIM-045)" — threat.hpp:148) and
it has stayed unread ever since; SIM-042 D3.4 deferred the hide rule
because "a hide rule has no trigger input — concealment state does not
exist"; SIM-043's §6 named the consumer ("SIM-045 — `canHide`'s consumer;
the hide rule's append once concealment state exists; the search-vs-hidden
contest over this ticket's shipped search chain"); threats.md:266 and
objectives.md:626 both record the deferral ("the house refuses dormant
stubs" — the stub waits because its subject did not exist);
action-execution.md:458-459 names what is still absent: "threat-*specific*
action vocabulary beyond the strike — hiding (SIM-045)". SIM-024's
extensibility recipe (§3.9, sim-024-action-definitions.md:767-788) even
names the kind: "adding, say, a `hide` kind (SIM-045 territory)".

This ticket spends all of it. It is the codebase's second action-vocabulary
expansion (`kHide` + `kSearch` — the first since SIM-044; SIM-024's recipe
exercised twice over), landing the **second objective type pair**
(`kHide`, `kSearchArea`), the **second new `PredicateKind` pair**
(`kHidden`, `kSearched`), two new generation rules (`kSearchHidden`,
`kHideSelf`), the **second production consumer of RandomService** (the
search-contest roll — SIM-006's stream-independence property, exercised
for the second time), a new event type (`SearchResolved` — the
explainability channel), a new order kind (`Hide` — the third `PlayerOrder`
alternative), and the **first graded `Observation.confidence`** (the field
has been flat 1.0 since SIM-013 — perception.hpp:211-217; the search
contest gives it semantics).

The design space had five forks, and the owner ruled on all five
(2026-12-30, "agree on all question recommendations" — §7 records the
rulings): the contest mechanics (Q1 — hybrid: deterministic vision gating
plus a seeded search-contest roll confined to the executor's resolution
block), threat concealment (Q2 — symmetric: one concealment state, both
kinds; `canHide` gets its consumer now), environmental modifiers (Q3 —
agent-side only this ticket; the house refuses dormant stubs, so no
environmental data ships ahead of SIM-048/054/055), the agility/evasion
hook (Q4 — spent now: agility joins the search contest as the defender's
term; SIM-036 explicitly left the ruling), and the character hide trigger
(Q5 — player order only; fear-driven autonomous hiding is recorded against
SIM-046).

What ships is additive by construction: the shipped perception gates keep
their shape (the concealment gate is one inserted check), the shipped
detection arithmetic is unchanged (`effectiveRangeFrom` keeps its
two-input shape — SIM-036 D6), the character chain is bit-identical where
nothing targets it, and every placeholder is isolated and flagged for
SIM-063. **A threat may fail to find a hidden character even when the
simulation knows their location** — the ticket's failure clause — and that
failure is the encounter's raw material.

## 1. Scope

### 1.1 Ticket details and acceptance criteria

Ticket text (issue #45):

> **Purpose:** Support concealment and searching as a contest between agent
> capabilities and perception.
>
> **Details:** define concealment state and relevant environmental
> modifiers; implement hiding actions and search behaviour; apply stealth
> to concealment/noise and awareness to detection; use perception rules
> rather than direct target visibility checks in AI; ensure a threat may
> fail to find a hidden character even when the simulation knows their
> location.
>
> **Acceptance criteria:** characters can hide; threats can search for
> hidden characters; stealth and awareness affect detection; threats do
> not automatically know hidden character positions; detection outcomes
> can be explained.

| Ticket detail | Where it lands |
|---|---|
| "define concealment state and relevant environmental modifiers" | The concealment state (D1): a binary `ConcealmentState` component, attached at spawn for both kinds, never detached. Environmental modifiers **defer whole** (→ owner ruling Q3-A): lighting is SIM-054, sound SIM-048, object interaction SIM-055 — the house refuses dormant stubs, so no environmental data ships; the detection gate (D3) is defined so those tickets feed the same seam without rework. |
| "implement hiding actions and search behaviour" | `kHide` (D4) and `kSearch` (D5) — two new action kinds on the shipped chain; the search behaviour is `resolveSearch`, the executor's second kind-aware resolution site (the `resolveAttack` template); the threats that search are generated by `kSearchHidden` (D8); the characters who hide are ordered by the `Hide` player order (D11) or lurk by the `kHideSelf` rule (D8). |
| "apply stealth to concealment/noise and awareness to detection" | Awareness→detection is **half shipped**: the vision-range arithmetic already carries awareness and stealth (`effectiveRangeFrom` — perception.cpp:114-132; SIM-036 D6) and stays unchanged (D3). Stealth→concealment lands as the contest's defender term (D5, Q1-A/Q4-A). Stealth→noise has **no model** — the noise system is SIM-048 (Q3-A); the change map records the seam (D3), never a speculative read. |
| "use perception rules rather than direct target visibility checks in AI" | The generation rules read **belief** (the consumer contract — knowledge.md:214-221: `findKnownEntity`/`factIsStale`/`recentHearings`; a target's authoritative location is never AI input); the executor's contest re-checks **truth** at resolution time (the `resolveAttack` re-check precedent — D5). AI code never asks "can I see X" directly; visibility is perception's answer (D3), concealed-ness is state's answer (D1). |
| "ensure a threat may fail to find a hidden character even when the simulation knows their location" | The seeded search-contest roll (D5): the resolution reads authoritative state (`findConcealment`/`findAgent` — the simulation knows) and may still fail (the draw on `kSearchStreamKey`). The unobserved-gap trigger (D8) means the threat searches a *believed* position, not a known one. Pinned §5.6. |

| Acceptance criterion | Where it lands |
|---|---|
| Characters can hide | D1/D4/D11 — the `Hide` order → the `kHide` objective → the plan `[kHide]` → the `kHide` action → the `ConcealmentState` write. Threats hide too (Q2-A — `kHideSelf`, the ambush posture): one state, kind-agnostic. |
| Threats can search for hidden characters | D5/D8 — `kSearchHidden` (gated `canSearch`, belief-only trigger) → the `kSearchArea` objective → the plan → `resolveSearch`'s contest. The walk-to-room half already ships (`kSearchLastKnown` — threat_objectives.cpp:167-205); this ticket adds the same-room discovery beat. |
| Stealth and awareness affect detection | D3 (the shipped vision-range arithmetic — `effectiveRangeFrom`, SIM-036 D6, unchanged) + D5 (the contest terms: searcher awareness up, target stealth up, target agility up — Q4-A — all shift p). Pinned §5.1/§5.7. |
| Threats do not automatically know hidden character positions | D3 — the vision gate skips concealed targets (concealed = not seen by vision, full stop); D8 — the search trigger is belief-only; D2 — the three reveal paths are the only channels by which concealment ends and knowledge begins. Hearing is **not** a concealment leak (D3 — `detectHearing` untouched; SIM-048 owns the audibility policy). |
| Detection outcomes can be explained | D6 — `SearchResolved` with the closed reason keys (`kFound`/`kNoConcealed`/`kMissed`); D5 — the success path publishes `ObservationMade` with **graded confidence** (= p — the first grader of the field, flat 1.0 since SIM-013); failures keep riding `ActionFailed`'s closed channel. |

### 1.2 Gap analysis — what already ships

The contest is not missing; its **subject** is. Every layer below shipped,
is tested on its own, and anticipated this ticket by name:

1. **Stealth and awareness are already in the vision range** —
   `effectiveRangeFrom` (perception.cpp:114-132; declared
   perception.hpp:195-196) is the one detection-range calculation with two
   attribute inputs (SIM-036 D6, parameterised by SIM-040 D4): awareness
   widens, stealth narrows, and the neutral anchor is a theorem (neutral/
   neutral returns the base bit-for-bit). This ticket **reads** the same
   attributes through the same fail-closed resolver
   (`attributeFractionsOf` — character.hpp:363; `attributeFractionNormalised`
   — attribute.hpp:264) and changes none of it.
2. **The belief-vs-truth contract is structural** (knowledge.md:214-221,
   SIM-041 D6): decision surfaces read belief queries for every fact about
   a target; a target's authoritative location (`findAgent`) is never
   threat-AI input; `findAgent` appears only for the agent's **own** state
   and as a liveness/kind gate. The generation rules (D8) obey it; the
   executor's contest (D5) re-checks truth at resolution — the
   `resolveAttack` re-check precedent (action_executor.cpp:285+).
3. **The walk-to-room search half ships** — `kSearchLastKnown`
   (threat_objectives.cpp:167-205): a live character believed *elsewhere*
   produces `kInvestigate{PointTarget{lastKnownPosition}}` (priority 0.5,
   `kPersistent`); the planner reduces the point to its room
   (`roomContaining` — goap_planner.cpp:408; the `kInvestigate` mapping at
   :732-745) and `kMove` walks there. What is missing is the
   **same-room discovery** beat — the character is believed present but
   unseen; that is `kSearchArea` + `resolveSearch` (D5/D7/D8).
4. **`canHide` exists, reserved and unread** (threat.hpp:148 — "The threat
   may conceal itself (SIM-045)"; the attribution list at :128 names this
   ticket). Unread since SIM-039; Q2-A gives it its consumer now.
   `findThreatDefinition`'s doc even anticipates it: "SIM-045's concealment
   will want it as well" (threat.hpp:375).
5. **`ThreatState` is the reserved drawer** — "Future threat runtime state
   (SIM-045's concealment) lands here as its ticket requires"
   (threat.hpp:299-310). Q2-A resolves where it lands: concealment is a
   **shared component** (both kinds gate on it), not a threat-only record —
   the drawer stays for threat-specific runtime state.
6. **The deferral notes name the ticket** — threats.md:266 ("**Hide defers
   to SIM-045** (`canHide` stays unread)"); objectives.md:626 ("Hide
   defers: `canHide`'s consumer is SIM-045 — the house refuses dormant
   stubs"); action-execution.md:458-459 ("vocabulary beyond the strike —
   hiding (SIM-045)"). The change map retires all three.
7. **RandomService is stream-isolated and has one production consumer**
   (SIM-006; random_service.hpp:14-20 — the stream-independence property:
   a stream's contents depend only on (master seed, stream key, draws from
   that stream)). The `kAttackStreamKey` precedent
   (action_executor.cpp:59-65 — the `inline constexpr` key adjacent to the
   system that draws; the hit-check draw at :305-308) is the template the
   search roll follows verbatim (D5/§4.3).
8. **`Observation.confidence` is a reserved, flat field** —
   `kDefaultObservationConfidence = 1.0f` (perception.hpp:217; the field
   at :249): "held constant until attribute-driven perception gives it
   graded semantics (SIM-030+). The field exists now so records never
   change shape" (perception.hpp:211-217). The search contest is the
   **first grader** (D5): a successful discovery stamps p; the vision path
   keeps 1.0 (the gate is deterministic — Q1-A).
9. **The event template ships** — `AttackResolved` (events.hpp:441-446:
   the payload, the `AnyEvent` variant member, the
   `kIsAnyEventAlternative` specialisation — the three places).
   `SearchResolved` is the same shape (D6).
10. **The action-vocabulary recipe names hide** — sim-024-action-
    definitions.md:767-788 (§3.9 "adding a kind, end to end", with "a
    `hide` kind (SIM-045 territory)" at :771): the append pattern this
    ticket exercises — enum value, `kAllActionKinds` row, parameter-table
    row, the declaration tables, registration; "nothing downstream switches
    on an open set without a compile-time gap".
11. **The planner's `SimState` grew a set once already** (the struck set —
    goap_planner.cpp:61-97, the doors map's pattern; `holdsSim`/
    `applyEffects` arms at :225+/:314+). The concealment/searched state
    joins it (D10); the `kAttacked` fail-closed authoritative-lens
    precedent (predicate_eval.cpp:170) and the payload-less
    `MovingPredicate` shape (action.hpp:500) are the models for the two
    new predicates.
12. **The order channel is a closed two-variant sum** — `PlayerOrder`
    (orders.hpp:107: `MoveToRoom`, `StayPut`); the slot handling
    (`kPlayerOrderPriority`/`kSlotsFull` — orders.cpp:109-143) and the
    StayPut idempotence precedent (orders.cpp:163) are the `Hide` shape
    (D11). Orders are runtime — no scenario-format work.
13. **The scoring tables are completeness-asserted** —
    `kDefaultEvaluationTerms.byType` (objective_scoring.hpp:288-315 — one
    row per `ObjectiveType`, the SIM-104 retune visible),
    `kExertingObjectiveTypes` (:725), `kSocialObjectiveTypes` (:607): the
    new types need rows or the build fails at the add site (D12).
14. **The generation table's ordering is the signal-freshness doctrine**
    (objective_generation.hpp:248-296): remainWithGroup 0.5, pursue 0.7,
    investigate 0.6, searchLastKnown 0.5, guard 0.3, attack 0.9, retreat
    1.0 (the SIM-104 retune — "priorities continue the
    signal-freshness ordering"). The new rows slot into the same ordering
    (D8/D9).

What is genuinely missing — this ticket's work:

1. **The concealment state itself.** No component records "hidden"; no
   vision gate consults one; `canHide` has no reader. Everything else is
   downstream of this.
2. **The two action kinds** and their resolution: `kHide` (a state write)
   and `kSearch` (a contest — the executor's second kind-aware site).
3. **The two objective types and their generation rules** — the trigger
   inputs did not exist before (SIM-042 D3.4's recorded reason); both do
   now (concealment state; the search chain).
4. **The order kind** — characters have no hide channel.
5. **The explainability event** — `SearchResolved` with closed reason keys.

### 1.3 Out of scope

- **The noise model** — SIM-048. Stealth's noise half has no model:
  `detectHearing` stays untouched (D3), hiding is not hearing-protection,
  and an attack's acoustic consequences are SIM-048's audibility policy.
  The change map records the seam; nothing speculative ships.
- **Environmental concealment modifiers** — lighting (SIM-054), sound
  propagation (SIM-048), object interaction (SIM-055). Q3-A: agent-side
  concealment only this ticket; the house refuses dormant stubs, so no
  environmental data ships ahead of its consumers. The gate is defined so
  those tickets feed the same seam later without rework (D3).
- **Scenario authoring of threats and environment** — SIM-046 (the
  encounter ticket; SIM-039 D3's "no threats slot" stands until the format
  work lands).
- **Threat diagnostics recording** — SIM-066 (the store-key generalisation
  stays an alternative; the `SearchResolved` feed is the recorded landing
  zone — §6).
- **Final tuning** — SIM-063 (every constant in this ticket is a flagged
  placeholder: the base chance, the three contest weights, the sight gap,
  the durations, the fatigue costs, the scoring rows, the rule priorities;
  the ambush archetype is Q2-A's enabled consumer).
- **Character autonomous escape** — **UNOWNED by any ticket.** Q5-A ruled
  the character hide trigger player-order-only; fear-driven *autonomous
  hiding* is recorded against SIM-046, but autonomous *escape* (fleeing a
  threat's room without an order) has no ticket home anywhere in the index
  — a follow-up issue is recommended (§6).
- **Hearing gating by concealment** — SIM-048's audibility policy (a
  concealed agent making noise is a design question the noise model owns;
  D3 keeps hearing pure authored radius meanwhile).
- **Graded confidence on the vision path** — the vision gate is
  deterministic (Q1-A): its observations keep flat 1.0; only the search
  contest grades (D5). Attribute-driven perception grading is SIM-030+'s
  reserved territory for the vision path.
- **Threat-vs-threat concealment contests** — the contest's contender set
  is "concealed agents in the searcher's room" (D5); generation produces
  no threat-on-threat search (the rule's `findCharacter` target gate —
  SIM-042's liveness-gate posture extends, as SIM-044 recorded).

## 2. Decisions

### D1 — Concealment: binary, symmetric, always attached (→ owner ruling Q2)

One component, one bit, both kinds:

- **`ConcealmentState`** (NEW — `include/barricade/world/concealment.hpp`,
  `src/world/concealment.cpp`): `{ bool hidden = false; }` — binary
  (hidden | not hidden), no gradation. **Always attached at spawn for both
  kinds** (the `MovementState`/`Senses` precedent — "attached here and
  never detached": character.cpp's spawn seam, threat.cpp's spawn seam) and
  **never detached**; `findConcealment` is the fail-safe accessor (missing
  component → null → read as "not hidden" — D3; the shipped behaviour
  stays bit-identical for any hand-built agent without the component).
- **Set** by the `kHide` action's completion (D4); **cleared** by the three
  reveal paths (D2). There is no other write path.
- **Symmetric** (→ owner ruling Q2-A): one concealment state, kind-agnostic
  gating — characters and threats hide through the same component and the
  same vision gate. `canHide` (threat.hpp:148, unread since SIM-039) gets
  its consumer now via the threat hide rule (D8 — the ambush posture). The
  last dormant capability flag retires; SIM-063's ambush archetype is
  enabled.
- **Why binary, not graded**: a graded concealment value needs environmental
  inputs (lighting, cover — Q3-A defers them all); a binary state is the
  seam those tickets feed. Grading the *discovery* (the contest's p →
  `Observation.confidence`, D5) is where uncertainty lives this ticket.
- **Why a component, not `ThreatState`**: the drawer doc (threat.hpp:299-310)
  reserved SIM-045's landing here, but Q2-A's symmetry makes concealment
  agent-family state — the `findConcealment` accessor is kind-agnostic
  exactly like `findAgent`/`findMovement`. `ThreatState` stays the
  threat-specific drawer (the retreat record's shape).
- **Rejected (Q2-B, recorded)**: character-only concealment — `canHide`
  stays dormant against the no-stub doctrine the house has invoked three
  times; the vision gate grows a kind check for no shipped benefit;
  SIM-063's ambush archetype needs a re-decision. The owner ruled A.

### D2 — The reveal paths: three ways cover blows

Concealment ends by exactly three paths — anything else leaves the state
untouched:

1. **Room-changing movement** — the room-transition site in movement.cpp:
   the door crossing flips `AgentState.room` and publishes
   `CharacterEnteredRoom` (movement.cpp:551); the reveal rides that write.
   **Same-room movement does NOT reveal** — a concealed agent shuffling
   within the room stays concealed (recorded: the alternative — movement
   reveal — would make hiding in a big room impossible and is SIM-063/046
   tuning territory at most; the decision as ruled is the binary one).
2. **A landed attack on the agent** — `resolveAttack`, `hit == true`
   (action_executor.cpp:285+): the victim's concealment clears at the
   damage write. **Damage-reveal applies to the VICTIM only**: attacking
   *while* hidden does **not** reveal the attacker — the **stealthy
   strike** (documented): an attack is a noise/visibility event, and the
   noise half has no model (SIM-048 — Q3-A); inventing attacker-reveal now
   would ship a speculative noise consequence the ticket refuses. The
   attack's own `AttackResolved` records the swing either way.
3. **Successful search discovery** — `resolveSearch`'s success (D5): the
   contender is revealed at the discovery write, beside the
   `ObservationMade` publish.

The reveal is a state write (`ConcealmentState.hidden = false`), not an
event: the trace of each reveal is the acting operation's own published
record (`CharacterEnteredRoom` / `AttackResolved` / `SearchResolved` +
`ObservationMade`). A `ConcealmentChanged` event is **refused** — no
consumer names it (the no-stub discipline; SIM-066's diagnostics read
state plus the existing event stream — §6).

### D3 — The vision gate: concealed is not seen (→ owner ruling Q1)

**`detectSameRoom` skips concealed targets** (perception.cpp:142-226): the
gate slots **after the same-room compare (:188-191) and before the range
gate (:205-210)** — concealed = not seen by vision, **full stop**; no
range arithmetic, no line-of-sight query, no partial detection runs for a
concealed target. The observer's own walk is unchanged (the observables
seam — `findObservables`, perception.cpp:69 — is untouched; the gate is
per-target inside the rule).

- **Missing component → not hidden**: `findConcealment` answering null
  reads as "not hidden" — the shipped behaviour is bit-identical (the
  SIM-036/040 pin suites pass unmodified; the fail-safe accessor's shape
  is the `findMovement` precedent).
- **`detectHearing` UNTOUCHED** (perception.cpp:227): the hearing radius
  stays pure authored (SIM-040 D2/D5 — "no default-wide ear"); hiding is
  **not** hearing-protection; a concealed agent in hearing range is still
  heard. The noise half of stealth has no model (SIM-048 — Q3-A): the
  change map records the seam (a future audibility policy gates what a
  concealed agent's actions emit), never a speculative read.
- **Stealth's visibility half is already shipped and unchanged** —
  `effectiveRangeFrom` (perception.cpp:114-132; SIM-036 D6) keeps its
  two-input shape (Q4-A — agility does **not** enter the range arithmetic;
  it joins the search contest instead, D5). The neutral anchor stays a
  theorem.
- **Q1's fork, recorded both ways**:
  - **A — hybrid (recommended; ruled)**: deterministic vision gating
    (concealed = not seen by vision, full stop) **plus** a seeded
    search-contest roll confined to the executor's resolution block (the
    `resolveAttack` template — D5). Perception stays randomness-free (the
    rules remain pure functions of world state — perception.hpp's contract);
    the roll lives in the action executor on a dedicated stream key
    (`kSearchStreamKey` — §4.3).
  - **B — fully probabilistic detection (rejected)**: the vision rule
    itself rolls per target — breaks perception's no-randomness invariant
    (a detection rule whose answer depends on a draw is not a gate; every
    SIM-036/040 pin on `detectSameRoom`'s purity breaks) and rewrites
    shipped detection for no AC's benefit.
  - **C — deterministic always-find (rejected)**: search always succeeds
    when a concealed contender exists — the ticket's failure clause
    ("a threat may fail to find a hidden character even when the
    simulation knows their location") is unmeetable; the contest is the
    ticket.
  - The owner ruled A.

### D4 — `kHide`: the concealment action

The second action-kind expansion since SIM-024, in the documented append
pattern (sim-024-action-definitions.md:767-788's recipe; every table's
completeness static_assert fails the build at the add site):

- **`ActionKind::kHide`** (appended before `kCount` — registry id 8).
  **Parameterless**: `kNone` / `NoParameter` (action.hpp:203/:273-277 —
  the `kWait`/`kStop` shape; the hiding agent is its own target).
- **Timed kind**, duration `SimDuration{1}` (placeholder — the SIM-024 D5
  posture; a beat to settle into cover; SIM-063 tunes).
- **`kInterruptible`** policy (the `kAttack` precedent — an interrupted
  concealment is *nothing*: no state was written, no inconsistent state to
  protect).
- **Condition effects**: `{kFatigue, +1}` (placeholder — settling into
  cover is mild exertion; SIM-063 tunes; the physical_condition.hpp effect
  row; the gate row follows the exerting posture — D12).
- **`isSatisfied`: already-hidden skips** — an agent that is already
  concealed satisfies the kind immediately (the plan completes without a
  state write; the idempotence composes with the order's — D11). The
  `kAttack` "never satisfied" posture does not apply: hiding has a
  checkable end-state.
- **Completion**: the state write (`hidden = true`) **before** the
  lifecycle event (the house ordering — the door precedent: the world
  change precedes `ActionCompleted`).
- **No domain event** (recorded): `ActionCompleted` + the state **are**
  the record. A concealment beat is not a world fact other systems
  consume; the discovery channel (`SearchResolved`/`ObservationMade`,
  D5/D6) is where concealment becomes observable.
- **Preconditions**: none beyond the shipped start pipeline (no entity, no
  room — any agent in any room may hide). The condition gate
  (`actionPossibleNow`) applies as for every exerting kind.

### D5 — `kSearch` and `resolveSearch`: the contest (→ owner rulings Q1, Q4)

- **`ActionKind::kSearch`** (appended before `kCount` — registry id 9).
  **Parameterless** (`kNone` — the searcher searches its room; the
  contender set is resolved at execution, not authored at planning — the
  room's concealment population is truth, and truth is re-read at the
  executor, not frozen in the plan).
- **Timed kind**, duration `SimDuration{1}` (placeholder); **fatigue
  `{kFatigue, +2}`** (placeholder — searching is harder work than
  hiding; SIM-063 tunes).
- **`isSatisfied`: never** (the `kAttack` posture — achievement happens
  at resolution, not as a state check: "the room has been searched" has no
  truth predicate; the search store the planner would need does not exist
  — D10's `kSearched` fail-closed lens records that).
- **Completion runs `resolveSearch`** — the `resolveAttack` template
  (action_executor.cpp:285+), the executor's **second kind-aware
  resolution site** (the first was SIM-044's; the kind-neutral executor
  stays kind-neutral everywhere else):
  1. **Contenders**: concealed agents in the searcher's room, via
     `findObservables` (ascending token — perception.cpp:69) filtered by
     `findConcealment` (hidden) — with an **authoritative room read**
     (`findAgent` on both sides: the resolveAttack re-check precedent —
     **resolution-time truth, not AI detection**; the knowledge contract
     (knowledge.md:214-221) governs generation, the executor re-checks the
     world). The simulation **knows** who is concealed here — and may still
     fail (step 4): the ticket's failure clause.
  2. **One contender per resolution** — the lowest token (later searches
     get the next; the zero-or-one posture — the generation rules'
     tie-break shape; a room full of hiders is searched one at a time,
     one search per action).
  3. **The contest**:

     ```
     p = kSearchBaseChance
         × (1 + (a − 0.5) · 2 · wAwareness)
         × (1 − (s − 0.5) · 2 · wStealth)
         × (1 − (g − 0.5) · 2 · wAgility)
     ```

     with `a` = the searcher's awareness, `s` = the contender's stealth,
     `g` = the contender's agility (all through `attributeFractionsOf` +
     `attributeFractionNormalised` — character.hpp:363 / attribute.hpp:264;
     non-finite → neutral 0.5, the fail-closed direction); `kSearchBaseChance`
     = 0.5 and the three weights = 0.3 each (isolated placeholders —
     flagged for SIM-063). The centred terms reuse `effectiveRangeFrom`'s
     shape (perception.cpp:124-130 — awareness up widens, defender
     attributes narrow); the neutral anchor is a theorem again:
     neutral/neutral/neutral → `p = kSearchBaseChance` bit-for-bit. The
     arithmetic order is fixed (§4.3); `p` is clamped [0, 1] at the
     arithmetic site. **Agility is the defender's term, not the range
     arithmetic's** (→ owner ruling Q4-A — SIM-036 explicitly left the
     ruling; `effectiveRangeFrom` keeps its two-input shape; the hook is
     neutral-preserving and flagged for SIM-063).
  4. **The draw**: **one** seeded draw —
     `world.random().stream(kSearchStreamKey).chance(p)` — on the new
     stream key (the SIM-006 convention: `inline constexpr` adjacent to
     the executor, beside `kAttackStreamKey` — action_executor.cpp:59-65;
     the stream-independence property: the search's draws never affect any
     other stream — random_service.hpp:14-20). The draw happens **only
     when a concealed contender exists** (no contender → no draw: the
     stream's state advances only when the contest runs — the
     determinism pin §4.3).
  5. **Success** → the contender is revealed (D2 path 3) **and**
     `ObservationMade` publishes (reason `kSameRoom`,
     **confidence = p** — the FIRST grader of the graded-confidence field,
     flat 1.0 since SIM-013 — perception.hpp:211-217/:249) **and**
     `SearchResolved{kFound}` publishes. The observation fills the
     searcher's belief through the shipped handler (the position is now
     known — fresh; pursuit/attack compose normally next turn).
  6. **Miss** → `SearchResolved{kMissed}`; the contender **stays hidden**;
     no observation publishes (the searcher learned nothing — the belief
     does not refresh).
  7. **No concealed contender** → `SearchResolved{kNoConcealed}` (the
     search ran over an empty set — honest, explainable, no draw).
  8. **Ordering**: writes → domain event → `ActionCompleted` (the house
     ordering — the resolveAttack step-8 precedent: "the completion is
     recorded, then its bodily consequence").
- **`ThreatDetected` is NOT emitted by search** (recorded): recognition
  stays perception's — a search discovery is the *searcher's* knowledge
  gain, not a detection event on the searcher; the seam (a future fear
  wiring reading `SearchResolved` on the *contender's* side — "someone is
  looking for me") is noted for SIM-046/§6, not shipped.

### D6 — `SearchResolved`: one new event type (the three-place change)

```cpp
struct SearchResolved {
  AgentId searcher; ///< Who searched (any agent kind; threat by generation).
  AgentId target;   ///< The contender — INVALID marker on kNoConcealed.
  bool found;       ///< The contest roll's result.
  SearchOutcomeReason reason; ///< kFound / kNoConcealed / kMissed.
};

enum class SearchOutcomeReason { kFound, kNoConcealed, kMissed };
```

- The `AttackResolved` template (events.hpp:441-446): the payload struct +
  the `AnyEvent` variant + the `kIsAnyEventAlternative` specialisation
  (fail-closed compile); the variant grows **30 → 31**; the catalog-count
  pin updates.
- **The closed reason keys are the explainability AC made literal**: every
  search outcome is one of three closed keys — found (the discovery), no
  concealed contender (the search ran over nothing), missed (the contest
  was run and lost). A consumer explaining "what happened when the threat
  searched" reads one record.
- **Publish point**: after the resolution's writes, before `finishComplete`
  (the door/attack precedent: the world change precedes `ActionCompleted`).
  Misses and no-ops publish too — the record is of the resolution, not
  only its success.

### D7 — The objective types: `kHide` and `kSearchArea`

Two new types (appended before `kCount`), each with its own payload — the
SIM-044 one-alternative-per-type rule (objective.hpp:285-297: "one
alternative per `ObjectiveType` … the alternatives stay distinct types"):

- **`ObjectiveType::kHide`** — payload `HideTarget{}` (empty — the
  `ObjectiveTargetKind::kNone` kind, like `kStay`/`StayTarget`: the acting
  agent hides itself; no entity, no room, no point). Persistence:
  `kTransient` (D8 — the beat is transient: a failed plan abandons it; the
  `kRetreat` precedent, objective_generation.hpp:292-295).
- **`ObjectiveType::kSearchArea`** — payload `SearchAreaTarget{Vec2 point}`
  (the `kPoint` kind — the `kInvestigate` shape, but a **distinct struct**:
  `PointTarget` is `kInvestigate`'s alternative; sharing it would make
  `std::get<PointTarget>` ambiguous — the SIM-044 §8.2 lesson). The point
  is the searched position (the rule's `lastKnownPosition` — D8).
  Persistence: `kPersistent` (the `kSearchLastKnown` precedent —
  objective_generation.hpp:271-275: a committed search intent survives
  plan interruption).
- **The full triangles**: the `kObjectiveTargetKinds` rows
  (objective.hpp:202-209 pattern — `kNone` for `kHide`, `kPoint` for
  `kSearchArea`); the `ObjectiveTarget` variant alternatives (declaration
  order aligned with `ObjectiveType` — the index-i-is-type-i doctrine);
  the `ObjectiveTargetTraits`/`ObjectiveTargetOf` specialisations; the
  `kObjectiveKindsCovered` check (objective.hpp:470) extends; the
  `validityOfTarget` arms (objective_instance.cpp:39+ — `kHide`: none,
  like `kStay`; `kSearchArea`: point validity, like `kInvestigate` —
  inside-a-room, fail-closed).

### D8 — The generation rules: `kSearchHidden` and `kHideSelf`

Two new rules (the threat dispatcher — threat_objectives.cpp; the
documented append: rule value, table row, dispatch line, premise case;
the completeness asserts fail the build at a missed step):

- **`GenerationRuleId::kSearchHidden`** — **priority 0.8** (above
  pursue's 0.7, below attack's 0.9 — objective_generation.hpp:248-296's
  signal-freshness ordering continues; placeholder, SIM-063 tunes. The
  value is the composition-verification 0.8, not the 0.75 this proposal
  first drafted — the measured arithmetic and the promoted decision live
  in D9).
  - **Trigger** (all of): `canSearch` (the capability gate — permissions,
    never obligations) + a fresh `kRoom` belief about a character + the
    believed room == the threat's own room + the character is live
    (`findCharacter` — the target gate) + the target's `lastObserved`
    (knowledge.hpp:189) is **older than `kSearchSightGap`** (NEW isolated
    constant — `SimDuration{2}`, placeholder, SIM-063).
  - **Output**: `kSearchArea` with `SearchAreaTarget{entry.lastKnownPosition}`
    — the lowest-token qualifier, zero or one; **belief-only** (the
    threat's own `KnowledgeBase` — knowledge.md:214-221's consumer
    contract; `findAgent` never as a target's location).
  - **The unobserved-gap gate is load-bearing**: it is what keeps
    pursue/attack owning the visible case — a target observed recently is
    pursued or attacked (the fresh-belief rules), not searched; the rule
    fires only when the character has been *present-but-unseen* long
    enough to be worth combing the room for.
- **`GenerationRuleId::kHideSelf`** — **priority 0.35** (above guard's
  0.3 — placeholder, SIM-063 tunes).
  - **Trigger**: `canHide` + **no fresh character belief** (the guard
    rule's negative trigger mirrored — threat_objectives.cpp:210: guarding
    is "nothing fresher wants the threat"; hiding is the lurk posture for
    a threat with nothing on it) + its own concealment **not hidden**
    (`findConcealment` — already-hidden threats produce nothing; no churn).
  - **Output**: `kHide` with `HideTarget{}` — the ambush posture (Q2-A's
    enabled consumer; SIM-063's archetype).
- **Both get `rulePremiseHolds` cases** (fail-closed, load-bearing — the
  SIM-042 m1 regression-net pattern) + dispatch lines in enum order
  (threat_objectives.cpp:370-374).
- **Guard interaction**: none — the guard rule's negative trigger (no
  fresh character belief) is unaffected for `kSearchHidden` (which
  requires one); `kHideSelf` composes with guard's window (the lurk
  priority 0.35 above guard's 0.3 — a canHide threat with nothing to fear
  lurks instead of standing; SIM-063 tunes the interaction).

### D9 — Priority composition (the documented decision)

The rows slot into the shipped signal-freshness ordering; the composition
is a decision, recorded:

- **Attack (0.9) stays ABOVE search (0.8)**: an attack-capable threat
  with a fresh belief **attacks the believed (hidden) position** — a blind
  swing, the seeded hit check — shipped SIM-044 semantics, untouched. When
  both rules fire on overlapping facts the priority arbitrates (attack
  wins); the unobserved-gap gate is what keeps pursue/attack owning the
  visible case in the common shape (D8).
- **Search beats pursue (0.8 vs 0.7)** so a hidden target triggers
  searching instead of pursuit churn (pursuing a position nobody can see
  is the churn this ticket exists to end). **The measured arithmetic**
  (implementation-time measurement, recorded here): the six-factor
  arithmetic does NOT carry a 0.05 priority gap on its own — every factor
  contributes positively, so pursue's higher risk/effort row (`kFollow`
  `{0.7, 0.4, 0.4}`) out-scores `kSearchArea`'s lower row `{0.7, 0.3,
  0.3}`, and the 0.05 priority gap alone contributes only 0.015 (0.05 ×
  the 0.30 priority weight). The drafted 0.75 **lost the uncommitted
  frame by 0.01** (search 0.44 vs pursue 0.45); **0.8 wins** (search
  0.455 vs pursue 0.450). **Promoted decision: 0.8** — the shipped value
  is a composition-verification value, not a tuned one.
- **The honest margin finding (committed frame).** In the **committed**
  frame — a pursuit primary already held — search cannot *switch* from it
  at **any** priority: the margin dynamics (SIM-044 §8.3 Finding 3's
  family — shipped and kind-neutral) leave the held primary out of the
  challenger's reach at any authorable priority. The pipeline composes via
  **promote-after-churn** instead: pursuit's 1 s `kFollow` completes (the
  held goal ends), search promotes on the next selection pass, and the
  contest resolves within ~2 turns. The ordering is real; the switch
  margin is not the composition mechanism — recorded honestly; SIM-063's
  turf.
- **Retreat (1.0) stays above both** — post-retreat re-engagement: a
  threat that withdrew re-engages through the same ordering (search the
  unseen, attack the seen).
- **A landed hit reveals the victim** (D2 path 2), then pursuit/attack
  compose normally through the shipped chain — the hit reveals the
  *victim's* concealment; the attacker's knowledge of the victim is
  unchanged by the reveal (the hit publishes no observation), so
  composition rides the existing belief/selection dynamics.
- SIM-063 owns final tuning; the priorities and margins are placeholders.

### D10 — The planner: state, predicates, goal mappings

- **`SimState` grows two members** (goap_planner.cpp:61-97 — the struck
  set's pattern): `{ bool hidden; std::set<RoomId> searched; }`; the
  `stateLess` order extends (the comparison/equality/hash updates travel
  with it — the doors/struck precedent).
- **Two new `PredicateKind`s**:
  - **`kHidden`** — payload-less `HiddenPredicate{}` (the
    `MovingPredicate` shape — action.hpp:500): "the acting agent is
    concealed".
  - **`kSearched`** — `SearchedPredicate{RoomId}`: "the acting agent has
    searched this room".
- **`holdsSim` arms**: `kHidden` → `sim.hidden`; `kSearched` →
  `sim.searched.count(room) > 0`.
- **`applyEffects` arms**: `+kHidden` sets `sim.hidden`; `+kSearched`
  inserts the room. The `kActionEffects` rows are **filled for
  `kHide`/`kSearch`** (the foundation agent left them empty — SIM-044's
  `kAttacked` effect is the shape).
- **Goal mappings** (the exhaustive switch):
  - `kHide` → goal `HiddenPredicate{}` — the plan `[kHide]` (the agent is
    in any room; the action is the whole plan — the `kStay` empty-plan
    sibling).
  - `kSearchArea` → `roomContaining(point)` (goap_planner.cpp:408 — the
    `kInvestigate` mapping's validation at :732-745: point outside rooms →
    `kPointOutsideRooms`, unknown room → `kUnknownRoom`) → goal
    `SearchedPredicate{room}` — the plan `[kMove?, kSearch]` (the move leg
    only when the room is not the agent's). **No entity binding** — the
    contest picks contenders at execution (D5); the mapping is
    knowledge/point validation only.
- **The authoritative lens** (`holdsPredicate` — predicate_eval.cpp:135+):
  - `kHidden` reads the agent's **real** `ConcealmentState` (the real
    state — an honest answer; the `kSameRoomAs` authoritative arm's
    precedent — :162).
  - `kSearched` answers **false, fail-closed** (no search store exists —
    the `AttackedPredicate` precedent, predicate_eval.cpp:170: "predicates
    are vocabulary, not truth"; the planner-facing effect is the `SimState`
    set, and the authoritative trace of a search is the event stream —
    `SearchResolved` — not a predicate).

### D11 — The hide order: player-driven concealment (→ owner ruling Q5)

- **`PlayerOrder` variant += `Hide{}`** (orders.hpp:107 — the `StayPut`
  shape, orders.hpp:99: an empty payload; the order names no target). The
  sum grows 2 → 3; the `interpretOrder` visit's static_assert and the
  rejection surface extend.
- **`interpretOrder` mirrors `MoveToRoom`'s slot handling**
  (orders.cpp:109-143 — `kPlayerOrderPriority`/`kSlotsFull`): the order
  commits the `kHide` objective (the same commit path — `startObjective`,
  the objective manager's slot dynamics shipped).
- **Idempotent no-op success when already hidden** (the StayPut idempotence
  precedent — orders.cpp:163: a second order finds the state already so,
  skips the commit, succeeds — no `OrderRejected` churn; the
  `isSatisfied` arm (D4) is the action-layer half of the same posture).
- **No scenario-format work**: orders are runtime (the `MoveToRoom`/
  `StayPut` precedent — the blueprint format does not grow).
- **Q5's fork, recorded both ways**:
  - **A — player order only (recommended; ruled)**: characters hide when
    the player orders it; the threat lurk (`kHideSelf`, D8) covers the
    autonomous side for threats; fear-driven *autonomous* character hiding
    is recorded against SIM-046 (the encounter ticket — the fear response
    to a searching threat is encounter material).
  - **B — fear-driven autonomous hiding now**: a character whose fear
    crosses a threshold hides on its own — no ticket owns the trigger
    semantics (SIM-046 is the encounter; SIM-063 the tuning), and the
    rule would ship without its authored thresholds — the dormant-stub
    shape.
  - **NOTE to record**: character autonomous **escape** (fleeing a threat's
    room without an order) remains **unowned by any ticket** — a follow-up
    issue is recommended (§6). Q5-A's ruling does not resolve it; hiding
    and fleeing are different responses.
  - The owner ruled A.

### D12 — Scoring: the rows for the new types

The per-type tables are indexed by `ObjectiveType` (the completeness
asserts enforce the rows at the add site — objective_scoring.hpp:343+):

- `kDefaultEvaluationTerms.byType` (objective_scoring.hpp:288-315):
  `kHide` → `{benefit 0.5, risk 0.1, effort 0.2}` (safety is the point,
  the cost is the beat); `kSearchArea` → `{0.7, 0.3, 0.3}` (valuable —
  the discovery ends the uncertainty; the M2-placeholder posture; both
  flagged, SIM-063 tunes).
- `kExertingObjectiveTypes` (:725): **both `true`** — `kHide`'s fatigue
  cost (+1, D4) makes it exerting, consistent with SIM-032's gate
  posture (the exerting kinds are gated); the SIM-037 damping composes
  (an exerting objective's scoring rides the shipped psychological
  modifiers).
- `kSocialObjectiveTypes` (:607): **both `false`** (hiding and searching
  are not coordination).

## 3. Change map

| File | Change |
|---|---|
| `docs/proposals/sim-045-hiding-and-detection.md` | **This document** — D1–D12 with the five owner rulings (§7), the gap analysis, the change map, the test plan, the follow-up index. |
| `include/barricade/world/concealment.hpp`, `src/world/concealment.cpp` | **NEW** — the `ConcealmentState` component (binary; the file doc: the symmetric Q2-A posture, the three reveal paths, the always-attached/never-detached lifecycle); `findConcealment` (the fail-safe accessor); the `hidden` write helper shared by the executor and the reveal sites. |
| `CMakeLists.txt` | The new source file registration (the explicit-list pattern). |
| `src/world/character.cpp` | The `ConcealmentState` attach at spawn (the documented seam — "attached here and never detached", character.cpp:70-112 pattern). |
| `src/world/threat.cpp` | The same attach at spawn (threat.cpp:79-132 pattern). |
| `include/barricade/world/perception.hpp`, `src/world/perception.cpp` | The `detectSameRoom` concealment gate (after the same-room compare, before the range gate — D3; the missing-component fail-safe); the rule doc (the gate's placement + the hearing-untouched note); `detectHearing` **untouched** (the change-map entry records the SIM-048 seam — D3). |
| `src/world/movement.cpp` | The room-transition reveal (D2 path 1 — the crossing site, movement.cpp:551): room-changing movement clears the agent's concealment; same-room position writes do not. |
| `include/barricade/world/action.hpp` | `ActionKind::kHide`/`kSearch` (+ the `kAllActionKinds` rows, the parameter-table rows — `kNone`, the `ActionParameterOf` specialisations, the triangle folds); the `kHide`/`kSearch` declaration tables (preconditions — none beyond the pipeline; effects — `+kHidden`/`+kSearched`; estimates; cost; `kInterruptible` policy); `PredicateKind::kHidden`/`kSearched` (+ the `HiddenPredicate`/`SearchedPredicate` payloads, the traits, the variant, the folds); the file doc (the kind counts; the predicate table). |
| `src/world/action_executor.cpp` | `isSatisfied` (the `kHide` already-hidden skip); the `kHide` completion (the state write before the lifecycle event); `resolveSearch` (the second kind-aware resolution site — D5's fixed order); `kSearchStreamKey` (`inline constexpr`, adjacent to `kAttackStreamKey` — the SIM-006 convention); the isolated constants (`kSearchBaseChance`, the three weights, `kSearchSightGap` — all flagged SIM-063); the attack-reveal hook (D2 path 2 — the victim's concealment clears at the hit). |
| `include/barricade/world/events.hpp` | `SearchResolved` + `SearchOutcomeReason` (+ the `AnyEvent` variant + the `kIsAnyEventAlternative` specialisation — the three places; 30 → 31); the per-field docs. |
| `include/barricade/world/physical_condition.hpp` | The `kActionConditionEffects` rows for `kHide` (+1) / `kSearch` (+2) — fatigue, placeholders; the gate rows per the exerting posture; the file doc (the new consumers). |
| `include/barricade/world/objective.hpp` | `ObjectiveType::kHide`/`kSearchArea` (+ the `kAllObjectiveTypes` rows); the `HideTarget`/`SearchAreaTarget` payloads (distinct structs — the SIM-044 one-alternative-per-type rule); the `kObjectiveTargetKinds` rows (`kNone`/`kPoint`); the `ObjectiveTarget` variant alternatives (order aligned); the traits/specialisations; the `kObjectiveKindsCovered` extension. |
| `include/barricade/world/objective_generation.hpp` | `GenerationRuleId::kSearchHidden`/`kHideSelf` (+ the `kAllGenerationRules` rows); the `kGenerationRules` rows (priorities 0.8/0.35; persistence `kPersistent`/`kTransient` — D8). |
| `src/world/objective_generation.cpp` | The `rulePremiseHolds` cases (fail-closed, load-bearing — the SIM-042 m1 pattern). |
| `src/world/threat_objectives.cpp` | The `searchHidden`/`hideSelf` rule bodies (D8 — the belief-only triggers, the unobserved-gap gate, the lowest-token/zero-or-one posture) + the dispatch lines (enum order — :370-374); the file doc (the rule count). |
| `include/barricade/world/objective_scoring.hpp` | The `kDefaultEvaluationTerms.byType` rows (`kHide`/`kSearchArea` — D12); the `kExertingObjectiveTypes` entries (both true); the `kSocialObjectiveTypes` entries (both false); the docs. |
| `src/world/objective_instance.cpp` | The `validityOfTarget` arms (`kHide`: none — like `kStay`; `kSearchArea`: point validity — like `kInvestigate`; D7). |
| `src/world/goap_planner.cpp` | `SimState` += `{hidden, searched}` (+ the `stateLess` order); the `holdsSim` arms (`kHidden`/`kSearched`); the `applyEffects` arms; the goal mappings (`kHide` → `HiddenPredicate`; `kSearchArea` → `roomContaining` → `SearchedPredicate` — D10); the lens-table doc. |
| `include/barricade/world/predicate_eval.hpp`, `src/world/predicate_eval.cpp` | The `groundPredicate` arms (`kHidden`/`kSearched` — the `NoParameter`/`RoomParameter` grounding); the `holdsPredicate` arms (`kHidden` — the real `ConcealmentState`; `kSearched` — fail-closed false, the `AttackedPredicate` precedent); the predicate-table doc. |
| `include/barricade/world/orders.hpp`, `src/world/orders.cpp` | The `Hide` order variant (+ the visit static_assert); the `interpretOrder` arm (the MoveToRoom slot handling — D11); the idempotent already-hidden no-op (the StayPut precedent); the order doc. |
| `tools/scenario_runner`, `tools/blueprint_editor` | Revisited only if an exhaustive switch over `ActionKind`/`ObjectiveType`/`PlayerOrder` breaks the build (the SIM-043/044 posture: the GUI target is GLFW-gated — correct-by-construction where unreachable; the labels gain the new members mechanically). |
| Existing test files (action definitions, planner, predicate-eval, objectives generation/definitions/scoring/selection, physical-condition, threats, orders, perception pins) | Mechanical pins for the enlarged tables/enum counts and the catalog-count pin; the SIM-036/040 perception pins pass **unmodified** (the non-hidden path is bit-identical — D3); the character behaviour pinned bit-identical (the full suite is the gate). |
| `tests/test_hiding.cpp`, `tests/CMakeLists.txt` | **New suite** `[hiding]` — §5's cases, named seed. |
| `docs/systems/perception.md` | The vision gate (+the concealment check — the placement, the fail-safe); the hearing-untouched note (the SIM-048 seam); the graded-confidence note (the search path — the vision path stays 1.0). |
| `docs/systems/threats.md` | The capabilities table (`canHide` resolves — the generation gate); the boundaries resolve ("Hide defers to SIM-045" — :266 — it lands here); the behaviours section gains the lurk/search beats; the component-set note (the concealment attach). |
| `docs/systems/objectives.md` | The rule table (+`kSearchHidden`/`kHideSelf` — the priorities, the unobserved-gap gate); the goal mappings (+`kHide`/`kSearchArea`); the scoring rows; the "Hide defers" sentence (:626) resolves. |
| `docs/systems/actions.md` | The vocabulary (+`kHide`/`kSearch` rows), the predicates section (+`kHidden`/`kSearched`), the determinism note (the search stream). |
| `docs/systems/action-execution.md` | The per-kind contract (+`kHide`/`kSearch`), the second resolution site (`resolveSearch` — the contest), the "vocabulary beyond the strike" note (:458-459) resolves. |
| `docs/systems/attribute-modifiers.md` | The contest's attribute consumption (awareness/stealth/agility — the centred-term shape; the neutral anchor; Q4-A's ruling recorded — agility joins the contest, not the range arithmetic). |
| `docs/systems/movement.md` | The reveal path (room-changing movement clears concealment — D2; same-room movement does not). |
| `docs/systems/orders.md` | The `Hide` order (+the idempotent no-op; the slot handling). |
| `docs/systems/knowledge.md` | The consumer contract extended by usage (the search rule reads belief only — D8); **no contract change** (the belief channel is reused unchanged). |
| `src/world/knowledge.cpp` | **No change expected** — the belief channel (`lastObserved`, `factIsStale`, `findKnownEntity`) is reused unchanged; the unobserved-gap gate reads `lastObserved` through the shipped queries. |
| `docs/systems/randomness.md` | **No change expected** — stream-independence is already documented (random_service.hpp:14-20); `kSearchStreamKey` joins the per-system-key convention SIM-044 recorded (a one-line entry at most, if the doc enumerates keys). |
| `CONTEXT.md` | The new **Concealment** domain term (the state + the three reveal paths + the contest — the domain vocabulary); the **Action**/**Objective**/**Order** entries gain the new members. |
| `include/barricade/world/simulation.hpp` | **No new system** — the canonical order stays ten; the reveal rides movement's write, the contest rides the executor, the gate rides perception (all in-place). |

## 4. Contracts

### 4.1 The vocabulary delta (the complete surface change)

| Surface | Before | After |
|---|---|---|
| `ActionKind` | 7 kinds (move, openDoor, closeDoor, wait, follow, stop, attack) | 9 (+`kHide` — registry id 8; +`kSearch` — registry id 9) |
| `ObjectiveType` | 7 types | 9 (+`kHide`; +`kSearchArea`) |
| `PredicateKind` | 8 predicates | 10 (+`kHidden`, +`kSearched`) |
| `GenerationRuleId` | **7 rules** (the character-side `kRemainWithGroup` included — objective_generation.hpp:139) | 9 (+`kSearchHidden`; +`kHideSelf`) |
| Event types (`AnyEvent`) | 30 | 31 (+`SearchResolved`) |
| `PlayerOrder` | 2 variants (`MoveToRoom`, `StayPut`) | 3 (+`Hide`) |
| Components | — | +`ConcealmentState` (both kinds, at spawn, never detached) |
| Random streams | `kAttackStreamKey` | +`kSearchStreamKey` (the search contest's draw) |
| New constants | — | `kSearchBaseChance` (0.5), the three contest weights (0.3 each), `kSearchSightGap` (`SimDuration{2}`) — all isolated placeholders, flagged SIM-063 |
| `ThreatCapabilities` | `canAttack`/`canRetreat` resolved; `canHide` unread | `canHide` resolves (the `kHideSelf` gate — threat.hpp:148) |

Note on the rule count: the enum holds **seven** rules today (the
character-side `kRemainWithGroup` counts — the enum was founded with it),
so the delta is 7 → 9, not 6 → 8.

### 4.2 A threat's turn — hunting a hidden character (canonical, end to end)

The setup: a character in the threat's room issues the `Hide` order → the
`kHide` objective commits → the plan `[kHide]` engages → the `kHide`
action completes → `ConcealmentState.hidden = true` (D4/D11).

1. **Perception** (shipped, gated): the threat's `detectSameRoom` walks
   the observables and **skips the concealed character** (D3 — the gate
   after the same-room compare, before the range gate); hearing is
   untouched (the character makes no noise model — SIM-048); no
   `ObservationMade` publishes; the character's belief entry ages —
   `lastObserved` passes `kSearchSightGap`.
2. **Generation** (SIM-042's walk, belief-only): `kSearchHidden` fires —
   `canSearch` + the fresh `kRoom` belief + the believed room == own room +
   the live character + the unobserved gap → the `kSearchArea` candidate
   (0.8 × scale) with `SearchAreaTarget{lastKnownPosition}`;
   `pursueTarget` also fires (0.7 — the same fresh belief) but loses the
   composition (D9 — search beats pursue: no churn after a position that
   cannot be seen); `kAttackTarget` fires only while the belief is still
   inside attack's freshness window (0.9 — the blind swing owns that case,
   D9; a landed hit reveals the victim); `kHideSelf` does not
   fire (a fresh character belief exists — its negative trigger); the
   guard rule stands down (a belief exists).
3. **Collection** (SIM-021): the premises hold (the `rulePremiseHolds`
   cases — fail-closed); the candidates enter the evaluation set.
4. **Scoring and selection** (SIM-022/023/037): the search's priority
   leads; the `kSearchArea` candidate commits (`kPersistent` — the intent
   survives plan interruption); the runner-up (pursue) stays in the pool.
5. **Planning** (SIM-025): the `kSearchArea` goal mapping —
   `roomContaining(point)` (the point validation — `kPointOutsideRooms`
   fail-closed) → goal `SearchedPredicate{room}`; the threat is already in
   the room → the plan `[kSearch]` (else `[kMove, kSearch]` — D10); the
   search grounds against the simulated state (no preconditions to fail).
6. **Execution** (SIM-027): the start pipeline — the condition gate
   (`actionPossibleNow` — fatigue permits), the commit (`ActionStarted`),
   the duration runs (never satisfied — D5); the completion applies
   `resolveSearch`'s resolution block: the contenders (concealed agents in
   the room — authoritative reads; the simulation **knows** where the
   character is), the contest p (awareness × stealth × agility — the
   centred terms), **one seeded draw** on `kSearchStreamKey`.
7. **The outcomes** (D5 steps 5–7):
   - **Found**: the character is revealed (D2 path 3) + `ObservationMade`
     publishes (reason `kSameRoom`, **confidence = p** — the first graded
     record) + `SearchResolved{kFound}` + `ActionCompleted`; the belief
     fills through the shipped handler — the position is known, fresh;
     next turn pursuit/attack compose normally (the fresh-belief rules
     fire; the unobserved-gap gate re-arms only when the belief ages past
     the gap again).
   - **Missed**: `SearchResolved{kMissed}` + `ActionCompleted`; the
     character **stays hidden**; no observation — the belief does not
     refresh; the next turn re-fires the search (the gap gate still holds)
     — the hunt continues, seeded independently per draw.
   - **No concealed contender**: `SearchResolved{kNoConcealed}` (the
     invalid target marker — the character revealed or left between
     generation and resolution; the world moved — the resolution-time
     truth answers honestly).
8. **Reconciliation** (SIM-028): the plan completed → the objective
   completes; the next turn's generation re-fires what the beliefs now
   want (the search again on the remaining gap, the lurk rule if the
   character left and the belief aged, the guard with nothing fresher).

### 4.3 Determinism

- **The search stream** (SIM-006): **one draw per contested resolution**
  (`chance(p)`), from the stream `kSearchStreamKey` names. The
  stream-independence property (random_service.hpp:14-20): the search's
  draws never affect any other stream (the attack stream included — the
  two consumers coexist); a draw happens **only when a concealed contender
  exists** — the no-contender path consumes nothing, so the stream's state
  advances predictably with the contest population.
- **The orderings**: the contender set walks `findObservables` in
  **ascending token order** (perception.cpp:69 — the determinism by
  construction) and the contest picks the **lowest token** (D5 step 2 —
  one contender per resolution; two hidden contenders resolve in token
  order across successive searches); the resolution block's step order is
  fixed (D5); the generation walk's order is shipped.
- **The arithmetic**: the contest formula's term order is fixed
  (base × awareness × stealth × agility — the `effectiveRangeFrom`
  posture: the arithmetic order is part of the contract, bit-identical at
  neutral); `p` is clamped [0, 1] at the arithmetic site; every attribute
  fraction passes through `attributeFractionNormalised` (non-finite →
  neutral — the fail-closed direction, the SIM-036 posture).
- **Perception stays randomness-free**: the vision gate is a pure
  function of world state (Q1-A — the rejected branch B is exactly this
  invariant's violation); the only new RNG in the codebase's hiding surface
  is the one executor draw.
- **The pins**: twin worlds + the same seed → bit-identical
  found/missed sequences, concealment states and event digests (§5.6);
  the golden-draw pin follows the SIM-006 posture (the raw `next()` stream
  pinned with golden vectors; the distributions tested by range and
  frequency — `chance`'s degradation is pinned: p 0 → never, p ≥ 1 →
  always, non-finite → the neutral path).

### 4.4 Fail-safe and fail-closed

- **Missing `ConcealmentState`** → read as "not hidden" (the fail-safe
  accessor — the shipped behaviour is bit-identical for any hand-built
  agent; D3).
- **No concealed contender at resolution** → `SearchResolved{kNoConcealed}`
  (the world moved under the search — generation's belief is not
  resolution's truth; the honest answer, no draw).
- **Non-finite attributes** → neutral 0.5 at the normaliser (the contest
  reduces to the base chance — the fail-closed direction; the
  `attributeFractionNormalised` contract).
- **`p` out of range** → clamped [0, 1] at the arithmetic site; `chance()`
  degrades out-of-range values naturally (the `RandomStream::chance` doc —
  the SIM-044 D6 posture).
- **`kSearchArea`'s point** outside every room → the goal mapping's
  `kPointOutsideRooms` / `kUnknownRoom` invalid-context arms (the
  `kInvestigate` precedent — goap_planner.cpp:732-745; no plan, honest).
- **`kHide` on an already-hidden agent** → the order's idempotent no-op
  success (D11) / the action's `isSatisfied` skip (D4) — no churn, no
  double write.
- **`kHideSelf` on an already-hidden threat** → no candidate (the trigger
  checks the state — no churn; D8).
- **The vocabulary**: every new table row and enum member is
  completeness-asserted at the add site (the generative folds fail the
  build on a half-wired kind); the event's three places fail closed (the
  trait specialisation); the order variant's visit is fail-closed
  (the closed-sum doctrine).
- **Capability gates degrade silently** ("permissions, never obligations"
  — SIM-040's posture): `canSearch`/`canHide` unset → the rules produce
  nothing, no churn, no warning.

## 5. Test plan

Suite `tests/test_hiding.cpp`, tag `[hiding]`, named seed (the
SIM-042/043/044 fixture pattern — authored definitions; door-connected
rooms for the movement cases): a **full** threat (vision + hearing,
`canSearch` (+ `canHide` variant), authored attributes), **variant**
definitions for the gates, and character fixtures with authored attributes
(for the modulation pins). Two harness shapes, as each case needs:
**end-to-end** (the full recipe — `installKnowledge` +
`installActionExecutor` + `installDecisionLoop` +
`installSimulationSystems`, `SimHarness` stepping) for the composed
behaviours, and **handler-level/unit-level** composition for the pins.

1. **Concealment gating (AC4)** — a hidden character is not seen by
   vision: the threat observer **and** the character observer (symmetric —
   Q2-A); the gate order pinned (same-room → concealment → range: a
   concealed target at zero range is still unseen); the non-hidden path
   **bit-identical** (the SIM-036/040 pin suites pass **unmodified** — the
   neutral-preservation pin); the missing-component fail-safe (a
   hand-built agent without the component is seen as before).
2. **Hearing unaffected** — a concealed agent within a hearing radius is
   still heard (`detectHearing` untouched — the pin; the SIM-048 seam
   recorded, not tested as behaviour).
3. **Hide lifecycle (AC1)** — the `Hide` order → the `kHide` objective
   commits → the plan `[kHide]` engages → `ActionStarted` → the duration
   elapses → the state write → `ActionCompleted` (the ordering pin — the
   state precedes the event); the idempotent re-order (already hidden →
   no-op success, no second commit); interruption mid-action (the
   concealment never lands — `kInterruptible`); the threat lurk variant
   (`kHideSelf` → the same chain, threat-side).
4. **Movement reveal (D2)** — room-changing movement (the door crossing)
   reveals; **same-room movement does not** (the within-room shuffle
   keeps the concealment — the pin that makes big rooms hideable).
5. **Attack reveal (D2)** — a hit on a concealed victim reveals the
   **victim**; a miss does not; **attacking while hidden does not reveal
   the attacker** (the stealthy strike — the documented asymmetry).
6. **Search contest (AC2/AC5)** — twin worlds + the same seed →
   bit-identical found/missed sequences (the determinism pin — §4.3);
   success → the contender revealed + `ObservationMade` (belief fills) +
   `SearchResolved{kFound}` + **graded confidence == p** (the first
   grader's pin — the field is no longer flat 1.0 on this path); failure →
   `SearchResolved{kMissed}`, the contender **stays hidden**, no
   observation, no belief refresh; no contender → `SearchResolved{
   kNoConcealed}` (the invalid target marker); **one contender per
   resolution** (two hidden contenders — the lowest token resolves first,
   the next search gets the other).
7. **Attribute modulation (AC3)** — the contest's terms pinned: searcher
   awareness up → p up; target stealth up → p down; target agility up →
   p down (Q4-A — the defender's term); neutral/neutral/neutral →
   `p == kSearchBaseChance` exactly (the neutral anchor); non-finite
   attributes → the neutral path (fail-closed); the clamp at [0, 1].
8. **The search rule trigger (D8)** — fires on the unobserved gap (the
   belief older than `kSearchSightGap`, believed room == own room);
   **silent when recently observed** (the gap gate — pursue/attack own
   the visible case); `canSearch` off → nothing (the premise exclusion —
   the SIM-042 m1 pattern); the `rulePremiseHolds` cases (fail-closed —
   the load-bearing regression net).
9. **The threat lurk rule (D8)** — `canHide` idles hide (`kHideSelf`
   fires when no fresh character belief and not hidden); non-`canHide`
   threats unchanged (the guard rule's behaviour bit-identical — the
   matrix pin); already-hidden → no candidate.
10. **Composition pins (D9)** — search beats pursue when the target is
    hidden (the selection pin — the 0.8 vs 0.7 ordering; the margin
    dynamics recorded honestly, SIM-044 §8.3 Finding 3's family);
    attack still beats search (the fresh-belief case — the blind swing
    ships untouched); retreat above both (the post-retreat re-engagement).
11. **Explainability (AC5)** — every outcome publishes exactly one
    `SearchResolved` with a closed reason key (the three-way matrix);
    the success path's `ObservationMade` carries the graded confidence;
    the failure paths keep riding `ActionFailed`'s closed channel where
    the action itself fails (the start-time refusals).
12. **The planner pins (D10)** — `kHidden`/`kSearched` `holdsSim` +
    `applyEffects`; the goal mappings (`kHide` → `[kHide]`; `kSearchArea`
    → `roomContaining` → `[kMove?, kSearch]`; the point-validation
    fail-closed arms); the authoritative lens (`kHidden` reads the real
    state — the honest answer; `kSearched` → false fail-closed — the
    `AttackedPredicate` precedent).
13. **The scoring-table consistency** — the new rows finite and in-range
    (the compile guard; the suite pins the actual values and the weight
    sum — the existing scoring-suite pattern); the exerting set
    (both true — the damping composes).
14. **The event catalog** — `SearchResolved`'s three places (the variant +
    the trait — the compile pin); the digest includes it; the
    stream-order pin (the writes → `SearchResolved` → `ActionCompleted`).
15. **Character-chain regression** — bit-identical where the additions
    are additive (the vocabulary grows; character behaviour changes only
    where the player orders a hide — the full suite green is the global
    form).

**Gate**: the full suite green before and after — baseline **770 cases /
273,575 assertions** (the suite run green at HEAD `f5cd700`, verified
2026-12-30); this ticket adds the `[hiding]` suite; zero regressions
beyond mechanical count-pin updates.

## 6. Follow-ups (ticket-indexed)

- **SIM-046** — the encounter: the escape/hiding interaction (the ticket's
  AC — this ticket's contest is its raw material); **fear-driven
  autonomous character hiding** (Q5's recorded deferral — the trigger
  semantics land with the encounter); **the fear-wiring seam for search
  discoveries** (D5's recorded note — `ThreatDetected` is not emitted by
  search; a "someone is looking for me" response reads `SearchResolved`
  on the contender's side — the encounter owns whether it fires); and
  **the unowned character-autonomous-escape gap** — *recommend a follow-up
  issue*: fleeing a threat's room without an order has no ticket home in
  the index (Q5-A ruled the hide trigger; escape is a different response
  and stays unowned — recorded for the owner, as SIM-044 recorded the
  health-0 gap for SIM-051).
- **SIM-063** — the archetypes tune **every placeholder this ticket
  ships**: `kSearchBaseChance` (0.5), the three contest weights (0.3 —
  including the agility hook Q4-A spent), `kSearchSightGap` (`SimDuration{2}`),
  the `kHide`/`kSearch` durations (`SimDuration{1}`), the fatigue costs
  (+1/+2), the scoring rows (`kHide`/`kSearchArea`), the rule priorities
  (0.8/0.35 — and the search-vs-pursue margin's edge, D9's recorded
  note), and the **ambush archetype** (Q2-A's enabled consumer — the
  `canHide` threat that lurks).
- **SIM-048** — the noise model: the stealth→noise change-map entry
  (D3's recorded seam — hiding is not hearing-protection until the
  audibility policy lands); the hearing audibility policy (what a
  concealed agent's actions emit); the attack's acoustic consequences
  (the stealthy strike's other half — D2's recorded note).
- **SIM-054** — lighting: feeds the same concealment gate (Q3-A's seam —
  the binary state stays; the *probability* of the hide succeeding, or
  the gate's per-lighting evaluation, is the lighting ticket's design
  against this component — no rework required).
- **SIM-055** — object interaction: the environmental concealment
  modifiers (cover, containers) join the same seam (Q3-A).
- **SIM-066** — the threat diagnostics: the search decisions would record
  here (the `SearchResolved` feed — the why-log's landing zone; the
  store-key generalisation stays an alternative, the SIM-043 D5 note).

## 7. Open questions (for the owner)

All five forks were put to the owner and **ruled on 2026-12-30: the owner
agreed Q1–Q5 as recommended.** The rulings are recorded here as decided;
the design above (§2) is the frozen implementation target.

- **Q1 (D3/D5) — contest mechanics.** **Ruled: A — hybrid.** Deterministic
  vision gating (concealed = not seen by vision, full stop) **plus** a
  seeded search-contest roll confined to the executor's resolution block
  (the `resolveAttack` template). Perception stays randomness-free; the
  roll lives in the action executor on a dedicated stream key
  (`kSearchStreamKey`). Rejected: **B** (fully probabilistic detection —
  breaks perception's no-randomness invariant + rewrites shipped
  detection); **C** (deterministic always-find — the ticket's failure
  clause unmeetable).
- **Q2 (D1/D8) — threat concealment.** **Ruled: A — symmetric.** One
  concealment state, kind-agnostic gating; `canHide` (threat.hpp:148,
  unread since SIM-039) gets its consumer now via a threat hide rule
  (ambush posture). Retires the last dormant flag; enables SIM-063's
  ambush archetype.
- **Q3 (D3/§1.3) — environmental modifiers.** **Ruled: A — agent-side
  concealment only this ticket.** No environmental data ships (lighting is
  SIM-054, sound SIM-048, object interaction SIM-055; the house refuses
  dormant stubs). The detection gate is defined so those tickets feed the
  same seam later without rework.
- **Q4 (D5) — agility/evasion hook** (SIM-036 explicitly left the ruling
  here). **Ruled: A — spent now.** Agility joins the SEARCH-CONTEST roll
  as the defender's term (not the range arithmetic; `effectiveRangeFrom`
  keeps its two-input shape). Neutral-preserving, flagged for SIM-063.
- **Q5 (D11) — character hide trigger.** **Ruled: A — player order only**
  (a `Hide` order variant, mirroring MoveToRoom/StayPut). Fear-driven
  autonomous hiding recorded against SIM-046. **NOTE**: character
  autonomous **escape** remains unowned by any ticket — a follow-up issue
  is recommended (§6).

## 8. Implementation record

_Appended at implementation (2026-12-30). The ticket landed as one
uncommitted bundle for the owner to commit; issue #45 stays open for the
owner to close._

### 8.1 Files as built

**New files:**

- `include/barricade/world/concealment.hpp` + `src/world/concealment.cpp`
  — `ConcealmentState { bool hidden = false; }` + the fail-safe
  `findConcealment` resolver (the findSenses posture); the binary rule,
  the three reveal paths, and the recorded seams (SIM-054 lighting /
  SIM-048 sound feed the same gate; noise has no model) in the file doc.
- `tests/test_hiding.cpp` — the `[hiding]` suite: 16 test cases, all
  §5-plan intents, named seeds `kHidingSeed` / `kHidingMissSeed` with
  their verified draw scripts in the header.
- `docs/proposals/sim-045-hiding-and-detection.md` — this document.

**Production — headers:** `action.hpp` (kHide/kSearch kinds — registry
ids 8/9; kNone parameters; empty preconditions; the +kHidden/+kSearched
effect rows; SimDuration{1} estimates, 1.0f costs, interruptible; the
kHidden/kSearched PredicateKinds + payloads + variant + traits),
`action_executor.hpp` (the per-kind contract rows + the determinism
paragraph — the second production RNG draw), `events.hpp`
(`SearchOutcomeReason` + `SearchResolved` — AnyEvent alternative #31,
trait-specialised), `objective.hpp` (kHide/kSearchArea types +
`HideTarget{}`/`SearchAreaTarget{point}` + the kind table + variant +
traits), `objective_generation.hpp` (kSearchHidden/kHideSelf + the rule
rows — priorities **0.8**/0.35), `objective_scoring.hpp` (the two byType
rows {0.5,0.1,0.2}/{0.7,0.3,0.3} + the exerting-set additions),
`orders.hpp` (the `Hide` order variant), `threat_objectives.hpp`
(`kSearchSightGap` — shared by the rule body and its premise re-check),
`physical_condition.hpp` (the fatigue rows {kFatigue,1}/{kFatigue,2},
gated), `perception.hpp` (the gate in the rule docs).

**Production — sources:** `character.cpp`/`threat.cpp` (the spawn
attaches — both kinds, always attached), `perception.cpp` (the
concealment gate in `detectSameRoom`; `detectHearing` untouched),
`movement.cpp` (the crossing-flip reveal — the movement system's only
room-transition site), `action_executor.cpp` (the isSatisfied cases, the
kHide completion's state write, `resolveSearch`, the attack-hit reveal,
the isolated constants block — `kSearchStreamKey`, `kSearchBaseChance`,
the three weights), `goap_planner.cpp` (SimState's hidden/searched +
holdsSim/applyEffects arms + the two goal mappings),
`objective_generation.cpp` (the two `rulePremiseHolds` cases),
`objective_instance.cpp` (the validity arms), `orders.cpp` (the Hide
handling), `predicate_eval.cpp` (the two lens arms — kHidden reads the
agent's real state; kSearched answers false fail-closed),
`threat_objectives.cpp` (the rule bodies + the dispatch appends),
`CMakeLists.txt` (the new source).

**Test pins (mechanical only):** `test_action_definitions.cpp`,
`test_world_state.cpp`, `test_objective_selection.cpp`,
`test_threat_attacks.cpp`, `test_goap_planner.cpp`,
`test_objective_definitions.cpp`, `test_objective_generation.cpp`,
`test_objective_scoring.cpp`, `tests/CMakeLists.txt`.

**Docs:** `perception.md`, `threats.md`, `objectives.md`, `actions.md`,
`action-execution.md`, `attribute-modifiers.md`, `movement.md`,
`orders.md`, `knowledge.md`, `attributes.md` (one-line), `CONTEXT.md`
(concealment as a domain term) — every SIM-045 deferral note resolved,
the evasion hook recorded as spent.

### 8.2 Deviations and ripples

1. **kSearchHidden priority 0.75 → 0.8** (the one value change from the
   drafted design, pre-authorised as a minimal composition fix). The
   measured arithmetic: all six factors contribute positively, so
   pursuit's higher risk/effort row ({0.7,0.4,0.4} vs {0.7,0.3,0.3})
   out-scores search's lower row — the 0.05 priority gap alone
   contributed only 0.015 utility, and at 0.75 search lost the
   uncommitted frame 0.440-vs-0.450. At 0.8 search wins 0.455-vs-0.450.
   D9's ordering holds (attack 0.57 > search 0.455 > pursue 0.450).
   SIM-063 owns the final value.
2. **The committed-frame margin finding** (D9's edge, measured): shipped
   generation commits both candidates, so search starts SECONDARY behind
   a held pursuit primary and cannot switch from it at ANY priority
   (it would need p > 1.28) — the shipped kind-neutral margin dynamic,
   not a ticket regression. The pipeline composes correctly via
   **promote-after-churn**: pursuit's 1 s `kFollow` completes →
   `completeObjective` → search promotes to primary → `kSearch` executes
   → the contest resolves (measured over 6 turns; search owns the hidden
   case within 2 turns). Pinned as test case 13. SIM-063's turf.
3. **`kSearchSightGap` lives in `threat_objectives.hpp`**, not the
   executor's constants block — it is shared by the rule body and its
   `rulePremiseHolds` re-check (one trigger, two measurement points).
4. **The Hide order commits an ad-hoc kPersistent kHide definition**
   (mirroring MoveToRoom's player-intention treatment); the generated
   kHideSelf objective stays kTransient per D7.
5. **The planner's `applyEffects` re-binds the parameterless kSearched
   effect to `sim.room`** — kSearch searches the agent's current
   simulated room (the room the goal mapping validated).
6. **kExertingObjectiveTypes** mirrors the shipped table's actual values
   (kAvoidArea/kRetreat = false) and adds true/true for the new types.
7. **kActionConditionGated = true for both new kinds** — the table's
   completeness assert forces an entry; gated is consistent with the
   shipped rule "every kind declaring a positive fatigue effect is
   exertion" (the SIM-032 four + SIM-044's attack). SIM-063 can revisit.
8. **ThreatState's reserved drawer (threat.hpp's SIM-045 note) is spent
   elsewhere**: Q2-A's symmetry ruling made concealment a kind-agnostic
   component rather than threat-side runtime state; threats.md records
   where the reservation landed.
9. **resolveSearch design choices** (within D5's spec): ONE contender
   per resolution (lowest token — later searches get the next); NO draw
   when no concealed contender exists (a stream's draws depend on the
   draw count — SIM-006 — so drawing for an empty room would shift every
   later draw); the CLAMPED probability rides out as the observation's
   confidence (an out-of-range probability must not ride out as a
   confidence either).
10. **Test-side findings** (no production changes): hearing
    reason/confidence are system-stamped (R5), not rule-stamped; the
    attack-reveal cases seed the attacker's belief first (kAttack's
    kKnowsAgent precondition); repeat searches need an explicit
    `completeObjective` between them in the handler-level harness (the
    executor reads the PRIMARY slot only); one digest-ordering pin
    corrected to observation-before-resolution.

### 8.3 Findings and owner decision points

- **None was fixed unilaterally.** The 0.75→0.8 bump is a mechanical
  placeholder adjustment inside the implementation's pre-authorised
  scope (SIM-063 owns the final value); the committed-frame margin
  dynamics are shipped kind-neutral behaviour, recorded for SIM-063.
- **Recommended follow-up (owner's call)**: character autonomous escape
  remains unowned by any ticket (§6) — a follow-up issue is recommended
  before SIM-046 leans on "escape/hiding".
- **SIM-063's tuning list** (all flagged in code): `kSearchBaseChance`
  0.5, the three contest weights 0.3, `kSearchSightGap` 2 s, the
  durations {1}, costs {1.0}, the fatigue rows {1, 2}, the scoring rows,
  the priorities 0.8/0.35, and the promote-after-churn margin dynamics.

### 8.4 Review rounds

- **Staged lead review** (recorded honestly — this round ran the lead's
  per-stage review rather than two independent review agents): the
  foundation diff (gate placement after same-room/before range, the
  movement reveal's write-before-event order, the full `resolveSearch`
  block, the concealment header), the decision side (the planner goal
  mappings, the rule bodies against the shipped rule idioms, the Hide
  order handling), the docs pass (citation spot-checks against the
  tree, deferral resolutions, the proposal's priority corrections), and
  an independent clean rebuild + full-suite re-run (§8.5). The owner may
  request an independent review round before committing.

### 8.5 Verification

- Baseline at ticket start: **770 cases / 273,575 assertions** (the
  SIM-044/103/104 state). Intermediate stages: 273,633 (foundation —
  +58 mechanical pins), 273,793 (decision side — +160 pins); no
  behavioural test broke at any stage.
- **Final (lead's independent clean rebuild + full run): 786 test cases
  / 274,488 assertions / 0 failures**, exit 0. Delta from baseline:
  +16 cases / +913 assertions (the new `[hiding]` suite 16/695 + the
  mechanical pin growth 218).
- The tools build clean with `BARRICADE_BUILD_TOOLS=ON` (verified
  out-of-repo during the decision side).
- Determinism: the one new draw lives on the isolated `kSearchStreamKey`
  (SIM-006 stream-independence — the attack stream and every other
  stream are unaffected); perception stays randomness-free; the
  twin-world pin (test case 10) holds the observation and
  SearchResolved streams bit-identical across identical worlds + seed.