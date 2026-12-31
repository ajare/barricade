# Implementation Proposal — SIM-047: Implement communication system

| | |
|---|---|
| **Ticket** | [#47 — SIM-047: Implement communication system](https://github.com/ajare/barricade/issues/47) |
| **Milestone** | M5 — Social and environmental systems |
| **Difficulty** | `hard` | **Priority** | `high` |
| **Depends on** | SIM-014 ✅ (#14 — character knowledge), SIM-005 ✅ (#5 — event system), SIM-010 ✅ (#10 — character runtime state) — the ticket's whole blocked-by list, all satisfied. The design additionally reads shipped surfaces the plan's dependency line does not name: SIM-021's collection (proposals), SIM-029 (decision diagnostics), SIM-034 (the snapshot-pass shape), SIM-035 (relationships — the gate's primary input), SIM-031/033 (the gate's psychology inputs and the fear channel) — all committed in M2/M3. |
| **Unblocks** | SIM-049 (#49, cooperation — a direct dependency), SIM-058 (#58, integrated encounter tests — a direct dependency); feeds SIM-048's sound-event surface (SIM-048 does not depend on this ticket) |
| **Status** | **Implemented** (2026-12-31) — the owner ruled the two-channel split, Q1–Q5 and the Q-C delivery-mode deferral (2026-12-31); §7 records the two remaining working defaults, shipped as working defaults pending ratification; §8 is the implementation record |

## 0. Overview

M4 made the encounter **uncertain**; M5 makes it **social**. SIM-047 is the
ticket where agents first exchange anything: knowledge, need, assessment.
The ticket's purpose is *"make communication a simulation mechanic with
range and consequences"* — and this proposal's position is that the
consequences are the whole design: a message must change what receivers
*know* and what they *consider doing*, and nothing else. Communication
never commands.

The design iteration split communication into **two channels**, and the
split is structural rather than cosmetic — because the codebase already
ships exactly two "influence without commanding" patterns, and the two
channels are one apiece:

- **Information** ≈ SIM-034's group-fear pass. CONTEXT.md: fear *"spreads
  and recedes through the group ... one snapshot pass per turn — without
  any of it commanding an objective."* Information sharing is the same
  shape: an automatic, per-turn pass over nearby agents, with a per-recipient
  **gate** deciding what each sender will and will not say. It installs
  belief and nothing else. It is never an objective.
- **Requests** ≈ SIM-021's live proposals. The evaluation set is already
  defined as *"active holdings plus live proposals whose premises still
  hold"* (CONTEXT.md, Objective). A request is an externally-originated
  live proposal: it enters the receiver's evaluation set, its consideration
  is scoring, its acceptance is selection, its refusal is a lost comparison
  with a recorded reason, and its lifetime is the premise check.

What ships is additive by construction: the knowledge install path gains
one record source (the SIM-045 precedent — a non-perception producer
already publishes `ObservationMade`; this layer installs it unchanged),
SIM-021's collection gains one proposal source, the diagnostics store gains
a share/withhold record, and two new closed vocabularies appear (message
content kinds, request kinds). No decision subsystem is added: the
information pass and the request surface both ride systems that ship and
are tested on their own.

The owner ruled the shape (2026-12-31): two channels (D1); information is
an automatic gated pass, never an objective (D2); the gate reads the
relationship with the receiver and content valence against the sender's
state (D3); withholdings are diagnostics-only (Q3); requests are
`kRequestHelp`-only (Q4), broadcast to all nearby (Q2), with the requester
holding no objective of its own (Q1); message-derived beliefs carry the
message time and the source (Q5). The owner also ratified the deferral of
the delivery-mode vocabulary to SIM-048 (Q-C, 2026-12-31 — the house
refuses dormant stubs; the two ticket acceptance criteria that depend on
the modes are reattributed to SIM-048, §7). Two working defaults remain
flagged in §7 for ratification: the `kDanger` fear nudge (D6) and the
characters-only scope (D10).

## 1. Scope

### 1.1 Ticket details and acceptance criteria

Ticket text (issue #47):

> **Purpose:** Make communication a simulation mechanic with range and
> consequences.
>
> **Implementation details:** implement `CommunicationSystem`; represent
> messages/signals and their sender, intended recipients, content category,
> delivery mode and time; support speaking, shouting and whispering
> initially; radios/intercoms can be added through the same interface
> later; deliver information only to agents that can receive the signal;
> generate sound events for audible communication modes; keep message
> content/knowledge transfer separate from sound detection.
>
> **Acceptance criteria:** characters can transmit information; information
> is not automatically shared with all characters; speaking modes have
> different transmission characteristics; audible communication can create
> detectable signals; delivery and knowledge updates are testable.

| Ticket detail | Where it lands |
|---|---|
| "Implement `CommunicationSystem`" | The two-channel module (D1): the information share pass (D2) and the request surface (D7/D8). Both are ordinary systems over shipped surfaces — the module adds no decision machinery. |
| "Represent messages/signals and their sender, intended recipients, content category, delivery mode and time" | The `Message` record (D4): sender, content kind + typed payload, publication time. Intended recipients are resolved at publication to the nearby receiver set (D9 — same room, v1); for information the receiver set is then **filtered per recipient by the gate** (D3), for requests it is the full nearby set (owner Q2 — broadcast). Delivery mode: **deferred to SIM-048** — see the row below and §7 Q-C. |
| "Support speaking, shouting and whispering initially; radios/intercoms later" | **Deferred whole** (→ owner ruling, §7 Q-C, 2026-12-31): transmission characteristics have no consumer until the acoustic model ships, and the house refuses dormant stubs (the SIM-045 Q3 precedent — environmental data did not ship ahead of its consumers). V1 ships one delivery mode (same-room, D9); `kSpeaking`/`kShouting`/`kWhispering` are append-only enum members the moment SIM-048 gives them a transmission characteristic to carry. The `Message` shape is defined so the append is one enum entry plus a gate term — no restructuring. |
| "Deliver information only to agents that can receive the signal" | V1: same-room agents only (D9 — the v1 reach of "can receive"); the gate additionally selects per recipient (D3), so delivery is a strict subset of the nearby set. Cross-room reach is SIM-048's acoustic ruling, read through the same seam. |
| "Generate sound events for audible communication modes" | **Hook recorded, emission lands with SIM-048** (follow-up, §6): the mode vocabulary is where the hook hangs; v1's single same-room mode generates no sound event, so nothing ships inert. SIM-048's sound events are the acoustic channel of communication; this ticket is the semantic channel. |
| "Keep message content/knowledge transfer separate from sound detection" | Structural: this ticket ships **only** the semantic channel — belief installation through the knowledge layer. Sound detection (perception's hearing rule) is untouched; the two channels meet only where a future mode's sound event is published by SIM-048's model, never inside this module. |

| Acceptance criterion | Where it lands |
|---|---|
| Characters can transmit information | D2/D4/D5 — the share pass reads the sender's fresh shareable beliefs, the gate admits recipients, and message-derived records install into their `KnowledgeBase` through the single install handler. |
| Information is not automatically shared with all characters | D3 — the per-recipient gate (relationship × content valence × sender psychology); every withhold is recorded in decision diagnostics (owner Q3), so *why* information did not spread is traceable. |
| Speaking modes have different transmission characteristics | **Deferred to SIM-048** (v1 ships one mode; §7 Q-C — owner-ratified, 2026-12-31) — the criterion cannot be met by a transmission characteristic with no acoustic model behind it; reattributed to SIM-048 explicitly, not silently dropped. |
| Audible communication can create detectable signals | Hook + follow-up (§6): v1's same-room mode is silent; audible modes are SIM-048's deliverable. |
| Delivery and knowledge updates are testable | §5 — the gate table and the premise gates are pure functions (unit level); message-derived records ride the install handler (handler level); the share pass and the request lifecycle run on the `SimHarness` (system level); the canonical walkthrough (§4.2) is a test. |

### 1.2 Gap analysis — what already ships

The channels are not missing; their **subjects** are. Every layer below
shipped, is tested on its own, and anticipated this ticket by name:

1. **The belief substrate** — `KnowledgeBase` (SIM-014): per-agent,
   `EntityId`-keyed, timestamped, "mergeable without a schema change"
   (sim-014 §5: *"the ticket where agents first exchange knowledge is also
   where contradictory beliefs between agents first matter"*). The single
   install handler converts records into belief through exactly one code
   path (knowledge.hpp — *"events become belief through exactly one code
   path, and only into the component the record names"*). SIM-045 already
   exercised the precedent this ticket extends: a **non-perception producer**
   (the executor's search resolution) publishes `ObservationMade` records
   and the layer installs them unchanged — message-derived records are the
   second such producer.
2. **The relationships the gate reads** — `RelationshipMap` (SIM-035):
   five dimensions (friendship, trust, loyalty, hostility, dependency),
   per-agent, directed, validated — *"may not like another character"* is
   low friendship / high hostility, a query away.
3. **The psychology the gate reads and the fear channel it feeds** —
   personality (SIM-031: sociability, caution, emotional stability),
   psychology (SIM-033: fear, with its accumulation channel and
   bravery/stability damping), attribute modifiers (SIM-036),
   psychological decision modifiers (SIM-037). The `kDanger` fear nudge
   (D6) reuses SIM-033's producer pattern — the attack's fear producer
   (SIM-044) is the precedent.
4. **The snapshot-pass shape** — SIM-034's group-fear pass: one pass per
   turn, reading beliefs, writing state, commanding nothing (CONTEXT.md,
   Fear). The information share pass (D2) is this shape with a gate.
5. **The proposal machinery** — SIM-020/021: the rule table, the
   produce → dedup → commit-or-pool path, and the collection that
   assembles *"active holdings plus live proposals whose premises still
   hold"* into the evaluation set. A request is a live proposal whose
   premise check already exists (D8).
6. **The consider/accept/refuse machinery** — SIM-022 (scoring: weighted
   factors, explainable arithmetic) and SIM-023 (selection: margin-threshold
   decision, recorded, published as an event). A request's acceptance is a
   won selection; its refusal is a lost comparison with the decision's
   recorded reason — SIM-049's *"refuse or fail to cooperate for explainable
   reasons"* (SIM-049's acceptance criterion) is met for free.
7. **The why-log** — decision diagnostics (SIM-029): the bounded per-agent
   record timeline, write-only with respect to the simulation. Withheld
   shares (owner Q3 — diagnostics-only) land here.
8. **The objective types a request grounds** — `kFollow`,
   `kMoveToLocation`, `kAvoidArea` (objective.hpp): an accepted help
   request composes through the existing planner the way `kSearchArea`
   already does (`[move → do]`); no new objective type ships for requests
   (D8 — acceptance grounds an *existing* type).

### 1.3 What is deliberately out

- **The acoustic model** — sound propagation, attenuation, delivery modes
  with transmission characteristics, audible communication's detectable
  signals, cross-room delivery: SIM-048's deliverable. This ticket is the
  semantic channel only (the ticket's own separation ruling).
- **Threats as communicators** — characters-only v1 (working default,
  D10/§7 Q-B): consistent with the scoping precedent (movement and
  decisioning were character-scoped in M1/M2 before SIM-042/043 widened
  them on their own tickets). Threats "communicate" acoustically via
  SIM-048 alone.
- **Radios/intercoms** — the ticket itself places them "through the same
  interface later"; the seam is the `Message` shape and the mode vocabulary.
- **Two-way communication beyond the help request** — questions, answers,
  rumour chains, deception: append-only content kinds later; each would
  need premise semantics this ticket does not design.
- **Trust-weighted belief** — the receiver's belief is unconditional in
  v1; trust shapes *who speaks to whom* (the gate), never *how much is
  believed*. Trust-weighted confidence on install is a follow-up (the
  `confidence` field and the `source` record are the seam).
- **Persistent request-lifecycle state** — request/accept/refuse/abandon
  records beyond the selection decision's own record: SIM-049's territory
  (its ticket text names those four transitions); v1 ships proposal →
  consideration → decision, with no new lifecycle storage.
- **Environment facts as content** — messages about rooms, doors or
  objects: the belief vocabulary is entity-shaped today (`KnownEntity`);
  extending it to world-object facts is a later vocabulary decision.
- **An explicit hostile fact kind** — `kDanger` conveys danger through the
  fear nudge (D6) plus a sourced position belief (D5); a dedicated
  `KnowledgeFact` kind ("X is hostile") is an append-only follow-up when a
  rule needs to read it as a premise.

## 2. Design decisions

### D1 — Two channels: information and requests (→ owner ruling, 2026-12-31)

Communication splits into exactly two kinds, and the split is the module's
spine:

- **Information** *is* a knowledge transfer. Its only world effect is
  installing belief into receivers' `KnowledgeBase` (D2/D5). It never
  becomes an objective, never becomes an action, and never targets a
  receiver's decision-making directly.
- **Requests** *are* proposals for consideration. A request is codified as
  data that enters other characters' objective-evaluation machinery as a
  live proposal (D7/D8). Whether it changes anyone's behaviour is the
  receivers' scoring's answer, per receiver.

The two channels share the `Message` representation (sender, content,
time) and the publication machinery, and nothing else. Information has no
recipient-side decision of its own (the gate is the sender's); requests
have no sender-side objective (owner Q1). The owner's ruling, in its own
words: *"Information is simple and should just expand a character's
knowledgebase... For requests, these need to be codified as some kind of
objective which other characters may consider."*

An earlier iteration default — single-tier `kInform`, all communication an
objective — is **retired** by this ruling: information never occupies an
objective slot, and requests are not objectives the *sender* holds; they
are candidates the *receiver's* pipeline considers.

### D2 — Information: the gated snapshot pass

The share pass is a snapshot system in SIM-034's shape: once per turn,
after belief installation (`resolveObservations`) and before the decision
loop, over every live character in ascending token order (the SIM-012
rule), holding fresh shareable beliefs. Per sender, per content kind:

1. **Premise gate** (D4) — the belief is still held and fresh (the
   sender cannot share what it no longer holds).
2. **Receiver set** — the nearby characters (D9 — same room, v1), sorted.
3. **Per-recipient gate** (D3) — admit or withhold; a withhold is recorded
   (D3), an admit publishes the message-derived record (D5).

The pass commands nothing: it writes belief into receivers and a record
into diagnostics, and receivers' own generation reads the result through
the ordinary pipeline. Same-turn cascade is bounded by the single-pass
rule: a belief installed by the pass can feed the receivers' generation
later in the same turn (the decision loop runs after the pass), but a
second share pass never runs within a turn — the SIM-034 fairness shape
(the pass does not feed perception; nothing in this ticket does).

**Why not an objective, and why not a pure system rule?** The owner's
ruling sits between the two, and the codebase has exactly this shape
before it: SIM-034's fear pass is neither an objective nor a command — it
is an automatic per-turn system whose per-agent semantics (the accumulation
and reassurance rules) are data. The share pass inherits that position:
automatic delivery, but a **character-level decision** (the gate) about
what is said to whom.

### D3 — The share gate: relationship × valence × sender state

The gate answers one question per (sender, content, receiver): *will this
sender share this content with this receiver?* It is a small, data-driven
predicate — a table row per content kind — not a scoring engine:

- **The relationship** (SIM-035, the primary term): low friendship / high
  hostility toward the receiver → withhold. *"They may not like another
  character, and not want to tell them something"* (owner) is the
  `RelationshipMap` read. Trust and loyalty may weigh (per-kind table
  terms); the dimensions ship, the weights are authored data.
- **Content valence × sender psychology** (SIM-031/033): *"they may not
  want to give another character bad news"* (owner). Bad-news kinds
  (`kDanger`, `kCondition`) are gated on the sender's emotional stability
  and fear — a panicked sender withholds chaos, a calm one shares;
  positive/neutral content (`kSighting`) gates on relationship alone.
- **World-state terms** where the kind defines them (e.g. a sender already
  concealed does not broadcast its position).

Fail-closed: an unreadable input (missing component, invalid token)
withholds and records the withhold — the gate never shares on error.
Every gate evaluation that withholds is recorded in decision diagnostics
(owner Q3 — diagnostics-only: a why-log question, not a world-state one;
the bus carries no withhold events). The recording is what makes *"why
didn't anyone warn anyone?"* traceable — precisely SIM-058's integrated
test problem.

### D4 — The content vocabulary: three kinds, premise-gated

A closed enum (append-only, the `ObservationKind` pattern), each kind with
a typed payload and a **sender premise gate** that enforces the design's
cardinal constraint structurally — *a sender can only say what it believes
or feels*:

| Kind | Payload | Sender premise | Means |
|---|---|---|---|
| `kSighting` | entity + room/position record | a fresh belief about the entity exists | "I saw X there" |
| `kDanger` | entity (+ room) | the sender holds a belief grounding the assessment (e.g. the entity attacked it, or it believes the entity is a threat) | "X is dangerous" — the warning proper |
| `kCondition` | the sender's health/fatigue values | the sender's own physical state | "I'm hurt / exhausted" |

You cannot send `kDanger` about an entity you hold no belief about, and
`kCondition` reflects actual state — the premise gate is checked at pass
time, and a premise that went stale between belief and share drops the
share (recorded, D3). The vocabulary is exactly as large as the premises
the rule table needs; rumours, deception, questions and environment facts
are §1.3's out-of-scope list, each an append-only extension.

### D5 — Installation: message-derived records ride the single install path

Message content reaches belief through the path that already exists:

- The record is an `ObservationMade` delivery with a new reason
  (`ObservationKind` gains `kMessage` — the enum is append-only) and a new
  **source** field (the sender; perception-derived records stamp source =
  observer, so the perception paths are behaviourally unchanged). The
  SIM-045 precedent is exact: a non-perception producer published
  `ObservationMade` and *"this layer installs it unchanged"*.
- The belief's timestamp is the **message time** — when the receiver
  learned it (owner Q5) — and the source is recorded on the belief.
  Staleness measures the age of the receiver's belief, and the existing
  windows/pruning apply unchanged; the evidence log keeps the by-value
  record (SIM-065 replay-friendly).
- **Confidence is 1.0 in v1** — belief is unconditional (the trust
  placement ruling: trust shapes who speaks, not how much is believed).
  The `source` field and the `confidence` field are the seam for
  trust-weighted install (a follow-up).
- One install code path stays one: the knowledge handler remains the only
  writer of belief, and the message reason changes no rule in it (the
  payload-only posture, R4 — records are data, never content-filtered).

### D6 — `kDanger` also nudges fear (working default — §7 Q-A)

A danger warning is perceived danger: the nudge feeds the receiver's
psychology accumulation channel (SIM-033) through the existing producer
pattern — the attack's fear producer (SIM-044) is the precedent — damped
by bravery and signed by emotional stability exactly as the accumulation
channel already damps. The nudge is bounded and deterministic (a fixed
per-kind amount scaled by the channel's existing modulation — no new RNG
consumer, no new state). Rationale for the default: the fear pass (SIM-034)
and the information pass are sibling snapshot passes, and a warning that
did not frighten anyone would leave the channel's semantics half-shipped.
Rationale against (for §7): a second world effect on one content kind is
the design's only "direct" effect, and deferring it keeps the first cut
belief-only. Owner's call; the nudge is isolated in one function and
deferring costs nothing structurally.

### D7 — Requests: `kRequestHelp`, broadcast, no sender objective (→ owner rulings Q1, Q2, Q4)

- **One kind in v1** (Q4): `kRequestHelp`. It is the kind SIM-049 needs
  and the one with a clean premise (injured, plan failed, overwhelmed —
  all sender-side state). More kinds (`kRequestFollow`, `kRequestFlee`)
  are append-only when their objective mappings exist.
- **Broadcast to all nearby** (Q2): the requester does not pick an
  audience; the receiver set is the same nearby set as information (D9),
  and the *receivers'* scoring does the selectivity — one fewer gate
  mechanism, and refusal stays explainable at the point where decisions
  are already explained (selection).
- **Purely a proposal to others** (Q1): the requester holds no objective
  for the request. Its needs already surface in its own generation rules
  (an injured character's state feeds its own rule premises); a waiting
  objective would spend one of three slots on something the requester
  cannot execute.

The request carries: requester, kind, payload, and its **premises** — the
beliefs/state it rests on ("I am injured", "the threat is in room R").
Premises are data the collection checks (D8), never a lifecycle machine.

### D8 — Requests are live proposals in the existing collection

A published request enters every nearby receiver's evaluation set through
SIM-021's collection as a **live proposal** — the collection's concept
extended to proposals that originate outside the agent. Then everything
is shipped machinery:

- **Considering** = scoring (SIM-022): the request candidate's factors
  include the relationship with the requester, the sender's condition
  (more injured → higher expected benefit), and the receiver's own
  commitments. No new scoring subsystem; the request is a candidate like
  any other, with its own factor rows.
- **Accepting** = winning selection (SIM-023): recorded as a selection
  decision, published as the decision event — the explanation channel
  already ships.
- **Refusing** = losing the comparison, with the decision's recorded
  reason. SIM-049's *"refuse or fail to cooperate for explainable
  reasons"* is met with no decline API: refusal is scoring losing, and
  the why is already on the record.
- **Executing** = the accepted request grounds an objective of an
  **existing** type (D8 — no new objective type ships): "help" composes
  `[move to the requester → help]` through the planner the way
  `kSearchArea` already composes `[move → search]`; the concrete help
  actions arrive with SIM-051 (medical) and SIM-049 (assistance).
- **Lifetime** = the premise rule, for free: the collection keeps only
  *"live proposals whose premises still hold"* — requester destroyed,
  injury resolved, threat moved → the request drops out of the evaluation
  set without new plumbing. Interruption consistency (SIM-049's
  acceptance criterion) inherits the same guard.

Storage: pending proposals live in a world-owned bounded list (the
decision-diagnostics shape — bounded, write-only, queryable), published
with a `RequestProposed` event (D11) so delivery is testable and the
evidence trail matches the belief channel's.

### D9 — Nearby = same room (v1); the mechanics are SIM-048's

V1's reach for both channels is the sender's room: the nearby set is the
agents sharing the sender's room (the same observable set perception's
same-room rule already walks). This is deliberately the smallest honest
reach — one id compare, deterministic, testable — and the seam for
SIM-048 is named: when the acoustic model ships, "can receive" becomes a
query against propagation (audible modes, walls, attenuation), and the
receiver-set computation is the one function that changes. The ticket's
"range and consequences" language is honoured by the seam, not by a
speculative range model.

### D10 — Characters only (working default — §7 Q-B)

V1 ships characters as senders and receivers; threats neither share nor
request. The scoping precedent is exact (movement and decisioning were
character-scoped in M1/M2; SIM-042/043 widened them on their own tickets
with their own rulings), and the house refuses dormant stubs: a threat
communication surface with no threat rule behind it would be one. Threat
communication (if ever) is an append: the share pass and the request
surface are kind-agnostic in shape, gated on a rule that does not exist.

### D11 — Events: one new type; the rest ride shipped channels

- **Information** rides `ObservationMade` with reason `kMessage` (D5) —
  delivery is testable through the channel the install handler already
  consumes, and no new event type is needed for the semantic effect.
- **Requests** publish `RequestProposed` (requester, kind, payload,
  recipient set, time) — the explainability channel for the proposal's
  birth, mirroring `SearchResolved`'s role in SIM-045.
- **Acceptance/refusal** ride SIM-023's selection-decision event — no new
  lifecycle events in v1 (persistent request state is SIM-049's, §1.3).
- **Withholds** publish nothing (owner Q3) — diagnostics only.

## 3. Change map

| File | Change |
|---|---|
| `include/barricade/world/communication.hpp` | New: the `Message`/content-kind vocabulary (D4), the request kind + `RequestProposal` (D7), the gate table (D3), the share-pass and request-surface entry points (free functions taking `WorldState&` — the SIM-003 access contract). |
| `src/world/communication.cpp` | New: the share pass, the gate evaluation, the proposal publication and premise-check surface. |
| `include/barricade/world/perception.hpp` | `ObservationKind` gains `kMessage` (append-only); `Observation` gains the `source` field (perception paths stamp source = observer — behaviourally unchanged). |
| `include/barricade/world/knowledge.hpp` / `src/world/knowledge.cpp` | `KnownEntity` gains `source`; the install handler admits `kMessage` records unchanged (the payload-only posture); staleness unchanged (message time — D5). |
| `include/barricade/world/objective_candidates.hpp` (SIM-021's collection surface) | The collection includes pending external proposals whose premises still hold (D8) — one added source, same assembly discipline. |
| `include/barricade/world/world_state.hpp` | The bounded pending-proposal list (D8 — the decision-diagnostics shape). |
| `include/barricade/world/decision_diagnostics.hpp` | The share/withhold record (D3/owner Q3). |
| `include/barricade/world/events.hpp` | `RequestProposed` (D11). |
| `src/world/simulation.cpp` | System registration: the share pass between `resolveObservations` and the decision loop (D2's ordering ruling). |
| `tests/test_communication.cpp` | New (§5). |
| `CONTEXT.md` | New terms at implementation: **Communication**, **Information**, **Request** (the two channels' glossary entries). |
| `docs/systems/communication.md` | New system doc at implementation. |

Untouched: perception's detection rules, the movement/navigation systems,
the objective manager's insertion rules, scoring's terms table structure,
selection's policy, the planner, the executor, the plan manager. The
change is additive at every seam.

## 4. Contracts

### 4.1 The vocabulary delta (the complete surface change)

- `ObservationKind` += `kMessage`; `Observation` += `source` (EntityId);
  `KnownEntity` += `source`.
- New closed enums: content kind (`kSighting`, `kDanger`, `kCondition`),
  request kind (`kRequestHelp`).
- New records: `Message`, `RequestProposal`; new event: `RequestProposed`;
  new diagnostics record: share/withhold.
- No new `ObjectiveType`, no new `GenerationRuleId` (the request's sender
  side is a proposal surface, not a rule-table row — D7/Q1), no new action
  kind (delivery is publication, not execution — D2), no new `PredicateKind`
  (requests are not planner predicates; acceptance grounds existing types).

### 4.2 One encounter — the warning chain (canonical, end to end)

Characters A and C and threat T are in room R; character B is attacked.

1. **Turn 10:** T attacks B (SIM-044's shipped chain). B's health drops;
   B's belief system records the attack; B holds fresh shareable beliefs
   (`kCondition` — own state; `kDanger` — T).
2. **Turn 11:** the share pass runs (D2's ordering: after belief
   installation, before the decision loop). Premise gates pass. Receiver
   set: A, C (same room). Gate per recipient (D3): A (high friendship)
   passes for `kCondition` and `kDanger`; C (high hostility toward B) is
   withheld for both — two diagnostics records (*considered sharing X with
   C, withheld: relationship*). A's `KnowledgeBase` gains two sourced
   beliefs at message time (D5); A's fear nudges via the `kDanger` channel
   (D6 — working default). C learns nothing; the withhold is traceable.
3. **Turn 12:** A's generation reads the fresh beliefs. If A is able and
   willing, A's own rules propose assistance (SIM-049's machinery — the
   request channel's mirror: self-generated, not requested). Separately,
   if B broadcasts, `RequestProposed` publishes to the nearby set.
4. **Turn 13:** each nearby receiver's collection admits B's request as a
   live proposal (D8, premises still hold). Scoring weighs relationship +
   B's condition; A wins selection on "help B" over its held objectives —
   the decision is recorded and published. C scores the same request
   lower (hostility) and it loses — an explainable refusal, no decline
   API. A's planner composes `[move → help]`; the executor runs it over
   the turns that follow.
5. **Throughout:** every share, withhold, proposal, consideration and
   decision is on the record — diagnostics for the withholds, selection
   decisions for the helping, `RequestProposed` and `ObservationMade`
   (`kMessage`) for the channel. Reproducible from seed and initial state
   (SIM-058's criterion).

### 4.3 Determinism

Inherited discipline, applied: the share pass walks characters in
ascending token order and receivers in the same sorted order; gate
evaluation is a pure function of (relationship record, content kind,
sender state) — no randomness is consumed anywhere; the proposal list is
id-ordered; collection inclusion follows the sorted receiver order. Two
identical worlds plus the same operation sequence yield bit-identical
belief state, diagnostics and event streams — pinned by the two-run test
(§5), the SIM-034/SIM-042 pattern.

### 4.4 Fail-safe and fail-closed

The gate is **fail-closed**: unreadable inputs withhold (D3). The premise
gates are fail-closed: a stale or missing premise drops the share/proposal
(the existing staleness posture — belief is held longer, never dropped
early, applies to the *sender's* premises; the *receiver's* installed
belief follows the same staleness rules as any other). Queries are
fail-safe throughout: invalid, stale, foreign or garbage tokens answer
null/false/empty, never throwing (the `findKnowledge` posture). A
destroyed sender's pending proposals drop on the premise check
(requester-destroyed — D8), with the registry-integrity handler's
precedent (SIM-014's `EntityDestroyed` subscription).

## 5. Test plan

`tests/test_communication.cpp`, on the `SimHarness` + `EventRecorder`
pattern (named seed, explicit seeds per suite), in the repo's standard
levels:

1. **Unit — the gate table** (D3): per content kind, admit/withhold over
   hand-built relationship records (friendship/high, hostility/high,
   neutral), content valence × sender psychology combinations, and the
   fail-closed cases (missing component → withhold + record). Pure
   functions, no world needed.
2. **Unit — the premise gates** (D4/D7): each content kind's sender
   premise (no belief → no share; stale belief → dropped share; state
   below threshold → `kCondition` admissible).
3. **Handler-level — message installation** (D5): publish a `kMessage`
   record; assert the receiver's `KnowledgeBase` gains the sourced belief
   at message time; assert the perception paths' behaviour is unchanged
   (source = observer); assert staleness/pruning treat message beliefs by
   the same windows.
4. **System-level — the share pass** (D2): the walkthrough's turns 10–11
   as a harness run — A admitted, C withheld, two diagnostics records,
   determinism across two runs (bit-identical belief/diagnostics/event
   state); ordering pinned (the pass runs between installation and
   generation).
5. **Request lifecycle** (D7/D8): `RequestProposed` publishes to the
   nearby set only; the collection admits the proposal while premises
   hold; scoring accepts for the friendly receiver and loses for the
   hostile one (the recorded decision explains it); acceptance grounds an
   existing objective type through the shipped chain; premise expiry
   (requester destroyed, condition resolved) drops the proposal with no
   new state to clean.
6. **Scenario-level — §4.2 end to end** (SIM-058's shape): the full
   A/B/C/T encounter as one repeatable test, expected outcomes plus the
   interruption case (B's request drops when the threat leaves the room
   and the premise fails).

## 6. Follow-ups (ticket-indexed)

- **SIM-048** — delivery modes with transmission characteristics
  (`kSpeaking`/`kShouting`/`kWhispering` — one enum entry each, D9's
  seam); sound-event emission for audible modes (the ticket's
  "generate sound events" detail); cross-room "can receive" as a
  propagation query; audibility policy (stealth → noise, SIM-045's
  deferred hook).
- **SIM-049** — cooperative task state (request/accept/refuse/abandon —
  the ticket's own four transitions); further request kinds and their
  objective mappings; assistance actions; request-lifecycle events.
- **SIM-050** — cohesion reads communication history (shared warnings,
  refused requests as cohesion inputs).
- **SIM-051** — medical content: `kRequestHelp`'s payload grounds medical
  actions; treatment decisions read condition beliefs.
- **SIM-058** — the integrated encounter scenarios (§4.2 is the shape);
  traceability assertions over the diagnostics channel.
- **Future (unindexed)** — trust-weighted belief install (the `source` +
  `confidence` seam, D5); rumour/deception content kinds; threat
  communicators (D10's append); an explicit hostile `KnowledgeFact` kind
  (§1.3); questions/answers; environment-fact messages.

## 7. Open questions (owner ratification)

The owner ruled the two-channel split, Q1–Q5 and Q-C (2026-12-31). Two
working defaults remain, flagged rather than assumed:

- **Q-A — the `kDanger` fear nudge (D6).** Working default: **in scope** —
  the nudge rides SIM-033's existing accumulation channel and the
  SIM-044 producer pattern; a warning that frightens nobody leaves the
  channel half-shipped. Alternative: defer, keeping the first cut
  belief-only. The nudge is one isolated function; deferring costs
  nothing structurally either way.
- **Q-B — characters-only (D10).** Working default: **yes** — the
  M1/M2 → SIM-042/043 scoping precedent, and the house refuses dormant
  stubs. Alternative: threats in v1 (needs threat-side gate data and
  rules — a real expansion, not a flag flip).
- **Q-C — the delivery-mode deferral (§1.1) — RULED (2026-12-31): defer.**
  The ticket text asks for speaking/shouting/whispering in this ticket;
  the owner ratified the deferral of the mode vocabulary to SIM-048,
  because transmission characteristics have no consumer without the
  acoustic model (the house's stub rule, the SIM-045 Q3 precedent). The
  two ticket acceptance criteria that depend on it ("speaking modes have
  different transmission characteristics"; "audible communication can
  create detectable signals") are reattributed to SIM-048 — the ticket
  amendment is recorded on issue #47 (2026-12-31: body amended with a
  dated note, criteria struck through rather than deleted), not silently
  dropped. V1 ships one delivery mode (same-room, silent, D9);
  `kSpeaking`/`kShouting`/`kWhispering` are one enum entry plus a gate
  term each when SIM-048 gives them a transmission characteristic.

## 8. Implementation record

*Filled 2026-12-31 at implementation time (files as built, deviations and
ripples, review rounds, verification) per the SIM-045 template.*

### 8.1 Files as built

The change map (§3) held, with the ripples below added. New files:
`include/barricade/world/communication.hpp`, `src/world/communication.cpp`,
`tests/test_communication.cpp`.

| Surface | As built |
|---|---|
| Vocabulary (§4.1) | `ObservationKind::kMessage` (the one kind with no rule function — `ruleForKind` answers null, documented); `Observation::source` (trailing field; perception and the executor's search-discovery stamp source = observer; the invalid default is informational); `KnownEntity::source` (copied by the install handler; trust never gates belief — D5). |
| Content vocabulary | `ContentKind{kSighting, kDanger, kCondition}` with the `kAllContentKinds` array and both completeness static_asserts (the `ObservationKind` pattern). |
| The gate | `ShareGateInput` (pure value) + `evaluateShareGate` (constexpr, no world): readability first (fail-closed `kUnreadable`), then `hostility >= kShareHostilityCeiling` (50), then bad-news + `fear > kBadNewsFearCeiling` (0.7) + `stability < kShareStabilityFloor` (0.0 — D3's second term; round 2). `isBadNewsContent` = kDanger/kCondition. Thresholds are isolated constants. D3's friendship term is vacuous on SIM-035's scale (8.2 (15)). |
| The novelty gate | `noveltyAdmitsEntity` — content novelty: admit when the receiver belief is missing or its room/position differs from the sender's belief content (round 2, M1: a time-instant comparison does not terminate the loop under continuous perception). `kCondition` carries no per-receiver novelty — it rides the publication turn (8.2 (14)). Silent skips — see 8.2 (6). |
| The fear nudge | `kDangerFearNudge = 15` (isolated placeholder); applied only on admitted `kDanger` shares via `accumulateFear` (the SIM-107 producer's call shape — validate, resolve the receiver's own damping fail-closed, one write path; round 2, m3). `kDangerFearFloor = 0.3` is the sender-side premise (D4), grounded on a threat subject (8.2 (13)). |
| The request surface | `RequestKind{kRequestHelp}` + array + asserts; `RequestRule` rows live in `communication.hpp` (`kRequestRules` — the generation-rule row's shape scoped to the request surface; v1 grounds help as `kFollow` on the requester at priority 0.6, persistent; `requestRuleFor` is the bounds-safe read — round 2, m7); `RequestProposal{requester, kind, time}`; `PendingRequestStore` (bounded 128, FIFO eviction, requester dedup, `removeRequester` — the sweep's removal path, round 2, M4) as `WorldState::pendingRequests()`. |
| The message record | `Message{kind, sender, subject, room, position, time}` — the module's vocabulary type between gate and publication; published records are the uniform `Observation` (reason `kMessage`, source = sender, confidence 1.0). The content kind does not ride the record (the belief schema carries no kind field — 8.2 (3)). |
| The share pass | `updateCommunication(WorldState&)` — system 8 of 11 (between group fear and personal generation; simulation.hpp's canonical-order doc renumbered). Phase A freezes (id, room, position, fear fraction, stability fraction, need); phase B computes (senders ascending → receivers ascending → items in walk order; the subject walk accepts any live agent — 8.2 (13); the condition item rides the publication turn — 8.2 (14)); phase C applies (diagnostics → publication → nudge), then self-resolves `ObservationMade`, then sweeps the store, then publishes requests. |
| Need premise | `conditionIndicatesNeed` added to `physical_condition.hpp` — the action-feasibility rule's own terms (health < `kMinHealthForAction` or fatigue ≥ `kMaxFatigueForAction`), stated kind-agnostically and fail-closed on a missing component. `conditionPermitsAction` is action-kind-parameterised and the need premise is not, so the helper states the thresholds directly (ripple — 8.2 (8)). |
| Diagnostics | `DiagnosticKind::kShare` + `ShareRecord{content, subject, receiver, admitted, reason}` + `appendShare` — every gate evaluation recorded, shares and withholds (owner ruling Q3). |
| Events | `RequestProposed{requester, kind, time}` — the three-place catalog pattern (struct, trait specialisation, variant); the two pinned-catalog test static_asserts updated 31 → 32 with the growth acknowledged. |
| Collection | The requested half in `collectObjectiveCandidatesDetailed`: self-exclusion, requester liveness, same-room, premise re-check against the requester's current state; failures recorded as `kPremiseFails` exclusions (the pool's discipline); candidates carry `rule = GenerationRuleId::kCount` as external provenance (8.2 (1)). |
| Presentation | The blueprint editor: `kShare` name/label/detail cases + `contentKindName`/`shareWithholdReasonName`/`entityIdText` (the core keeps no name tables); the scenario runner's event formatter: a `RequestProposed` overload (the exhaustive `std::visit` — found by the tools build, 8.2 (9)). |

Untouched, as promised: the perception detection rules, movement/navigation,
the objective manager's insertion rules, scoring's terms table, selection's
policy, the planner, the executor (beyond the source stamp), the plan
manager.

### 8.2 Deviations, limitations and decisions made during implementation

1. **External candidates carry `rule = kCount`** (the sentinel). §4.1
   forbade new `GenerationRuleId`s, and an external proposal is not a
   generation-rule candidate (owner ruling Q1); the sentinel is the
   provenance marker, documented at the collection site. `rulePremiseHolds`
   is never called on external candidates (its premise is checked in the
   requested half, against the requester's current state).
2. **Committed request objectives keep `ObjectiveSource::kInternal`.**
   `kExternal` was considered and deferred: the source enum is SIM-017's
   surface, and v1's single request kind commits through the shipped
   `commitSelection` path unchanged. A follow-up can add the variant when
   a consumer needs to distinguish them.
3. **`kCondition` installs a location belief only.** The belief schema
   (`KnownEntity`) carries position/room, not health/fatigue — the
   condition report tells the receiver *where the sender is* and (via the
   fear nudge's absence/presence and the request channel) *that the sender
   needs help*; the body state itself is SIM-049's (a proper condition-
   belief schema). Flagged, not hidden: the share record and the receiver's
   installed belief are both honest about what they carry. D4's table
   specified the payload as "the sender's health/fatigue values" — that
   payload cannot ride the shipped belief schema; recorded here as the
   design's schema gap, not an implementation shortcut.
4. **The pass self-resolves `ObservationMade` mid-phase.** The bus
   documents mid-phase `resolveType`; the pass is registered after
   `resolveObservations`, so the queue holds only its own records when it
   resolves. This is D2's cascade bound made structural: one pass per
   turn, and message-installed beliefs feed generation and the decision
   loop in the same turn.
5. **The novelty gate reads receivers' knowledge bases.** The gate itself
   is pure (relationship × valence × psychology); the novelty bound is a
   system-level anti-noise read (the receiver's belief index), because
   continuous perception re-stamps beliefs every turn and an unbounded
   pass would re-share everything every turn. The reading is confined to
   the system (no character-level decision reads another's KB — the
   fairness argument is about decisions, and novelty makes no decision).
   The bound is **content** novelty (a different room or position is new
   information; a matching belief ends the loop) — round 2 found that the
   original time-instant comparison does not terminate the loop under
   continuous perception (8.3, M1).
6. **Novelty skips and the subject skip record nothing.** Owner ruling Q3
   requires every *gate* evaluation in the why-log; the novelty bound is a
   system dedup, not a sender decision, so its skips are silent — the
   sender's ring is bounded (64) and would otherwise fill with
   up-to-date-pair noise. The subject skip (8.2 (7)) is likewise silent.
7. **Subject == receiver shares are skipped** (added during
   implementation, found by the test suite): "I saw you" told to you would
   install a *self-belief*, and self-belief slots are a hazard for rules
   that walk the belief index (group rules counting themselves as group
   members). The pair never reaches novelty or the gate.
8. **`conditionIndicatesNeed` is a new public helper** (ripple): the need
   premise is used by both the pass (phase A) and the collection's premise
   re-check; stating it once in `physical_condition.hpp` keeps the two
   sides from drifting. It restates the shipped thresholds — no new
   numbers.
9. **Two exhaustive-visitor ripples the change map did not name**: the
   blueprint editor's `DiagnosticKind` switches (three sites — name,
   label, detail tree) and the scenario runner's `std::visit` event
   formatter. Both found by building the tools target
   (`BARRICADE_BUILD_TOOLS=ON`); both extended, none bypassed.
10. **`kUnreadable` is unreachable in system tests.** Characters always
    spawn with a `RelationshipMap` (the spawn-attached components), so the
    gate's fail-closed branch has no system-level trigger; it is covered
    by the pure gate unit tests only. The branch stays (fail-closed is the
    posture; a future component-less agent kind would need it).
11. **Q-A and Q-B shipped as working defaults** (§7): the fear nudge is
    in scope; the pass is characters-only. Both remain flagged pending
    ratification — neither is structural to reverse.
12. **The `Message` vocabulary type exists but records stay uniform.**
    `Message` carries the content kind between gate and publication; the
    published record is the uniform `Observation` (8.1). The kind drives
    the sender's gates and the nudge; the receiver-side belief does not
    carry it (8.2 (3)). `Message` has no consumer outside the pass (the
    house's no-dormant-stubs rule noted): it is the design's message
    vocabulary made concrete; removing it would move the kind/subject/
    room/position quadruple back into an unnamed struct.
13. **`kDanger` is grounded on the subject being a threat** (round 2, M2).
    D4 requires "a belief grounding the assessment"; the first pass
    grounded it on the sender's global fear alone, which lets a scared
    sender brand every character it believes in dangerous. The shipped
    grounding: the subject must BE a threat (`findThreat`) AND the sender
    must fear it (≥ `kDangerFearFloor`) — "X is dangerous" requires X to
    be dangerous. A belief-grounded assessment ("it attacked me") is
    SIM-049's hostile-fact-kind work (§1.3's seam). The subject role is
    likewise NOT narrowed to characters (round 2, M2): D10 scopes
    senders and receivers; the §4.2 warning chain's subject is the
    threat, and the pass shares beliefs about live agents (characters and
    threats alike).
14. **The condition report rides the request's publication turn**
    (round 2, M3). `kCondition` shares once per need episode — together
    with the `kRequestHelp` proposal it accompanies — instead of every
    turn. The original per-receiver novelty (the receiver's position-
    belief freshness) suppressed the report exactly for receivers who can
    SEE the sender, inverting the channel's purpose: v1 has no condition
    perception, so the report is the only channel that carries the
    condition at all, and the visible receiver is the one most likely to
    act on it. The ride is the stateless bound; per-receiver novelty was
    removed with it.
15. **The panic term reads stability as well as fear** (round 2, m1 — D3
    fidelity). Bad news withholds when fear is over the ceiling AND
    stability is below `kShareStabilityFloor` (0.0): "a calm one shares"
    is now literal. D3's friendship term is recorded as **vacuous on
    SIM-035's shipped scale** (values [0, 100], neutral 0 = the floor —
    no "low friendship" exists below which to withhold); the hostility
    term carries the relationship clause until the scale gains a negative
    range.
16. **The pending store sweeps every pass** (round 2, M4 — the §4.4
    EntityDestroyed-cleanup precedent, now followed). Proposals whose
    requester is gone or whose premise resolved are dropped by the pass
    itself (`removeRequester`), so the store never carries zombies:
    re-injury re-publishes, destruction leaves nothing for collection to
    exclude, and the why-log stays clean. Collection's premise check
    remains as the same-turn second line.
17. **The fear nudge rides `accumulateFear` whole** (round 2, m3 — the
    SIM-107 producer's call shape): validate, resolve the receiver's own
    damping fractions fail-closed, one arithmetic site, one write path.
    The first pass inlined the arithmetic and duplicated two helper
    fractions; the duplication is gone.
18. **`requestRuleFor` is the bounds-safe table read** (round 2, m7 — the
    house fail-safe posture): a corrupted store kind answers the first
    row, never an out-of-range index.
19. **The boundary asymmetry is deliberate** (round 2, n1): hostility
    withholds at **≥** the ceiling (at-ceiling hostility is already
    hostility "toward the receiver"); panic withholds only **>** the fear
    ceiling (the sender exactly at the ceiling is not yet panicked). Both
    pinned by unit tests.
20. **`RequestProposed` carries requester, kind and time only** (round 2,
    m2 — a D11 deviation, recorded). D11 specified a payload and a
    recipient set on the event: the payload is inert in v1 (`kRequestHelp`
    carries no data — its premise IS the requester's state, and the
    `RequestProposal` likewise carries none), and the recipient set is
    resolved at **collection** time, not publication. The resolution
    difference is semantic and in this direction deliberate: a receiver
    who moves away between publication and collection is excluded — they
    are no longer nearby, which is what D9's reach means. When a payload-
    bearing request kind ships (SIM-049's), the event and proposal shapes
    grow with it.

### 8.3 Review rounds

- **Round 1 (implementation + test suite, 2026-12-31).** The 21-case test
  suite caught two real defects before any review: (a) a duplicate
  `admitted` field — `ShareDecision` carried its own `admitted` defaulting
  false while phase B set `record.admitted`, so phase C never published
  (the diagnostics showed admitted shares while nothing installed — the
  instrumentation found it in one pass); fixed by removing the duplicate
  field (one field, no drift). (b) the subject == receiver share (8.2
  (7)). Full suite green afterwards: 663 cases / 271,993 assertions,
  including the 21 new `[communication]` cases.
- **Round 2 (adversarial review, 2026-12-31).** An independent reviewer
  sub-agent (full read of the proposal and every implementation file, a
  clean build, the full suite, and three empirical probes compiled
  against the repo's own libraries) returned a ship-with-fixes verdict.
  Findings and dispositions:
  - **M1 — the novelty gate did not end the re-share loop** (probed:
    admitted `kDanger` records accumulated +2/turn over 6 turns; receiver
    fear climbed monotonically while the sender kept perceiving). Time-
    instant comparison fails under continuous perception: perception
    re-stamps the sender's belief every turn, and a receiver that cannot
    see the subject never catches up. **Fixed**: entity novelty is now
    content novelty (a different room or position is new information; a
    matching belief ends the loop) — a stationary subject shares once, a
    moved subject re-shares because a new position IS new information.
    Pinned by the rewritten loop test (including the moved-subject
    contrast).
  - **M2 — the §4.2 warning chain could not ship** (threat subjects were
    filtered out; character-subject `kDanger` was misattribution-prone:
    global fear alone branded every believed-in character dangerous).
    **Fixed**: the subject walk accepts any live agent (`findAgent`), and
    `kDanger` requires the subject to BE a threat (`findThreat`) — see
    8.2 (13). Pinned by the new warning-chain test (pass-level §4.2 shape)
    and the misattribution-guard test.
  - **M3 — the `kCondition` channel carried no condition information and
    was suppressed exactly where it matters** (probed: a visible, hurt
    sender produced zero share records — the receiver's fresh position-
    belief masked the report). The schema half (no health/fatigue fields)
    is the design's gap — recorded in 8.2 (3). The inversion is **fixed**:
    the report rides the request's publication turn (8.2 (14)), reaching
    every nearby receiver once per need episode, visible or not.
  - **M4 — zombie proposals** (probed: a resolved proposal stayed in the
    store forever; re-injury never re-published; collection re-excluded
    dead candidates every turn). **Fixed**: the pass sweeps the store
    every turn (8.2 (16)). Pinned by the sweep/re-publication and
    destroyed-requester tests.
  - **M5 — the walkthrough fixture had dead perception**, making its
    share assertion an artifact. **Fixed**: the walkthrough compiles its
    environment and now pins the full chain — perception-installed belief
    with `source = observer` (the §5.3 pin, m8), the condition report
    reaching nearby with `source = sender`, the request winning selection,
    and the condition report sharing exactly once across four turns.
  - **m1 — the gate read neither friendship nor stability.** Stability
    term **added** (8.2 (15)); friendship term recorded as vacuous on
    SIM-035's [0, 100] scale (8.2 (15)).
  - **m2 — `RequestProposed` lacks D11's payload/recipient set.** Recorded
    as a deviation with the collection-time resolution rationale (8.2
    (20)); inert in v1.
  - **m3 — the nudge bypassed the cited precedent's call shape and
    duplicated helpers.** **Fixed**: `accumulateFear` whole (8.2 (17));
    the duplicated fraction helpers are gone.
  - **m4 — §8 unfilled while the code cited it.** §8 filled (this section;
    the two header citations resolve).
  - **m5 — `objective_candidates.hpp` docs stale.** **Fixed**: the header
    documents the external-proposal source.
  - **m6 — novelty/subject skips record nothing.** Recorded (8.2 (6));
    SIM-058's traceability assertions, if they need skip records, are a
    bounded-record extension.
  - **m7 — unguarded `kRequestRules` index.** **Fixed**: `requestRuleFor`
    (8.2 (18)).
  - **m8 — no test pinned `source = observer` on the perception paths.**
    **Fixed**: the compiled walkthrough pins it (M5).
  - **n1–n5** — boundary asymmetry documented (8.2 (19)); `Message`'s
    dormant-surface exception recorded (8.2 (12)); the dead
    `senderObserved` field removed with M1's rework; the per-sender
    relationship-map read hoisted; the walkthrough carries
    `SIM_HARNESS_CONTEXT` and the nudge is pinned bit-exact (9 at
    neutral: `lround(15 × (1 − 0.5 × 0.75))`).
  - **Test gaps closed**: stale-belief drop (D4's premise gate), threat
    warning chain, misattribution guard, store sweep + re-publication,
    destroyed requester, FIFO eviction at the cap (unit), message-time
    assertion (Q5), bit-identical determinism (upgraded from existence
    bools), the perception `source` pin. **Recorded as out of v1 scope**:
    the hostile-receiver-loses-with-recorded-decision scenario — refusal
    is SIM-023's shipped selection machinery (tested there) with SIM-037's
    shipped relationship terms; the request channel's job (broadcast +
    collection admission) is pinned, and the integrated encounter test is
    SIM-058's (§6). The full §5.6 A/B/C/T scenario ships at pass level
    (the warning-chain test) because the attack machinery is SIM-044's
    tested surface; SIM-058 owns the integrated run.
  - Full suite after the fixes: **668 cases / 272,087 assertions**, all
    green, zero warnings; tools build green.

### 8.4 Verification

- **Builds:** core + tests (`/tmp/bb-sim047`, clang-19, `-Wall -Wextra`,
  zero warnings) and the full tools build (`BARRICADE_BUILD_TOOLS=ON`:
  editor_lib, barricade_scenario, barricade_tests).
- **Tests:** `tests/test_communication.cpp` — 26 cases covering the
  proposal §5's obligations: pure gate unit tests (all four outcomes,
  both boundaries, the panic term's stability input, fail-closed,
  bad-news classification), pure content-novelty tests, the install path
  (message records install with provenance and the message's time; the
  monotonicity guard holds against stale messages), the share pass
  (install + provenance + diagnostics; hostility withhold; panic withhold
  with good-news contrast; the exact-damped fear nudge — 9 at neutral;
  the fear floor isolated against a threat subject; the misattribution
  guard; the threat warning chain — §4.2's shape at pass level; the
  stale-belief premise gate; same-room scope; the novelty loop ending
  for a stationary subject and re-sharing for a moved one; two-run
  determinism of bit-compared beliefs, diagnostics and events), the
  request lifecycle (publication + dedup; collection admission for
  same-room agents, self-exclusion; premise-resolution exclusion; the
  store sweep + re-injury re-publication; the destroyed requester; FIFO
  eviction at the cap), and the end-to-end walkthrough under the canonical
  order with a LIVE compiled environment (injured character → request →
  nearby character holds the follow objective; perception's `source =
  observer` pin; the condition report's provenance and once-per-episode
  cadence across four turns).
- **Determinism:** the two-run test (identical seed, identical fixture,
  bit-compared beliefs — room, position, time, source — diagnostics and
  events) plus the ascending-order walks in the pass itself; the full
  suite's determinism tests unchanged and green.
- **Full suite:** 668 cases / 272,087 assertions, all green.