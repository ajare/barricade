# SIM-043 — Implement threat planning and movement (proposal)

| | |
|---|---|
| **Ticket** | [#43 — SIM-043: Implement threat planning and movement](https://github.com/ajare/barricade/issues/43) |
| **Milestone** | M4 — Threat AI |
| **Difficulty** | `hard` | **Priority** | `high` |
| **Depends on** | SIM-042 ✅ (#42, committed — objectives commit, owner domain `AgentId` shipped), SIM-025 ✅ (#25, GOAP planner), SIM-012 ✅ (#12, movement system) — all three blockers closed |
| **Unblocks** | SIM-044 (#44, attacks), SIM-045 (#45, hiding), SIM-063 (#63, archetypes) |
| **Status** | **Implemented** — owner agreed Q1–Q2 as recommended (Q1-A: threats attach `PhysicalCondition` at spawn; Q2: retreat defers whole to SIM-044); implementation and both review rounds complete (uncommitted, pending merge), §8 records it |

## 0. Overview

SIM-042 committed threat objectives and left them **inert** by design: its D6
deferred "the threat decision chain (collection → scoring → selection →
commit for threats, the threat sweep walk, threat diagnostics)" to this
ticket. SIM-043 is the ticket that activates them. Its hard core is a domain
completion, not new behaviour: the whole acting chain — movement (SIM-012),
planning (SIM-025), plan management (SIM-026), collection and selection
(SIM-020/021/023), execution (SIM-027), the decision loop (SIM-028) — is
typed on `CharacterId` end to end. SIM-042 widened the owner domain at the
objective layer (the `AgentId` domain, D1) and said explicitly where the rest
stands: *"the character decision chain stays `CharacterId`-typed … SIM-043
brings the threat chain."* This ticket completes that widening — the chain's
agent parameters, walks, record keys and event payloads move to `AgentId`,
with kind-scoped dispatch exactly per SIM-042 D2's pattern — and resolves the
one fork the widening exposes: **the condition gate**. Threats spawn without
a `PhysicalCondition`, and the shipped gate is fail-closed on a missing
component ("an agent whose condition cannot be resolved cannot be proven
able"), so threats cannot plan or execute *anything* until this ticket
settles whether threats attach one (recommended, D7/Q1) or are exempt (D7).

What ships without any new behaviour: **pursuit** (SIM-042's `kPursueTarget`
→ `kFollow` → the shipped minimal-tracking plan), **search**
(`kSearchLastKnown` → `kInvestigate` → point→room → `kMove`), **investigate**
(the hearing rule, same execution), **guard** (`kGuardLocation` → `kStay` →
empty plan) — the four SIM-042 rules become executable through shipped
planning and execution machinery. The ticket's replanning requirements
("replan when a target is lost or a route becomes invalid") are shipped
mechanisms now exercised for threats: the knowledge-lens staleness verdict,
the sweep's validity endings, movement R3's re-plan-or-give-up, and the
executor's fail-bridge. No new canonical system lands (the order stays at
ten), no new `ActionKind` lands, no new event type lands. **Hide** defers
(SIM-045 — SIM-042 D3.4's owner ruling stands); **retreat** defers whole to
SIM-044 unless the owner overrides (D8/Q2): it has no trigger input until
attacks exist, and shipping its vocabulary now would be a dormant stub — the
shape the no-stub discipline refuses twice already.

## 1. Scope

### 1.1 Ticket details and acceptance criteria

| Ticket detail | Where it lands |
|---|---|
| "Allow threats to plan and execute pursuit, search and other movement" | The chain widens to `AgentId` (D1): threat selection → threat planning (the same `PlanningContext`, D3) → threat execution (D4) → threat movement (D2), composed in the existing systems' walks. No new system; no new behaviour layer. |
| "Define threat-specific actions using the common action model" | **No new `ActionKind`** (D6): the common action model *is* the definition mechanism — pursuit is `kFollow`, search/investigate is `kMove` grounded through the `kInvestigate` point→room mapping, guard is `kStay` (empty plan); threat-specificity is authored data (definitions: capabilities, senses, preferences, attributes), never new kinds (SIM-039's "no subclassing — variety is data"). |
| "Reuse navigation and movement systems" | D2 — the legs/crossings machinery carries no character-specific data (movement.hpp's scope boundary recorded exactly this); the request API re-types to `AgentId` and the write path becomes a kind-scoped dispatch (SIM-039 D7's decision, taken: **generalise**, not a threat arm). Navigation is reused untouched. |
| "Support pursuit, search, guarding, hiding and retreat where supported by capabilities" | Pursuit/search/guard ship as compositions (D6). Capability gating stays at **generation** (SIM-042's rules gate `canSearch`/`canGuard`; a threat's only objective source is those gated rules — no order channel — so the action layer needs no second gate). **Hide** defers (SIM-045, SIM-042 D3.4 ruling). **Retreat** defers whole (D8/Q2 — no trigger input exists until SIM-044). |
| "Replan when a target is lost or a route becomes invalid" | Shipped machinery, now exercised for threats (D6): staleness of the plan's knowledge assumptions (target moved or forgotten) → `replan`; sweep's validity endings (target dead → `kTargetInvalid` → abandoned → plan discarded); movement R3 (blocked crossing → re-plan to the same destination, or give up `kNoRoute` → the executor's fail-bridge → the persistence differential → silent retry). Pinned §5.4–§5.6. |
| "Ensure threats obey the same physical world constraints as characters" | D2 — doors resolve live at crossings (R2), routes are real graph edges, the strict-interior invariant holds (movement's validation, shared). D7 — the condition question: under the recommended ruling threats attach `PhysicalCondition` and obey the same fatigue gate; either way the physical-world constraints (doors, paths, rooms) are identical. |

| Acceptance criterion | How it is delivered and pinned |
|---|---|
| "Threats plan and execute movement independently" | The threat unit of work (D5) runs selection + reconciliation inside `runDecisionLoop`; `updateActions` starts its steps; `updateMovement` walks it — each system's walk now covers every live agent in global ascending token order. Pinned: §5.1 (end-to-end pursuit through the canonical recipe), §5.2 (end-to-end search), plus the character-chain regression battery (the full suite green). |
| "Threats can change plans when circumstances change" | Pinned: §5.4 (target moves → the follow plan's assumption goes stale → replan to the newly believed room — full follow-tracking, SIM-028's matrix row), §5.5 (door state changes under a route → R2 crossing behaviour, R3 re-plan-or-give-up, the fail-bridge retry), §5.6 (target destroyed → the sweep ends the holding → the discard handler reclaims the plan). |
| "Threat movement respects doors, paths and other world constraints" | Pinned: §5.5 (a closed door on the route is opened at the crossing and restored; routes exist only through compiled edges; positions stay strictly inside room interiors; a locked door yields no route and the give-up path). The movement layer's own constraints are unchanged code — the threat walk inherits them whole. |
| "Threats can search a last-known location" | Pinned: §5.2 — the search rule commits `kInvestigate { PointTarget }` at the belief's `lastKnownPosition`; the plan reduces the point to its room; the threat walks there and arrives; the objective completes. Belief-vs-truth: the character's post-belief movement never leaks into the plan (the planner's structural information boundary, D3). |

### 1.2 Gap analysis — what already ships

The chain is not missing; its **domain** is. Every layer below shipped, is
tested on its own, and anticipated this ticket by name:

| Shipped by | What it provides to this ticket |
|---|---|
| SIM-012 | The legs/crossings machinery ("carries no character-specific data" — movement.hpp's scope boundary), door policy R2, re-plan-or-give-up R3, the determinism posture, `MovementState` — **already attached to threats at spawn** (SIM-039: "SIM-043 drives it"). |
| SIM-025 | The planner — pure, context-gated, the information boundary structural ("the only `findAgent` call is `findAgent(context.planner)`"). `goap_planner.hpp` recorded this ticket's need verbatim (citing the SIM-025 proposal §5.1): "Threat planning (SIM-039/043) will need an EntityId-based variant when threats are no longer characters-only" — landed as `AgentId` (D3; the `AgentId` domain did not exist when the note was written). The objective→goal mapping covers all three shipped target types already (`kFollow`, `kInvestigate`, `kStay`). |
| SIM-026 | The plan lifecycle, the two-lens validity query (the knowledge lens reads the holder's **own** `KnowledgeBase` — threat plans validity-check against threat beliefs, for free), the persistence differential. |
| SIM-020/021/023 | Generation (pool re-keyed to `AgentId` by SIM-042), collection (holdings + pool + premises — every input query is already `AgentId`-capable), scoring (type-keyed, takes no agent id — SIM-042 D6 verified threat scoring degrades to neutral with **zero scoring change**), selection (margin hysteresis, kind-neutral). |
| SIM-027 | The executor's start pipeline, per-kind contracts, movement-outcome stamps, the interruption matrix, `sweepDeadRecords` — and its §"deliberately absent" named this ticket: "No threat execution … dated to SIM-039" (SIM-043 is the dated ticket). |
| SIM-028 | The unit of work, the reconciliation matrix, the orphan-reclamation handlers (objective-id keyed — owner-agnostic already; they cover threat endings the moment threat objectives are selected and completed). |
| SIM-039/040/041 | The threat spawn set (incl. idle `MovementState`), threat perception, threat knowledge — the belief inputs the chain consumes. |
| SIM-042 | `AgentId`, `findThreatDefinition`, the four committed rules (the executable inputs), and the review's m1 follow-up: the four `rulePremiseHolds` threat cases have no direct coverage and "SIM-043 wires threat collection and is the natural home for that regression net" (§6). |

What is genuinely missing — this ticket's work:

1. **The chain's agent domain.** `startMovement`/`cancelMovement`/
   `findMovement`, `PlanningContext::planner`, `PlanManager::engage`/
   `checkPlanValidity`'s agent parameter, `collectObjectiveCandidates`/
   `sweepInvalidObjectives`/`commitSelection`/`runDecisionSelection(Traced)`,
   the executor's record map and `find`/`interruptAction`, and the three
   systems' walks are all `CharacterId`-typed and character-guarded.
2. **The event payloads.** The movement family (5 structs), the action family
   (4) and the plan family (6) publish `CharacterId`; threat plans and threat
   movement cannot publish through them. SIM-042 re-typed the objective
   family; this completes the chain. `planOwnerCharacter` (SIM-042 §7.2
   item 6's flagged caveat — "SIM-043's threat planning must revisit it")
   is the narrowing this ticket retires.
3. **The walks.** `updateMovement` views `CharacterState+MovementState`;
   `updateActions` and `runDecisionLoop` walk `liveCharacters`. Threats must
   join all three in **global ascending token order** (the SIM-012 rule —
   door crossings serialise across kinds, so the order cannot be
   kind-partitioned).
4. **The write path.** Movement writes positions through `setLocation`
   (character-guarded); threats write through `setThreatLocation`
   (threat-guarded). SIM-039 D7 reserved the decision — generalise vs threat
   arm — for this ticket (D2 takes it).
5. **The condition gate.** `conditionPermitsAction(nullptr, kind)` answers
   false — recorded as existing "for SIM-039's threats (until they attach
   one)" (physical_condition.hpp). Threats cannot act until the fork is
   resolved (D7/Q1).
6. **The kind-scoped diagnostics.** The diagnostics store is
   character-keyed (SIM-042 D6); the loop's records and the three outcome
   subscriptions must stop trying to record threat events as characters
   (D5).
7. **The room reads.** The executor's `isSatisfied`/`computeRoute` and
   `predicate_eval`'s `holdsPredicate` read `CharacterState.agent.room`; the
   kind-agnostic read is `findAgent` (the same `AgentState` field for both
   kinds — characters composed, threats standalone).
8. **The docs** — every scope boundary this ticket dissolves says so in
   writing (the change map lists them).

### 1.3 Out of scope

- **Attacks and damage** — SIM-044 (`canAttack` stays unread; under the Q1-A
  ruling the condition component and its widened write guard are already
  attached and ready for the health axis).
- **Hiding and the concealment contest** — SIM-045 (`canHide` stays unread;
  SIM-042 D3.4's owner ruling stands; a hide rule has no trigger input —
  concealment state does not exist).
- **Retreat** — deferred whole to SIM-044 pending Q2 (D8): no trigger input
  exists (attacks are SIM-044; threats have no psychology — recorded), and
  "leave/avoid" has no shipped predicate (`kAvoidArea`'s goal mapping is
  `kGoalUnsupported` — recorded). Shipping the vocabulary now would be
  unreachable by construction — the dormant-stub shape SIM-020's founding
  decision and SIM-042 D3.4 both refused.
- **The threat diagnostics store** — stays character-keyed (SIM-042 D6;
  first-consumer rule: no threat why-log surface exists). A threat
  explanation demand lands the generalisation — SIM-066's territory if it
  comes (D5, §6).
- **A per-threat generation overload** — SIM-042 §4.1 conditioned it on
  consumer demand; none exists (no threat editor surface; the tests compose
  generation at handler level, the SIM-042 pattern).
- **Sub-room pursuit** — `kFollow`'s minimal tracking (SIM-027 D12: the
  target's **known room**) is the shipped semantic; sub-room tracking is a
  gameplay decision no ticket names.
- **The `ThreatDetected` rename** — stays deferred (SIM-040 §6's condition —
  "the first consumer that reads the payload by name" — is still unmet).
- **The movement-event names** — `CharacterMoved`/`CharacterEnteredRoom`
  keep their names when their payloads widen (recorded naming debt; SIM-040's
  rename-deferral precedent — the rename lands with the first threat-facing
  display surface, SIM-046/the editor's threat readouts). The other thirteen
  re-typed payloads are name-neutral already (`actor`, `agent`, `character`
  fields aside, the struct names say no kind).
- **Orders for threats** — the order channel stays character-only (player
  orders; `MoveToRoom`/`StayPut`). Threats have no order path, which is what
  makes the hold check vacuous for them (D5) and keeps capability gating at
  generation (D6).
- **Threat psychology / fear** — stays character-side (SIM-042 D3.4 recorded:
  a threat has no psychology; `PsychologyState` is deliberately absent from
  the spawn set). The fear-magnitude ruling remains re-routed (§6).
- **Scenario/blueprint threat authoring** — SIM-046's encounter (or a format
  ticket) brings it; tests author threats through `spawnThreat` directly,
  the SIM-040/041/042 pattern.
- **The threat sweep's world-wide shape** — the per-agent sweep entry is the
  chain's tool (the decision loop composes it per agent); a world-wide
  sorted sweep walk has no consumer (the loop's walk IS the world-wide
  composition, per agent as it goes).

## 2. Decisions

### D1 — The chain completes its widening to `AgentId` (SIM-042 D1's second half)

SIM-042 widened the owner domain at the objective layer and left the acting
chain character-typed on purpose. This ticket completes the widening with
the same recipe SIM-042 D1 established: **re-type the parameter to `AgentId`
(the domain SIM-042 minted), widen the kind guard from "a live character" to
"a live agent", and let existing `CharacterId` call sites compile untouched
via the implicit upcast.**

- **The surfaces** (the complete list — every one is a parameter re-type
  plus a guard widening, not a rewrite):
  - Movement: `startMovement` / `cancelMovement` / `findMovement` take
    `AgentId` (D2).
  - Planning: `PlanningContext::planner` → `AgentId` (D3).
  - Plan management: `PlanManager::engage` and `checkPlanValidity`'s agent
    parameter → `AgentId`; `replan` is already objective-id keyed and needs
    no signature change.
  - Collection/selection: `collectObjectiveCandidates(Detailed)`,
    `sweepInvalidObjectives`, `commitSelection`,
    `runDecisionSelection(Traced)` → `AgentId`.
  - Execution: the executor's record map re-keys to `AgentId`
    (`(ActionId, AgentId)` stays unambiguous — SIM-027 D2's ruling extends),
    `find` / `interruptAction` / the private transition helpers re-type.
  - The loop: `runDecisionLoop` walks **live agents** (D5).
- **The walks merge, they do not partition.** Each of the three systems
  processes every live agent — characters and threats together — in **global
  ascending token order** (the SIM-012 rule). Kind markers are disjoint (an
  entity carries exactly one), so a merged sorted list is total and
  deterministic; the merge is what lets door crossings serialise across
  kinds (movement.md's token-order argument, extended). Character-vs-
  character order is preserved bit-identically; the change is that threats
  now interleave.
- **Kind-scoped steps follow SIM-042 D2's pattern** — one mechanism, two
  dispatches, where policy differs: diagnostics recording is
  character-only (D5); the hold check is vacuous for threats (no order
  channel → nothing suspends a threat — the same code runs for both kinds);
  everything else (selection, the reconciliation matrix, the start pipeline,
  the stamps) is identical across kinds by construction.
- **Retired:** `planOwnerCharacter` (plan_manager.cpp's narrowing helper —
  SIM-042 §7.2 item 6 flagged it: "sound today only because … threat
  objectives are inert; SIM-043's threat planning must revisit it"). The
  plan events publish the instance owner (`AgentId`) directly; the caveat
  resolves by deletion.

Rejected alternatives: **a parallel threat arm** (a threat movement module,
a threat decision loop, threat-typed managers) — duplicates shipped, tested
machinery the "without duplication" doctrine exists to prevent; SIM-039 D7
reserved exactly this decision and the arm was its rejected side. **EntityId
instead of `AgentId` for the agent parameters** — `EntityId` admits world
objects into agent-typed surfaces (the guard would have to re-establish
agent-ness at every site); `AgentId` is the domain that says "agent" in the
type system, and the guard widens to `findAgent`'s documented posture
verbatim.

Recorded consequences: the event-payload re-typings (§1.2 item 2 — the
ripple list in §3); `planOwnerCharacter`'s deletion; the editor's mechanical
re-typing (`sim_session.cpp`'s payload reads and `app.cpp`'s label formatting
— the `blueprint_editor` GUI target is gated off in this build environment,
so those changes are correct-by-construction but not compile-verified here,
the SIM-042 §7.2 item 2 posture); existing tests compile via the upcast
wherever they pass `CharacterId` (SIM-042 §7.2 item 7's lesson: the implicit
upcast absorbs most of it); **character behaviour is bit-identical** — the
full suite green is the gate.

### D2 — Movement generalises (SIM-039 D7's decision: generalise, not a threat arm)

- **The request API**: `startMovement` / `cancelMovement` / `findMovement`
  take `AgentId`. The kind guard widens from `CharacterState` to
  **agent-shaped**: a live entity with an `AgentState` (the `findAgent`
  resolver — characters' composed component, threats' standalone — one
  signature, both kinds) **and** a `MovementState` (the R1 invariant: always
  present, never detached, on both kinds). Fail-safe posture verbatim:
  invalid/stale/foreign/garbage tokens answer `kFailure`/`nullptr`; world
  objects and future non-agent kinds are rejected (no `AgentState`); never
  throws.
- **The write path**: position writes dispatch **kind-scoped at the one site
  inside movement.cpp** — a threat (a `ThreatState` present) writes through
  `setThreatLocation`, a character through `setLocation`; each module keeps
  its own strict-interior validation rule as a private rule (the
  threat.hpp/movement.md precedent — neither learns the other's internals).
  The legs/crossings machinery itself is untouched: it carries no
  character-specific data (movement.hpp's scope boundary, the SIM-039 D7
  reservation, both said it would generalise).
- **The walk**: `updateMovement` collects every **moving** agent from the
  merged kind views and processes in global token order (D1). The budget is
  `movementSpeed(agilityFraction)` resolved through `attributeFractionsOf`
  — already `EntityId`-typed: **threats move at their authored agility**
  (fail-closed to the neutral baseline where attributes cannot resolve — the
  shipped posture), and a threat that authors nothing walks at
  `kDefaultMovementSpeed`.
- **Unchanged wholesale**: door policy R2 (live resolution at crossings;
  open-pass-restore), re-plan-or-give-up R3 (same destination; `kNoRoute` on
  no route), supersession, the pre-check relocation trigger, the
  zero-delta no-op rule, determinism (token order, fixed arithmetic order,
  no RNG). Threats obey exactly the physical constraints characters do —
  the ticket's wording, structurally.
- **The events**: the five movement-family payloads re-type
  `CharacterId` → `AgentId`. **The struct names stay** (`CharacterMoved`,
  `CharacterEnteredRoom` carry the naming debt — recorded in §1.3; the
  rename lands with the first threat-facing display surface, SIM-040's
  deferral precedent). The executor's stamp handlers key off the re-typed
  payloads with no kind logic (a stamp stamps whatever record exists under
  the token).

### D3 — Planning: one context, both kinds

- `PlanningContext::planner` → `AgentId`. The reservation said "an
  EntityId-based variant" (written before `AgentId` existed); `AgentId` is
  the landing — the reservation's intent ("not characters-only") honoured,
  with the agent-ness in the type (D1's rejected-alternative note: `EntityId`
  would admit world objects into an agent-typed surface). The planner's
  **information boundary is structural
  and covers threats for free**: every agent-information read goes through
  the planner's own `KnowledgeBase` (`findKnownEntity` / `knowsAgent` —
  `EntityId`-typed, threats carry a KB), and the only `findAgent` call is
  the planner's own (`findAgent(context.planner)->room` — kind-agnostic,
  resolves both kinds' location). A threat plans from threat beliefs; that
  is the code path, not discipline.
- **The lenses** need no change in substance: `kInRoom` (self) is already
  kind-agnostic; `kMoving` takes `findMovement` (re-typed, D2); the door and
  room lenses are world-side. The objective→goal mapping is untouched — the
  three types the SIM-042 rules emit map exactly (`kFollow` →
  `{kInRoom{lastKnownRoom(entity)}}`; `kInvestigate` → `{kInRoom{room(point)}}`,
  the strict-interior point reduction; `kStay` → `{kInRoom{own room}}` → the
  empty plan).
- **The bounds** are unchanged: `planningBoundsFor(attributeFractionsOf(owner))`
  — a threat's authored intelligence scales its search exactly as a
  character's does (fail-closed to the shipped caps).
- **The SIM-032 capability gate** at search entry: resolved by Q1 — under
  the recommended ruling (D7-A) threats pass through their component and the
  gate is untouched; under D7-B the nullable overload's contract changes
  (recorded there).
- Determinism, purity and the result vocabulary are inherited whole.

### D4 — Execution: one executor, both kinds

- The record map re-keys to `AgentId` (one slot per agent — SIM-027 D2's
  ruling extends: `(ActionId, AgentId)` unambiguous); `find` /
  `interruptAction` re-type with the guard widening to agent-shaped
  (invalid/dead/foreign → the existing rejection enums, unchanged).
  `sweepDeadRecords`'s posture is unchanged — dead = invisible, now covering
  dead threats (the holdings filter already widened in SIM-042).
- `updateActions`: the merged walk (D1), one transition per agent per turn
  (SIM-027 D4 — extended, not redefined); the start pipeline's check order
  is untouched; the per-kind contract table is untouched — the delegated
  kinds (`kMove`, `kFollow`) now delegate for threats too, and the stamps,
  the interruption matrix, the first-stamp-wins guard and the restart edge
  all extend without change.
- **The room reads widen**: `isSatisfied` (kMove/kFollow) and `computeRoute`
  read the agent's room through `findAgent` instead of `CharacterState` —
  the same `AgentState` field, one signature, both kinds. `holdsPredicate`
  (the shared validation surface) widens the same way — its `kInRoom`
  authoritative read becomes `findAgent(agent)->room`.
- **The condition contact points** (the executor's two: `actionPossibleNow`
  at step start, `applyActionConditionEffects` at completion) re-type to
  `AgentId`; their semantics follow the Q1 ruling (D7). Under D7-A:
  `applyConditionDelta`'s guard widens from `CharacterState` to live-agent +
  component-present — SIM-039's "extends its guard and attaches condition
  then", pulled forward — and `PhysicalConditionChanged` (already
  `EntityId`-typed) announces threat condition changes like any other.
- The `PlanReplanned` stamp handler is objective-keyed — no change.

### D5 — The threat unit of work: selection + reconciliation, unrecorded

- **The walk**: `runDecisionLoop` walks live agents (D1). Per agent: the
  hold check (vacuous for threats — nothing suspends them; the same
  status-check code runs for both kinds), **selection** (the shipped chain —
  sweep → collect → score → select → commit), **reconciliation** (the
  matrix over the primary only; secondaries never execute — SIM-027 D3
  extends). Scoring degrades to neutral for personality and relationships
  (SIM-042 D6 verified their resolvers fail-close for threats). Condition
  is the Q1-A exception: `spawnThreat` attaches `PhysicalCondition::
  healthy()`, and the selection chain resolves it into the scoring context
  — bit-identical to the neutral default at spawn (strain 0 → ×1.0f; §5.9's
  pin holds honestly), but once a threat's fatigue rises above 0 it damps
  exerting-type effort scoring (SIM-037's rule via the shared resolver) —
  Q1-A's consistent consequence that threats tire like characters, not a
  regression. Recorded in §8.
- **The sweep** — SIM-042 D6's recorded gap ("a threat's `kFollow` whose
  target dies stays held-and-eligible until SIM-043 wires the threat loop's
  sweep") closes: the chain's pre-collection sweep runs for threats through
  the same entry, ending invalid holdings (`kEntityDestroyed` on a dead
  target — `validityOfTarget`'s `findAgent` check, kind-agnostic).
- **Diagnostics stay character-keyed** (SIM-042 D6 stands; first-consumer
  rule — no threat why-log surface exists, and the store's content discipline
  — fear/personality/relationship context — is character-chain material).
  The threat unit of work runs the selection chain and records **nothing**;
  the loop's three record appends (`kHold`/`kSelection`/
  `kPlanReconciliation`) are kind-guarded (record iff the agent is a
  character — a `findCharacter` check at the append site). The three outcome
  subscriptions (`PlanFailed`, `ActionInterrupted`, `ActionFailed` — their
  payloads re-typed in D1) become kind-guarded the same way: record iff the
  event's agent/actor is a character. This is the mirror of
  `planOwnerCharacter` — the narrowing resolved at **record** time (a kind
  check) instead of at publish time (a blind cast).
- **Orphan reclamation** needs no change: the discard handlers are
  objective-id keyed and owner-agnostic — they cover threat objective
  endings the moment the chain runs (the objective layer published owner
  `AgentId` in SIM-042). Owner death stays the recorded limitation
  (`purgeAgent` has no shipped caller — SIM-068's territory), extending to
  threats identically.
- Rejected (recorded): **generalise the store key to `AgentId` now** — no
  consumer exists; threat records would churn the ring with no reader
  (memory-only, but pure cost); SIM-066 (the decision-explanation model) is
  the named ticket if a threat explanation demand lands. The rule-provenance
  channel (`ObjectiveCandidate::rule`) already carries threat provenance for
  that day (SIM-042 D6).

### D6 — The behaviours: what ships, and how it composes

**No new `ActionKind` ships.** The ticket's "define threat-specific actions
using the common action model" lands as: the common action model is the
definition mechanism (the `ActionDefinition` registry, the grounding
triangle, the per-kind executor contracts — all shipped), and the threat
behaviours are the shipped kinds dispatched identically for both agent
kinds. The ticket's named set composes as:

| Behaviour | Rule (SIM-042) | Objective → plan | Execution |
|---|---|---|---|
| Pursuit | `kPursueTarget` (fresh same-room belief) | `kFollow { EntityTarget }` → `{kInRoom{lastKnownRoom}}` | `kFollow`: route to the known room; arrival completes the step; target moves → assumption stale → replan (full follow-tracking); target dies → the sweep ends the holding |
| Search | `kSearchLastKnown` (`canSearch`; fresh other-room belief) | `kInvestigate { PointTarget = lastKnownPosition }` → `{kInRoom{room(point)}}` | `kMove`: walk to the room; arrival completes; if the character is there, perception installs a fresh same-room belief and pursuit takes over the next generation; if the belief ages out (the 30 s window), search stops firing |
| Investigate | `kInvestigateDisturbance` (a hearing in window) | `kInvestigate { PointTarget = hearing position }` → same | same `kMove` execution. Entity-agnostic by design (SIM-041's log-scan): a threat investigates a disturbance whatever it was — including another threat's (recorded, not a leak: the hearing log is the threat's own) |
| Guard | `kGuardLocation` (`canGuard`; no fresh character belief) | `kStay` → `{kInRoom{own room}}` — already true → **empty plan** | The engage completes at once; the next turn's reconciliation completes the objective. An idle threat cycles commit→complete every two turns: behaviourally correct (hold position), event churn **recorded, not a defect** — the shipped lifecycle doing its job; an authored guard point that would end the churn is SIM-063's recorded landing zone (SIM-042 D4) |

- **Capability gating stays at generation** — one chain, gated at the top:
  `canSearch`/`canGuard` gate the rules (SIM-042); a threat's **only**
  objective source is those gated rules (no order channel — §1.3), so an
  action-level capability gate would be a second gate with no independent
  trigger, free to drift from the first. The capabilities' attribution
  comments resolve: `canSearch`'s reader is now rule + chain end to end;
  `canGuard`'s likewise.
- **Replanning when circumstances change** (the ticket's wording) is shipped
  machinery exercised for threats — the four endings and their paths:
  1. **Target moved** — the plan's assumption (the believed room) goes stale
     against the threat's own updated beliefs → the reconciliation's
     `kStaleAssumption` row → `replan` → a fresh plan to the new known room
     (SIM-028's full follow-tracking row, verbatim).
  2. **Target forgotten** — the knowledge prune removes the belief → the
     assumption goes stale with it → replan → the planner's knowledge gate
     answers `kNoPlan`/`kGoalUnsatisfiable` (the target is unknown) →
     `failPlan` → the persistence differential (all threat rules are
     `kPersistent` — SIM-042's table) → the holding survives, silent-retried
     (event-quiet) until the target is re-observed — then the held objective
     is plannable again and pursuit resumes — or dies (then swept). The
     dead-weight hold costs memory and a slot, and **selection keeps it**:
     scoring is type-keyed and takes no world handle (SIM-022), so the
     holding's score cannot see its unachievability, and a forgotten target
     produces no higher-scoring challenger of another type to displace it
     (margin hysteresis, SIM-023). That is the shipped posture — "stale
     entries cost memory only" (SIM-023) — extended to threats without
     change; re-observation and death are its two exits.
  3. **Route invalidated** — movement R3: a blocked crossing re-plans to the
     **same destination** (`MovementReplanned`); no route → gives up
     (`kNoRoute`) → the executor's stamp → `ActionFailed{kMovementInterrupted}`
     → `failPlan(kExecutionFailed)` → the differential → retry when the world
     changes (a door opened) — SIM-028's `kFailed` recovery row.
  4. **Target destroyed** — the sweep ends the holding (`kTargetInvalid`) →
     `ObjectiveAbandoned` → the discard handler reclaims the plan (phase 5)
     → the next generation run commits whatever the threat's beliefs now
     want (guard, investigate, nothing).
- **Give-up policy: none** — the stateless silent retry extends (the
  persistence differential + margin hysteresis shape it; no event spam —
  `failPlan`'s guard and the rejections-publish-nothing rule hold for
  threats identically).

### D7 — The condition gate (→ owner ruling Q1)

The fork, stated exactly. The shipped gate is **fail-closed on a missing
component**: `conditionPermitsAction(nullptr, kind)` answers false, and
physical_condition.hpp records why the nullable overload exists — "In M3
every character is spawned with the component, so this overload exists for
**SIM-039's threats (until they attach one)** and for garbage tokens."
Threats spawn without `PhysicalCondition` (SIM-039's recorded component set;
threat.hpp: "A threat that becomes damageable (a SIM-044 decision) extends
its guard and attaches condition then"). Both gate contact points read it:
the planner's entry snapshot (a null snapshot refuses every gated kind —
move/open/close/follow — so **no threat objective is plannable**) and the
executor's `actionPossibleNow` (false → every gated step start fails
`kPreconditionFailed`). The ticket cannot ship without settling this; the
two rulings are:

#### D7-A — Threats attach `PhysicalCondition` at spawn (recommended)

- `spawnThreat` attaches the component (the validate-once default —
  healthy/fresh; `PhysicalCondition::healthy()`'s shape). The write path
  widens as SIM-039 recorded: `applyConditionDelta` /
  `applyActionConditionEffects` re-type to `AgentId`, and the guard widens
  from `CharacterState` to **live agent + component present** (the
  `findAgent` posture; world objects still fail — no `AgentState`).
- **The gate itself — the single rule, the fail-closed posture, the
  thresholds — is untouched.** Planner and executor contact points are
  untouched. `PhysicalConditionChanged` (already `EntityId`-typed) announces
  threat condition changes like any other.
- **Consequences, recorded in full**: threats tire like characters —
  +3 fatigue per completed `kMove`/`kFollow` (strength-scaled through
  `exertionScale` — authored attributes apply), the gate refuses gated kinds
  at fatigue ≥ `kMaxFatigueForAction` (90) — roughly **30 completed move
  actions** — and **no recovery exists** (restoration is SIM-051's territory,
  recorded since SIM-032 Q4). A heavily-exerted threat therefore freezes out
  of gated actions, event-quiet (the silent-retry loop; `kWait`/`kStop` are
  never gated). That is the shipped M3 fact for characters too (they tire;
  recovery is unbuilt) — the ticket's "same physical world constraints as
  characters" wording reads naturally with it, and SIM-044 inherits the
  component and the widened guard for the health axis (attacks damage; low
  health refuses exertion — the rule already covers both axes).
- **Cost**: it pulls SIM-039's recorded sequencing forward ("attaches
  condition then" — SIM-044) — a recorded deviation with its reason (the
  gate must let threats act; attaching is the minimal change that keeps the
  single rule), and the fatigue freeze is a real gameplay consequence the
  owner weighs before SIM-046's encounter (the thresholds are "tuning, not
  structure" — SIM-032 — and SIM-063's archetypes author the attributes).

#### D7-B — Threats are exempt from the condition gate

- The nullable overload's contract flips: a missing component answers
  **true** — "an agent without a condition component is not condition-gated."
  One site (the rule's nullable overload — the planner's snapshot check and
  `actionPossibleNow` both delegate to it); effect application stays
  fail-closed no-op for threats (no component → the delta write fails → the
  executor ignores the result, its existing `static_cast<void>` posture).
- **Consequences**: threats never tire — behaviour is driven purely by
  authored attributes; no freeze, ever. **Costs**: a documented fail-closed
  contract flips to fail-open-at-missing ("cannot be proven able" → "not
  gated") — and the fail-open direction is what **future** component-less
  agent kinds would inherit by default; SIM-044 faces the same fork again
  when damage lands (a damageable threat needs the health axis to gate —
  which this ruling pre-empts by contract rather than by its own decision).

**Recommendation: D7-A.** It keeps the single fail-closed rule verbatim (the
house's core posture), changes no shipped contract the test suite pins, and
lets SIM-044 inherit instead of re-decide. The freeze consequence is real
but is a shipped M3 fact with a recorded recovery home (SIM-051) and
tunable constants. The owner may prefer D7-B (threat-behaviour purity, no
fatigue model until damage demands one); the proposal ships under either —
the difference is confined to the spawn set, the gate's nullable contract,
and the effect path (§3 marks the Q1-dependent rows).

### D8 — Retreat and hide defer (retreat → owner ruling Q2)

- **Retreat** — the ticket names it; SIM-042 D3.4 attributed it "SIM-043/044"
  (action semantics here, trigger state at SIM-044). The no-stub discipline
  refuses the split-as-stub reading: a retreat behaviour needs (a) a
  **trigger** — post-attack withdrawal state (SIM-044) or a fear-like input
  (threats have no psychology — recorded, SIM-042 D3.4); (b) a **goal
  expression** — "leave/avoid" has no shipped predicate (`kAvoidArea`'s goal
  mapping is `kGoalUnsupported` — recorded); (c) a **rule** — nothing
  commits a retreat objective today. Shipping (b)+(c) now produces
  vocabulary unreachable by construction — the exact shape SIM-020's
  founding decision ("the codebase carries no dormant enum values, stubs or
  flags") and SIM-042 D3.4 both refused. **Recommendation: defer retreat
  whole to SIM-044**, where trigger and action land together against a real
  consumer; record as a deviation from the ticket's content list (the SIM-042
  hide-deferral shape, one ticket later). The `canRetreat` attribution
  comment resolves to SIM-044. **The owner may override (Q2)** — the override
  path is explicit: new predicate + action kind + rule now, trigger at SIM-044,
  with a recorded waiver of the no-stub rule (the vocabulary ships dormant —
  the codebase's first, and the owner's call to make).
- **Hide** — SIM-045 (SIM-042 D3.4's owner ruling stands; `canHide` stays
  unread; the concealment contest does not exist yet). No re-opening.

## 3. Change map

Q1-dependent rows are marked; everything else lands under either ruling.

| File | Change |
|---|---|
| `docs/proposals/sim-043-threat-planning-and-movement.md` | **This document** — D1–D8 with the two owner rulings (Q1–Q2), the gap analysis, the change map, the test plan, the follow-up index. |
| `include/barricade/world/movement.hpp`, `src/world/movement.cpp` | `startMovement`/`cancelMovement`/`findMovement` → `AgentId`; kind guard widens to agent-shaped (`findAgent` + `MovementState`); the write-path kind dispatch (threat → `setThreatLocation`, character → `setLocation`) at the one site; the merged walk (global token order); the scope-boundary paragraph resolves (SIM-039 D7's decision recorded). |
| `include/barricade/world/events.hpp` | The movement family (5), the action family (4) and the plan family (6) payloads re-type `CharacterId` → `AgentId`; the movement family keeps its names (recorded debt); docs per struct. |
| `include/barricade/world/goap_planner.hpp`, `src/world/goap_planner.cpp` | `PlanningContext::planner` → `AgentId`; the §5.1 reservation resolves; the lens table and mapping are untouched (docs note). |
| `include/barricade/world/plan_manager.hpp`, `src/world/plan_manager.cpp` | `engage`/`checkPlanValidity` agent parameters → `AgentId`; `planOwnerCharacter` **deleted** (the plan events publish the owner directly); the six plan-event publish sites re-typed; docs. |
| `include/barricade/world/objective_candidates.hpp`, `src/world/objective_candidates.cpp` | `collectObjectiveCandidates(Detailed)` / `sweepInvalidObjectives` → `AgentId` (the SIM-042 D1 "stays character-typed" list resolves). |
| `include/barricade/world/objective_selection.hpp`, `src/world/objective_selection.cpp` | `commitSelection` / `runDecisionSelection(Traced)` → `AgentId`; the context resolvers are already kind-agnostic (fail-closed) — docs only. |
| `include/barricade/world/action_executor.hpp`, `src/world/action_executor.cpp` | Records re-key to `AgentId`; `find`/`interruptAction`/private helpers re-typed; `isSatisfied`/`computeRoute` room reads → `findAgent`; the merged walk; the stamp handlers key off the re-typed payloads; docs (the "no threat execution" absence resolves). |
| `include/barricade/world/predicate_eval.hpp`, `src/world/predicate_eval.cpp` | `holdsPredicate` agent parameter → `AgentId`; the `kInRoom` authoritative read → `findAgent` (the same field, both kinds). |
| `include/barricade/world/decision_loop.hpp`, `src/world/decision_loop.cpp` | The merged agent walk; the threat unit of work (hold check vacuous; records kind-guarded — character-only appends); the three outcome subscriptions kind-guarded; docs (the "character-scoped" boundary resolves). |
| `include/barricade/world/decision_diagnostics.hpp` | **No code change** (the store stays character-keyed — D5); a docs note records the scoping and the SIM-066 landing zone. |
| `include/barricade/world/physical_condition.hpp`, `src/world/physical_condition.cpp` | **Q1-A**: `applyConditionDelta`/`applyActionConditionEffects` → `AgentId`, guard widens to live-agent + component-present; the gate rule and thresholds untouched. **Q1-B**: the nullable overload's contract flips (missing → permit) with its doc; tests re-pin. |
| `include/barricade/world/threat.hpp`, `src/world/threat.cpp` | **Q1-A**: `spawnThreat` attaches `PhysicalCondition` (the recorded "extends its guard" pulled forward); the component-set doc resolves. **Both**: the `canRetreat` attribution comment resolves to SIM-044 (D8); the "acting systems stay character-guarded" paragraphs resolve (perception/knowledge/objectives/acting — the chain is complete). |
| `include/barricade/world/threat_objectives.hpp`, `src/world/threat_objectives.cpp` | **No expected change** — generation shipped; its premise cases get their regression net through collection (§5.8, SIM-042 m1). |
| `tests/test_threat_planning.cpp`, `tests/CMakeLists.txt` | **New suite** `[threat-planning]` — §5's cases, named seed. |
| Existing test files (movement, action execution, plan manager, decision loop, decision diagnostics, objectives candidates/generation/manager, sim session, threat suites) | Mechanical re-typing where they pin the re-typed payloads; the diagnostics kind-guard pins (threat events record nothing); character behaviour pinned bit-identical (the full suite is the gate). |
| `tools/blueprint_editor/src/sim_session.cpp`, `tools/blueprint_editor/src/app.cpp` | Mechanical re-typing of the movement/action/plan payload reads and label formatting (the editor spawns characters only today — behaviour identical; GUI target gated off here — correct-by-construction, the SIM-042 §7.2 item 2 posture). |
| `docs/systems/movement.md` | The scope boundary resolves (agents, both kinds); the request API and write-path dispatch; the merged walk. |
| `docs/systems/planning.md` | The context's planner domain; SIM-025 §5.1's reservation closes; the threat-plan information boundary (structural). |
| `docs/systems/action-execution.md` | The "no threat execution" absence resolves; the record key; the merged walk; the condition contact points per Q1. |
| `docs/systems/decision-loop.md` | The "character-scoped" boundary resolves; the threat unit of work; the diagnostics scoping (D5). |
| `docs/systems/threats.md` | A "Planning and movement (SIM-043)" section; the component-set table (Q1-A: the condition row); the capability attributions resolve (`canSearch`/`canGuard` end to end; `canRetreat` → SIM-044); the boundaries list updates. |
| `docs/systems/objectives.md` | The chain's domain note (the owner domain's second half: collection/selection/execution/loop — `AgentId`); the generation-vs-decision boundary wording if it names the split. |
| `CONTEXT.md` | No glossary change expected (Threat, Belief, Plan, Movement all pre-exist); revisited if the owner wants a term. |
| `include/barricade/world/simulation.hpp` | **No new system** — the canonical order stays ten; the per-system docs note the merged walks (the order list's prose). |

## 4. Contracts

### 4.1 The generalised surfaces (the complete signature delta)

| Surface | Before | After |
|---|---|---|
| `startMovement` / `cancelMovement` / `findMovement` | `CharacterId` | `AgentId` (guard: live agent + `MovementState`) |
| `PlanningContext::planner` | `CharacterId` | `AgentId` |
| `PlanManager::engage` / `checkPlanValidity` (agent param) | `CharacterId` | `AgentId` |
| `collectObjectiveCandidates(Detailed)` / `sweepInvalidObjectives` | `CharacterId` | `AgentId` |
| `commitSelection` / `runDecisionSelection(Traced)` | `CharacterId` | `AgentId` |
| `ActionExecutor::find` / `interruptAction` / record key | `CharacterId` | `AgentId` |
| `holdsPredicate` (agent param) | `CharacterId` | `AgentId` |
| Movement (5) / action (4) / plan (6) event payloads | `CharacterId` | `AgentId` |
| `applyConditionDelta` / `applyActionConditionEffects` | `CharacterId` | `AgentId` (**Q1-A**; Q1-B leaves these) |
| `conditionPermitsAction` (nullable overload) | missing → false | unchanged (**Q1-A**); missing → true (**Q1-B**) |

Every `CharacterId` call site compiles untouched via the implicit upcast
(SIM-042 D1's recorded consequence, exercised again).

### 4.2 A threat's turn (the canonical order, end to end)

With the full recipe installed (`installKnowledge` + `installActionExecutor`
+ `installDecisionLoop` + `installSimulationSystems`), one `scheduler.step`
does, for each threat, in the existing ten systems:

1. `updateMovement` — a threat mid-route consumes its budget (authored
   agility), doors resolve live at crossings, arrivals interrupt nothing
   but the movement's own plan; the merged token order serialises crossings
   across kinds.
2. `updateActions` — the threat's in-flight record is consumed (a stamp
   landed) or its current step starts (the pipeline: satisfaction → registry
   → door resolution → preconditions → condition (**per Q1**) → route →
   commit); one transition per turn.
3. `updatePerception` / 4. `resolveObservations` / 5. `updateKnowledge` —
   the threat observes and believes through the shipped pipeline (SIM-040/
   041 — unchanged); its beliefs age and prune on the shipped schedule.
6. `updateFear` / 7. `updateGroupFear` — character-side; threats are
   structurally invisible (no `PsychologyState`).
8. `generatePersonalObjectives` — character-side; unchanged.
9. `generateThreatObjectives` — the threat proposes from its own definition,
   state and beliefs (SIM-042 — unchanged) and commits or pools.
10. `runDecisionLoop` — the threat's unit of work: sweep → collect → score
    (neutral context) → select → commit; then the reconciliation matrix
    (initial plan / stale replan / failed retry / completion / in-flight
    skip). No diagnostics record (D5).

The rhythm is the documented one: a plan engaged this turn starts its first
step **next turn** (SIM-027/028's one-turn engage→execute lag — threats
inherit it; nothing about it is threat-specific).

### 4.3 Determinism

Global ascending token order in all three walks (the SIM-012 rule, explicit
sort — the merge is sorted, never entt order); fixed check orders (the
pipeline, the matrix, the validity lenses); no RNG; no clock reads beyond the
world's simulation time; ordered `std::map` storage (the executor's records,
the plan manager, the diagnostics — character-keyed); cross-agent isolation
structural (no agent's unit of work reads another's decision state; movement
crosses no agent boundary except the door serialisation, which token order
makes deterministic). Identical setups and identical step sequences produce
bit-identical positions, holdings, plans and event streams — pinned (§5.10),
with the merged order explicitly pinned (a threat and a character interleaved
by token).

### 4.4 Fail-safe and fail-closed

Invalid, dead, foreign or garbage tokens answer the existing rejection shapes
everywhere (`kFailure`, `nullptr`, the result enums) — never throws, never
UB; world objects and future non-agent kinds are rejected by the widened
guards (no `AgentState` / no `MovementState`); dead owners are invisible at
every query (the holdings filter, the executor's records, the plan manager's
holding lookup — all widened in SIM-042 or re-keyed here); the condition gate
follows the Q1 ruling's contract verbatim; a threat with no definition
content, no senses and no capabilities plans nothing and acts nothing (the
fail-closed defaults, end to end).

## 5. Test plan

Suite `tests/test_threat_planning.cpp`, tag `[threat-planning]`, named seed
(the SIM-042 fixture pattern — authored definitions — plus door-connected
rooms for the route cases, which the no-door generation fixture lacks): a
**full** threat (vision + hearing, `canSearch` + `canGuard`, authored
attributes) and **variant** definitions for the gates. Two harness shapes,
as each case needs: **end-to-end** (the full recipe — `installKnowledge` +
`installActionExecutor` + `installDecisionLoop` + `installSimulationSystems`,
`SimHarness` stepping) for the composed behaviours, and **handler-level**
composition (the SIM-042 pattern) for the unit-level pins.

1. **End-to-end pursuit (AC1)** — a character perceived in the threat's room
   → the `kFollow` objective commits → the plan engages → the threat moves
   (`CharacterMoved` stream under the threat's token) → arrival completes the
   objective; the character chain is bit-identical to its pre-ticket
   behaviour (the widening regression pin, at suite level — the full suite
   green is the global form).
2. **End-to-end search (AC4)** — the character leaves; the belief is fresh;
   the threat (`canSearch`) commits `kInvestigate` at `lastKnownPosition`,
   walks to the room, arrives, completes. **Belief-vs-truth**: the character
   keeps moving after the belief — the plan targets the believed room, never
   the authoritative position (the planner's structural boundary, exercised).
3. **Guard behaviour** — no fresh belief + `canGuard` → `kStay` commits →
   the empty plan completes (the two-turn cycle pinned honestly); `canGuard`
   off → no candidate, no churn.
4. **Replan on target movement (AC2)** — the pursued character changes rooms
   → the assumption goes stale → the reconciliation replans → the new plan
   targets the newly believed room (full follow-tracking, SIM-028's row —
   the threat-side pin).
5. **Route change under the threat (AC2/AC3)** — a closed door on the route:
   the crossing opens it and restores it (R2, threat-side); a locked door:
   no route → `kNoRoute` → `ActionFailed` → `failPlan` → the persistent
   retry → the door opens → recovery (the `kFailed` recovery row).
6. **Dead target** — the pursued character is destroyed → the sweep ends the
   `kFollow` holding (`kTargetInvalid` / `kEntityDestroyed`) →
   `ObjectiveAbandoned` → the discard handler reclaims the plan → the next
   generation commits what the beliefs now want (guard, with `canGuard`).
7. **Condition behaviour (Q1-dependent)** — **Q1-A**: a threat's fatigue
   rises with completed moves (the effect path, strength-scaled); the gate
   refuses gated kinds at the threshold (the attach + widened guard + the
   single rule, pinned); character condition behaviour unchanged. **Q1-B**:
   the exemption contract pinned (a threat is never gated; the nullable
   overload answers permit); effect application no-ops. Either way: a
   character without the component still fails closed (the garbage-token
   posture survives).
8. **The premise regression net (SIM-042 m1)** — the four
   `rulePremiseHolds` threat cases exercised through collection: a pooled
   candidate whose premise fails (a stale or missing belief, a missing
   capability, or a fresh belief where the guard rule requires none) is
   excluded from the evaluation set, with the exclusion visible in the
   collection result; the four cases' bodies and their rule bodies re-verified
   consistent (the review's m1 follow-up closes).
9. **Scoring neutrality and the no-leak battery** — a threat's scores carry
   the neutral context (no personality/condition/relationship modulation —
   SIM-042 D6's claim, pinned at suite level); one threat's beliefs never
   feed another's plan or selection; a threat's unit of work never reads
   another's holdings, plans or pool (the structural isolation, exercised);
   the authoritative `findAgent` position of a moved character never enters
   any threat plan (the SIM-041 consumer contract, extended to planning).
10. **Determinism** — twin worlds + the same step sequence → bit-identical
    positions, holdings, plans and event digests; the **merged walk order**
    pinned explicitly (a threat and a character, tokens interleaved, crossing
    one door — the serialisation order is the token order).
11. **Destroy integrity** — destroying a threat mid-move / mid-action: the
    record sweeps (`sweepDeadRecords`), the holdings go invisible, the plan
    orphans are reclaimed by the discard handler, no crash, no dangling;
    character behaviour untouched.
12. **Character-chain regression** — the character decision/movement/
    planning surfaces are bit-identical (the widening is structural, not
    behavioural); the diagnostics store records characters only (a threat
    event stream appends nothing — the kind guards pinned).

**Gate**: the full suite green before and after — baseline **742 cases /
271,897 assertions** (SIM-042 §7.4); this ticket adds the `[threat-planning]`
suite.

## 6. Follow-ups (ticket-indexed)

- **SIM-044** — attacks and damage; **retreat lands here whole** (the Q2
  deferral: trigger state + action + rule together, against a real consumer);
  under Q1-A the condition component and the widened write guard are already
  in place for the health axis (no re-decision); the `canRetreat` attribution
  comment resolves here.
- **SIM-045** — `canHide`'s consumer; the hide rule's append once concealment
  state exists; the search-vs-hidden contest over this ticket's shipped
  search chain (the perception contest, not the movement chain).
- **SIM-046** — the encounter validates the full loop end to end; threat
  authoring enters the scenario format (or a format ticket); the first
  threat-facing display surface — where the movement-event rename debt
  (`CharacterMoved`/`CharacterEnteredRoom`) and the `ThreatDetected` rename
  land (SIM-040 §6's condition).
- **SIM-051** — condition recovery (rest/treatment): the recorded home of
  the Q1-A freeze consequence, for characters and threats alike.
- **SIM-063** — the archetypes tune `ThreatObjectivePreferences` and the
  authored attributes (speed via agility, exertion via strength, planning
  reach via intelligence — all shipped consumers); authored guard points, if
  the archetypes need them, extend `ThreatObjectivePreferences` (SIM-042 D4's
  landing zone) — and with a guard-point vocabulary, the guard churn (§D6)
  has its authored fix.
- **SIM-066** — threat diagnostics / the threat why-log, if the decision
  explanation model demands it (the store-key generalisation is D5's
  recorded alternative; the rule-provenance channel already carries the
  data).
- **SIM-068** — the owner-death lifecycle bridge (`purgeAgent`'s caller):
  the recorded limitation extends to threats identically; the bridge closes
  it for both kinds.
- **The determinism-hardening pass** (SIM-042 m6) — this ticket's
  determinism test (§5.10) follows the same posture; the multi-run / pool /
  bit-level refinements SIM-042 recorded stay with the pass.
- **The fear-magnitude ruling** — stays re-routed (SIM-040 §6 → the
  psychology-side ticket or SIM-046's encounter work; SIM-042 §6 flagged it
  for the owner — unchanged).

## 7. Open questions (for the owner)

- **Q1 (D7) — the condition gate.** Do threats **attach
  `PhysicalCondition` at spawn** (recommended: the single fail-closed rule
  survives untouched; threats tire like characters — ~30 completed move
  actions to the gate, no recovery until SIM-051; SIM-044 inherits), or are
  they **exempt from the gate** (no fatigue ever; the nullable contract
  flips missing→permit — fail-open for future component-less kinds, and
  SIM-044 re-faces the fork for damage)?
- **Q2 (D8) — retreat.** **Defer retreat whole to SIM-044** (recommended:
  no trigger input exists — attacks are SIM-044, threats have no psychology;
  the vocabulary would ship dormant, against the no-stub discipline), or
  **ship the retreat vocabulary now** (a new predicate + action kind + rule,
  trigger at SIM-044 — requires an explicit waiver of the no-stub rule)?

## 8. Implementation record

### 8.1 Files as built

The change map (§3) landed as specified, plus the consistency ripples and the
two no-op findings §8.2 records. The load-bearing pieces:

- **Event payload re-typing** (`events.hpp`): the movement family
  (`CharacterMoved`, `CharacterEnteredRoom`, `MovementCompleted`,
  `MovementInterrupted`, `MovementReplanned` — the field stays named
  `character`, the struct names are recorded naming debt), the action family
  (`ActionStarted`/`Completed`/`Interrupted`/`Failed` — field `actor`) and the
  plan family (`PlanEngaged`/`Interrupted`/`Resumed`/`Completed`/`Failed`/
  `Replanned` — field `agent`) re-typed `CharacterId` → `AgentId`.
  `ThreatDetected.observer` and `OrderIssued.character` stay `CharacterId`
  (kind-scoped surfaces: a detection observer and an order issuer are
  characters by construction).
- **Movement generalisation** (`movement.hpp`/`.cpp`): `startMovement`/
  `cancelMovement`/`findMovement` take `AgentId`; `writeAgentPosition` does
  the kind dispatch at the one site (`setThreatLocation` for a threat,
  `setLocation` otherwise); `updateMovement`'s walk collects both
  `view<CharacterState>` and `view<ThreatState>` into one `std::sort`ed token
  order (door crossings serialise across kinds).
- **The condition path (Q1-A)** (`physical_condition.hpp`/`.cpp`,
  `threat.cpp`): `applyConditionDelta`/`applyActionConditionEffects` take
  `AgentId`; the `findPhysicalCondition` and `applyConditionDelta` guards
  widen `CharacterState` → `findAgent`; `spawnThreat` attaches
  `PhysicalCondition::healthy()`. The gate rule and its thresholds
  (`kMaxFatigueForAction` = 90, `kMinHealthForAction` = 25, the gated kinds)
  are untouched — the ticket widened the guard, not the rule.
- **Planning** (`goap_planner.hpp`): `PlanningContext::planner` → `AgentId`
  (SIM-025 §5.1's reservation resolves); the lens table and mapping untouched.
- **The plan manager** (`plan_manager.hpp`/`.cpp`): `engage`/
  `checkPlanValidity` take `AgentId`; `planOwnerCharacter` **deleted**; the
  six plan-event publish sites publish `entry->instance.owner` directly.
- **The objective surfaces** (`objective_candidates`, `objective_selection`,
  `predicate_eval`): the agent parameter → `AgentId`; `holdsPredicate`'s
  `kInRoom`/`kAtDoor` reads route through `findAgent` (the same field, both
  kinds).
- **The action executor** (`action_executor.hpp`/`.cpp`): `records_` re-keys
  to `std::map<AgentId, ActionInstance>`; `transitionCharacter` →
  `transitionAgent`; `liveCharacters` → `liveAgents` (the merged walk);
  `sweepDeadRecords` guards `findAgent`; the `kUnknownCharacter` enum member
  is kept (enum members are append-only).
- **The decision loop** (`decision_loop.hpp`/`.cpp`): `liveCharacters` →
  `liveAgents` (the merged walk); `hasInFlightRecord`/`reconcilePrimary` take
  `AgentId`; the `characterForDiagnostics` helper (the guarded narrowing for
  the record); `appendHold`/`appendSelection`/`appendPlanReconciliation` and
  the `PlanFailed`/`ActionInterrupted`/`ActionFailed` subscriptions are
  kind-guarded — a threat's unit of work runs selection + reconciliation
  **unrecorded** (D5; the store stays character-keyed).
- **Tests**: the new `[threat-planning]` suite (`tests/test_threat_planning.cpp`,
  13 cases, named seed `0x043E4ADED`) + the two threat-behaviour pins in
  `tests/test_threats.cpp` updated for Q1-A and the agent-scoped `findMovement`
  (§8.2 item 3).
- **Docs**: `threats.md`'s new "Planning and movement (SIM-043)" section +
  the component-set table (the Q1-A condition row); the scope/walk/record-key
  updates in `movement.md`, `decision-loop.md`, `action-execution.md`,
  `planning.md`, `objectives.md`; `physical-condition.md`'s threat claims
  (§8.2 item 8); the merged-walk / canonical-order prose in `simulation.hpp`
  and `simulation.cpp`; the character-keyed note in `decision_diagnostics.hpp`;
  the scope-boundary note in `threat_objectives.hpp` (§8.2 item 7).

### 8.2 Deviations and ripples

1. **The editor is a no-op (the map overpredicted).** §3 predicted
   "mechanical re-typing of the movement/action/plan payload reads and label
   formatting" in `sim_session.cpp`/`app.cpp`. None was needed: SIM-001's
   implicit-upcast recipe made the re-typing transparent. `sim_session.cpp`
   compiles unchanged (verified — it is part of `editor_lib`, which builds
   clean); `app.cpp`'s event formatter passes the re-typed `AgentId` fields to
   `labelOf(EntityId)`, which upcasts implicitly. The `blueprint_editor` GUI
   target is gated off in this environment, so `app.cpp` is
   correct-by-construction regardless. The same bounded-ripple posture as
   SIM-042 §7.2 item 7 (the map's re-typing prediction overpredicted).
2. **The existing test suite compiled unchanged.** §3 predicted "mechanical
   re-typing where they pin the re-typed payloads" across the existing test
   files. The implicit `CharacterId`/`ThreatId` → `AgentId` upcasts let every
   existing test compile as-is; the only test file that changed is
   `tests/test_threats.cpp`, and its change is not mechanical re-typing but the
   two behaviour-pin updates of item 3.
3. **Two threat-behaviour pins updated (`test_threats.cpp`).** These pinned
   pre-SIM-043 behaviour the ticket intentionally changes: (a) the
   `spawnThreat` component-set test asserted `findMovement(threat) == nullptr`
   (the character-kind guard) — `findMovement` is now agent-scoped and
   resolves the threat's idle `MovementState`; (b) the "resolver posture" test
   asserted `findPhysicalCondition(threat) == nullptr` — Q1-A attaches a
   healthy condition and the resolver now answers it. Both now pin the
   post-ticket behaviour (the character contrast assertions are kept). No
   other test pinned the old behaviour — the full suite is the gate.
4. **Same-room pursuit reconciliation (§5 case 1).** §5's case 1 ("End-to-end
   pursuit … the threat moves") is reconciled with the shipped semantics: the
   pursue rule fires on a character believed in the threat's **own** room, and
   the planner's `kFollow` goal is the believed room
   (`InRoom(belief->lastKnownRoom)`) — already satisfied → an **empty plan that
   completes immediately, no movement**. Real end-to-end movement is verified
   on the **search** path (§5.2 — the believed room differs → a `kMove` plan).
   Case 1 pins the commit + empty plan + completion + no-move honestly, and
   `threats.md` records it. Not an implementation defect — the planner's
   shipped semantics.
5. **§5 case 5's locked-door trigger is unreachable; adapted.** The
   `kLocked`/`kBroken`/`kDestroyed` door states have no public-API path (no
   lock/damage ops ship). The route-change case exercises the reachable half:
   R2 open-pass-restore via a **closed** door, and `kNoRoute` via an
   **isolated** (doorless) room. The persistent retry is event-quiet by design
   (the initial `kNoPlan` stores and publishes nothing; the `kFailed` retry is
   guarded by `failPlan`'s `kWrongState` → silent), pinned as a quiet retry
   with the objective surviving; the `kNoRoute` reason is observable at the
   planner/replan layer (the structured `PlanResult`), not via events.
6. **§5 case 11's dead-owner nuance.** For a dead owner the shipped mechanism
   is *invisibility* (dead-owner filtering on `findSet`/`plans().find`) plus
   the reasoned record sweep (`sweepDeadRecords` → `ActionInterrupted`); the
   discard handler reclaims a plan when the objective ends via an event
   channel (pinned for the alive-agent path, §5.6). A dead threat's objective
   never publishes `ObjectiveAbandoned` (nothing sweeps a dead owner's
   holdings — SIM-068's owner-death lifecycle bridge is the recorded
   follow-up). Pinned as implemented, not a bug.
7. **`threat_objectives.hpp` — a docs-comment change (the map said "no
   expected change").** The map predicted no change, but its scope-boundary
   comment ("a committed threat objective is inert until SIM-043's chain
   consumes it") became a factual contradiction once SIM-043 shipped the
   chain. Updated to record the inert gap closed (docs only — generation is
   unchanged, and its premise cases got their regression net through
   collection, §5.8 / SIM-042 m1, as planned).
8. **`physical-condition.md` — a bounded ripple (not in the map).** The map
   did not list `physical-condition.md`, but its threat claims ("the overload
   exists for SIM-039's threats (until they attach one)"; "live entities
   without a `CharacterState` (the kind guard)"; the SIM-039 boundary "they
   need the component attached at spawn, or an explicit exemption") went stale
   under Q1-A and the widened guard. Updated to match the shipped behaviour —
   the bounded-ripple pattern SIM-034 §3.8 established.
9. **SIM-042 §7.2 item 6's caveat resolved.** SIM-042 recorded that
   `planOwnerCharacter`'s narrowing "has no character-ness check of its own —
   sound today only because the character decision loop is its sole caller and
   threat objectives are inert (D6); SIM-043's threat planning must revisit
   it." SIM-043 revisits and resolves it: `planOwnerCharacter` is deleted and
   the plan events publish the objective's owner (`AgentId`) directly — no
   narrowing, no blind cast. The one narrowing that remains (the diagnostics
   side, `characterForDiagnostics`) is kind-checked by construction (a guarded
   `findCharacter` follows the `.raw()` construction).
10. **Stale forward-reference comments updated.** `simulation.cpp`'s system-9
    comment ("committed threat objectives are inert until then") and
    `simulation.hpp`'s canonical-order list (which omitted
    `generateThreatObjectives`) were updated to reflect the shipped chain;
    `decision_loop.cpp`'s `characterForDiagnostics` comment dropped its
    dangling `planOwnerCharacter` reference.
11. **Q1-A scoring ripple (recorded; no code change).** D5 originally claimed
    the threat's scoring context carried no condition ("zero scoring change").
    Under Q1-A the selection chain resolves the agent's (now agent-scoped)
    `PhysicalCondition` into the `EvaluationContext`, so condition is no
    longer free for threats. At spawn it is bit-identical to the neutral
    default (healthy; `conditionStrain` = max(fatigue, hurt) = 0 → effort
    modulation ×1.0f), so §5.9's pin (healthy condition) holds honestly and
    the suite is green; but `conditionStrain` reads both axes, so once a
    threat's fatigue rises above 0 its condition damps exerting-type effort
    scoring (SIM-037's rule via the shared resolver) — the consistent
    one-mechanism outcome ("threats tire like characters"), not a regression.
    D5's wording was corrected to match; the gate freeze and thresholds are
    untouched (Q1-A); recovery stays SIM-051.

### 8.3 Review rounds

Two reviewers ran against the uncommitted surface (this proposal + the
33-file diff + the new suite), read-only.

**Round 1 — ticket conformance.** Does the implementation, the tests and the
docs match the proposal — D1–D8, the acceptance criteria, the §5 test plan,
the change map and the Q1–Q2 rulings? Verdict: **conforms with minor gaps** —
no blocker, no major. Both rulings are implemented exactly as ruled (Q1-A:
`spawnThreat` attaches `healthy()`, the guards widen to live-agent +
component-present, the gate rule and thresholds verifiably untouched; Q2:
retreat/hide cleanly deferred — `canRetreat`/`canHide` are read nowhere in
`src/`). All 12 §5 items are covered by the 13 cases, and all five semantic
adaptations are faithful reflections of shipped semantics, not cop-outs
(same-room pursuit is the planner's already-satisfied empty plan; locked
doors are genuinely unreachable — no lock/damage API ships — so the
absent-route half plus the recovery row pin; the retry is event-quiet by
D6; the dead-owner case pins the shipped invisibility plus the reasoned
sweep; `kNoPlan`/`kNoRoute` is the planner's shipped refusal vocabulary).
The no-stub doctrine holds and there is no scope creep. The change map was
walked item by item; its two overpredicted rows (the editor re-typing, the
existing-test re-typing) landed as no-ops and are recorded in §8.2.
Disposition:

- **m1 — fixed.** `physical-condition.md`'s mutation-path section still
  showed the `CharacterId` signature and "live character" prose; updated to
  `AgentId` + "live agent of any kind" (and "the character already sits at"
  → "agent").
- **m2 — fixed.** `plan_manager.hpp`'s `kUnknownAgent` and engage check-1
  docs still read "live character" / "findCharacter"; both now mirror the
  agent posture (as `action_executor.hpp`'s `kUnknownCharacter` site does),
  member names kept.
- **m3 — fixed.** D5's "no condition in the scoring context / zero scoring
  change" was inaccurate under Q1-A; the wording is corrected and the ripple
  recorded as §8.2 item 11 (no code change — the gate freeze holds).
- **m4 — fixed.** §8 was an unfilled placeholder; it is this record.
- **n1 — fixed.** The nullable-overload rationale clause in
  `physical_condition.hpp` lagged Q1-A (also found in Round 2); reworded.
- **n2 — fixed.** The AC-table cross-reference typo (the AC3 row cited §5.3
  for route-change content that is §5 item 5); corrected.

**Round 2 — code quality & safety.** Is the code correct, deterministic,
fail-closed and convention-compliant? Verdict: **sound with minor issues** —
no blocker, no major. The exhaustive guarded-narrowing audit found every
`.raw()` site sound by construction: `writeAgentPosition`'s kind dispatch is
guarded by `findThreat` (a character token answers null and falls to
`setLocation`, whose own lookup rejects non-characters; an unforeseen kind
fails closed), `characterForDiagnostics` is guarded by `findCharacter` at
record time, and the three walks' tokens come from the registry's own kind
views (the view is the kind proof). All three merged walks (`updateMovement`,
`updateActions`, `runDecisionLoop`) collect both `view<CharacterState>` and
`view<ThreatState>` and `std::sort` into one ascending token order — no entt
iteration order survives, and door crossings serialise across kinds (pinned
under both spawn orders). The fail-closed posture survives the widening
intact (nothing opened; garbage tokens still refuse). Belief-vs-truth is
structural: `kFollow`/`kInvestigate` ground through the planner's own KB, and
the only authoritative reads are the planner's own room/condition/movement.
Q1-A is exactly as ruled (the rule body, the 25/90 thresholds and the effect
table are byte-identical). No stubs, no dead code, no unused enum values.
Memory/lifetime safe (the write paths assign in place; events enqueue, never
resolve mid-step). The tests are strong and non-tautological (they fail if
the feature were removed). Conventions adhered; the build is clean.
Disposition:

- **m1 — fixed.** The nullable-gate overload's rationale clause still read
  "until they attach one"; reworded (the overlap with Round 1 n1).
- **m2 — fixed.** §8 was empty; it is this record (the overlap with Round 1
  m4).
- **n1 — fixed.** The one added line over 80 columns (`predicate_eval.hpp`'s
  `kInRoom` table row, 83 cols); the redundant "(findAgent)" was dropped —
  the prose above documents it and no other row names its resolver — and the
  row re-wrapped to 80. The remaining >80 lines in that table are
  pre-existing rows outside this diff.

### 8.4 Verification

- `barricade_core` and `barricade_tests` build clean — the only warnings are
  the four pre-existing `-Wmissing-designated-field-initializers` in
  `test_sim_session.cpp` (no new warnings). Both review rounds surfaced
  documentation/comment/record items only — no code change was required — so
  the final surface compiles and tests identically to the post-implementation
  state.
- Full suite green: **755 test cases / 272,564 assertions**. The new
  `[threat-planning]` suite contributes 13 cases / 668 assertions over the
  SIM-042 baseline of 742 cases; the character and other suites are untouched
  and green — no regressions. (The two `test_threats.cpp` pin updates — §8.2
  item 3 — reflect the intended Q1-A and agent-scoped-`findMovement`
  behaviour, not weakened coverage.)
- `./tests/barricade_tests "[threat-planning]"` — 13 cases / 668 assertions,
  all green.