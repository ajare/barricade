# Barricade

Barricade is a headless survival simulation: characters and threats act
in a built environment under deterministic, inspectable simulation rules.

## Language

### Environment

**Room**:
A contiguous interior space enclosed by a closed, non-self-intersecting
boundary: an ordered ring of vertices, concave permitted, where the ring
closes implicitly from the last vertex back to the first.
_Avoid_: area, zone, space, level

**Wall**:
An atomic straight segment of the built boundary, running between two
adjacent vertex positions on a common line. Owned by the Environment and
referenced by rooms; rooms that share a boundary reference the same walls.
_Avoid_: edge, side

**Door**:
An opening through a wall that connects two rooms and carries a state
governing whether the connection may be traversed. A door exists only
where two rooms share a wall. Owned by the Environment.
_Avoid_: gate, portal, hatch

**Path**:
An ordered list of rooms, starting and ending at the query endpoints, in
which each consecutive pair of rooms is joined by a navigation edge (a
door).
_Avoid_: route, trajectory

**Blueprint**:
The authored specification of the built environment: its rooms and doors
as designed. Each room and door is fixed once added; the Environment is
compiled from the Blueprint, and the compiled result is the only mutable
layer.
_Avoid_: plan, layout, map

### Characters

**Agent**:
An entity that acts in the built environment: a character or a threat.
Agents share location state — the room they occupy and their position
within it — and differ through their definitions.
_Avoid_: actor, unit, NPC

**Character**:
An agent aligned with the player's side. Its runtime state references an
immutable character definition rather than copying definition data; the
definition describes the character's type and is authored once.
_Avoid_: person, survivor, unit

### Attributes

**Attribute**:
An agent's enduring capability on one dimension — bravery, intelligence,
awareness, strength, agility, stealth, leadership (SIM-030). Authored
data: part of the character definition, validated to the 0–100 scale,
never runtime state and never a probability. Capability says what an
agent *can* do well; personality (SIM-031) says how it tends to behave,
and physical condition (SIM-032) says how its body currently allows it
to act.
_Avoid_: skill, trait, stat, characteristic

### Personality

**Personality**:
An agent's authored behavioural tendencies — risk preference, sociability,
caution and emotional stability (SIM-031). Signed on a −100…+100 scale
where 0 means no leaning; authored data: part of the character definition,
validated at construction, never runtime state. Personality says how an
agent *tends to behave*; attributes say what it *can* do, and psychology
(SIM-033) says how it currently *feels*.
_Avoid_: mood, emotion, attribute

**Trait**:
One behavioural tendency dimension of personality (SIM-031): risk
preference, sociability, caution or emotional stability. A trait is always
a personality dimension — never a capability; calling an attribute a trait
is the conflation SIM-031 exists to prevent.
_Avoid_: attribute, skill, stat

### Physical Condition

**Physical Condition**:
An agent's *current* bodily state — health and fatigue (SIM-032). Runtime
state: attached at spawn beside `CharacterState`, changed only through
controlled operations; never authored data, never part of the character
definition. Physical condition says how the body *currently allows* the
agent to act; attributes say what it *can* do, and personality says how it
*tends to* behave.
_Avoid_: attribute, personality, injury

**Health**:
The uninjured axis of physical condition (SIM-032): 0–100, 100 unhurt,
0 incapacitated. Damaged by attacks (SIM-044); low health makes physical
actions infeasible.
_Avoid_: hit points, life, stat

**Fatigue**:
The exertion axis of physical condition (SIM-032): 0–100, 0 fresh, 100
exhausted. Raised by physical actions; high fatigue makes physical actions
infeasible.
_Avoid_: energy, stamina

### Psychology

**Psychology**:
An agent's *current* emotional state — fear today (SIM-033). Runtime
state: attached at spawn beside `CharacterState`, changed only through
controlled operations; never authored data, never part of the character
definition. Psychology says how the agent currently *feels*; attributes say
what it *can* do, personality says how it *tends to* behave, and physical
condition says what the body *currently permits*.
_Avoid_: mood, emotion, mental state

