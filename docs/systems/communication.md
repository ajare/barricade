# Communication

SIM-047 (M5 — Social and environmental systems) is the ticket where
agents first exchange anything: knowledge, need, assessment
(see [CONTEXT.md](../../CONTEXT.md) for the Communication term).
Communication is a two-channel system, and the split is structural, not
cosmetic: the codebase already ships exactly two "influence without
commanding" patterns, and the channels are one apiece. The module adds
no decision machinery — the information pass is a snapshot system in
SIM-034's shape, and the request channel is SIM-021's collection with
one added proposal source.

## The idea: two channels

- **Information** *is* a knowledge transfer. Its only world effect is
  installing belief into receivers' `KnowledgeBase` — through the one
  existing install path ([knowledge.md](knowledge.md)). It never becomes
  an objective, never becomes an action, and never targets a receiver's
  decision-making directly; the receiver's own pipeline decides what to
  do with what it learned.
- **Requests** *are* proposals for consideration. A request is codified
  as data that enters other characters' objective evaluation as a **live
  proposal** — SIM-021's collection contract ("active holdings plus live
  proposals whose premises still hold") extended to proposals that
  originate outside the agent. Its consideration is scoring (SIM-022),
  its acceptance is selection (SIM-023), its refusal is a lost
  comparison with a recorded reason, and its lifetime is the premise
  check.

