# Implementation Proposal — SIM-020: Implement personal objective generation

| | |
|---|---|
| **Ticket** | [#20 — SIM-020](https://github.com/ajare/barricade/issues/20) |
| **Milestone** | M2 — Objectives and decision-making |
| **Difficulty** | hard |
| **Priority** | medium |
| **Status** | Proposed |
| **Depends on** | SIM-017 (#17, objective definitions) ✅; SIM-019 (#19, objective manager) ✅; SIM-014 (#14, character knowledge) ✅ — per the tracker; transitively SIM-001 (#1), SIM-003 (#3), SIM-004/016 (#4/#16, clock/scheduler/turn), SIM-005 (#5, events), SIM-010 (#10, character state), SIM-012 (#12, movement determinism), SIM-013 (#13, perception) — all ✅ |
| **Blocks** | SIM-021 (#21, candidate generation) — per the tracker; transitively the whole SIM-022→023→028→029 pipeline |

## 1. Scope

Ticket purpose, verbatim:

> Allow characters to develop intentions independently of direct player commands.

Ticket implementation details, verbatim:

> - Generate initial personal objectives such as remain with group, seek a safe location, avoid a known danger, investigate a known disturbance and address an immediate personal need.
> - Base generation on the agent's current state and knowledge, not omniscient world state.
> - Define how generated objectives are deduplicated and how often candidate generation runs.
> - Keep generation rules modular and data-driven where practical.
> - Do not yet implement sophisticated social reasoning.

Acceptance criteria, verbatim:

> - Characters can generate objectives without player intervention.
> - Generated objectives use only available knowledge and state.
> - Duplicate or contradictory candidates are handled predictably.
> - Personal objectives can compete with player-directed objectives.

**The gap this fills.** SIM-017 shipped the objective *vocabulary*, SIM-018
the objective *instance*, SIM-019 the objective *manager* — and the
manager landed with **zero producers**. Nothing in the codebase can put an
objective into the manager today: the only intent in the simulation is the
player order, which still commits movement plans directly (SIM-015) and
bypasses the manager entirely until SIM-028 rewires it. This ticket is the
first producer of any kind — the first thing that can create an objective
without a player — and the first ticket of the decision pipeline
(generate → collect → score → select → plan → execute, SIM-020–028). After
it, a character who sees a companion may spontaneously hold a follow
objective, source `kInternal`, no player involved. The ticket makes
characters *want*; making them *act* on wants is SIM-024 onward.

**The scope ruling (owner, 2026-12-16).** The ticket's example list —
"such as remain with group, seek a safe location, avoid a known danger,
investigate a known disturbance and address an immediate personal need" —
is illustrative, and four of the five examples have **no input knowledge to
trigger them** (§1.2 below). Per owner ruling, this ticket implements the
generation framework plus the **one** rule whose inputs exist today; the
four deferred generators appear in prose only (this section and §1.6),
never as dormant enum values, stub functions, flags, or commented-out
placeholders. Adding one later is the repo's standard append pattern: one
enum value, one table row, one rule body. This is a deliberate, recorded
deviation from the ticket's example list; the implementation record (§7)
carries it forward, and the issue should be annotated accordingly when the
ticket is actioned.

**The shape of the deliverable.** One new header (`objective_generation.hpp`)
plus its implementation TU, one new test suite, one new `WorldState` member
+ accessor (the candidate pool), and one new system in the canonical turn
order. **No new event payloads** (commitment is observable through the
instance layer's existing `ObjectiveStarted`; D6). **No changes to any
existing API** — generation is a pure consumer of the manager, knowledge,
perception and character layers; not one line of `objective.hpp`,
`objective_manager.*`, `knowledge.*`, `character.*` or `events.hpp` moves.

### 1.1 Terminology used in this proposal

- **Rule** — one entry of the generation table: a trigger pattern over an
  agent's own state and beliefs, plus the objective definition and explicit
  priority it produces. Type: `GenerationRule`, keyed by `GenerationRuleId`.
- **Candidate** — one rule's output for one agent in one run: a definition,
  a concrete target, a priority, and the rule's provenance. Type:
  `ObjectiveCandidate`.
- **Live rule** — a rule whose input knowledge exists today. Exactly one:
  `kRemainWithGroup` (D9). The four deferred generators are *not* rules in
  this ticket (§1 scope ruling); they are roadmap prose.
- **Commit** — inserting a candidate through
  `ObjectiveManager::insertObjective(..., ObjectiveSource::kInternal,
  priority)` when the agent has a free slot (D1).
- **Pool / unaccepted candidate** — a candidate the agent could not commit
  because the set was full; it lives in the world-held
  `ObjectiveCandidatePool`, outside the manager (D1, D8). SIM-021's second
  input source, per SIM-019 §5.1.
- **Generation run** — one execution of `generatePersonalObjectives` over
  one world: every live character processed once, in ascending token order
  (D3).
- **Fresh belief** — a `KnownEntity` slot whose room fact is within its
  staleness window at `world.now()` (`factIsStale` == false; D5, D9).
- **Same-type suppression** — the dedup policy: a candidate whose
  `definition.type` is already held, or already produced this run, is
  dropped (D2).

### 1.2 The input gap — why one rule is live

The ticket's five example generators each need a *trigger fact* — something
the agent can know that fires the rule. M1 knowledge (SIM-014) is position
and room beliefs about observed entities, `knownRooms`, and the observation
log; `ObservationKind` has exactly one member (`kSameRoom`). Mapping the
examples onto what exists:

| Ticket example | Trigger fact needed | Exists today? | Status |
|---|---|---|---|
| Remain with group | "agent X is here, just now" — a fresh same-room belief | **Yes** — perception (SIM-013) publishes `ObservationMade`; knowledge (SIM-014) records it with a staleness window | **Live** (D9): `kFollow` on the believed agent |
| Seek a safe location | danger/safety semantics | No — no safety fact; fear is SIM-033, threats SIM-039+ | Deferred (prose) |
| Avoid a known danger | a danger knowledge kind | No — knowledge stores position/room only; threat knowledge is SIM-041 | Deferred (prose) |
| Investigate a known disturbance | a disturbance fact (a point, an event) | No — perception only reports "entity X is here"; nothing declares disturbances. (`kInvestigate`/`PointTarget` exist as vocabulary, waiting) | Deferred (prose) |
| Address an immediate personal need | needs/vitals | No — `CharacterState` is definition + position/room; attributes are SIM-030, condition SIM-032 | Deferred (prose) |

The follow rule is live because the whole chain — *see → believe → want →
store* — already exists end to end for exactly one sentence: **"I recently
saw agent X in my room."** Position-and-room beliefs are the only facts the
knowledge system holds, and `kFollow` is the only goal type whose trigger
those facts can supply. The other four would each need the knowledge system
to say a sentence it cannot yet express; this ticket does not fabricate
trigger semantics for them (a proxy like "stale belief = disturbance" would
invent meaning SIM-021+ would have to undo).

Why follow, specifically, is the right naive form of "remain with group":
the ticket names it first, the survival scenario makes staying near other
survivors the baseline instinct (the roadmap grows the real social semantics
later — SIM-033/034/035/049), the ticket forbids sophisticated social
reasoning *for now*, and `kFollow` was planted for exactly this re-entry —
SIM-015's R2 deferred it ("it re-enters as an objective type and an
action"), and SIM-017 built the type with that in mind (D4: the target is
an `EntityId` *because* knowledge is keyed by entity ids — "following is
knowledge-driven"). "Group" ≈ "agents I'm with" is a documented placeholder,
not a claim about social bonds.

### 1.3 Requirement mapping

| Ticket requirement | Where it lands |
|---|---|
| Generate initial personal objectives (example list) | §1 scope ruling + §1.2 input gap + §3.4 (the one live rule; the four deferred, in prose) |
| Based on the agent's current state and knowledge, not omniscient world state | §3.5 (D5 — structural: rules read own state, own fresh beliefs, own holdings; test-pinned) |
| Define how generated objectives are deduplicated | §3.6 (D2 — same-type suppression against holdings and within-run) |
| Define how often candidate generation runs | §3.8 (D3 — every turn, recomputed, no cooldown) |
| Keep generation rules modular and data-driven where practical | §3.2 (D4 — enum-keyed table, indexed side table, fixed dispatch; the decision-model seam) |
| No sophisticated social reasoning yet | §3.4 (D9 — the naive proximity form; group/trust semantics explicitly out) |
| AC1: generate without player intervention | §3.8 (wired into the canonical turn) + §6 case 10 (end-to-end, zero player input) |
| AC2: only available knowledge and state used | §3.5 (D5) + §6 cases 2, 3 (truth-exists-belief-absent pin; foreign-knowledge irrelevance) |
| AC3: duplicates/contradictions handled predictably | §3.6 (D2) + §6 cases 4, 5 |
| AC4: personal objectives compete with player-directed | §3.7 (D1 — coexistence via free-slot commit; never replaces; pool holds what a full set rejects) + §6 cases 5, 6 |

### 1.4 Decisions on record (inherited)

- **SIM-017 D1**: `ObjectiveSource` is instance metadata, never a
  definition field — and `kInternal` is defined as "Generated by the agent
  itself (SIM-020)". This ticket is that value's first producer; the
  definition a rule emits is source-neutral and reusable.
- **SIM-017 D2**: definitions are immutable values held by value. The rule
  table's `ObjectiveDefinition` entries are `constexpr` and copied into
  candidates by value; nothing mints, mutates or catalogs definitions.
- **SIM-017 D4**: `EntityTarget` is entity-domain typed because knowledge
  is — this ticket is the first consumer that reads that design literally.
- **SIM-019 §5.1 (SIM-020 note)**: generated objectives enter through
  `insertObjective(..., kInternal, <explicit priority>)`; dedup compares
  against `findSet` holdings; unaccepted candidates stay **outside** the
  manager ("the generator's own structure"); "a full set rejecting
  generation is correct behaviour, not a failure". D1/D2/D8 honour all
  four.
- **SIM-019 §3.10 / D5**: the manager holds *accepted* objectives only and
  is not a candidate pool; insertion-into-full-sets rejection exists so
  scoring can weigh candidates the agent does not hold — this ticket is
  that first push against capacity.
- **SIM-019 D3**: `priority` is explicit committed importance; the manager
  never seeds from `definition.priorityDefault`. Generation passes the
  rule table's priority explicitly; the definition's seeds stay untouched
  (SIM-022 decides whether to read them — §5.1).
- **SIM-018 D3**: `startObjective` is the only creation path; generation
  never fabricates an instance — every commit delegates creation (and
  target validation) to it, once, like every other producer.
- **SIM-014 (belief layer)**: knowledge is per-agent belief, never truth;
  staleness is derived at query time; queries are fail-safe (null/false,
  never throws); the non-omniscience boundary is structural. Generation
  reads beliefs only — `findAgent` truth is never on a rule's path to
  another entity.
- **SIM-013**: perception publishes `ObservationMade`; agents never
  observe the world directly. The rule's trigger is a belief, never a
  fresh perception read.
- **SIM-016**: the canonical turn order and its fairness points; belief
  installation is deferred to phase 5, giving a documented **one-turn
  belief lag** — generation inherits it (acts on beliefs installed last
  turn's resolution; D7 records this rather than fighting it).
- **SIM-012 / SIM-003 determinism discipline**: sorted walks (never entt
  iteration order), ascending token order, no randomness, no hidden mutable
  state, plain values — the enumeration and tie-break rules below are these
  rules applied, not new machinery.
- **WorldState ownership contract (SIM-003)**: one owner per state
  category, held by value inside the world — the candidate pool takes that
  shape (D8), exactly like `objectives_`.
- **Issue #20 owner comment (2026-12-14)**: "We will want to use an
  optional decision model later to generate personal objectives… giving
  the model all the possible objectives, plus character state, and asking
  what it wants to do." D4 keeps candidate *production* behind a swappable
  seam so that model is a later replacement, not a rework: same inputs
  (agent state + knowledge + holdings), same outputs (candidates).
- **SIM-015 R2**: `kFollow` was deferred from movement orders to re-enter
  "as an objective type and an action" — this ticket lands the objective
  half of that re-entry (the action half is SIM-024's follow action).

### 1.5 Decisions proposed (flagged for review)

The detail sections carry the rationale; each item here names the decision,
its home, and the rejected alternative where one was weighed.

- **D1 — Output contract: commit-when-there's-room, pool-for-rejections**
  (§3.7). Candidates commit through
  `insertObjective(..., kInternal, explicit priority)` when a slot is free;
  `kSlotsFull` rejections land in the candidate pool; any other rejection is
  dropped (unreachable from live rules, pinned). Generation never replaces,
  suspends or evicts — player holdings are untouched by construction.
  Honours SIM-019 §5.1 and makes D5's full-set rejection the designed
  behaviour. Rejected: **pool-only** (characters would never hold anything
  until SIM-023 lands; orphans the contract SIM-019 left) and
  **commit-with-eviction** (contradicts SIM-019 D5's no-eviction insert and
  performs SIM-023's selection job here).
- **D2 — Dedup: same-type suppression, one held objective per type**
  (§3.6). A candidate whose `definition.type` is held (any slot, any
  status) or already produced this run is dropped. No payload `operator==`
  is added — SIM-019's note keeps the door open, dedup doesn't want it;
  `objective.hpp` stays untouched. Cross-type contradiction is deliberately
  undetected in M2 (no live rules can contradict; spatial reasoning is
  SIM-022/025's) — stated, not overlooked.
- **D3 — Cadence: every turn, recomputed, no cooldown** (§3.8). The pool
  is a per-turn handoff, not a cache: `clear()` at run start, refill per
  agent; no eviction policy, no rotting state; repeat runs are no-ops via
  dedup. The rules are the throttle.
- **D4 — Rule framework: enum-keyed `constexpr` table; the decision-model
  seam** (§3.2). `GenerationRuleId` (closed enum, `kCount`, the
  `kSameRoom` single-kind precedent) + `kGenerationRules` indexed by it (the
  `kFactStaleDurations` pattern) + fixed table-order dispatch. A future
  decision model (issue #20's comment) replaces candidate *production*
  behind the same seam — same inputs, same outputs, no API churn. No
  virtual bases, no function-object registry.
- **D5 — Non-omniscience is structural** (§3.5). Rules read exactly three
  things, all the generating agent's own: its `AgentState`, its
  `KnowledgeBase` (freshness-gated), its holdings. Never another entity's
  truth, never another agent's beliefs. Pinned by the
  truth-exists-belief-absent test.
- **D6 — No new events** (§3.10 guarantee 5). Commitment is observable
  through the instance layer's existing `ObjectiveStarted`; pool state is
  queryable; SIM-029 diffs queries/events. The event catalog discipline
  holds — nothing is added.
- **D7 — Turn placement: phase-4 system #4, after `updateKnowledge`; wired
  now** (§3.8). The one-turn belief lag is inherited from SIM-016 and
  recorded, not fought. Rejected: **defer wiring to SIM-028** — the AC
  "generate without player intervention" must be observable in real runs,
  not only in tests, and SIM-016 is a registration seam by design.
- **D8 — Pool storage: world-held map, one `WorldState` member** (§3.3).
  Mirrors the `objectives_` pattern exactly (SIM-019 D1 precedent);
  dead-owner entries are erased by the next run's clear and liveness-
  filtered by the query in the meantime; no purge API beyond that.
  Rejected: **spawn-attached entt component** — would touch the spawn path
  for transient derived state, and the world-held pattern is already proven.
- **D9 — The live rule: remain with group, naively** (§3.4). Trigger: a
  fresh belief of another agent in my current room that resolves to a live
  character; output: exactly zero-or-one `kFollow` candidate on the
  lowest-token such agent at the table priority. "Group" ≈ "agents I'm
  with" — a documented placeholder; the real social semantics arrive with
  SIM-033/034/035/049. The target liveness check keeps future threat
  beliefs from becoming follow targets and keeps `kTargetInvalid`
  unreachable from live rules.
- **D10 — Candidate provenance; no type→rules index yet** (§3.9).
  `ObjectiveCandidate` carries its `GenerationRuleId` (tests + SIM-029);
  the derived "which rules can produce type X" table waits for its first
  consumer (the SIM-017 first-consumer rule).
- **D11 — Priority: explicit per rule, from the table, finite at compile
  time** (§3.2). The rule row's `priority` is what `insertObjective`
  receives — the definition's seeds stay unread (SIM-019 D3); M2 values are
  placeholders (the scale is established when SIM-022/028 land); tuning is
  a table edit. The compile-time `isfinite` check guards the one place a
  non-finite priority could be authored.

### 1.6 Out of scope

- **The four deferred generators** — safe location, avoid danger,
  investigate disturbance, personal need. Registered nowhere in code
  (§1 scope ruling); each waits on its input ticket (SIM-033/039/041 for
  danger/threat/fear semantics, a future disturbance fact kind, SIM-030/032
  for needs). The append pattern is documented in §5.1 so the future ticket
  finds the recipe.
- **Scoring, selection, planning, execution** — SIM-021–028. The
  generation header's include list must make those unnameable (SIM-019's
  pattern for scores): no utility, score, weight, plan or action type is
  reachable from `objective_generation.hpp`.
- **Acting on generated objectives** — no consumer exists; a held follow
  objective is inert until SIM-024/025/027 land. This ticket's observable
  claim is "holds", never "trails".
- **Player-order rewire** — SIM-028. Orders still commit movement plans
  directly today; `interpretOrder` is untouched.
- **No `operator==` on target payloads** — same-type suppression (D2)
  makes it unnecessary; SIM-019's note permits adding it "if dedup wants"
  — dedup doesn't want it. `objective.hpp` is untouched.
- **No new events** (D6); **no priority-based eviction or replacement** —
  generation never calls `replaceObjective` and never suspends/abandons
  anything; **no cross-agent or group semantics**; **no confidence use**
  (constant 1.0 until SIM-030); **no randomness** (D3); **no type→rules
  index** (first-consumer rule — §3.9); **no pool purge API** beyond the
  per-run clear (D8).

## 2. Ground rules inherited

The layers below this one are finished; this ticket consumes their
contracts verbatim.

1. **`insertObjective` is the entry path** (SIM-019 D5, SIM-018 D3).
   Generation never constructs instances, never bypasses the manager, never
   touches `ObjectiveSet` slots directly. Creation validation (owner → id →
   kind → target semantics) happens in the manager/instance layer, once,
   exactly as for every producer.
2. **The manager's rules are not generation's to adjust.** Capacity three,
   make-before-break replacement, no eviction on insert (D5), auto-promotion
   as structural postcondition — all inherited untouched. Generation works
   *within* them: free-slot commit or rejection, nothing else.
3. **Priority is explicit and committed** (SIM-019 D3). The rule table
   supplies a finite float per rule; the manager's `kInvalidPriority`
   guard is the backstop. The definition's `priorityDefault` is never read
   by the manager and generation does not seed from it either.
4. **Belief, not truth** (SIM-014). Every rule input about another entity
   is a `KnownEntity` belief gated by freshness; "where is B?" is answered
   by `findKnownEntity`-style reads, never `findAgent`. `findAgent` on the
   generating agent itself is the one authoritative read — it is the
   agent's own state, and the ticket says so ("the agent's current state
   and knowledge").
5. **Determinism discipline** (SIM-003/006/012): sorted walks, ascending
   token order, table-order dispatch, total-order tie-breaks, no RNG, no
   hidden state. Same world + same operation sequence → bit-identical
   holdings, pool, and event stream.
6. **Fail-safe queries** (the `findKnowledge`/`findCharacter` posture):
   invalid, stale, foreign or garbage tokens answer null/false, never
   throw. The new public query (`findGeneratedCandidates`) inherits it.
7. **Event catalog discipline** (SIM-005/SIM-018 §3.7): payloads are added
   in three places or not at all; this ticket adds none (D6) and appends no
   enum value.
8. **WorldState ownership contract** (SIM-003): state categories are held
   by value inside the world; systems receive state, they never own it. The
   pool is a world-held category (D8); the rule table is `inline constexpr`
   data, not state.
9. **The turn is the unit** (SIM-016): generation is a phase-4 system in
   the canonical order; it changes nothing about how movement, perception
   or knowledge behave.

## 3. Design

### 3.1 Files and layering

New: `include/barricade/world/objective_generation.hpp`,
`src/world/objective_generation.cpp`, `tests/test_objective_generation.cpp`
(+ `tests/CMakeLists.txt` entry).

Changed: `include/barricade/world/world_state.hpp` +
`src/world/world_state.cpp` (one member + accessor pair — the SIM-019
`objectives_` pattern exactly); `include/barricade/world/simulation.hpp` +
`src/world/simulation.cpp` (one canonical-order entry + doc updates);
`tests/CMakeLists.txt`; docs (§4.2).

Layering — the header's include list is the separation, structural as
SIM-019's was for scores:

```
objective_generation.hpp
  ├─ core/ids.hpp                     (CharacterId, ObjectiveId-adjacent tokens)
  ├─ world/objective.hpp              (ObjectiveDefinition, ObjectiveTarget,
  │                                    ObjectiveType, ObjectiveSource)
  └─ <cstddef>, <map>, <vector>       (the pool's containers; WorldState fwd-declared)

objective_generation.cpp
  ├─ world/character.hpp              (findAgent, findCharacter — own state)
  ├─ world/knowledge.hpp              (findKnowledge, KnownEntity, KnowledgeFact,
  │                                    factIsStale — beliefs)
  ├─ world/objective_manager.hpp      (insertObjective, findSet — commit/dedup)
  ├─ core/entity_registry.hpp         (view walk + tokenFromEntt)
  └─ <algorithm>                      (the sorted-walk precedent)
```

Nothing above generation is nameable from the header: no scoring, no
plan, no action, no scheduler types. Generation sits **above** manager +
knowledge + character as a pure consumer and **beside** nothing else — it
does not feed movement, perception or knowledge.

### 3.2 The rule framework (D4) — shape

```cpp
/// Closed enum, appended to only — the ObservationKind pattern. One live
/// value + sentinel; the kSameRoom precedent (a single-kind enum with the
/// same completeness machinery) shows the shape is not over-engineering.
enum class GenerationRuleId {
  kRemainWithGroup, ///< D9 — the one rule whose input knowledge exists.
  kCount,           ///< Sentinel: never a real rule; keeps the checks below
                    ///< compile-checked.
};

inline constexpr GenerationRuleId kAllGenerationRules[] = {
    GenerationRuleId::kRemainWithGroup};

/// One table row per rule, indexed by GenerationRuleId — the
/// kFactStaleDurations pattern: the enum is a policy key, side tables are
/// indexed by it, completeness is a static_assert.
struct GenerationRule {
  GenerationRuleId id;
  ObjectiveDefinition definition; ///< constexpr, held by value (SIM-017 D2):
                                  ///< type kFollow + kPersistent + zero seeds.
  float priority;                 ///< Explicit insert priority (D11); the
                                  ///< manager never reads priorityDefault.
};

inline constexpr GenerationRule kGenerationRules[] = { /* one row, D9/D11 */ };
```

Plus the house generative checks, folded over every rule rather than
written per rule: every `GenerationRuleId` appears in `kAllGenerationRules`
in enum order; every table index holds exactly its enum's row; every
priority is finite (`std::isfinite`, the manager's guard mirrored at
compile time — the table is the first place a non-finite priority could be
authored).

**The decision-model seam** (issue #20's comment): the table + dispatcher
*is* the first candidate-production strategy. A future model replaces
production behind the same seam — same inputs (the agent's state, beliefs
and holdings), same outputs (`ObjectiveCandidate`s) — with no API churn:
`generatePersonalObjectives`, the candidate struct, the commit path and
the pool all stay. No virtual bases, no registry of function objects: a
`constexpr` table and a fixed dispatch, the repo's style.

### 3.3 The candidate and the pool

```cpp
struct ObjectiveCandidate {
  ObjectiveDefinition definition; ///< What kind of goal (by value).
  ObjectiveTarget target;         ///< The concrete target (the variant).
  float priority;                 ///< Committed importance if accepted.
  GenerationRuleId rule;          ///< Provenance: which rule proposed it
                                  ///< (tests + SIM-029 diagnostics; D10).
};
```

Aggregate, trivially copyable — the house `static_assert` pair
(`std::is_aggregate_v`, `std::is_trivially_copyable_v`), as every value
type in the objective layer carries.

The pool (D8) is a small world-held class mirroring `ObjectiveManager`'s
place in `WorldState`:

```cpp
class ObjectiveCandidatePool {
 public:
  void clear(); ///< Erase all entries — called once at run start (D3).
  void add(CharacterId owner, const ObjectiveCandidate &candidate);
  const std::vector<ObjectiveCandidate> *find(CharacterId owner) const noexcept;
  bool empty() const noexcept;
  // Iteration (diagnostics): owner order — std::map order, deterministic.

 private:
  std::map<CharacterId, std::vector<ObjectiveCandidate>> pools_;
};
```

`WorldState` gains one member + the accessor pair
(`ObjectiveCandidatePool &candidatePool()` + const overload), placed after
`objectives_` with the same ownership comment. Dead-owner entries are
handled twice over: the per-run `clear()` erases them at the next run, and
the public query liveness-filters in the meantime (SIM-019 D12's pattern —
a dead owner's candidates are invisible, never actionable). No purge API
beyond that (§1.6).

### 3.4 The live rule: remain with group (D9)

One rule body, emitting **zero or one** candidate per agent per run:

1. **Own state** — `findAgent(world, self)` → the agent's room. Null
   (dead/garbage) → the run skips the agent (fail-safe).
2. **Trigger scan** — the agent's own `KnowledgeBase.known` (a
   `std::map<EntityId, KnownEntity>` — token order, deterministic),
   skipping the agent's own token (self-belief slots never arise from
   perception, but records are data, and the skip is one comparison),
   keeping entries where:
   - the room belief is **fresh** — `factIsStale(entry,
     KnowledgeFact::kRoom, world.now()) == false`;
   - `entry.lastKnownRoom ==` own room — the agent is believed to be
     *here*;
   - the believed token resolves to a **live character** —
     `findCharacter(world, CharacterId(token.raw())) != nullptr`. This is
     a liveness/domain check on the believed target, not a truth read
     (it answers "is this token a live character", never "where is it" —
     the same posture as the manager's owner-liveness boundary), and it
     keeps the rule's semantics honest for the future: follow means
     following *agents*, and when SIM-039/040 make threats observable, a
     threat belief will not silently become a follow target. It also makes
     `kTargetInvalid` unreachable from this rule (§3.7).
3. **Selection** — among qualifying beliefs, the **lowest entity token**
   (total order; no RNG; the SIM-019 promotion-rule discipline). One
   candidate: "remain with group", not "follow everyone".
4. **Output** — `ObjectiveCandidate { kFollow definition,
   EntityTarget{chosen}, table priority, kRemainWithGroup }`.

The dedup gate (D2) applies before commit: if the agent already **holds**
a `kFollow` (any slot, any status — held means held; a suspended follow
still occupies its slot and its type), the candidate is suppressed. The
rule is deliberately dumb — the ticket's "no sophisticated social
reasoning" — and the proposal records what it is *not*: no bond, no trust,
no group membership, no distance preference, no re-following logic when the
target moves (that is SIM-024's follow action and SIM-028's reconsideration
policy).

### 3.5 Non-omniscience, structurally (D5)

A rule may read exactly three things, all about the generating agent:

- its own `AgentState` (`findAgent` on its own token — authoritative about
  itself);
- its own `KnowledgeBase` (`findKnowledge` on its own token — beliefs,
  freshness-gated);
- its own holdings (`findSet` — for dedup).

Never: `findAgent` on another entity, another agent's knowledge,
authoritative state about anything other than itself, the perception system
directly. The boundary is enforced the way SIM-014's was — by what the code
can name and read, and pinned by tests (§6 case 3: the truth exists in the
world, the belief does not, nothing is generated; an agent's generation is
unaffected by any other agent's knowledge). The commit path's liveness and
target checks read the world through the manager — those are the manager's
contract, not the rule's omniscience.

### 3.6 Dedup and contradiction policy (D2)

**Same-type suppression — one held objective per type per agent.** A
candidate is dropped when its `definition.type` matches:

- any holding of the agent (`findSet` — every slot, every status; the
  manager permits multiple same-type holdings, generation's policy is
  deliberately stricter), or
- any candidate already produced for this agent this run (within-run
  collapse; with one live rule it cannot fire today, but the gate is
  written once, generally, and the second rule that lands inherits it).

**Why no payload equality.** Suppression compares `definition.type`
(an enum) — the target variant is never compared, so `operator==` is not
added to `objective.hpp` (SIM-019's note keeps the door open; this ticket
walks through it). A same-type-different-target candidate is not a
"contradiction" to resolve — it is a *switching* question, and every
switching decision belongs to SIM-023.

**Contradictions, stated plainly.** Cross-type contradiction (e.g. a future
move-to-room candidate whose destination lies inside a held avoid-area) is
**not detected in M2** — documented as deliberate, not overlooked: there
are no live rules that could contradict (one rule, one type), and spatial
reasoning is SIM-022/025 territory. The predictable-policy the AC asks for
is: same-type collisions are suppressed; everything else is left to the
scoring pipeline, where both candidates can be weighed.

### 3.7 Commit and pool flow (D1)

Per agent, per run, after dedup:

```
candidate → insertObjective(world, owner, definition, target,
                            ObjectiveSource::kInternal, priority, id)
  kInserted        → done. ObjectiveStarted was published by the instance
                     layer (generation publishes nothing — D6); the entry
                     sits in a free slot (primary if empty, else first
                     free secondary — the manager's placement rule).
  kSlotsFull       → the candidate goes to the pool
                     (candidatePool().add(owner, candidate)) — SIM-021's
                     input. SIM-019 §5.1 verbatim: "a full set rejecting
                     generation is correct behaviour, not a failure."
  anything else    → dropped. Unreachable from live rules by construction
                     (owner validated by the walk; target liveness-checked
                     in the rule; priority compile-checked finite; id
                     exhaustion is the manager's practically-unreachable
                     guard) — and pinned as such in tests. A future rule
                     that can produce a legitimate rejection reopens this
                     line deliberately.
```

**Generation never replaces.** It never calls `replaceObjective`, never
suspends, never abandons — player holdings are untouched by construction,
which is the competition story this ticket can honestly tell: generated and
player objectives **coexist** in free slots, a full set rejects generation
(and the rejection becomes SIM-021's candidate), and the real *competition*
— scoring, thresholds, replacement — is SIM-022/023's, where the pool
finally meets the holdings on one score sheet.

**Known interaction, recorded not fixed:** generation filling every free
slot could starve a future player order — harmless today (orders bypass the
manager until SIM-028) and SIM-028's rewire can commit through replacement
or priority; with one conservative rule (one candidate, one trigger), slot
filling is slow. If it ever bites, the knobs are rule-table priorities and
SIM-023's thresholds — not this ticket's machinery.

### 3.8 Cadence and turn wiring (D3, D7)

`generatePersonalObjectives(WorldState&)` is a `SimTask`, registered in
`installSimulationSystems` as **phase-4 system #4**, after
`updateKnowledge`, before event resolution:

```
phase 4:  updateMovement → updatePerception → updateKnowledge
          → generatePersonalObjectives        ← new
phase 5:  event resolution (ObjectiveStarted from commits delivers here)
```

- **Every turn, recomputed, no cooldown.** The run starts with
  `candidatePool().clear()`, then processes every live character once,
  ascending token order (the `knowledgeHolders`/movement precedent:
  `view<CharacterState>` walk → `std::sort` → `CharacterId(token.raw())`,
  the established domain-conversion pattern). The pool is a **per-turn
  handoff, not a cache**: candidates never survive a run, so there is no
  eviction policy and no rotting state; repeat runs are natural no-ops via
  dedup. "How often does generation run?" — every turn; the rules are the
  throttle.
- **Enumeration source**: `view<CharacterState>` — the character-ness
  marker (every character carries it; threats will not). Sorted walk per
  SIM-012; no entt iteration order ever reaches observable behaviour.
- **The one-turn belief lag is inherited, not fought**: beliefs from this
  turn's perception install in phase 5, after generation has run — an
  agent acts on what it knew as of last turn's resolution. SIM-016
  documents the same lag for knowledge; generation records it here.
- **Why wire it now** (rejected alternative: defer wiring to SIM-028): the
  AC "generate without player intervention" must be observable in a real
  run, not only in tests; SIM-016 is a registration seam by design; and a
  generation system nobody registers would be an AC unverifiable in
  practice. SIM-021+ add their systems the same way as they land.
- **Fairness notes** for `simulation.hpp`: generation reads the generating
  agent's own state/knowledge/holdings only (no cross-agent reads), writes
  only to that agent's set and pool, processes in token order — the same
  five fairness points SIM-016 established, restated for the new system.

### 3.9 Determinism

Inherited discipline, applied — nothing new invented:

- agent walk: sorted tokens (SIM-012 rule);
- belief scan: `std::map` key order (token order);
- rule dispatch: fixed table order;
- multi-candidate selection: lowest entity token (total order);
- no randomness consumed anywhere — the `RandomService` is untouched
  (randomness stays available for later tickets that want it; this one
  doesn't need it, and determinism-by-construction beats determinism-by-
  testing here);
- fixed check order (own state → beliefs → dedup → commit), so the same
  world always yields the same holdings, the same pool, and the same
  event stream — pinned by the two-world test (§6 case 8), the SIM-019
  pattern.

The one derived table deliberately **not** added: a type→rules index
("which rules can produce type X"). No consumer exists; the first-consumer
rule (SIM-017's discipline) says it lands when SIM-021/022/029 actually
asks. Candidate provenance (`rule` field, D10) is the diagnostic handle in
the meantime.

### 3.10 Guarantees (checkable invariants)

1. Generation mutates an agent's holdings **only** through
   `insertObjective` — never replaces, suspends, abandons, or touches slots
   directly; a failed commit leaves every holding byte-identical.
2. Every rule input about another entity is a freshness-gated belief of
   the generating agent; no rule path reads `findAgent` on another entity
   or another agent's `KnowledgeBase`.
3. A run produces at most one candidate per agent per type; a type already
   held never gains a candidate.
4. The pool contains **only unaccepted candidates** (committed candidates
   are in the manager, never the pool) and only entries for owners that
   were live at run time; the public query is null for dead/invalid/foreign
   tokens.
5. `kGeneratedObjective` events from the generator itself: **none** — the
   only events a run causes are the instance layer's `ObjectiveStarted`
   for committed candidates, in commit order.
6. Same world setup + same turn sequence → bit-identical holdings, pool
   contents, and event stream (two-world pin).
7. The generation header cannot name a scoring, plan, action or scheduler
   type (include-list check — structural, like SIM-019's).

## 4. Files

| File | Change |
|---|---|
| `include/barricade/world/objective_generation.hpp` | **New** — `GenerationRuleId`, `kAllGenerationRules`, `GenerationRule`, `kGenerationRules`, `ObjectiveCandidate`, `ObjectiveCandidatePool`, `generatePersonalObjectives`, `findGeneratedCandidates`; full Doxygen in house style |
| `src/world/objective_generation.cpp` | **New** — dispatcher, rule body, dedup gate, commit routing, sorted character walk, pool maintenance |
| `include/barricade/world/world_state.hpp` / `src/world/world_state.cpp` | One member + accessor pair (`candidatePool()`), after `objectives_` |
| `include/barricade/world/simulation.hpp` / `src/world/simulation.cpp` | Phase-4 system #4 + doc updates (phase list, fairness notes) |
| `tests/test_objective_generation.cpp` + `tests/CMakeLists.txt` | **New** — §6 suite, tag `[generation]` |
| `docs/systems/objectives.md` | New "Generation" section (§4.2 outline) |
| `CONTEXT.md` | One-sentence extension of the Objective term (generation: where self-wants come from) |

Untouched, deliberately: `objective.hpp`, `objective_instance.hpp`,
`objective_manager.*`, `knowledge.*`, `character.*`, `events.hpp`,
`orders.*`, `movement.*`, `perception.*`, the editor.

### 4.1 New API surface at a glance

```cpp
namespace barricade {

enum class GenerationRuleId { kRemainWithGroup, kCount };
inline constexpr GenerationRuleId kAllGenerationRules[];

struct GenerationRule { GenerationRuleId id; ObjectiveDefinition definition; float priority; };
inline constexpr GenerationRule kGenerationRules[];

struct ObjectiveCandidate {
  ObjectiveDefinition definition;
  ObjectiveTarget target;
  float priority;
  GenerationRuleId rule;
};

class ObjectiveCandidatePool {
 public:
  void clear();
  void add(CharacterId owner, const ObjectiveCandidate &candidate);
  const std::vector<ObjectiveCandidate> *find(CharacterId owner) const noexcept;
  bool empty() const noexcept;
};

void generatePersonalObjectives(WorldState &world);   // the SimTask

const std::vector<ObjectiveCandidate> *findGeneratedCandidates(
    const WorldState &world, CharacterId owner) noexcept;

} // namespace barricade
```

### 4.2 `docs/systems/objectives.md` extension (outline)

A "Generation: where self-wants come from" section after the manager
section: the pipeline position (stage 1 of 7); the rule table and its
one live entry; the input-gap table (§1.2) condensed, with the deferred
four and their input tickets; the commit/reject contract; the pool as
SIM-021's second source; the non-omniscience boundary; the dedup policy;
what is deliberately absent (acting on objectives, switching, the deferred
generators). The "What is deliberately absent", "Determinism" and
"Boundaries" sections gain generation entries; the Events section gains
nothing (D6).

## 5. Resolved questions

- **Dormant rule entries?** No — owner ruling (§1): prose only. No enum
  values, stubs, flags or tripwire tests for the deferred four; the append
  pattern is documented in §5.1 instead.
- **Output contract?** Commit-when-there's-room + pool-for-rejections
  (D1), over pool-only (leaves characters never holding anything until
  SIM-023; orphans SIM-019 D5's rationale) and over commit-with-eviction
  (contradicts SIM-019 D5 and performs SIM-023's job here).
- **Rule enum axis?** Rules, not objective types — rules are generation
  logic; types are the goal vocabulary; several rules may later share a
  type (§3.2, §3.9). The candidate carries both.
- **Payload equality?** Not needed — same-type suppression compares the
  type enum; `objective.hpp` untouched (D2).
- **Pool shape?** World-held map (D8), over a spawn-attached entt
  component (would touch the spawn path for transient derived state; the
  world-held pattern is SIM-019's own precedent).
- **Turn wiring now or at SIM-028?** Now (D7) — the AC must be observable
  in real runs; SIM-016 is a registration seam by design.
- **Rule target validation?** The rule liveness-checks believed targets as
  live characters (§3.4) — keeps `kTargetInvalid` unreachable from live
  rules and keeps future threat-b beliefs from becoming follow targets.

### 5.1 Notes for downstream tickets

- **SIM-021 (candidates)**: the two sources are exactly
  `findSet` (held, eligibility-filtered) + `findGeneratedCandidates`
  (unaccepted) — SIM-019 §5.1's pair, now both real. Pool candidates carry
  `rule` provenance and table priorities; the sweep half composes
  `checkObjectiveValidity` → `abandonObjective(kTargetInvalid)` through the
  manager's wrappers as planned. Candidates in the pool are this-turn
  handoffs: a run that rebuilds the pool each turn means SIM-021's input
  is always one generation run old at most — read it after generation,
  before the next run.
- **SIM-022 (utility)**: committed `priority` is the manager's number, not
  a score — read it only if committed importance belongs as an input
  (SIM-019 §5.1 leaves that open). The definition's `priorityDefault` /
  `urgencyDefault` seeds are zero in the rule table today: per-type default
  *values*, if the evaluator wants them, are indexed tables added then
  (SIM-017's first-consumer note). Factor weights are data — the rule table
  is the precedent for where tuning lives.
- **SIM-023 (selection)**: generation never replaces — the selector is the
  sole switching authority, and the pool is where generated wants finally
  compete with holdings on one score sheet. A generated objective that
  survives selection commits through the same `insertObjective` path
  (source stays `kInternal`); replacement of a holding goes through
  `replaceObjective` (make-before-break) as SIM-019 D6 fixed.
- **SIM-028 (integration)**: the first player producer lands here —
  `interpretOrder` mints `kPlayer` objectives. The starvation interaction
  (§3.7) is SIM-028's to manage (replacement or priority at order commit),
  not generation's. Reconsideration policy decides when the generation
  system's output re-enters decisions; generation itself re-runs every
  turn regardless.
- **SIM-029 (diagnostics)**: candidate `rule` provenance answers "why did
  the agent want this" for uncommitted wants; committed wants are answered
  by `findSet` + the `ObjectiveStarted` stream. No new events were added
  for generation — diff queries/events, the established posture.
- **SIM-030/032/033/039/041 (the deferred four's inputs)**: the append
  recipe when an input lands — one `GenerationRuleId` value (before
  `kCount`), one `kAllGenerationRules` entry, one `kGenerationRules` row
  (definition + explicit priority), one rule body in the TU, and the
  count pin in `tests/test_objective_generation.cpp`
  (`kGenerationRuleCount == 1u` — the deliberate scope-change signal,
  §7.2) updated to the new count; the
  completeness static_asserts fail the build at the add site if any is
  missed. No other existing code changes. Disturbance knowledge needs a new fact
  kind or record shape in the knowledge layer first — that is SIM-041/
  perception territory, not a generation change.
- **Editor**: `TurnEventCollector` can surface `ObjectiveStarted`
  (source `kInternal`) in the turn log when the editor ticket picks it up
  — the typed-subscriber pattern is already there; the pool is queryable
  via `findGeneratedCandidates` for a future inspector. Neither is this
  ticket's (§1.5 of SIM-019's scope ruling stands).

## 6. Verification

Test suite `tests/test_objective_generation.cpp`, tag `[generation]`, on
SimHarness + EventRecorder (recorder reads delivered events — `resolveAll()`
before reading; `settle()` between scenarios). Cases:

1. **Mechanism** — two characters share a room and observe each other;
   after the belief installs, a generation run commits a `kFollow` for the
   observer: `kInserted`, `source == kInternal`, the rule table's priority,
   `ObjectiveStarted` published with the right payload, entry in the
   expected slot.
2. **Trigger precision** — belief about an agent in a *different* room →
   nothing; belief past its staleness window → nothing; agent alone →
   nothing. (Same-room + fresh is the whole trigger.)
3. **Non-omniscience pins** — target exists in the world but was never
   observed → nothing generated (truth exists, belief doesn't); the
   generating agent's output is unaffected by any other agent's knowledge;
   `findAgent` truth about others never influences a candidate (pinned by
   constructing a world where belief and truth disagree).
4. **Dedup** — agent already holds `kFollow` (any status, including
   suspended) → candidate suppressed, holdings byte-identical; cross-round
   repetition is a no-op; within-run collapse gate exercised directly
   (two same-type candidates in one production pass collapse to one).
5. **Competition — full set** — three player-sourced holdings (inserted
   via the manager in the test) → generation rejects (`kSlotsFull`), the
   candidate lands in the pool, and every holding is byte-identical
   afterwards (nothing replaced, suspended or ended); pool query returns
   exactly the unaccepted candidate with its provenance.
6. **Competition — coexistence** — one player holding + free slots → the
   generated candidate commits into a free slot alongside it; both held;
   sources distinguish them (`kPlayer` vs `kInternal`).
7. **Target selection** — two fresh same-room beliefs → the lowest-token
   agent is chosen; stable across runs; self-belief token never selected.
8. **Determinism** — two worlds, same seed, same setup, same turn
   sequence → bit-identical holdings, pool contents, and event digest
   (SIM-019's two-world pattern, `eventDigest` including the started
   objective's id/owner).
9. **Pool lifecycle** — a candidate present after run 1 does not survive
   into run 2 when the trigger is gone (rebuild semantics); dead-owner
   entries are erased by the next run's clear and invisible to the query
   in the meantime (liveness filter); `findGeneratedCandidates` is null
   for invalid/dead/foreign tokens (fail-safe posture).
10. **End-to-end AC** — full harness turn loop, zero player input: a
    character alone generates nothing; a companion enters the room (moves
    in, perceived, believed); within a bounded number of turns the
    character holds a `kFollow` objective. The ticket's AC1, made
    executable.
11. **Fail-safes** — run against an empty world, a world with dead agents,
    and component-less tokens → no throw, no state change; rule-table
    integrity: priorities finite (compile-assert + one runtime pin), table
    completeness (static_asserts).
12. **Structural** — the generation header names no scoring/plan/action
    type (include-list inspection — documented in the review, as SIM-019's
    was).

Gates, as SIM-019's: full debug suite green (existing 265 cases + the new
suite), `[generation]` filter green, ASan/UBSan build green, zero warnings
under `-Wall -Wextra`, then the review + bug-hunt sub-agent rounds and the
implementation record (§7).

## 7. Implementation record

Shipped as designed (§1–§6), with implementation-level deviations
recorded in §7.2 and review-round outcomes in §7.3.

**Scope-ruling carry-forward (for the issue annotation)**: exactly one
generation rule is live — `kRemainWithGroup`. The four deferred
generators (safe location, avoid danger, investigate disturbance,
personal needs) exist only as prose in §1.2 with their input tickets
(SIM-030/032/033/039/041) and the four-step append recipe (§3.2); no
enum values, stubs, dormant flags or commented placeholders were shipped
for them, per the owner's ruling of 2026-12-16.

### 7.1 Files

- `include/barricade/world/objective_generation.hpp` — new; the file-level
  Doxygen (what the generator is, the input gap + scope ruling + append
  pattern, non-omniscience, the decision-model seam, determinism, scope
  boundaries), `GenerationRuleId` + `kAllGenerationRules` +
  `kGenerationRuleCount`, the generative-order `static_assert`,
  `GenerationRule`, `kGenerationPriorityIsFinite`, `kGenerationRules`
  (one row), the table-integrity `static_assert`s (size, alignment,
  finite priorities), `generationRuleFor`, `ObjectiveCandidate` (+ the
  SIM-017-pattern aggregate/trivially-copyable asserts),
  `ObjectiveCandidatePool`, `generatePersonalObjectives` and
  `findGeneratedCandidates`.
- `src/world/objective_generation.cpp` — new; the sorted character walk
  (`view<CharacterState>` → tokens → `std::sort`, the
  `knowledgeHolders` precedent), the `kRemainWithGroup` rule body (own
  agent → own knowledge → per-entry `factIsStale` gate → same-room and
  liveness checks → first map match = lowest token), the dedup gate
  (per-type produced array, first-wins; holdings check over all three
  slots and every status), the commit routing (`insertObjective` with
  `kInternal` + the row's priority; `kSlotsFull` → pool; other
  rejections dropped), the pool method definitions, and the run entry
  (clear → walk).
- `include/barricade/world/world_state.hpp` +
  `src/world/world_state.cpp` — the `candidatePool_` member (after
  `objectives_`), the `candidatePool()` accessor pair and the
  ownership-list bullet (§3.3's placement, §4's file table).
- `src/world/simulation.cpp` — `generatePersonalObjectives` registered as
  phase-4 system #4 after `updateKnowledge`, with the fairness note (own
  state/beliefs/holdings only; ascending token order; one-turn belief lag
  inherited); the "these three addSystem calls" comment updated.
- `include/barricade/world/simulation.hpp` — the canonical-order phase
  list extended with system #4 and its fairness/belief-lag note (§4's
  file table).
- `tests/test_objective_generation.cpp` — new; 11 `TEST_CASE`s tagged
  `"[generation]"` covering §6's verification plan (see §7.2.1), with the
  manager suite's fixture shapes (named seed, programmatic rooms + door,
  `SlotSnap`/`bitsEqual` snapshot comparisons, event digests) and the
  `static_assert`s for §6's structural item.
- `tests/CMakeLists.txt` — one line after `test_objective_manager.cpp`.
- `CMakeLists.txt` — `src/world/objective_generation.cpp` into
  `barricade_core` (after `objective_manager.cpp`).
- `docs/systems/objectives.md` — extended with "Generation: where
  self-wants come from" (§4.2's outline shipped: pipeline position, rule
  table + the one live rule + the deferred four, the commit/reject
  contract, the pool as SIM-021's second source, the non-omniscience
  boundary, what is deliberately absent); "What is deliberately absent",
  Determinism, Boundaries (two new bullets: generation-vs-manager,
  belief-vs-truth) and References reconciled. The Events section gains
  nothing (D6).
- `CONTEXT.md` — the Objective term extended with one sentence on where
  self-wants come from (§4's file table: no new glossary term).
- Untouched, as planned: `objective.hpp`, `objective_instance.hpp`,
  `objective_manager.*`, `knowledge.*`, `character.*`, `events.hpp`,
  `orders.*`, `movement.*`, `perception.*`, the editor.

### 7.2 Deviations from the proposal text

1. **§6's twelve verification items ship as eleven `TEST_CASE`s**: item
   12 (the structural include-list check) is a review-time inspection,
   recorded here and in the review round (§7.3), with its runtime
   half — the aggregate/trivially-copyable/table-integrity
   `static_assert`s — in the test file's preamble. The other eleven items
   map one-to-one onto test cases (item 2's three trigger-precision
   scenarios and item 9's three lifecycle scenarios are `SECTION`s of
   their cases).
2. **Case 7's dynamic half was reworked around a manager guarantee the
   test plan had glossed**: destroying a follow target does *not* make
   the holder switch — the manager never rewrites holdings (SIM-018 D4:
   nothing auto-terminates; the validity sweep is SIM-021's job, and it
   does not exist yet). The test now demonstrates re-selection with a
   *fresh* agent (lowest surviving token) and pins the holder's
   invariance (same entry, same target, until a sweep ends it). This is
   a test-plan clarification, not a design change: generation's
   contract ("never rewrites") is unchanged and now explicitly pinned.
3. **Two harness facts shaped the fixture** (not design deviations):
   the `EventRecorder` reads *delivered* events only, so the fixture's
   `generateAndResolve()` resolves after each run before assertions read
   the log; and the movement system's budget is elapsed-simulation-time
   based, so the `walkTo` helper advances the clock (`harness.step()`
   with no systems registered) rather than calling `updateMovement`
   alone.
4. **`docs/systems/turn-resolution.md` was updated** (review-round
   finding): the change made three of its sentences falsehoods (phase-4
   table row, "the three installed systems", "three `addSystem` calls")
   and its Boundaries bullet's predicted insertion point ("beside
   perception, before movement") was overtaken by D7's landing *after*
   the belief prune. The file is not in §4's table — the table predates
   the review — but leaving the canonical-order doc contradicting the
   shipped order was judged worse; the update is recorded here as a
   deviation.
5. **The one-live-rule `static_assert` pin was kept** (review NIT): the
   review flagged that §5.1's append recipe did not mention updating the
   `kGenerationRuleCount == 1u` pin in the test file, so a future rule
   addition would fail the build unannounced by the recipe. Resolution:
   the pin stays (it is the deliberate scope-change signal, and its
   message says so) and the recipe now names it as the fifth step.

### 7.3 Review and bug-hunt rounds

Two independent sub-agent rounds, per the SIM-019 pattern.

**Code review** (read-only; rebuilt, reran both gates, verified the
include-list structural item §6.12): verdict *faithful to the proposal,
ready for commit after the MINOR fixes* — all of D1–D11 verified
item-by-item (including the no-TOCTOU argument between `holdsType` and
`insertObjective`, the determinism audit — sorted walk, `std::map` belief
scan, no RNG, no unordered iteration — and the scope ruling honored with
no stubs or placeholders). Findings: **0 BLOCKER, 0 MAJOR, 4 MINOR, 4
NIT**; all landed or dispositioned:

- MINOR 1 — `ObjectiveCandidatePool::find`'s Doxygen read as the
  opposite of the implementation on the dead-owner case. **Fixed**
  (docstring rewritten: no liveness filtering in the raw lookup; the
  layer is `findGeneratedCandidates`).
- MINOR 2 — `simulation.hpp`'s *function-level* docs still said "three
  systems" (the file-level phase list had been updated; two spots were
  missed). **Fixed** (both sentences now name four systems).
- MINOR 3 — `turn-resolution.md` falsehoods. **Fixed** (§7.2.4).
- MINOR 4 — the dedup gate's `produced[typeIndex]` index was unguarded
  (unreachable today; a future garbage enumerator would be OOB UB).
  **Fixed** twice over, per the bug-hunt round's independent suggestion:
  a runtime fail-closed `continue` in `processAgent` (the D1 drop line)
  and a compile-time `kGenerationTypesInRange` static_assert over the
  table (fails at the add site).
- NIT 5 — `holdsType` hardcodes the three slots. **Left as-is** (the
  reviewer's own "fix both or neither": the test file repeats the
  pattern and the manager suite has precedent for both styles; the
  count is a compile-time constant today).
- NIT 6 — the pool's copy-deleted/move-defaulted posture vs the
  manager's delete-all-four. **Doc aligned** (the class doc now states
  why the manager's rationale — a duplicated issuance counter — does not
  apply to the pool).
- NIT 7 — the count pin vs the append recipe. **Resolved** (§7.2.5).
- NIT 8 — coverage observations: (a) within-run collapse is
  unexercisable with one live rule — acknowledged in the test's comment
  and verified by review; (b) "unaffected by other agents' knowledge" is
  structural (the rule body can name only the owner's knowledge) —
  review-verified; (c) a live component-less entity — **test added**
  (case 11's new section: the bare entity is invisible to the walk, the
  real characters behave normally).

**Bug hunt** (8 throwaway ASan/UBSan probe programs under `/tmp`, ~45
scenarios, no repo files touched): verdict *ship* — **0 confirmed bugs
at any severity**. Exercised clean: re-entrancy (double/triple runs in
one turn — commit path a full no-op, pool path rebuilds identically,
re-entry across a state change commits exactly once); target death with
`EntityDestroyed` still pending (the rule's liveness gate suppresses
corpse-following before the handler drops the belief); self-belief slots
(scan continues past an injected self-belief to the real lowest token;
self-only agents generate nothing; invalid/never-existed belief keys
fail-safe); staleness boundary (age == window commits, +1 does not;
future-dated beliefs stay fresh — the documented fail-safe direction);
entt token reuse confirmed versioned (a stale belief can never alias a
recycled slot); pool lifecycle over 50 runs (no growth; dead owner
query-null immediately, raw entry erased next run; a `kSlotsFull`
rejection consumes no `ObjectiveId`); suspended/sanctioned slot states
(all suppress or commit per contract); determinism under churn scripts,
spawn permutations and duplicate perception passes (holdings, pool and
full event streams byte-identical); the wired phase-4 path matching the
hand-driven run exactly, one-turn belief lag holding, `ObjectiveStarted`
delivering in phase 5 in token-commit order; and the priority guard at
its ±inf/NaN/denormal/0.0 boundaries. Full repo suite green under
ASan/UBSan.

Two hardening suggestions (both landed, neither a shipping blocker): the
compile-time type-range assert (MINOR 4's second half) and a `\warning`
on `findGeneratedCandidates` documenting the pointer's invalidation
window (a probe that held the pointer across a run hit exactly that —
the read window was documented in §5.1 but not in the query's own
docstring; the API surface stays pointer-returning per §4.1, with the
window now explicit at the point of use).