**Fear**:
The emotional axis of psychology (SIM-033): 0–100, 0 calm, 100 maximally
afraid. Accumulated from perceived danger through the accumulation channel,
modulated by the agent's authored layers (bravery damps; emotional stability
is signed), decayed unconditionally each turn by the recovery rule, and
entering decisions through the evaluation context (damping risk-attractive
goals). It spreads and recedes through the group (SIM-034): nearby
characters' fear propagates between them and bravery reassures, one
snapshot pass per turn — without any of it commanding an objective.
_Avoid_: panic, terror, fright

### Relationships

**Relationship**:
A directed social state one agent holds toward another (SIM-035): runtime
state — a per-agent `RelationshipMap` attached at spawn, holding one
validated `Relationship` per target agent, changed only through controlled
operations. Directed and asymmetric by construction: A's relationship
toward B is A's own state and can differ from B's toward A. Five
independent dimensions — friendship, trust, loyalty, hostility and
dependency — each 0–100, neutral ("no particular feeling toward this
agent") until moved. Relationships are queried, never assumed: none drives
a decision by itself; the social and cooperation systems (SIM-037/049/050)
consume them.
_Avoid_: affinity, reputation, bond, rapport

### Movement

**Movement**:
A time-consuming operation that moves an agent along a Path over
simulation time. Movement is requested by an action or another
authorised simulation operation; the movement system executes it and
never chooses an agent's goal.
_Avoid_: travel, transit

### Orders

**Order**:
A player-intent instruction issued to a character: a request for a
state of affairs — reaching a room, holding position, or concealing
oneself (hide — SIM-045 appended the third kind). An order is
translated into an **objective** — the agent's durable *why* — and never
prescribes low-level actions; routing, planning and execution are the
decision pipeline's (SIM-028).
_Avoid_: command, directive

### Objectives

**Objective**:
An agent's intended state of affairs — reaching a room, holding
position, following, investigating, avoiding, striking (attack) or
withdrawing (retreat — SIM-044's two threat types), concealing oneself
(hide) or combing a position for the concealed (search-area — SIM-045's
concealment pair). An objective is the
agent's durable *why*: it is independent of any plan or action pursuing
it, survives their interruption, and ends only when completed,
abandoned, or invalidated. Objectives originate from player orders or
from the agent's own generation — a per-turn pass over a table of
generation rules that reads only what the agent itself believes and
holds, proposing wants it can justify from its own knowledge (SIM-020);
the ones eligible for evaluation — active holdings plus live proposals
whose premises still hold — are assembled by collection into an
evaluation set that carries no scores and decides nothing (SIM-021);
the set's candidates are then weighed into explainable utility scores —
weighted factors from one central terms table, computed from the set
alone, stored nowhere (SIM-022) — and over those scores one candidate is
*decided on*: a winner under a margin-threshold switching policy, with
the decision itself recorded (SIM-023).
An agent holds up to three at once —
one primary and two secondary — each with an explicit priority, held by
the objective manager (SIM-019), which stores them and enforces the
insertion/replacement/suspension/promotion/removal rules while scoring
(SIM-022) and selection (SIM-023) stay outside it.
_Avoid_: intent, mission, task

**Utility score**:
One candidate objective's worth as evaluated: a number between 0 and 1
plus a per-factor breakdown — priority, urgency, expected benefit, risk,
time/effort and existing commitment, weighted by one central terms table
(SIM-022). A score is explainable arithmetic, never a probability: it
weighs a candidate, it neither ranks nor decides (selection is SIM-023's),
and it is stored nowhere — scores live only as returned values.
_Avoid_: rating, value, importance

**Selection decision**:
The outcome of choosing among eligible objective candidates: which one
an agent pursues or keeps, and why — one of five recorded reasons,
carrying the winner, the compared utility totals and the margin they
were measured under (SIM-023). The decision is self-contained — made
from a frozen evaluation set and score pair, it explains itself later
regardless of pool churn — and it is published as an event once made.
Switching is stickied by a margin threshold (strictly greater wins), so
similarly attractive candidates do not oscillate; the policy is
stateless: the margin derives from the terms table, never from stored
switching history. A decision is not a ranking (the set's order is not
a decision), not a score (a score weighs, a decision chooses), and not
stored switching state (none exists).
_Avoid_: ranking, score, hysteresis

### Planning

**Plan**:
A proposed sequence of actions pursuing an objective: an ordered list of
grounded steps with their costs, and the knowledge assumptions the
sequence rests on. A plan is a *proposal*, never a commitment — the
objective is the agent's durable *why*, the plan one proposed way to
pursue it, the action the concrete operation executed. Plans are managed
over time: engaged, interrupted, resumed, completed, failed and
replanned, each transition recorded — while the objective persists
independently. Plan interruption never discards the objective; a failed
plan ends only a `kTransient` objective (through its persistence policy,
never by itself); and a plan whose assumed beliefs have gone stale is
replanned, not discarded with the objective. Plans are produced by the
planner (SIM-025) as inert data and managed by the plan manager
(SIM-026); execution of a plan's steps is the executor's (SIM-027), and
the decision loop that composes planner, selection and execution into
the canonical turn is SIM-028's.
_Avoid_: layout, scheme, schedule, intention

**Decision loop**:
The per-turn composition that selects, plans, reconciles and completes —
the tenth canonical system: over each live agent in ascending token
order, selection decides what is pursued, reconciliation reads the
primary objective's plan state and acts per the reconciliation matrix
(replan, wait on the record at hand, complete), and the discard handlers
retire the plans of ended objectives (SIM-028). It is policy over
shipped surfaces, never a system above the managers: every surface it
calls — selection, planner, plan manager, objective manager, executor —
ships and is tested on its own.
_Avoid_: decision engine

**Decision diagnostics**:
The `WorldState`-owned, bounded per-agent record timeline (SIM-029):
what a decision *was*, with its candidates, scores and reasons,
queryable after the turn. The event stream stays the decision log;
diagnostics are the why-log. Write-only with respect to the simulation.
_Avoid_: decision log (the event stream's role), trace store

### Actions

**Action**:
A concrete operation an agent performs in the built environment: move,
open door, close door, wait, follow, stop — attack (SIM-044) — and,
since SIM-045, hide and search.
The triad's third member — the objective is the durable *why*, the plan
proposes the sequence, the action is the operation executed. An action
is defined once, as immutable data, and its execution is runtime
behaviour; a definition never executes anything.
_Avoid_: task, maneuver, execution

**Action definition**:
The immutable, reusable description of one action kind: its kind, the
parameter it grounds against (room, door, entity, none), its duration
and cost estimates and its interruption policy — and, by kind, its
preconditions and effects over the predicate vocabulary. Stored in the
action registry and referenced by ActionId; never runtime state.
_Avoid_: action type

**Action registry**:
The world's store of action definitions. Issues ActionIds and is the
planner's discovery surface: what actions exist, what each needs as a
parameter, what each establishes and removes. Ships with the
engine-builtin nine (SIM-044 appended the attack; SIM-045 appended the
concealment pair, hide and search); extensible by
registration.
_Avoid_: library

**Action execution**:
The running of a planned action over simulation time — the executor
(SIM-027) validates preconditions against authoritative state at step
start, runs the kind's mapped operation, tracks progress and duration,
and applies effects at the recorded resolution points. Distinct from
plan management (SIM-026 guards the sequence) and from the movement
system (which runs routes): execution is the layer that turns plan steps
into world operations, one action at a time per character.
_Avoid_: plan management (guards the sequence), movement (runs routes)

**Attack**:
A strike on a known entity in the same room (SIM-044) — the simulation's
first means of harm: a threat attacks a character through an explicit,
testable `kAttack` action. An attack is a timed, interruptible action
resolved at completion in a fixed order — authoritative re-check (the
target live, in-room, condition-resolvable), the threat definition's
attack config (damage, accuracy), a seeded hit check (the codebase's
first production RNG draw), damage through the condition module's single
write path (clamped; an attack never heals; no death — health 0 means
incapacitated), the psychology/relationship producers, the threat's
pending-withdrawal record, and the `AttackResolved` event (misses
publish too; failures ride `ActionFailed`'s closed reason). The
attacker tires (the effect table's fatigue); a hurt or tired body is
gate-refused from attacking. The vocabulary is kind-neutral, but only
threats generate attack objectives by shipped rules; character combat
is SIM-053's. An attacked character becomes afraid **and** hostile or
distrustful toward the threat (the hostility/trust deltas fire — SIM-103
widened the relationship write path's target guard to any live agent).
_Avoid_: damage (the condition movement), combat (the SIM-053 superset)

**Action instance**:
One action being run by one character — the executor's in-flight record
(action, objective, step index, start time, duration or delegation). One
instance per character at a time; it ends through completion,
interruption or failure, and every ending is a published lifecycle event
carrying a closed reason (reasoned removal — no silent cleanup).
_Avoid_: action definition (the reusable type), plan step (the ledger entry)

**Predicate**:
A proposition over the simulation that goals, preconditions and effects
are stated in — an agent is in a room, a door is passable, an agent is
known. Predicates are vocabulary, not truth: which lens evaluates one
(authoritative world state, an agent's knowledge, the agent's own
state) is the planner's decision, never the vocabulary's.
_Avoid_: fact (the knowledge domain owns that term), signal

### Concealment

**Concealment**:
An agent's binary hidden state (SIM-045): concealed or not — no levels,
no per-observer values, no randomness in the state itself. One shared
component (`ConcealmentState`), attached at spawn for both agent kinds
and never detached; kind-agnostic by construction (a symmetry ruling —
threats and characters conceal through the same state). Concealment is
**same-room concealment**: a hidden agent is excluded from same-room
vision detection (the gate lives in perception's same-room rule). SIM-048
ruled the acoustic side (D4): concealment does **not** muffle noise —
hide's acoustic teeth come from **silence** (a concealed, motionless
agent emits nothing), not from muffling; a concealed *moving* agent's
footsteps are still heard (stealth-modulated). The state
ends through exactly **three reveal paths**, each a write site in its
owning module: room-changing movement (crossing into a different room
blows cover), a landed attack (a hit reveals the victim; a miss leaves
concealment intact; the attacker's own concealment is untouched — the
stealthy strike), and a successful search discovery (the contest's
success reveals the contender beside the search's observation). The
search contest itself (the seeded roll that decides discovery) is the
action executor's resolution, not concealment's — the component is inert
data; the gate reads it, the reveal paths write it.
_Avoid_: invisibility, camouflage, stealth (the attribute)

### Acoustics

**Sound**:
An acoustic fact about a place: a position, an intensity (metres of
audibility) and a time (SIM-048). Sounds are emitted through one write
site (`emitSound` — no sound store, no system), propagate through the
built topology — distance within rooms and door-crossing penalties
consume the budget, walls block, openings attenuate — and are heard by
agents holding the hearing sense as **noise arrivals**: a listener hears a
sound iff the budget remaining on the cheapest route to them is
non-negative, scaled by the listener's sensitivity. Propagation is
instantaneous (the simulation does not model distances where the speed of
sound is a factor). Four categories ship — door, impact, footstep, voice;
the voice is a sound, not a channel: hearing a voice is a disturbance
about the sender, never the message.
_Avoid_: noise (the arrival mechanism is hearing's term)

### Perception

**Observation**:
A record that an agent's perception has detected an entity: who observed
whom, where, when, and under which capability. Observations are generated
by perception under an agent's capabilities and are the only channel
through which agents learn about the world; they grant no access to
authoritative world state. SIM-045 extends the channel by usage: a
successful search discovery publishes an observation of the same record
shape (the executor is its publisher; graded confidence — the contest's
probability — is the field's first grader), and the belief handler
installs it unchanged. SIM-047 adds message records (reason `kMessage`,
published by the share pass) and SIM-048 adds hearing records (reason
`kHearing`, published by the sound module) whose room/position are the
**sound's** — where it came from, not what was observed — and whose
`observed` may be the invalid sentinel for a sound with no detected
source.
_Avoid_: sensor reading, sighting, detection report

### Beliefs

**Knowledge**:
An agent's own record of what its perception has observed — known entities,
last-known positions and known rooms. Knowledge is per-agent belief, never
authoritative truth; every entry carries the time of the observation that
produced it and can become stale.
_Avoid_: memory, intel, awareness

**Disturbance**:
An agent's belief that something was heard at a place: a hearing
observation within the agent's retention window (SIM-041). Disturbances are
point beliefs, not entity facts — they answer "where did I hear something?",
never "what is where" (that is knowledge). The wider sense of the term — a
sound whose source was not detected — ships with SIM-048's acoustic model:
a hearing record's `observed` may be the invalid sentinel, so a
disturbance can answer "I heard something at P" with no entity behind it.
_Avoid_: clue, alarm

### Communication

**Communication**:
The two-channel exchange between agents (SIM-047): **information** — a
knowledge transfer that installs belief and never becomes an objective —
and **requests** — proposals other characters consider. Communication
never commands: the receiver's own pipeline decides what to do with what
it learns and what it is asked. Characters only in v1; same-room reach;
one silent delivery mode.
_Avoid_: signal (the acoustic model's term, SIM-048), command

**Information**:
The knowledge-transfer channel of communication (SIM-047): a gated,
per-turn share pass over nearby agents that installs belief into
receivers' **knowledge** through the single install path — the sender
recorded as source, the message time as the belief's timestamp.
Information is never an objective, never an action, and never commands
the receiver; trust shapes who speaks (the **share gate**), not how much
is believed.
_Avoid_: message (the sender's content item), objective

**Request**:
The proposal channel of communication (SIM-047): a broadcast proposal —
`kRequestHelp` only in v1 — that enters nearby receivers' objective
evaluation as a live proposal (SIM-021's collection), where consideration
is scoring, acceptance is a won **selection decision**, and refusal is a
lost comparison with a recorded reason. A request is never a command, the
requester holds no objective for it, and its lifetime is the premise
check: published once while the premise holds, swept when the premise
resolves or the requester dies, re-published on a fresh episode.
_Avoid_: order (the player-intent instruction), objective

**Share gate**:
The sender's per-recipient decision in the information channel (SIM-047):
*will this sender share this content with this receiver?* A small
data-driven predicate over the **relationship** with the receiver (a
hostility ceiling), content valence against the sender's psychology (bad
news withheld from a panicked sender), and readability — fail-closed: an
unreadable input withholds. Every evaluation is recorded in **decision
diagnostics**, shares and withholds alike.
_Avoid_: receiver-side filter (the gate is the sender's)

**Message**:
The sender's shareable content item (SIM-047): kind, sender, subject,
and the room/position the sender's belief places the subject in. An
admitted message installs into the receiver's knowledge as a belief with
the sender as source; the content kind drives the sender's gate and the
fear nudge and does not ride the belief record.
_Avoid_: observation (the perception record — the message rides the same
channel with reason `kMessage`)

**Novelty gate**:
The stateless, system-level anti-noise bound of the share pass (SIM-047):
an entity belief shares only when the receiver's belief about the
subject does not already carry the sender's content — a different room
or position (a stationary subject shares once; a moved subject re-shares
because a new position IS new information). A condition report carries
no per-receiver bound: it rides the request's publication turn, once per
need episode. It ends the re-share loop without any per-agent
communication state — a system dedup, not a decision, so its skips
record nothing.
_Avoid_: share gate (the character-level decision)

### Time

**Turn**:
One fixed simulation step: the unit in which time advances uniformly
and all agents act against the same consistent snapshot. A turn runs a
defined lifecycle of five ordered phases — snapshot preparation, time
advancement, scheduled work, the system update (every registered system,
in registration order), and event resolution — and the phases only ever
run forward: a phase that has run is not re-run. A turn is the
observation and consistency boundary, not the action boundary — an order
commits its intention within one turn, and the decision pipeline carries
it out over the turns that follow; nothing is executed turn by turn
(SIM-028).
_Avoid_: tick, frame, round
