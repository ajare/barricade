# SIM-042 — Implement threat objective generation (proposal)

| | |
|---|---|
| **Ticket** | [#42 — SIM-042: Implement threat objective generation](https://github.com/ajare/barricade/issues/42) |
| **Milestone** | M4 — Threat AI |
| **Difficulty** | `hard` | **Priority** | `high` |
| **Depends on** | SIM-039 ✅ (#39, committed), SIM-041 ✅ (#41, committed), SIM-020 ✅ (#20, committed) — all three blockers closed |
| **Unblocks** | SIM-043 (#43, threat planning and movement — consumes exactly what this ticket ships) |
| **Status** | **Implemented** — owner ruled Q1–Q3 as recommended (§2, D1–D3); implementation complete (uncommitted pending review/merge), §7 records it |

## 0. Overview

Threats get their own goals: a `generateThreatObjectives` phase-4 system
consults a threat rule set over each threat's **own** definition, state and
knowledge, and commits the survivors through the **shared** objective
architecture — the same definitions, targets, instances, manager, pool and
lifecycle events every character objective uses. The ticket's hard core is
structural, not behavioural: the objective layer is typed on `CharacterId`
end to end, so threats can hold nothing until the owner domain widens — this
ticket introduces the `AgentId` domain (the `ids.hpp` static-polymorphism
mechanism, extended) and re-types the owner across the instance, manager,
pool and generation layers, leaving the character decision chain
(collection/selection/diagnostics/decision loop) character-typed until
SIM-043 brings the threat chain. Four of the ticket's six named objectives
ship as rules — investigate disturbance, pursue (absorbing approach), search
last-known location, guard location — while hide and retreat defer with
recorded rationale (their trigger inputs do not exist yet; the house
discipline refuses dormant stubs). Threat-specific preferences land as the
`ThreatProperties::objectives` member SIM-039's one-member-per-ticket
doctrine reserved for this ticket.

## 1. Scope

### 1.1 Ticket details and acceptance criteria

| Ticket detail | Where it lands |
|---|---|
| "Add initial objectives: investigate disturbance, approach detected character, pursue target, search last-known location, guard location, hide and retreat" | **Four rules ship** (§2 D3): investigate disturbance → `kInvestigate`; pursue (absorbing "approach detected character") → `kFollow`; search last-known location → `kInvestigate`, gated `canSearch`; guard location → `kStay`, gated `canGuard`. **Hide and retreat defer** with rationale (D3.4) — their capability attributions and trigger inputs point at SIM-045/SIM-043–044. |
| "Define threat-specific candidate-generation rules" | Threat rule rows appended to `kGenerationRules` + a kind-scoped threat dispatcher and rule bodies in a new `threat_objectives` module (§2 D2). |
| "Base objective generation on threat definition, current state and threat knowledge" | Each rule reads exactly three things about the generating threat: its `ThreatDefinition` (capability gates + preference scales, via the new `findThreatDefinition` resolver), its own `AgentState` (its room), and its own `KnowledgeBase` (beliefs via `findKnownEntity`, disturbances via `recentHearings`, freshness via `factIsStale`). Nothing else is nameable or read (§2 D3, §4.2). |
| "Reuse objective lifecycle and utility evaluation where possible" | Lifecycle: committed candidates go through `ObjectiveManager::insertObjective` — the same instance layer, the same `ObjectiveStarted` publication, the same dedup/pool discipline as characters (§2 D1). Utility evaluation: scoring is type-keyed and takes no world handle — threat candidates score identically under the existing `EvaluationTerms` with **zero scoring change** (a threat resolves to the neutral `EvaluationContext` naturally: `findPersonalityDefinition` → null, `findPhysicalCondition` → null, `findRelationship` → miss — the fail-closed resolvers' documented answers). |
| "Keep threat-specific preferences configurable" | `ThreatProperties::objectives` — a `ThreatObjectivePreferences` aggregate of per-`ObjectiveType` priority scales, neutral 1.0, fail-closed on non-finite (§2 D5). |

| Acceptance criterion | How it is delivered and pinned |
|---|---|
| "Threats generate objectives independently" | `generateThreatObjectives` is its own system over its own walk (the `ThreatState` view, ascending token order), with its own rule dispatch, its own holdings and its own pool entries; character generation is untouched. Pinned: §5.1 (spawn-empty), §5.12 (determinism), plus the character-chain regression battery (the full suite green). |
| "Objectives use the shared objective architecture" | Same `ObjectiveDefinition`/`ObjectiveTarget` vocabulary, same instance lifecycle, same manager and pool, same `ObjectiveSource::kInternal` commit contract, same events. The `AgentId` widening (§2 D1) is what makes "shared" honest: threats hold real instances through the real manager. Pinned: §5.2 (commit fires `ObjectiveStarted` with the shared lifecycle), §5.9 (dedup/pool through the shared manager rules). |
| "Objective generation respects threat knowledge" | Rules read the generating threat's own knowledge only — the SIM-020 D5 boundary, extended to threats structurally (what the rule bodies can name) and test-pinned: an unobserved entity generates nothing; a character's post-loss movement never appears in any candidate; one threat's beliefs never feed another's. Pinned: §5.8 (the no-leak battery). |
| "Different threat definitions can produce different objective candidates" | Two configuration axes, both authored data: the capability gates (`canSearch`, `canGuard` — a rule fires only when its flag is set, degrading silently otherwise) and the preference scales (§2 D5). Pinned: §5.5 (search gate), §5.6 (guard gate), §5.7 (two definitions, identical knowledge, different candidate sets). |

### 1.2 Gap analysis — what already ships

The thin new-code surface is a decision, recorded so it reads as one (the
SIM-041 §1.2 precedent):

| Shipped by | What it provides to this ticket |
|---|---|
| SIM-017/018/019 | The objective vocabulary (`kFollow`, `kInvestigate`, `kStay` — three of the five types cover this ticket's four rules), the instance lifecycle, the manager (holdings, issuance, dedup-adjacent rules, dead = invisible). |
| SIM-020 | The generation discipline end to end: the rule table + generative static_asserts, the commit/reject contract (`kSlotsFull` → pool), same-type suppression, the per-turn hand-off pool, the non-omniscience boundary, the append recipe. |
| SIM-021 | The premise-filter mechanism (`rulePremiseHolds` — per-rule dispatch, fail-closed default) whose threat cases this ticket appends. |
| SIM-022 | Type-keyed scoring that needs **no change** for threat candidates (neutral context; §1.1). |
| SIM-039 | `ThreatDefinition`/`ThreatProperties`/`ThreatCapabilities` (the `canSearch`/`canGuard` gates) and the documented extension point: "Behaviour configuration (SIM-042's 'threat-specific preferences') has no member yet — the one-member-per-ticket doctrine defers it to SIM-042, where the preference shape is known." |
| SIM-040 | Threat perception: threats observe through the shipped pipeline; `Observation` carries the observed entity's position snapshot; threats observe each other (the unfiltered `findObservables` seam — test isolation uses separate rooms per threat, the SIM-041 pattern). |
| SIM-041 | The knowledge inputs, exactly as its §6 follow-up anticipated: `recentHearings` (the disturbance query), `findKnownEntity` + `factIsStale` (the belief/age composition), the staleness lifecycle, and the recorded consumer contract: **threat decision surfaces read belief queries only** — `findAgent` never feeds threat AI. |
| SIM-014 | The belief/truth split and the prune path — including the fact this ticket must reckon with (§2 D3.2): `updateKnowledge` prunes fully-stale entries **before** generation runs in the same turn. |

What is genuinely missing — this ticket's work:

1. **The owner domain.** `ObjectiveInstance::owner` is a `CharacterId`;
   `startObjective` validates "a live character"; the manager and the pool
   are `CharacterId`-keyed; `findGeneratedCandidates` and `rulePremiseHolds`
   take `CharacterId`. Threats cannot hold objectives through any of it.
   Widening it is the ticket's hard core (§2 D1).
2. **The threat rule set** — rule ids, table rows, bodies, dispatch, premise
   cases (§2 D2/D3).
3. **The system entry** — `generateThreatObjectives`, its registration and
   its pool interaction (§4.1).
4. **The preferences member** — `ThreatProperties::objectives` (§2 D5).
5. **The definition resolver** — `findThreatDefinition` (the
   `findPersonalityDefinition` precedent; the rules are its first consumers).
6. **The docs** — the owner-domain widening touches the objective layer's
   contract docs as much as its code.

### 1.3 Out of scope

- **Threat planning, selection, movement and actions** — SIM-043. Threat
  objectives are **committed but inert** this ticket: nothing plans, executes
  or switches them. The threat decision chain (collection → score → select →
  commit for threats, the threat sweep walk, threat diagnostics) lands with
  SIM-043/its diagnostics ticket (first-consumer rule).
- **Attacks** — SIM-044 (`canAttack` stays unread).
- **Hiding and the concealment contest** — SIM-045 (`canHide` stays unread;
  its attribution in `threat.hpp` already says so).
- **Hide and retreat *rules*** — deferred, with rationale (§2 D3.4). This is
  a recorded deviation from the ticket's six-item content list.
- **The `ThreatDetected` rename** — SIM-040 §6 deferred it to "the first
  consumer that reads the payload by name"; this ticket's rules read
  `KnowledgeBase`, never the event, so the condition is not met and the
  rename stays deferred (recorded, §6).
- **The fear-magnitude ruling** — SIM-040 §6 nominates SIM-042 for it
  (`accumulateFear` from `ThreatDetected`). It is **not** threat-objective
  content: it wires *character* fear, and this ticket's rules read knowledge,
  not events. Re-routed (§6, flagged for the owner).
- **Knowledge-based urgency tuning** — SIM-041 §6 noted the staleness queries
  make "a belief about to go stale" readable; they are (the rules' freshness
  gates), but the rule rows ship `urgencyDefault = 0.0f` like every row
  today. Urgency authoring is a tuning ticket's work.
- **Scenario/blueprint threat authoring** — SIM-039 D3 reserved nothing;
  SIM-046's encounter (or a format ticket) brings it. Tests author threats
  through `spawnThreat` directly, the SIM-040/041 pattern.
- **A per-threat generation overload** — the character per-agent overload
  exists for the editor's Generate button; no threat editor surface exists,
  so the first-consumer rule declines it (§4.1).
- **Entity-less disturbances** — SIM-048 (SIM-041 D2's seam; today's hearings
  are always entity-tied, which is all the investigate rule needs).

## 2. Decisions

### D1 — The owner domain widens to a new `AgentId` (→ owner ruling Q1)

The shared architecture is typed on `CharacterId` end to end, and threats are
a separate id domain (`ThreatId` does not convert to `CharacterId`; both
upcast to `EntityId`). AC2 ("objectives use the shared objective
architecture") and the ticket's "reuse objective lifecycle" therefore force
one question first: **what may own an objective?** This ticket answers:
**any live agent** — and says so in the type system.

- **`ids.hpp` gains the `AgentId` domain** — the documented "adding an
  identifier domain" recipe (a tag struct + a using-alias + upcast traits;
  `AgentDefinitionId` is the precedent): `AgentTag`, `using AgentId =
  Id<AgentTag>`, and three trait specialisations — `Character→Agent`,
  `Threat→Agent`, `Agent→Entity`. The existing `Character→Entity` and
  `Threat→Entity` traits **stay**: C++ user-defined conversions do not chain,
  so `CharacterId → EntityId` must remain direct. `docs/types/core-types.md`
  gains the seventh domain row and the subtype note.
- **`ObjectiveInstance::owner` becomes `AgentId`**, and `startObjective`'s
  owner validation widens from "a live character" to "**a live agent**" —
  checked via `findAgent`, the kind-agnostic resolver whose contract reserved
  exactly this ("SIM-039's threats resolve through the same signature once
  ThreatState exists"). World-object tokens stay rejected (no `AgentState`);
  the fixed check order (owner → id → kind → semantics) and `kInvalidOwner`
  are unchanged. Future agent kinds resolve through the same check with no
  change — the `findAgent` promise paying off at the owner site.
- **The manager and the pool re-key to `AgentId`** — `ObjectiveManager`'s
  holdings map, every owner parameter (`insertObjective`, `findSet`,
  `replaceObjective`, `purgeAgent`, …) and `ObjectiveCandidatePool`'s map.
  Existing `CharacterId` call sites compile untouched (the implicit upcast);
  the dead-owner invisibility check widens to `findAgent` — same posture,
  "dead = invisible" now covers dead threats.
- **The generation surface re-types** — `holdsType`/`processAgent`/
  `findGeneratedCandidates`/`rulePremiseHolds` take `AgentId` owners/agents.
  `findGeneratedCandidates`'s liveness check widens with them; the recorded
  consequence is the `ids.hpp` contract verbatim: raw-value kind confusion
  (a `CharacterId` value naming a threat entity) is the caller's
  responsibility — the upcast exists so the token *is* an agent, and every
  walk mints kind-typed tokens from kind-guaranteed views.
- **The character decision chain stays `CharacterId`-typed**: collection
  (`collectObjectiveCandidates`, `sweepInvalidObjectives`), selection
  (`commitSelection`, `runDecisionSelection`), the diagnostics store and the
  decision loop's walk. They are the character chain; SIM-043 brings the
  threat chain, and the first-consumer rule declines widening them now.
  Threat holdings are consequently **invisible to every character-side
  consumer** and to the character sweep — recorded gaps with no consumer to
  harm (§2 D6).

Rejected alternatives: **pool-only generation** (threat candidates pool but
never hold — weakens AC2 and skips the lifecycle the ticket names; SIM-043
would widen anyway, and splitting the widening across two tickets pays the
migration cost twice) and **a parallel threat-side holder** (duplicates the
architecture the "without duplication" doctrine exists to prevent).

Recorded consequences: the owner-comparison sites in existing tests (22
occurrences across 8 files, plus a handful of downcast assignments) need
mechanical re-typing — compile-visible, not
semantic; `purgeAgent` widens (it already works on dead owners — the
blueprint editor's `removeAgent` keeps compiling via the upcast); a destroyed
threat's stale holdings cost memory only, invisible via the widened dead
filter, the documented SIM-019 posture.

### D2 — One rule vocabulary, kind-scoped dispatch (→ owner ruling Q2)

The threat rules are generation rules, and the generation layer already has
exactly one mechanism for them: the closed `GenerationRuleId` enum, the
indexed `kGenerationRules` table with its generative completeness asserts,
the per-rule premise dispatch, and the produce → dedup → commit-or-pool
discipline. The ticket's "threat-specific candidate-generation rules" are
**appended rows and rule bodies**, not a parallel mechanism:

- **`GenerationRuleId` gains four values** (appended before `kCount`):
  `kPursueTarget`, `kInvestigateDisturbance`, `kSearchLastKnown`,
  `kGuardLocation` — the append recipe's six steps, with the count pin in
  `test_objective_generation.cpp` updated (the documented step; the
  generative static_asserts keep the table honest for free).
- **`kGenerationRules` grows one row per new id** — the table becomes the
  all-agent rule table (its docs updated accordingly); the rows are
  kind-neutral data (definition + priority), and **dispatch is kind-scoped**:
  the character dispatcher (`generateCandidates`) fires the character rule
  only; a new threat dispatcher fires the threat rules only. One table, two
  dispatchers, zero new machinery.
- **A new module, `threat_objectives.{hpp,cpp}`**, owns the threat side: the
  `ThreatState`-view walk (ascending token order — the SIM-012 rule), the
  threat dispatcher, the four rule bodies, `generateThreatObjectives`, and
  the premise cases' threat-side queries. The shared produce → dedup →
  commit-or-pool helper is extracted so both walkers compose it — the
  discipline is shared, the rule sets are not.
- **`rulePremiseHolds` grows the four threat cases** (agent parameter now
  `AgentId`) — the SIM-021 §5.1 lesson (a missed premise case silently
  excludes) is carried by the append recipe's premise step, exercised here
  four times. The character case is untouched.
- **`findThreatDefinition(world, ThreatId)`** joins `threat.hpp` — the
  `findPersonalityDefinition` precedent: the definition behind a threat's
  `ThreatState`, null for invalid/stale/foreign/destroyed tokens and for
  character tokens (the catalog variant makes the mix-up structural). The
  rules are its first consumers; SIM-043/044/045 will want it too.

Rejected alternative: **a separate `ThreatRuleId` enum with its own table,
pool and premise function** — it fragments the provenance channel
(`ObjectiveCandidate::rule` carries one enum today), duplicates the
completeness-assert machinery and the commit discipline, and gives SIM-063's
archetype work two rule vocabularies to configure against.

### D3 — The rule set: four rules ship, two defer (→ owner ruling Q3)

#### D3.1 The shipped rules

Each rule emits **zero or one** candidate per threat per run (the
`kRemainWithGroup` discipline), reading only the generating threat's own
definition, `AgentState` and `KnowledgeBase`:

| Rule | Gate | Trigger (the threat's own knowledge) | Output | Priority |
|---|---|---|---|---|
| `kPursueTarget` | — | A **fresh** belief about a **live character** whose last-known room **equals** the threat's room — the character is believed here; pursue it (lowest-token qualifying character). | `kFollow { EntityTarget }` | 0.7 |
| `kInvestigateDisturbance` | — | `recentHearings` non-empty — a disturbance was heard within the retention window; the candidate points at the **most recent** hearing's position. | `kInvestigate { PointTarget }` | 0.6 |
| `kSearchLastKnown` | `canSearch` | A **fresh** belief about a **live character** whose last-known room **differs** from the threat's room — the character was last known elsewhere; go look there (lowest-token qualifying character's `lastKnownPosition`). | `kInvestigate { PointTarget }` | 0.5 |
| `kGuardLocation` | `canGuard` | **No** fresh belief about any live character — nothing to pursue or search; hold position (the threat's current location). | `kStay` | 0.3 |

The priorities are M2-style placeholders (the `kGenerationRules` D11
posture — tuning is a table edit), ordered by signal freshness: a fresh
pursuit target outranks a fresh hearing, which outranks a fresh-but-unconfirmed
belief, which outranks an idle posture.

Notes on the semantics:

- **"Approach detected character" is absorbed by `kPursueTarget`.** Approach
  and pursuit read the identical knowledge fact (a fresh belief about a
  character believed to be here) and produce the identical output; the
  generation layer has no state that distinguishes them (whether the target
  is fleeing is not threat knowledge). The distinction, if it ever earns
  itself, is an append (the recipe) — not a dormant split now.
- **Pursue/search target liveness is `findCharacter`** — the
  `kRemainWithGroup` posture verbatim ("a threat belief will not silently
  become a follow target"): a threat pursuing or searching for **another
  threat** is not authored, and the belief scan's `findCharacter` gate keeps
  it that way even though threats observe each other (the SIM-040 D11
  seam). Guard's negative trigger counts the same way: beliefs about other
  threats do not suppress guarding.
- **Investigate is entity-agnostic** — it reads the *log* (disturbances are
  point beliefs: CONTEXT.md's Disturbance term — "where did I hear
  something?", never "what is where"), so it fires for any heard disturbance
  whatever the observed entity is; pursue/search/guard read the *belief
  index* (entity facts). The two knowledge containers, two rule families.
- **"Most recent" hearing = the delivery-order tail** of `recentHearings`'s
  answer (deterministic; within-run time ties resolve to delivery order —
  the log's own order).
- **Within-run dedup makes investigate outrank search for the shared
  `kInvestigate` type** when both fire (production order is dispatch order,
  first-wins) — consistent with their priorities (0.6 > 0.5) and with the
  reading that a heard disturbance is the more immediate signal. Recorded,
  not accidental.
- **Guard's negative trigger gives it complementary semantics**: guarding is
  what a threat wants *when it has no one to pursue or search for*. A held
  guard objective survives a later detection (the held/generated asymmetry —
  a committed want outlives its triggering belief), and generation's dedup
  keeps the set stable.

#### D3.2 The discriminator correction — SIM-041 D4's assumption, tested

SIM-041 §2 D4 recorded that "SIM-042's pursue-vs-search discriminator
composes the two shipped queries (`findKnownEntity` for the belief,
`factIsStale` for its age)". Testing that composition against the shipped
turn order finds a gap to record: **an age-based discriminator is
unreachable at generation time.** The canonical phase-4 order runs
`resolveObservations` → `updateKnowledge` (the prune) → generation, and
`updateKnowledge` erases every entry whose facts are all stale; both
`KnowledgeFact`s share one window (`kKnowledgeStaleDuration`, 30 s) and one
timestamp, so **every entry that survives the prune is fresh** — a
"stale-but-present" belief never reaches a rule.

This ticket therefore discriminates pursue from search by **room**
(believed here → pursue; believed elsewhere → search), and keeps `factIsStale`
as the rules' **freshness gate** — the two-call composition survives, but as
a validity check ("act on fresh belief only", the SIM-020 D5 discipline)
rather than as the discriminator. The check is not dead code:
`knowledge.hpp` documents partial staleness ("position aged, room fresh")
as the legitimate state per-fact windows will produce, and when that lands
the gate becomes load-bearing exactly as SIM-041 anticipated. The correction
is recorded here so the boundary is a tested fact, not a documentation
drift — and SIM-041's D4 wording stands as the forward-looking intent it
was.

#### D3.3 The knowledge boundary, restated for threats

A threat rule reads exactly three things, all its own: its
`ThreatDefinition` (gates + preferences — authored data, never world state),
its `AgentState` (its own room), and its own `KnowledgeBase` (freshness-gated
beliefs, the hearing log). It never reads another agent's knowledge, never
the authoritative truth about a target's current position (`findAgent` on a
**target** is a liveness/kind check only — the SIM-041 consumer contract),
and never the perception system directly. Belief beats truth, by design: a
character that moved after the last observation is still pursued toward where
it was believed to be — that *is* the search behaviour, not a leak of it.

#### D3.4 Hide and retreat defer — the no-stub discipline

The ticket's content list names six objectives; two defer, with rationale
rather than silence:

- **Hide** — `canHide`'s attribution in `threat.hpp` is already SIM-045
  ("concealment"), and a hide rule has no trigger input: concealment state
  and the hiding contest are SIM-045's content. A rule registered now would
  be unreachable by construction.
- **Retreat** — no knowledge input distinguishes "should retreat" from
  "should pursue": both read the same fresh belief, and a threat has no
  psychology (fear is character-side; `PsychologyState` is deliberately
  absent from the spawn set). Retreat's meaning arrives with its **action**
  (SIM-043 names it: "pursuit, search, guarding, hiding and retreat") and
  plausibly a trigger state (post-attack withdrawal — SIM-044). The
  `canRetreat` attribution moves from "SIM-042/043" to **SIM-043/044**
  (comment update, `threat.hpp`).

The precedent is the generation layer's own founding decision: SIM-020
registered only the one rule whose inputs existed — "the codebase carries no
dormant enum values, stubs or flags for them"
(`docs/systems/objectives.md`, *Deliberately absent from generation*).
The same discipline refuses two rules whose inputs do not. The owner may
overrule (Q3); the alternative reading — shipping retreat as `kAvoidArea`
around a believed character — is recorded as considered-and-declined: it
would put a threat that both pursues and flees the same character into the
same candidate set, and the `kAvoidArea` radius would be an invented knob
with no consumer.

### D4 — Guard is hold-position (`kStay`), not an authored location

"Guard location" needs a location. Three candidates: an authored guard room
on the definition (a `RoomId` cross-referencing world content from the
catalog — a dangling-reference class the definition/runtime split avoids,
and authoring-order fragile); the threat's spawn room (state that moves and
rots); or **the threat's current position** — guard what you hold. This
ticket ships the third: `kGuardLocation` emits `kStay` (the vocabulary's
hold-position type, generated at `kInternal` source like any self-want) when
`canGuard` is set and nothing fresher wants the threat. The location is
implicit (wherever the threat is); SIM-043's movement decides how a threat
gets back to a guard point after pursuing, and SIM-063's archetypes, if they
need authored guard points, extend `ThreatObjectivePreferences` — the
extension point exists and is the recorded landing zone.

### D5 — Preferences: per-type priority scales on `ThreatProperties`

SIM-039 reserved the preferences member for this ticket ("the preference
shape is known" now). The shape:

```cpp
struct ThreatObjectivePreferences {
  // Per-ObjectiveType priority scale applied to the rule row's priority at
  // candidate production. Neutral 1.0; non-finite entries fail closed to
  // 1.0 at the arithmetic site (the scoring normaliser's posture).
  std::array<float, kObjectiveTypeCount> priorityScale;
};
```

- It rides `ThreatProperties::objectives` — the one-member-per-ticket
  doctrine, the `CharacterProperties` precedent; `spawnThreat` needs no
  change (the rules resolve the definition at generation time, immutable for
  life).
- The scale is **multiplicative** (row priority × scale) — it preserves the
  table's relative ordering, where an additive bias could invert it.
- Keyed by `ObjectiveType` — the policy-key doctrine (scoring is keyed by
  type; generation's provenance by rule): one scale tunes every rule that
  produces a type (the two `kInvestigate` rules share their knob — one
  "investigation" preference, which is what an archetype authors).
- Fail-closed throughout: default-neutral aggregate, non-finite → 1.0 at the
  arithmetic site, and the scale never touches the manager's committed
  priority validation (the product stays finite by construction — both
  factors finite; pinned in tests).
- This is what SIM-063's archetypes will tune ("slow persistent pursuer" =
  a high `kFollow` scale, `canGuard` off; "sound-investigating threat" = a
  high `kInvestigate` scale) — configurable **without** a code change per
  definition, the ticket's "keep threat-specific preferences configurable".

### D6 — The threat decision chain stays out until SIM-043

Generation commits; **selection consumes** — and no threat selection exists
until SIM-043. The recorded consequences, all first-consumer-rule-shaped:

- Threat holdings are **not collected, scored or selected** by the character
  chain (its walk is the `CharacterState` view — threats are invisible to it
  structurally), and **not swept**: a threat's `kFollow` whose target dies
  stays held-and-eligible until SIM-043 wires the threat loop's sweep. No
  consumer reads it, so the gap is inert — the SIM-019 "stale entries cost
  memory only" posture.
- Threat **diagnostics** stay character-keyed (`DecisionDiagnosticsStore` is
  `CharacterId`-typed; its content — fear, personality, relationships — is
  character-chain material). The rule-provenance channel (`ObjectiveCandidate
  ::rule`) carries threat provenance for when a threat diagnostic surface
  exists.
- **Scoring needs no change**: when SIM-043's chain scores threat candidates,
  the existing `EvaluationContext` resolution degrades to neutral for them
  naturally (no personality, no condition, no relationships — the fail-closed
  resolvers' documented answers), and the type-keyed priors apply as-is.
- The `ThreatDetected` event keeps its single publisher and no consumer
  (§1.3); the fear wiring SIM-040 §6 nominated for this ticket is re-routed
  (§6).

## 3. Change map

| File | Change |
|---|---|
| `docs/proposals/sim-042-threat-objectives.md` | **This document** — D1–D6 with the three owner rulings (Q1–Q3), the gap analysis, the change map, the test plan, the follow-up index. §7 records the implementation. |
| `include/barricade/core/ids.hpp` | `AgentTag` + `AgentId` + the three upcast traits (`Character→Agent`, `Threat→Agent`, `Agent→Entity`); file-header subtype note updated. |
| `docs/types/core-types.md` | The seventh identifier domain row; the subtype-relationship note (Agent as the parent of Character and Threat; the no-chaining note for the direct Entity upcasts). |
| `include/barricade/world/objective_instance.hpp`, `src/world/objective_instance.cpp` | `owner` → `AgentId`; `startObjective`'s owner validation → live agent via `findAgent`; `kInvalidOwner` docs; the creation-contract paragraph. |
| `include/barricade/world/objective_manager.hpp`, `src/world/objective_manager.cpp` | Holdings map keyed by `AgentId`; every owner parameter re-typed (call sites compile via the upcast); dead-invisible check → `findAgent`; docs (owner domain, dead = invisible). |
| `include/barricade/world/objective_generation.hpp`, `src/world/objective_generation.cpp` | `GenerationRuleId` +4 values; `kGenerationRules` +4 rows; pool keyed by `AgentId`; `holdsType`/`processAgent`/`findGeneratedCandidates`/`rulePremiseHolds` re-typed; the four threat premise cases; the shared commit helper extracted; the character dispatcher untouched. |
| `include/barricade/world/threat_objectives.hpp`, `src/world/threat_objectives.cpp` | **New module**: the threat walk, the threat dispatcher, the four rule bodies, `generateThreatObjectives(WorldState&)`. |
| `include/barricade/world/threat.hpp`, `src/world/threat.cpp` | `ThreatObjectivePreferences` + `ThreatProperties::objectives`; `findThreatDefinition` (the `findPersonalityDefinition` precedent); capability attribution comments (`canSearch`/`canGuard` readers land here; `canRetreat` → SIM-043/044; `canHide` stays SIM-045); the "SIM-042 fills it" preference-shape placeholder resolves. |
| `include/barricade/world/simulation.hpp`, `src/world/simulation.cpp` | `generateThreatObjectives` registered as canonical order **#9** (after `generatePersonalObjectives`, before the decision loop — renumbered #10); the canonical-order list and its fairness paragraph. |
| `tests/test_threat_objectives.cpp`, `tests/CMakeLists.txt` | **New suite** `[threat-objectives]` — 12 cases (§5), named seed. |
| `tests/test_objective_generation.cpp` | The count pin (`kGenerationRuleCount == 1u` → the new count) — the documented append step; the table-invariant battery extends over the new rows for free. |
| 8 existing test files (decision loop, objective candidates/generation/instances/manager, orders, plan manager, sim session) | Mechanical owner re-typing at the 22 `owner`-comparison sites plus the handful of downcast-assignment sites (compile-visible; no semantic change). |
| `docs/systems/objectives.md` | The generation section: the all-agent rule table, the threat dispatch, the owner domain (`AgentId`), the premise cases; the boundaries list (generation vs manager — "the generating agent's own knowledge", agent-kind-neutral). |
| `docs/systems/threats.md` | A "Objective generation (SIM-042)" section or bullet set; the `ThreatProperties` table row for `objectives`; capability attributions resolved; the boundaries list updated (objectives landed on the generation layer; this module ships the data and the resolver). |
| `docs/systems/knowledge.md` | The consumer-contract bullet: SIM-042 is now the consumer — belief queries only, `findAgent` never threat-AI input (the SIM-041 contract, now exercised). |
| `CONTEXT.md` | No glossary change expected (Objective, Belief, Disturbance all pre-exist); revisited if the owner wants a term. |
| `include/barricade/world/events.hpp` | **No change** — generation publishes no events of its own (the SIM-020 D6 posture); the instance layer's existing `ObjectiveStarted` is the observable. |

## 4. Contracts

### 4.1 `generateThreatObjectives(WorldState&)`

A `SimTask`, registered in phase 4 at canonical order **#9** — after
`generatePersonalObjectives` (#8) and before `runDecisionLoop` (#10,
renumbered). Per run:

- **The walk**: every live threat (`ThreatState` view), ascending token
  order (the SIM-012 rule — sorted, never entt iteration order).
- **The pool interaction**: each live threat's pool entry is reset before it
  is processed (the per-agent overload's scoped-reset pattern) — the threat
  run never calls the whole-pool `clear()`, which belongs to the world-wide
  personal run (and is what reaps dead threats' stale entries, hidden by the
  liveness filter in the meantime). A reader always sees at most one
  generation run old, per owner.
- **Per threat**: the threat dispatcher consults the table over the
  threat's own definition, state and beliefs; survivors dedup (same-type,
  within-run and against holdings) and commit through `insertObjective` with
  `ObjectiveSource::kInternal` and the (preference-scaled) row priority;
  `kSlotsFull` lands the candidate in the pool, any other rejection is
  dropped (unreachable from live rules — the SIM-020 D1 posture).
- **No events of its own**; the only events a run causes are the instance
  layer's `ObjectiveStarted` for committed candidates.
- **Fail-safe**: an invalid, dead or component-less threat contributes
  nothing and changes nothing; the function never throws.
- **Determinism**: sorted walk, fixed dispatch order, constexpr tables, no
  randomness, no timestamps on candidates — two identical worlds produce
  bit-identical holdings, pool and event digest (pinned, §5.12).

There is deliberately **no per-threat overload** this ticket (the
first-consumer rule — no threat editor surface exists; the world-wide form
plus handler-level composition covers the tests, and SIM-043 adds the overload
if its consumers demand it).

### 4.2 The rule contract

| Rule | Reads (own only) | Emits | Premise case (`rulePremiseHolds`) |
|---|---|---|---|
| `kPursueTarget` | `AgentState` (own room); `KnowledgeBase::known` (fresh, non-self, `findCharacter`-live, same-room); definition (preferences) | `kFollow { EntityTarget }`, lowest-token qualifier | Target is an `EntityTarget`, resolves as a **live character**, and the agent still holds a **fresh** belief record for it (the `kRemainWithGroup` case's shape). |
| `kInvestigateDisturbance` | `KnowledgeBase` hearing log (`recentHearings`); definition (preferences) | `kInvestigate { PointTarget }` — the delivery-order-tail hearing's position | PointTarget finite, and a hearing record **at the candidate's point** (exact value match — the candidate copied it from that record) still within the window. |
| `kSearchLastKnown` | `AgentState`; `KnowledgeBase::known` (fresh, `findCharacter`-live, other-room); `ThreatCapabilities::canSearch`; definition (preferences) | `kInvestigate { PointTarget }` — the qualifier's `lastKnownPosition` | PointTarget finite, and the agent still holds a fresh belief about a live character whose `lastKnownPosition` matches the candidate's point. |
| `kGuardLocation` | `KnowledgeBase::known` (the negative scan); `ThreatCapabilities::canGuard`; definition (preferences) | `kStay` | The negative trigger still holds: **no** fresh belief about any live character exists. (When a belief appears, the guard *proposal* is excluded; a held guard survives — the held/generated asymmetry.) |

The preference scale applies at production: effective priority = row
priority × `priorityScale[type]`, non-finite scale → 1.0 (D5).

### 4.3 No new storage, no new queries

The ticket ships **no new knowledge storage and no new world queries**:
`recentHearings`, `findKnownEntity`, `factIsStale`, `findThreat`,
`findAgent`, `findCharacter` all ship, and the rule bodies are their
first threat-side composition. The only new production code is the
`AgentId` domain, the rule set + system, the preferences member, the
definition resolver, and the shared commit-helper extraction.

## 5. Test plan

Suite `tests/test_threat_objectives.cpp`, tag `[threat-objectives]`, named
seed (`kThreatObjectivesSeed`), the SIM-041 fixture pattern: three no-door
rooms (A/B/C), authored definitions — a **full** threat (vision + hearing,
`canSearch` + `canGuard`), a **blank** threat (no senses, no capabilities),
and **variant** definitions for the gates and scales; `updatePerception`
registered, generation invoked directly (handler-level) and through the
scheduler (system-level) as each case needs.

1. **Spawn-empty and character-chain regression** — a freshly spawned threat
   generates nothing (no knowledge, no definition content); the character
   generation chain is bit-identical to its pre-ticket behaviour (the
   owner-widening regression pin, at suite level).
2. **Pursue commits through the shared lifecycle** — a character believed in
   the threat's room (fresh, same-room) → one `kFollow` candidate committed
   via `insertObjective`: `ObjectiveStarted` fires, `source == kInternal`,
   the rule provenance rides the candidate, the priority is the row's
   (scale-neutral) value; belief-vs-truth: the character then moves — the
   held objective is untouched and no new candidate appears from the moved
   position (generation reads belief, never truth).
3. **Pursue target liveness** — beliefs about a dead/destroyed character and
   about another **threat** generate nothing (the `findCharacter` gate, both
   directions).
4. **Investigate disturbance** — the U-room hearing pattern (SIM-041's
   fixture: heard, not seen) → `kInvestigate` at the heard position; window
   boundaries: a hearing just outside the retention window generates nothing,
   an equal-age one does (the `recentHearings` complement, re-exercised at
   rule level); two hearings → the delivery-order tail wins.
5. **Search gate** — a fresh other-room belief + `canSearch` → `kInvestigate`
   at `lastKnownPosition`; the same knowledge with `canSearch` off → nothing
   (the capability degrades silently — "permissions, never obligations").
6. **Guard gate and negative trigger** — `canGuard` + no fresh character
   belief → `kStay`; `canGuard` + a fresh belief → no guard candidate;
   `canGuard` off + no belief → nothing. A belief about another threat does
   not suppress guarding.
7. **AC4 — definitions diverge** — two definitions (different capability
   sets, different preference scales) over **identical** knowledge produce
   different candidate sets; the same definition over identical worlds
   produces identical sets (the control).
8. **AC3 — the no-leak battery** — an unobserved entity generates nothing; a
   character's post-loss movement never appears in any candidate or held
   target, bit-identically; one threat's beliefs never feed another's
   (two threats, separate rooms — the SIM-040 D11 isolation); the
   authoritative `findAgent` position of a moved character is never read into
   a candidate (the SIM-041 consumer contract, exercised).
9. **Dedup and the pool** — a held type suppresses its candidate (any slot,
   any status); a full set (3 held) pools the next candidate — the pool entry
   is queryable under the threat owner via the re-typed
   `findGeneratedCandidates`, with the dead-owner invisibility pinned.
10. **Preferences arithmetic** — a scale ≠ 1.0 multiplies the row priority
    (exact product, bit-pinned); a non-finite scale fails closed to the
    neutral product; the committed priority stays finite (the manager's
    guard never fires from authored paths).
11. **Destroy integrity** — destroying a threat with holdings: its set is
    invisible (`findSet` null via the widened dead filter), its pool entries
    invisible immediately and erased at the next personal run's clear; no
    crash, no dangling, character holdings untouched.
12. **Determinism** — two identical worlds + the same step sequence →
    bit-identical threat holdings, pool contents and event digest (the
    two-run dump, the SIM-041 pattern).

Existing-suite updates: the generation count pin
(`test_objective_generation.cpp:67`) and the 22 owner-comparison sites
across 8 files plus the downcast-assignment sites (mechanical re-typing). **Gate**: the full suite green before and
after (baseline 728 cases / 271,488 assertions; this ticket adds the
`[threat-objectives]` suite).

## 6. Follow-ups (ticket-indexed)

- **SIM-043** — the threat decision chain: collection/scoring/selection for
  threats (the re-typed owner domain is ready for it), the threat sweep walk,
  the per-threat generation overload if its consumers demand it, retreat
  action semantics (`canRetreat`'s attributed home, with SIM-044), and how a
  threat's movement reaches a `kInvestigate`/`kFollow`/`kStay` target (the
  knowledge inputs and the committed objectives both ship; the acting surface
  does not).
- **SIM-044** — `canAttack`'s consumer; the retreat trigger state
  (post-attack withdrawal) that would earn the retreat rule's append.
- **SIM-045** — `canHide`'s consumer; the hide rule's append once
  concealment state exists; the search-vs-hidden contest over the shipped
  search rule.
- **SIM-046** — the encounter validates the full loop; threat authoring
  enters the scenario format (or a format ticket).
- **SIM-063** — the archetypes tune `ThreatObjectivePreferences` (authored
  guard points, if the archetypes need them, extend the member — D4's
  landing zone).
- **SIM-048** — entity-less disturbances (the investigate rule reads
  entity-tied hearings today; the log-scan query is the seam it codes
  against either way).
- **The `ThreatDetected` rename** — stays deferred: SIM-042's rules read
  `KnowledgeBase`, never the event, so SIM-040 §6's condition ("the first
  consumer that reads the payload by name") is not met. The first event
  consumer lands the rename.
- **The fear-magnitude ruling** — SIM-040 §6 nominates SIM-042 for the
  `accumulateFear` wiring; it is character-fear content, not threat-objective
  content, and this ticket's rules read knowledge, not events. **Re-routed**
  to a psychology-side ticket or the SIM-046 encounter work — flagged for
  the owner (a scope note, not a ruling request).
- **Knowledge-based urgency** — the staleness queries make belief-age urgency
  readable (SIM-041 §6); the rows ship `urgencyDefault = 0.0f`. Urgency
  authoring is a tuning ticket's work.

## 7. Implementation record

### 7.1 Files as built

The change map (§3) landed as specified, plus the consistency ripples and the
one functional editor fix §7.2 records. The load-bearing pieces:

- **`AgentId`** (`core/ids.hpp`): the seventh identifier domain — `AgentTag` +
  `AgentId`, the `Character→Agent` / `Threat→Agent` upcasts and the
  `Character→Entity` / `Threat→Entity` / `Agent→Entity` direct upcasts. Every
  objective surface's owner domain widened to it; the character decision chain
  stays `CharacterId` (D1).
- **The rule table** (`objective_generation.hpp`): five rows under one
  vocabulary — `kRemainWithGroup` (character) + the four threat rules
  `kPursueTarget` 0.7 / `kInvestigateDisturbance` 0.6 / `kSearchLastKnown`
  0.5 / `kGuardLocation` 0.3, all `priorityDefault`/`urgencyDefault` 0.0,
  `kPersistent`. Dispatch is kind-scoped; within-run dedup is first-wins per
  type (investigate outranks search for the shared `kInvestigate`).
- **The shared commit** (`objective_generation.cpp`):
  `commitGeneratedCandidates(WorldState&, AgentId, ...)` extracted to namespace
  scope (it is header-declared) — both walkers compose it; local dedup +
  `holdsType` + insert-or-pool.
- **The threat module** (`threat_objectives.hpp`/`.cpp`, new):
  `generateThreatObjectives(WorldState&)` — the `ThreatState` walk (ascending
  token), the four rule bodies (each gated on `findThreatDefinition` + the
  threat's own `AgentState`/`KnowledgeBase`), the preference-scale arithmetic
  (`objectiveScale`: bound + `isfinite` → 1.0 fail-closed), the per-owner pool
  reset.
- **`ThreatObjectivePreferences`** (`threat.hpp`): `priorityScale` (one
  multiplicative scale per objective type, constexpr neutral factory) +
  `ThreatProperties::objectives` (the deferred behaviour-configuration member,
  D4's landing); `findThreatDefinition` (the `findPersonalityDefinition`
  precedent).
- **Registration** (`simulation.cpp`/`.hpp`): `generateThreatObjectives` as
  canonical order **#9** (after `generatePersonalObjectives`, before
  `runDecisionLoop` renumbered #10); the canonical-order list and its
  determinism paragraph.
- **Tests**: the new `[threat-objectives]` suite
  (`tests/test_threat_objectives.cpp`, 13 cases, named seed `0x0420BF7C3`) +
  the mechanical owner re-typing across the existing suite.

### 7.2 Deviations and ripples

1. **Canonical-count ripple (consistency, beyond the change map).** Adding
   canonical system #9 moved the decision loop from ninth to tenth. The
   ordinal/count references asserting the old count were factual contradictions
   with the shipped code and were updated: `docs/systems/turn-resolution.md`
   (the phase-4 order list, the "nine installed" count, the generation
   paragraph), `decision-loop.md`, `decision-diagnostics.md`, `relationships.md`
   (the stale "nine stays nine"), `blueprint-editor.md`,
   `docs/tutorials/blueprint-editor.md` (three),
   `include/barricade/world/simulation.hpp` (the determinism paragraph),
   `decision_loop.hpp` (three doc comments), `CONTEXT.md` (the Decision loop
   entry), and `relationship.hpp` (a stale "the tenth canonical system"
   forward-reference, reworded count-agnostic). The SIM-034 proposal (§3.8)
   established this bounded-ripple pattern when its own system landed.
2. **Editor system-label array (functional fix, beyond the change map).**
   `tools/blueprint_editor/src/app.cpp`'s `kSystemLabel`/`kSystemDesc` are
   hardcoded per registration order; inserting `generateThreatObjectives` at
   index 8 would have mislabelled the threat system as "Decision loop" and
   fallen the decision loop back to the generic "System" (the `sys < 9` guards).
   Both arrays were extended to ten entries and the guards to `sys < 10`. The
   `blueprint_editor` GUI target is gated off (`BARRICADE_EDITOR_HAS_GUI`) in
   this build environment, so this change is correct-by-construction but not
   compile-verified here; `editor_lib` (the tested core) is unaffected.
3. **Test-suite case count.** §5 planned twelve cases; the suite ships fourteen.
   §5.4's investigate coverage split into "investigate disturbance" (the rule +
   the dedup suppression) and "investigate window boundaries" (the
   inclusiveness pin); a third case, "investigate takes the delivery-order
   tail", was added in review — the quality review's M1 found §5.4's
   tail-selection pin was carried by comment only (the block actually pinned
   dedup), so the new case pins `hearings.back()` against a `front()`
   regression.
4. **Count pin.** `tests/test_objective_generation.cpp`'s
   `kGenerationRuleCount == 1u` → `== 5u` — the documented append step; the
   table-invariant battery (finite priorities, coverage, order) extends over the
   new rows unchanged.
5. **`events.hpp` — the map's "No change" row is imprecise.** The map listed
   `include/barricade/world/events.hpp` as "**No change** — generation
   publishes no events of its own". Generation does publish no events, but the
   file changed: the five objective-event owner payloads (`ObjectiveStarted`
   and siblings) were re-typed `CharacterId`→`AgentId`, because the instance
   layer publishes the instance's owner and a threat owner cannot be downcast
   to a character. A necessary D1-consistent ripple (the plan-event payloads
   keep `CharacterId`). The map is left as approved; this record corrects it.
6. **`src/world/plan_manager.cpp` — changed but not listed in the map.** The
   plan layer stays character-typed (D1), but a plan event carries the
   objective's owner, now an `AgentId`. A `planOwnerCharacter` narrowing helper
   bridges the six plan-event publish sites (instance owner `AgentId` → plan
   event `CharacterId`). Zero behaviour change. *Caveat for SIM-043:* the
   narrowing has no character-ness check of its own — sound today only because
   the character decision loop is its sole caller and threat objectives are
   inert (D6); SIM-043's threat planning must revisit it.
7. **The map's test-file prediction overpredicted.** The map's "8 existing test
   files / 22 owner-comparison sites" expected mechanical re-typing; only two
   files changed (`test_objective_generation.cpp`'s count pin,
   `test_plan_manager.cpp`'s snapshot field). The remaining owner comparisons
   compile unchanged via the implicit `CharacterId→AgentId` upcast. No
   implementation impact.

### 7.3 Review rounds

Two independent read-only reviews ran against the uncommitted change surface
(HEAD `d48134f`), following the SIM-041 two-reviewer pattern. Both re-built and
re-ran the suite and confirmed it green before reporting.

**Round 1 — ticket conformance.** Does the code do what the proposal ruled?
Verdict: **conforms on all six axes** — D1–D6, the §3 change map, the §4
contracts, the §5 test plan, the Q1–Q3 rulings, and the no-dormant-stubs /
no-scope-creep rules. No code change was required; every required fix was
documentation, and all of it landed in this record: the status line and §7 were
stale (they now reflect the ruling and the implementation); the §3 map's
`events.hpp` "No change" row and its omission of `src/world/plan_manager.cpp`
were imprecise (§7.2 deviations 5–6); and the map's "8 test files / 22 sites"
re-typing prediction overpredicted — only two files changed via the implicit
upcast (§7.2 deviation 7).

**Round 2 — code quality & safety.** Is the code correct, deterministic,
fail-closed and convention-compliant? Verdict: **no Critical findings** — no
UB, no dangling, no determinism leak; fail-closed discipline holds and the
belief-vs-truth separation was verified line by line. One Major and a batch of
Minor/Nit items; disposition:

- **M1 (Major) — fixed.** §5.4's "delivery-order tail wins" pin was carried by
  comment only; the block actually pinned dedup, so a `back()`→`front()`
  regression would have passed the suite. Added the dedicated case "investigate
  takes the delivery-order tail" (fresh threat, two hearings, empty set → the
  committed `kInvestigate` must target the second hearing) and corrected the
  dedup block's comment.
- **m1 — follow-up.** The four new `rulePremiseHolds` threat cases have no
  direct test coverage. They are inert today (no threat consumer invokes them)
  and were verified consistent with the rule bodies; SIM-043 wires threat
  collection and is the natural home for that regression net.
- **m2 — fixed.** `knowledge.md`'s consumer-contract bullet overclaimed "never
  `findAgent`"; the rules do call it for the generating threat's own room.
  Reworded to match D3.3 (belief queries for all target information;
  `findAgent` only for own state / the liveness-and-kind gate).
- **m3 — fixed.** 80-column violations on new/changed lines (four test lines,
  two `app.cpp` lines, plus `threat_objectives.cpp`'s include comment) all
  re-wrapped.
- **m4 — fixed.** `guardLocation`'s `kb == nullptr` branch declined the
  candidate while its comment and the matching premise case said the trigger
  holds. The no-knowledge case now falls through to emit the guard candidate,
  matching the premise and the negative-trigger semantics. Unreachable today
  (`spawnThreat` always attaches a KB), so behaviourally inert.
- **m5 — documented, not changed.** A negative finite preference scale passes
  the fail-closed arithmetic and would invert the table's ordering. D5 as ruled
  pins only non-finite → 1.0; widening it is a behaviour change reserved to the
  owner. `threat.hpp` now records the gap and points at SIM-063 (which owns the
  tuning) to add a clamp.
- **m6 — follow-up.** The determinism test is sound but thin vs the SIM-020
  precedent (single run, vacuous pool comparison, string-vs-bit priority
  compare; entt-order independence is pinned by review, not test). §5.12's
  stated property is met for the single-run case; the multi-run / pool /
  bit-level refinements are recorded for a determinism-hardening pass.
- **Nits fixed:** n1 (`ObjectiveAbandoned`'s `owner` comment realigned to the
  struct's comment column, trimmed to stay within 80 cols), n3 (window-boundary
  comment reworded to what is actually asserted), n5 (`priorityScale` doxygen
  collapsed to a single trailing brief). Not actioned: n2 (case-count drift —
  now §7.2 item 3), n4 (`planOwnerCharacter`'s SIM-043 caveat — §7.2 item 6),
  n6 (pre-existing missing EOF newline in `objective_generation.hpp`, outside
  this diff).

### 7.4 Verification

- `barricade_core` and `barricade_tests` build clean — the only warnings are
  the four pre-existing `-Wmissing-designated-field-initializers` in
  `test_sim_session.cpp` (no new warnings).
- Full suite green: **742 test cases / 271,897 assertions**. The new
  `[threat-objectives]` suite contributes 14 cases / 401 assertions; the
  proposal's gate baseline was 728 cases / 271,488 assertions.
- `./tests/barricade_tests "[threat-objectives]"` — 14 cases / 401 assertions,
  all green.