The owner's ruling (2026-12-31), in its own words: information "should
just expand a character's knowledgebase"; requests "need to be codified
as some kind of objective which other characters may consider." An
earlier iteration default — single-tier `kInform`, all communication an
objective — is retired by that ruling. The two channels share the
`Message` representation (sender, content, time) and the publication
machinery, and nothing else: information has no recipient-side decision
of its own (the gate is the sender's); requests have no sender-side
objective (owner ruling Q1).

One entry point carries both: `updateCommunication(WorldState&)`
(`communication.hpp`/`communication.cpp`) — the share pass and the
request publication. State types are inert data; entry points are free
functions taking `WorldState&` (the SIM-003 access contract).

## The cardinal constraints

- **Communication never commands.** The only world effects are belief
  installation (information), a bounded fear nudge (below), and the
  pending-proposal store (requests). No objective is forced, no plan
  rewritten, no receiver's decision targeted.
- **A sender can only say what it believes or feels.** Every content
  kind carries a sender premise gate, checked at pass time: a sender
  cannot share what it no longer holds, and `kCondition` reflects the
  sender's actual physical state.
- **Trust shapes who speaks, not how much is believed.** The gate reads
  the relationship with the receiver (SIM-035); the installed belief is
  unconditional in v1 — confidence 1.0, the sender recorded as source.
  Trust-weighted install is a follow-up; the `source` and `confidence`
  fields are the seam.

## Turn position and the pass

`updateCommunication` is **system 8 of the eleven** canonical systems
(`src/world/simulation.cpp`): it runs after this turn's belief
installation (`resolveObservations`), the knowledge prune, the fear
recovery and the group-fear pass (`updateGroupFear` — SIM-034), and
before generation (`generatePersonalObjectives`). It reads the turn's
finalized beliefs, and the message-derived beliefs it installs feed
generation and the decision loop later in the same turn.

The pass is a frozen-snapshot system in SIM-034's shape, in three phases
over the ascending-token walk (the SIM-012 rule):

1. **Freeze** — every live character's id, room, position, fear
   fraction, stability fraction and need state (the shipped
   action-feasibility rule), one frozen record per character.
2. **Compute** — every share item, novelty check and gate evaluation
   from the frozen reads only, so the apply-phase writes cannot feed
   back into the compute-phase decisions.
3. **Apply** — the diagnostics record per evaluation, the admitted
   `ObservationMade` deliveries, the `kDanger` fear nudge, the store
   sweep (resolved/dead proposals dropped), and the justified request
   publications.

**Self-resolve.** The pass publishes its admitted contents as
`ObservationMade` records (reason `ObservationKind::kMessage`, source =
the sender) and resolves its own deliveries mid-phase-4 (the bus's
documented mid-phase `resolveType` — the pass is registered after
`resolveObservations`, so the queue holds only the pass's records).
Message-derived beliefs therefore install through the one install
handler **before generation reads them in the same turn**. The cascade
bound is the single-pass rule: one share pass per turn, ever — an
installation cannot re-trigger sharing, and the pass does not feed
perception (SIM-034's fairness shape).

Share items are the sender's own: fresh, non-stale beliefs about live
**agents** — characters *and* threats (the subject role is not narrowed
to characters: the warning chain's subject is the threat) — plus a
condition item when the sender is in need and its request is not already
pending (the condition report rides the request's publication turn —
once per need episode). The receiver set is the nearby — same room, v1
(Boundaries) — and a subject is never its own receiver: "I saw you" told
to you installs a self-belief, a hazard for rules that walk the belief
index.

## The content vocabulary

A closed enum (`ContentKind`), append-only (the `ObservationKind`
pattern), each kind with a sender premise gate:

| Kind | Payload | Sender premise | Means |
|---|---|---|---|
| `kSighting` | subject + the room/position the sender's belief places it in | a fresh belief about the subject (a live agent) exists | "I saw X there" |
| `kDanger` | subject + room/position | a fresh belief about the subject, the subject **is a threat** (`findThreat` — the v1 grounding: "X is dangerous" requires X to be dangerous, so a scared sender never brands innocents), **and** the sender's fear fraction at or above `kDangerFearFloor` (0.3 — the sender's fear is its assessment; the attack producer's fear write is how a sender acquires it) | "X is dangerous" — the warning proper |
| `kCondition` | the sender's own current room/position (subject = sender) | the sender's condition fails the shipped action-feasibility rule — health below `kMinHealthForAction` or fatigue at or above `kMaxFatigueForAction` (reused, not re-authored) — **and** the sender's request is not already pending (the report rides the publication turn: once per need episode, not every turn) | "I'm hurt / exhausted" |

The receiver-side record is uniform: the belief schema carries
position/room, not the kind — the kind drives the sender's gate and the
fear nudge, and the `ShareRecord` diagnostics entry carries it for the
why-log. Questions, rumour, deception and environment facts are out of
scope (proposal §1.3); each is an append-only extension.

## The share gate

The gate answers one question per (sender, content, receiver): *will
this sender share this content with this receiver?* It is a small,
data-driven predicate (`evaluateShareGate` — a pure function, no world),
not a scoring engine; its whole data is three authored thresholds
(gameplay placeholders, flagged — the `kAwarenessRangeWeight`
precedent). The check order is the documented one:

- **Readability first (fail-closed).** An unresolved relationship
  component withholds (`kUnreadable`) — the gate never shares on error.
- **The hostility ceiling (all kinds).** Sender→receiver hostility at
  or above `kShareHostilityCeiling` (50) withholds (`kHostile`) — "may
  not like another character, and not want to tell them something"
  (owner) is the `RelationshipMap` read; an absent pair is the neutral
  zero (the lazy-entry rule), which passes. D3's companion term — *low
  friendship* — is **vacuous on SIM-035's shipped scale**: relationship
  values are [0, 100] and neutral (the absent pair) is 0, the scale's
  floor, so no "low friendship" exists below which to withhold; the
  hostility term carries the relationship clause until the scale gains a
  negative range (a SIM-035 change).
- **The panic term (bad news only).** `kDanger` and `kCondition` are
  the bad-news kinds; a sender withholds them (`kPanicked`) when fear
  fraction is above `kBadNewsFearCeiling` (0.7) **and** emotional
  stability fraction is below `kShareStabilityFloor` (0.0) — D3 gates
  bad news on stability *and* fear: a panicked (afraid **and** unstable)
  sender withholds chaos, a calm one shares even when afraid. `kSighting`
  gates on relationship alone.

## The novelty gate

Continuous perception re-stamps beliefs every turn and a hurt sender
stays hurt; without a bound the pass would re-share everything every
turn. The novelty gate ends the loop **statelessly** — no per-agent
communication state exists (the reads are the system's; the
character-level decision stays the gate's):

- **Entity kinds** (`kSighting`/`kDanger`): **content** novelty — admit
  when the receiver holds no belief about the subject, or the sender's
  belief places the subject somewhere the receiver's belief does not (a
  different room or position). Comparing observation *instants* would
  not work: perception re-stamps the sender's belief every turn while a
  receiver that cannot see the subject never catches up, so the pair
  would re-share forever. Content novelty ends the loop for a stationary
  subject — shared once, not re-shared while it stays put — while a
  moved subject re-shares, because a new position IS new information.
- **`kCondition`**: no per-receiver novelty — the report rides the
  request's publication turn (once per need episode, above), which is
  itself the bound. A per-receiver novelty check would suppress the
  report exactly for receivers who can *see* the sender (their fresh
  position-belief would mask it — and the report is the only channel
  that carries the condition at all in v1).

A novelty skip is a system dedup, not a decision: it records nothing
(the gate's every evaluation records — Diagnostics below).

## The fear nudge

A danger warning is perceived danger: an admitted `kDanger` share also
nudges the receiver's fear (`kDangerFearNudge` — 15, a gameplay
placeholder, isolated in one constant). The nudge is `kDanger`-only and
rides the shipped accumulation channel whole: `accumulateFear` (the
SIM-107 producer's call shape — validate, resolve the receiver's own
damping fractions fail-closed, the one accumulation arithmetic site,
the single write path — event-only-on-change;
[psychology.md](psychology.md)). No new RNG consumer, no new state; a
neutral receiver feels exactly `lround(15 × (1 − 0.5 × 0.75))` = 9 —
pinned bit-exact by the tests.

## The request channel

- **One kind in v1** (owner ruling Q4): `kRequestHelp` — the kind
  SIM-049 needs and the one with a clean sender-side premise (the
  action-feasibility rule above). Further kinds (`kRequestFollow`,
  `kRequestFlee`) are append-only when their objective mappings exist.
- **Broadcast to all nearby** (owner ruling Q2): the requester does not
  pick an audience; the receivers' scoring does the selectivity, and
  refusal stays explainable where decisions are already explained
  (selection).
- **No sender-side objective** (owner ruling Q1): the requester's needs
  already surface in its own generation rules; a waiting objective would
  spend one of three slots on something the requester cannot execute.
  The request surface is a proposal surface, not a rule-table row.

A publication appends a `RequestProposal` — requester, kind, time; inert
data, no frozen premises — to the world's `PendingRequestStore` and
publishes `RequestProposed`. The store is world-owned, bounded
(`kMaxPendingRequests` — 128, FIFO-evicting at the cap), append-order,
write-only with respect to the decision pipeline (the diagnostics-store
posture), and dedups on requester: an injured sender publishes once
while the premise holds, not every turn.

**The store sweep.** Every pass drops proposals whose requester is gone
or whose premise resolved (the SIM-014 `EntityDestroyed`-cleanup
precedent the proposal §4.4 cites; silent maintenance — store integrity
is not a character decision). The store never carries zombies: a
recovered sender re-publishes on re-injury (a second episode, a second
event), a destroyed requester's proposal is gone before collection ever
sees it, and the why-log stays free of dead candidates. Collection's
premise check remains as the second line (same-turn edge), recorded as
`kPremiseFails` below.

### Collection: the requested half

Pending proposals enter every nearby receiver's evaluation set through
SIM-021's collection ([objectives.md](objectives.md)) as live proposals
— the collection's contract with one added source, in store append
order. The filters: the requester is another live character, in the
agent's room (the same-room reach), whose premise still holds (the
requester's condition still fails the action-feasibility rule — the
premise check reads the requester's **current** state at collection
time, so a resolved premise drops the request with no lifecycle
machinery). A failed premise is recorded exactly as the pool's
(`kPremiseFails`); the provenance sentinel marks the candidate external
— not a generation-rule row — so `rulePremiseHolds` is never called on
it.

Everything downstream is shipped machinery: consideration is scoring
(SIM-022 — the request is a candidate like any other), acceptance is a
won **selection decision** (SIM-023 — recorded and published), refusal
is the lost comparison with the decision's recorded reason (no decline
API), and acceptance grounds an **existing** objective type: v1 grounds
`kRequestHelp` as `kFollow` on the requester (the shipped type closest
to assistance — the `kRequestRules` table row). Proper assistance
actions are SIM-049/SIM-051's.

## Diagnostics

Every gate evaluation is recorded — shares **and** withholds (owner
ruling Q3): a `ShareRecord` (content kind, subject, receiver, admitted,
reason) appended to the **sender's** decision-diagnostics ring
([decision-diagnostics.md](decision-diagnostics.md)). The withhold is
what makes *"why didn't anyone warn anyone?"* traceable; the admit's
world effect is the receiver's installed belief and the published
record. Withholds publish no event — diagnostics-only: a why-log
question, not a world-state one; the bus carries no withhold events.

## Determinism

Ascending token order for the character walk (senders and receivers);
`std::map` key order for belief walks; the frozen snapshot for the
compute phase; the proposal list in append order; no randomness consumed
anywhere. Identical setups and operation sequences yield bit-identical
belief, diagnostics and event state — the SIM-034/SIM-042 two-run
pattern, pinned by `tests/test_communication.cpp`.

## Boundaries

- **Characters only — senders and receivers** (working default D10 —
  the M1/M2 scoping precedent): the `CharacterState` view is the walk's
  marker, so the scope cannot silently widen. Threats neither share nor
  request; they "communicate" acoustically via SIM-048 alone. The
  **subject** role is not narrowed: a sender may warn about a threat
  (D10 scopes the communicators, not the content — the §4.2 warning
  chain's subject is the threat).
- **Same-room reach** (D9): "nearby" is one room-id compare — the
  smallest honest reach. When the acoustic model ships, "can receive"
  becomes a propagation query and the receiver-set computation is the
  one function that changes: SIM-048 widens the seam.
- **Delivery modes are SIM-048's** (owner ruling Q-C — the house refuses
  dormant stubs): v1 ships one silent mode; `kSpeaking`/`kShouting`/
  `kWhispering` are one enum entry plus a gate term each when SIM-048
  gives them a transmission characteristic, and audible modes' sound
  events are SIM-048's deliverable. The semantic channel (this module)
  and the acoustic channel never meet inside this module.
- **Proper help objectives and actions are SIM-049's** — the v1
  `kFollow` grounding is the shipped placeholder; SIM-049 also owns the
  request-lifecycle state (request/accept/refuse/abandon records) this
  ticket deliberately does not store.
- **Condition content stops at location belief**: the belief schema
  carries position/room, not health/fatigue — a `kCondition` share
  installs "the sender is at room/position P". Medical content (reading
  condition beliefs, treatment) is SIM-051/SIM-049's follow-up.
- **Out of scope** (proposal §1.3): trust-weighted belief (the `source`
  + `confidence` seam), rumour/deception/question kinds, environment
  facts, radios/intercoms (the `Message` shape and mode vocabulary are
  the seam), an explicit hostile fact kind.

## References

- Ticket: [#47 — SIM-047](https://github.com/ajare/barricade/issues/47)
- Proposal and decisions (D1–D11, owner rulings Q1–Q5 and Q-C):
  `docs/proposals/sim-047-communication-system.md`
- Code: `include/barricade/world/communication.hpp`,
  `src/world/communication.cpp`, the collection's requested half
  (`src/world/objective_candidates.cpp`), the diagnostics record
  (`include/barricade/world/decision_diagnostics.hpp` — `ShareRecord`),
  `include/barricade/world/events.hpp` (`RequestProposed`),
  `src/world/simulation.cpp` (the system-8 registration)
- Tests: `tests/test_communication.cpp` (tag `[communication]`)
- Related: [knowledge.md](knowledge.md) (the belief substrate and the
  one install path the message records ride),
  [psychology.md](psychology.md) (the accumulation channel, the single
  write path, the SIM-034 snapshot-pass precedent),
  [relationships.md](relationships.md) (the gate's primary input),
  [objectives.md](objectives.md) (the collection the requests enter),
  [decision-diagnostics.md](decision-diagnostics.md) (the why-log the
  shares record into), [turn-resolution.md](turn-resolution.md) (the
  canonical order)