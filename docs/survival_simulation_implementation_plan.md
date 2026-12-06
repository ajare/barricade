# Survival Simulation --- Staged Implementation Plan

**Document purpose:** Engineering roadmap expressed as
dependency-tracked implementation tickets.\
**Scope:** Core C++ simulation and game logic. Rendering, UI, audio
presentation, input devices, networking and other I/O-facing work are
intentionally excluded.\
**Source basis:** Survival Simulation Game Design Specification v0.2,
especially its architecture, data-driven design, simulation consistency,
development priorities and testing sections. The ticket breakdown adds
implementation sequencing and engineering detail to those requirements.

------------------------------------------------------------------------

## 1. How to use this plan

### 1.1 Ticket fields

Every ticket has:

-   **Difficulty:** one of `trivial`, `easy`, `medium`, `hard`.
-   **Priority:** one of `low`, `medium`, `high`.
-   **Dependencies:** tickets that must be completed before this ticket
    is considered unblocked. A ticket with no dependencies is
    immediately unblocked.
-   **Implementation:** suggested responsibilities, data structures and
    behaviour.
-   **Acceptance criteria:** observable conditions that must be met
    before the ticket is closed.

Difficulty is an estimate of implementation complexity and uncertainty,
not duration.

Priority is a **tie-breaker among currently unblocked tickets**. It is
not permission to bypass dependencies. When choosing the next ticket,
first identify all tickets whose dependencies are complete, then prefer
higher-priority tickets among that set. If priorities are equal, prefer
the ticket that most directly advances the current milestone or unblocks
the greatest amount of downstream work.

### 1.2 Dependency convention

Dependencies are expressed using ticket IDs, for example `SIM-001`.

-   A dependency is a hard prerequisite unless explicitly described as a
    soft integration relationship.
-   Tickets may be worked on in parallel when their dependencies are
    complete and they do not modify the same interface without
    coordination.
-   A milestone is complete only when its milestone-exit criteria are
    met, not merely when every ticket has been marked done.
-   Cross-cutting tickets are developed incrementally; their listed
    dependencies represent the earliest sensible point at which the work
    can be completed.

### 1.3 Architectural principles

The implementation should preserve these principles throughout the
roadmap:

1.  **Headless simulation core:** simulation logic must run without a
    renderer, UI or platform-specific I/O.
2.  **Composition over deep inheritance:** characters and threats should
    share agent infrastructure and differ through definitions,
    capabilities, senses, actions and behaviour rules.
3.  **Definitions separate from runtime state:** immutable data
    describes entity/action/objective types; mutable state describes the
    current simulation.
4.  **Systems own behaviour:** state is held in model objects; systems
    implement reusable simulation rules.
5.  **Authoritative world versus agent knowledge:** AI decisions use
    information available to the agent, not omniscient world state.
6.  **Objectives, plans and actions are distinct:** an objective
    describes what an agent wants to achieve, a plan describes a
    proposed sequence, and actions are concrete operations.
7.  **Data-driven content:** scenario content, character traits, action
    definitions, threat capabilities and environmental properties should
    be data-driven wherever practical.
8.  **Determinism and explainability:** the same initial conditions,
    inputs and random seed should be reproducible; decisions should be
    diagnosable.
9.  **Consistent decision snapshots:** agents should evaluate decisions
    against a consistent snapshot so processing order does not grant
    unfair information advantages.
10. **Test systems independently:** each system should have focused
    tests as well as integrated scenario tests.

------------------------------------------------------------------------

## 2. Milestone summary

  -----------------------------------------------------------------------
  Milestone         Focus             Intended result   Exit gate
  ----------------- ----------------- ----------------- -----------------
  M0                Architecture and  A headless,       SIM-007
                    foundations       deterministic,    
                                      testable          
                                      simulation        
                                      framework         

  M1                Core simulation   Characters        SIM-016
                                      navigate          
                                      connected rooms   
                                      in response to    
                                      high-level        
                                      movement          
                                      instructions      

  M2                Objectives and    Characters        SIM-029
                    decision-making   interpret orders, 
                                      select            
                                      objectives, plan  
                                      and execute       
                                      actions           

  M3                Attributes and    Characters        SIM-038
                    psychology        exhibit different 
                                      capabilities,     
                                      temperaments and  
                                      fear responses    

  M4                Threat AI         Threats perceive, SIM-046
                                      investigate,      
                                      pursue, hide and  
                                      attack            
                                      independently     

  M5                Social and        Communication,    SIM-058
                    environmental     cooperation and   
                    systems           environmental     
                                      interactions      
                                      create complex    
                                      encounters        

  M6                Scenario          Multiple          SIM-064
                    framework         scenarios reuse   
                                      the same          
                                      simulation        
                                      framework         
  -----------------------------------------------------------------------

### Recommended first playable prototype

Complete M0 and M1 before adding sophisticated AI or content. The first
prototype should contain approximately ten connected rooms, three
characters, doors, basic perception and independent character knowledge.
The player should be able to issue a movement instruction and observe
characters finding and following routes as simulation time advances.

Do not add threats, fear, inventory, relationships or complex planning
to this first prototype. Validate the world, movement, time and
knowledge foundations first.

------------------------------------------------------------------------

# 3. Tickets

## M0 --- Architecture and foundations

**Goal:** Establish the technical foundation without committing
prematurely to detailed gameplay behaviour.

**Milestone deliverable:** A simulation can be constructed, advanced and
inspected through automated tests, with reproducible time and random
behaviour.

### SIM-001 --- Establish core identifiers and types

-   **Difficulty:** trivial
-   **Priority:** high
-   **Dependencies:** None

**Purpose:** Establish common value types used across modules and
prevent accidental mixing of identifiers.

**Implementation details:** - Define strongly typed identifiers such as
`EntityId`, `CharacterId`, `ThreatId`, `RoomId`, `ObjectiveId` and
`ActionId`. - Define common scalar types, time/duration types,
positions, directions and basic geometry types needed by the
simulation. - Define shared enums and result/status types only where
they are genuinely cross-module concepts. - Keep the types independent
of rendering, UI and platform APIs. - Prefer explicit conversions and
well-defined invalid/null identifier semantics.

**Acceptance criteria:** - An identifier from one domain cannot be
accidentally passed where another identifier type is expected. - Common
types can be included by all core modules without circular
dependencies. - Core types have unit tests for validity, comparison,
hashing and conversion behaviour where applicable.

### SIM-002 --- Implement entity registry

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-001

**Purpose:** Provide stable identity and lookup for runtime entities.

**Implementation details:** - Implement an `EntityRegistry` responsible
for entity identity, registration, lookup and destruction. - Decide and
document whether IDs are monotonically allocated, generational handles
or another stable scheme. - Provide validity checks and safe handling of
stale IDs. - Keep entity identity separate from entity-specific state
storage. - Define lifecycle events or hooks needed by later systems,
without making the registry responsible for gameplay behaviour.

**Acceptance criteria:** - Entities can be registered, retrieved and
destroyed. - Invalid and stale IDs are detected safely. - An ID cannot
silently refer to a different entity after destruction and reuse. -
Registry operations have unit tests.

### SIM-003 --- Establish simulation state

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-001, SIM-002

**Purpose:** Define the authoritative owner and access boundary for
simulation state.

**Implementation details:** - Implement `WorldState` as the root
container for authoritative simulation state. - Establish ownership
boundaries for the entity registry, environment, world objects and
simulation time. - Define read and write access patterns for systems;
avoid unrestricted global mutable access where practical. - Support
construction of a world from test data. - Keep the model independent of
UI and rendering representations.

**Acceptance criteria:** - Every authoritative state category has a
clear owner. - Systems can access required state without owning it. - A
test world can be constructed programmatically. - There are no circular
module dependencies.

### SIM-004 --- Implement simulation clock and scheduler

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-003

**Purpose:** Provide predictable time advancement and a defined system
update lifecycle.

**Implementation details:** - Implement simulation time and duration
types. - Implement a scheduler that invokes registered simulation
systems in an explicit order. - Support scheduled events for work that
should occur at a future simulation time. - Define the update phases,
including state snapshot preparation, system updates and event
resolution. - Start with a simple fixed-step or explicitly advanced
simulation clock; defer final real-time pacing decisions until gameplay
requirements are clearer.

**Acceptance criteria:** - Simulation time advances predictably. -
System update ordering is explicit and testable. - Scheduled events
execute at the intended simulation time. - Tests demonstrate repeatable
update sequences.

### SIM-005 --- Implement event system

-   **Difficulty:** medium
-   **Priority:** medium
-   **Dependencies:** SIM-001, SIM-004

**Purpose:** Allow systems to communicate important state changes
without direct dependencies on one another.

**Implementation details:** - Implement typed event publication and
subscription. - Define an event-processing point in the simulation
lifecycle. - Add initial event types such as `EntityCreated`,
`EntityDestroyed`, `CharacterMoved`, `CharacterEnteredRoom`,
`ActionStarted`, `ActionCompleted` and `ThreatDetected`. - Decide
whether events are processed immediately, queued until a phase boundary,
or both; prefer queued resolution for gameplay interactions requiring
consistent snapshots. - Define event lifetime and ordering rules.

**Acceptance criteria:** - Systems can publish and subscribe to events
without direct references to each other. - Event ordering is
deterministic. - Event handlers cannot accidentally cause unbounded
recursive event dispatch. - Event processing is covered by tests.

### SIM-006 --- Implement deterministic random number generation

-   **Difficulty:** easy
-   **Priority:** high
-   **Dependencies:** SIM-001, SIM-003

**Purpose:** Make simulation variation reproducible and diagnosable.

**Implementation details:** - Provide a seeded random-number service. -
Support separate random streams or stable per-system/per-agent streams
where needed so unrelated execution-order changes do not unnecessarily
alter all random outcomes. - Make random services explicit dependencies
of systems that need them. - Record the seed as part of simulation setup
and diagnostics. - Avoid hidden use of global random functions.

**Acceptance criteria:** - The same seed and sequence of random requests
produces the same results. - Systems do not depend on uncontrolled
global randomness. - Tests can reproduce a random sequence from its
seed.

### SIM-007 --- Establish automated simulation test harness

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-003, SIM-004, SIM-005, SIM-006

**Purpose:** Make all subsequent development testable without a renderer
or external I/O.

**Implementation details:** - Provide helpers to construct a test world,
spawn entities, advance simulation time and inspect state. - Support
deterministic seed selection. - Capture events and, as later systems are
added, decisions and plans. - Add fixtures for small worlds and
repeatable simulation runs. - Establish conventions for unit tests,
system tests and integrated scenario tests.

**Acceptance criteria:** - Tests can create and advance a simulation
without rendering or external services. - A test can inspect relevant
world and agent state. - A failing test provides enough information to
reproduce the failure. - At least one smoke test constructs and advances
an empty world.

**M0 exit criteria:** - The core can run headlessly. - Time and system
ordering are deterministic. - Randomness is seedable. - Events can be
observed. - Automated tests can construct and advance a simulation.

------------------------------------------------------------------------

## M1 --- Core simulation

**Goal:** Demonstrate characters moving through an environment in
response to high-level player instructions.

**Milestone deliverable:** Multiple characters navigate connected rooms,
obey basic movement instructions and maintain independent knowledge of
what they have perceived.

### SIM-008 --- Implement room definitions

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-001, SIM-003

**Purpose:** Represent the building or environment as connected spaces.

**Implementation details:** - Define immutable `RoomDefinition` data and
runtime room identity/state where needed. - Support room IDs,
properties, dimensions or spatial boundaries, and connectivity. -
Represent disconnected areas naturally. - Avoid embedding navigation
algorithms in room objects. - Provide queries for room existence and
connected exits.

**Acceptance criteria:** - Rooms can be created and connected. -
Disconnected regions are representable. - Room connectivity can be
queried deterministically. - Room data can be constructed in tests.

### SIM-009 --- Implement world objects and doors

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-008, SIM-003

**Purpose:** Introduce objects that affect connectivity and movement.

**Implementation details:** - Define a base `WorldObject` representation
and object identity. - Implement `DoorState`, including connected spaces
and open/closed state. - Define passability queries separately from door
mutation. - Provide operations to open and close doors; later these
operations will be exposed as actions. - Ensure room connections and
door state cannot disagree silently.

**Acceptance criteria:** - Doors connect the intended rooms or spaces. -
Closed doors prevent traversal. - Door state can be changed through
simulation operations. - Passability queries reflect current door state.

### SIM-010 --- Implement character runtime state

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-002, SIM-003, SIM-008

**Purpose:** Establish the initial runtime representation of characters.

**Implementation details:** - Implement shared `AgentState` identity and
location fields, with `CharacterState` as the character-specific
composition/extension. - Store current position and room association. -
Reference an immutable character definition rather than copying
definition data into mutable state. - Add only the minimal physical
state required for movement at this stage. - Keep character behaviour in
systems rather than methods that directly run the simulation.

**Acceptance criteria:** - Characters can be spawned into a valid
room/position. - Character location can be queried and updated through
controlled operations. - Character definitions and runtime state are
separate. - Invalid location assignments are rejected.

### SIM-011 --- Implement navigation graph

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-008, SIM-009

**Purpose:** Find routes through the room network.

**Implementation details:** - Build or query a graph of traversable room
connections. - Implement an initial shortest-path algorithm appropriate
to the graph. - Account for closed doors and other impassable
connections. - Return a path result that distinguishes success, no route
and invalid endpoints. - Keep pathfinding separate from movement
execution and AI preference evaluation.

**Acceptance criteria:** - A route is found between connected rooms when
one exists. - Disconnected rooms return no route. - Closed doors are
respected. - Path results can be validated and tested against known
graphs.

### SIM-012 --- Implement movement system

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-010, SIM-011, SIM-004

**Purpose:** Move characters along valid routes over simulation time.

**Implementation details:** - Implement `MovementSystem` with explicit
movement state and progress. - Represent movement as a time-consuming
operation. - Track the current path segment and destination. - Detect
arrival and invalidated paths. - Support interruption and
cancellation. - Do not let the movement system choose character goals;
it executes movement requested by an action or other authorised
simulation operation.

**Acceptance criteria:** - Characters move between rooms over simulation
time. - Movement cannot pass through impassable objects. - Movement can
be interrupted. - Arrival and path invalidation are reported reliably.

### SIM-013 --- Implement basic perception

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-010, SIM-008, SIM-003

**Purpose:** Establish a non-omniscient observation pipeline.

**Implementation details:** - Implement the first `PerceptionSystem` and
basic vision checks. - Begin with same-room detection and simple
visibility/range rules. - Generate `Observation` records rather than
directly giving the agent unrestricted world state. - Include observer,
observed entity, observation time and confidence/quality fields where
useful. - Keep detection rules separate from knowledge storage.

**Acceptance criteria:** - Characters detect entities only when basic
perception rules allow it. - Detection produces observations. -
Perception does not automatically share information with other
characters. - Tests verify both successful and unsuccessful detection.

### SIM-014 --- Implement character knowledge base

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-013, SIM-010

**Purpose:** Give every character an independent record of what they
have observed.

**Implementation details:** - Implement `KnowledgeBase` and initial
`Observation` storage. - Track known room information, known entities
and last-known positions. - Update knowledge from observations, not
direct world-state inspection. - Establish timestamps and a basic method
for ageing or invalidating stale information. - Keep the distinction
between authoritative world truth and an agent's knowledge explicit.

**Acceptance criteria:** - Characters maintain independent knowledge. -
Observations update only the observing character's knowledge. -
Characters do not automatically know about undetected entities. -
Last-known positions can become stale without changing authoritative
entity positions.

### SIM-015 --- Implement basic player movement orders

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-012, SIM-014

**Purpose:** Provide the first high-level instruction path from player
intent to character movement.

**Implementation details:** - Define `PlayerOrder` and a basic
`OrderInterpreter`. - Support move-to-room, follow-character and
stay-in-current-room instructions. - Translate orders into movement
intentions without prescribing low-level path steps. - Validate targets
and report unreachable destinations. - Keep the order model extensible
for later objective-based interpretation.

**Acceptance criteria:** - Orders can be assigned to individual
characters. - A move order results in route selection and movement. -
Follow and stay orders have clear basic semantics. - Invalid or
unreachable destinations are handled explicitly.

### SIM-016 --- Implement basic turn and time resolution

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-004, SIM-012, SIM-013, SIM-014, SIM-015

**Purpose:** Integrate movement, perception and instruction execution
under consistent simulation timing.

**Implementation details:** - Define the update sequence for movement,
observation generation, knowledge updates and event resolution. -
Prepare a consistent decision/observation snapshot before processing
agents where applicable. - Ensure one character's update order does not
grant another character unfair access to newly generated information. -
Keep the initial update model simple and documented. - Add integrated
tests for several characters moving simultaneously.

**Acceptance criteria:** - Multiple characters can move and perceive in
one simulation. - Characters are evaluated against a consistent
snapshot. - Processing order does not create unintended information
advantages. - The same setup and inputs produce reproducible outcomes.

**M1 exit criteria:** - A small multi-room environment can be
constructed. - Characters can move through it using pathfinding. - Doors
affect traversal. - Basic perception updates independent character
knowledge. - Player-issued movement instructions work. - Time advances
consistently.

------------------------------------------------------------------------

## M2 --- Objectives and decision-making

**Goal:** Characters interpret player instructions, generate personal
objectives and independently determine how to achieve them.

**Milestone deliverable:** A character can receive a high-level order,
select an objective, plan a sequence of actions, execute it and recover
sensibly from interruptions.

### SIM-017 --- Implement objective definitions

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-001, SIM-010

**Purpose:** Define the reusable types of goals agents can pursue.

**Implementation details:** - Define `ObjectiveDefinition`, objective
type and source. - Represent target requirements, priority/urgency
defaults and persistence policy. - Include player-directed and
internally generated objective sources. - Keep definitions immutable and
separate from active objective instances. - Start with move-to-location,
follow, stay, investigate and avoid-area objective types.

**Acceptance criteria:** - Objectives are represented independently of
actions. - Objectives can originate from player orders or internal
generation. - Definitions are data-driven. - Objective types can be
extended without changing the objective manager's core lifecycle.

### SIM-018 --- Implement objective instances and lifecycle

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-017

**Purpose:** Represent the changing runtime state of an agent's goals.

**Implementation details:** - Implement `ObjectiveInstance` and statuses
such as active, suspended, completed and abandoned. - Track target,
progress and relevant runtime context. - Define start, suspend, resume,
complete and abandon transitions. - Specify how target destruction,
target movement or changed conditions affect validity. - Preserve an
objective when its current plan is interrupted, unless the objective
itself is no longer valid.

**Acceptance criteria:** - Objective lifecycle transitions are explicit
and tested. - Temporary interruption does not automatically destroy an
objective. - Invalid objectives can be identified and ended
appropriately. - Objective state is independent of plan and action
state.

### SIM-019 --- Implement objective manager

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-018, SIM-010

**Purpose:** Manage an agent's active intentions and their relative
importance.

**Implementation details:** - Implement `ObjectiveManager`. - Initially
support one primary objective and up to two secondary objectives. -
Define insertion, replacement, suspension and removal rules. - Keep
objective storage separate from the logic that scores candidates. -
Provide queries for current and eligible objectives.

**Acceptance criteria:** - Agents can hold a primary and secondary
objectives. - Objective priorities are explicit. - Replacing one
objective does not corrupt unrelated objectives. - Manager behaviour is
deterministic and tested.

### SIM-020 --- Implement personal objective generation

-   **Difficulty:** hard
-   **Priority:** medium
-   **Dependencies:** SIM-017, SIM-019, SIM-014

**Purpose:** Allow characters to develop intentions independently of
direct player commands.

**Implementation details:** - Generate initial personal objectives such
as remain with group, seek a safe location, avoid a known danger,
investigate a known disturbance and address an immediate personal
need. - Base generation on the agent's current state and knowledge, not
omniscient world state. - Define how generated objectives are
deduplicated and how often candidate generation runs. - Keep generation
rules modular and data-driven where practical. - Do not yet implement
sophisticated social reasoning.

**Acceptance criteria:** - Characters can generate objectives without
player intervention. - Generated objectives use only available knowledge
and state. - Duplicate or contradictory candidates are handled
predictably. - Personal objectives can compete with player-directed
objectives.

### SIM-021 --- Implement objective candidate generation

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-019, SIM-020

**Purpose:** Build the set of objectives eligible for evaluation.

**Implementation details:** - Implement `ObjectiveCandidateGenerator`. -
Collect active objectives and newly generated candidates. - Identify
objectives whose targets or assumptions have become invalid. - Filter
candidates that cannot currently be pursued. - Keep candidate generation
separate from utility scoring.

**Acceptance criteria:** - Candidate generation and scoring are separate
responsibilities. - Candidates are based on agent knowledge and state. -
Invalid candidates are excluded or explicitly marked. - Candidate
generation can be tested independently.

### SIM-022 --- Implement utility evaluation

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-021, SIM-017

**Purpose:** Score objectives using consistent, inspectable factors.

**Implementation details:** - Implement `UtilityEvaluator`. - Initially
evaluate priority, urgency, expected benefit, risk, time/effort and
existing commitment. - Return both a score and a breakdown of
contributing factors. - Keep evaluation terms centralised and
configurable. - Avoid treating attributes as direct success
probabilities; later attribute modifiers should influence the relevant
factors.

**Acceptance criteria:** - Each candidate receives an explainable
utility score. - Evaluation factors can be tested independently. - The
same inputs produce the same score. - The evaluator does not inspect
information outside the decision context.

### SIM-023 --- Implement decision selection

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-022, SIM-019

**Purpose:** Select which objective the agent should pursue.

**Implementation details:** - Implement `DecisionSelector`. - Compare
candidate scores and select the best eligible objective. - Add
commitment/hysteresis so similarly attractive objectives do not cause
constant switching. - Define thresholds for replacing an existing
primary objective. - Record the selected objective and the reason for
switching or remaining committed.

**Acceptance criteria:** - Agents do not oscillate between similarly
scored objectives. - A sufficiently important new objective can replace
an existing one. - Objective switching is explainable. - Selection is
deterministic for the same decision context.

### SIM-024 --- Implement action definitions and registry

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-001, SIM-009, SIM-012

**Purpose:** Define the concrete operations available to planners.

**Implementation details:** - Implement immutable `ActionDefinition` and
`ActionRegistry`. - Define preconditions, effects, duration/cost
estimates, resource requirements and interruption policy. - Register
initial actions: move, open door, close door, wait, follow and stop. -
Separate declarative action data from specialised execution handlers
where complex behaviour requires code. - Make action capabilities
discoverable by the planner.

**Acceptance criteria:** - Actions are independent of objectives. -
Definitions can be registered and queried. - Preconditions and effects
have a consistent representation. - Action execution details are not
embedded in objective definitions.

### SIM-025 --- Implement GOAP planner

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-024, SIM-021, SIM-014, SIM-011

**Purpose:** Find a feasible sequence of actions that satisfies an
objective.

**Implementation details:** - Implement `GOAPPlanner` using world-state
predicates, goal conditions, action preconditions and effects. - Search
action sequences and evaluate plan cost. - Provide explicit planning
context containing only relevant agent knowledge and physical
constraints. - Return success, no-plan and invalid-context results
distinctly. - Keep the planner independent of action execution.

**Acceptance criteria:** - The planner finds a sequence for simple
reachable objectives. - Impossible objectives produce a clear no-plan
result. - Planning respects known constraints and does not use
omniscient information. - Planning results are deterministic for the
same context.

### SIM-026 --- Implement plan management

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-025, SIM-018

**Purpose:** Manage a plan over time while preserving the objective that
motivated it.

**Implementation details:** - Implement `Plan`, current action index and
`PlanManager`. - Associate every plan with an objective. - Track
validity and assumptions. - Support interruption, resumption, completion
and replanning. - Distinguish a failed plan from an abandoned objective.

**Acceptance criteria:** - A plan is associated with an objective. -
Plan interruption does not automatically discard the objective. -
Invalid plans are reconsidered. - Valid plans are not repeatedly
discarded without a meaningful reason.

### SIM-027 --- Implement action execution

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-024, SIM-026, SIM-004

**Purpose:** Execute planned actions over simulation time.

**Implementation details:** - Implement `ActionExecutor` and
`ActionSystem`. - Validate preconditions at action start. - Track action
progress and duration. - Apply effects at the defined resolution
point. - Support interruption, cancellation and failure. - Emit action
lifecycle events.

**Acceptance criteria:** - Actions execute over simulation time. -
Preconditions are checked before execution. - Effects are applied at the
specified point. - Actions can be interrupted by changing
circumstances. - Action lifecycle transitions are tested.

### SIM-028 --- Integrate objective, planning and action systems

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-015, SIM-023, SIM-025, SIM-026, SIM-027

**Purpose:** Connect the complete agent decision pipeline.

**Implementation details:** - Integrate order interpretation, objective
management, candidate generation, utility evaluation, selection,
planning, plan management and action execution. - Ensure the order
interpreter creates or modifies intentions rather than prescribing a
sequence of low-level actions. - Define when agents reconsider
decisions. - Ensure failed plans return useful information to objective
management. - Add an end-to-end test for a multi-step order such as
moving through a closed door to a destination room.

**Acceptance criteria:** - A character receives a high-level order. -
The character selects an objective. - A feasible plan is generated. -
Actions execute and change the world. - The objective completes or is
appropriately interrupted. - The character can recover from a failed or
invalidated plan.

### SIM-029 --- Implement decision diagnostics

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-022, SIM-023, SIM-025, SIM-027

**Purpose:** Make character behaviour understandable and debugging
practical.

**Implementation details:** - Record candidate objectives and utility
scores. - Record the selected objective and rejected alternatives. -
Record planning failures and relevant constraints. - Record action
interruption and failure reasons. - Provide structured diagnostic data
rather than relying only on free-form strings.

**Acceptance criteria:** - An unexpected decision can be traced through
candidate generation, evaluation and selection. - Planning failures
identify relevant missing conditions or constraints. - Action
interruption reasons are recorded. - Diagnostics can be asserted in
automated tests.

**M2 exit criteria:** - Characters can interpret high-level
instructions. - Personal objectives can be generated. - Objective
selection is utility-based and stable. - GOAP produces feasible action
sequences. - Actions execute over time. - Objectives persist
appropriately through plan interruption. - Decisions and failures are
diagnosable.

------------------------------------------------------------------------

## M3 --- Character attributes and psychology

**Goal:** Make characters recognisably different through capabilities,
personality and current emotional state.

**Milestone deliverable:** Characters with different attributes and
temperaments respond differently to comparable situations; fear and
group influence modify behaviour without becoming arbitrary commands.

### SIM-030 --- Implement character attributes

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-010, SIM-017

**Purpose:** Represent enduring capabilities that influence performance
and evaluation.

**Implementation details:** - Implement `AttributeSet` with the seven
core attributes: bravery, intelligence, awareness, strength, agility,
stealth and leadership. - Use the specification's 0--100 range. - Treat
values as relative capabilities, not direct probabilities. - Provide
centralised attribute access and evaluation helpers. - Keep attribute
definitions separate from character runtime state where appropriate.

**Acceptance criteria:** - All seven attributes are represented. -
Attributes are separate from skills, personality, psychology and
physical condition. - Attribute values are validated. - Systems can
query attributes without duplicating calculation rules.

### SIM-031 --- Implement personality definitions

-   **Difficulty:** medium
-   **Priority:** medium
-   **Dependencies:** SIM-010, SIM-030

**Purpose:** Represent behavioural tendencies separately from
capability.

**Implementation details:** - Implement `PersonalityDefinition`. -
Define data-driven traits and their behavioural tendencies. - Include
initial dimensions such as risk preference, sociability, caution and
emotional tendencies as appropriate to the design. - Keep personality
influence probabilistic or evaluative rather than hard-coded commands. -
Do not conflate bravery with leadership or sociability.

**Acceptance criteria:** - Personality is separate from attributes. -
Personality influences preferences rather than dictating fixed
actions. - Definitions are data-driven. - Personality effects can be
tested independently.

### SIM-032 --- Implement physical condition

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-010, SIM-024

**Purpose:** Represent current bodily condition and physical
limitations.

**Implementation details:** - Implement `PhysicalCondition`. - Include
health, fatigue and injury-related capability limitations. - Define how
condition affects action feasibility and costs. - Provide controlled
operations for condition changes. - Keep the model extensible for later
detailed injury and medical systems.

**Acceptance criteria:** - Physical condition is independent of
attributes. - Physical limitations can make actions infeasible or more
costly. - Actions can modify physical condition through defined
effects. - Condition changes are tested.

### SIM-033 --- Implement individual fear system

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-030, SIM-031, SIM-032, SIM-014

**Purpose:** Model fear as a changing psychological state that responds
to perceived danger.

**Implementation details:** - Implement `PsychologyState` and
`FearSystem`. - Track current fear and its changes over time. - Define
fear accumulation from perceived threats and relevant observations. -
Define recovery when danger subsides. - Use bravery to modify fear
response and resistance, without turning bravery into immunity. - Expose
fear as an input to decision evaluation rather than directly forcing an
action.

**Acceptance criteria:** - Fear responds to perceived danger. - Fear can
recover over time. - Bravery modifies fear responses. - Fear influences
objective evaluation. - Fear behaviour is reproducible and testable.

### SIM-034 --- Implement group fear influence

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-033, SIM-030, SIM-010

**Purpose:** Allow nearby characters to influence one another's
emotional state.

**Implementation details:** - Implement `GroupPsychologySystem`. -
Determine which agents are close enough to influence one another. -
Model fear propagation and reassurance. - Allow brave characters to
reduce fear in others. - Define influence strength, decay and update
ordering. - Keep this system distinct from leadership and
relationship-based cooperation.

**Acceptance criteria:** - Fear can spread between nearby characters. -
Brave characters can reassure others. - Proximity affects influence. -
Group influence does not imply automatic obedience. - Update order does
not produce unintended cascading advantages.

### SIM-035 --- Implement relationships and trust

-   **Difficulty:** hard
-   **Priority:** medium
-   **Dependencies:** SIM-010, SIM-031

**Purpose:** Represent directed social relationships between individual
characters.

**Implementation details:** - Implement `Relationship` and
`RelationshipMap`. - Support friendship, trust, loyalty, hostility and
dependency as separate dimensions. - Allow A's relationship toward B to
differ from B's relationship toward A. - Define event-driven or
system-driven relationship changes. - Provide queries for later social
and cooperation systems.

**Acceptance criteria:** - Relationships are individual and potentially
asymmetric. - Relationship dimensions are independent. - Relationships
can change through simulation events. - Relationship data can be queried
without coupling to AI implementation.

### SIM-036 --- Implement attribute modifiers in decision-making

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-030, SIM-022, SIM-025, SIM-013

**Purpose:** Connect each attribute to the system responsible for its
effects.

**Implementation details:** - Awareness modifies perception and
detection calculations. - Bravery modifies fear response and risk
evaluation. - Intelligence modifies planning/problem-solving quality,
not specialised skill success. - Strength modifies physical action
feasibility and exertion. - Agility modifies movement and evasion. -
Stealth modifies noise and visibility calculations. - Leadership
modifies social influence and coordination. - Use shared evaluation
functions rather than scattered unrelated bonuses.

**Acceptance criteria:** - Each attribute influences its intended
domain. - Effects are implemented in the responsible systems. -
Attribute calculations are centralised and testable. - No attribute
becomes a universal performance bonus.

### SIM-037 --- Implement psychological decision modifiers

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-033, SIM-034, SIM-035, SIM-023, SIM-032

**Purpose:** Integrate emotional, social and physical state into
decisions.

**Implementation details:** - Add fear, relevant personality tendencies,
relationships and physical condition to the decision context. - Define
how fear changes risk evaluation and willingness to pursue objectives. -
Allow social context to affect decisions without guaranteeing
compliance. - Ensure physical limitations influence plan feasibility. -
Record the relevant factors in decision diagnostics.

**Acceptance criteria:** - Frightened characters can become reluctant to
pursue dangerous objectives. - Brave characters tolerate greater risk
without becoming reckless. - Personality and relationships influence
decisions in distinguishable ways. - Physical limitations are
respected. - Behaviour remains explainable.

### SIM-038 --- Implement character differentiation test scenarios

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-036, SIM-037, SIM-029

**Purpose:** Verify that character differences are visible and balanced.

**Implementation details:** - Create repeatable scenarios comparing
brave and timid characters approaching danger. - Compare intelligent and
less intelligent characters solving planning problems. - Compare
observant and less observant characters detecting information. - Compare
strong and less strong characters performing demanding actions. -
Compare leadership effects on group behaviour. - Run multiple seeds
where randomness is involved and examine distributions as well as
individual outcomes.

**Acceptance criteria:** - Attribute differences produce recognisable
behavioural differences. - High bravery increases risk tolerance without
making characters reckless. - Intelligence improves problem-solving
without granting automatic specialist competence. - Leadership
influences others without guaranteeing obedience. - No attribute makes a
character universally superior.

**M3 exit criteria:** - Seven core attributes are implemented and used
consistently. - Personality is separate from capability. - Physical
condition affects feasibility. - Fear and group fear influence
decisions. - Relationships and trust are represented. - Repeatable tests
demonstrate meaningful character differentiation.

------------------------------------------------------------------------

## M4 --- Threat AI

**Goal:** Introduce autonomous threats that perceive the world, maintain
their own knowledge and pursue objectives independently.

**Milestone deliverable:** A complete survival encounter in which
characters and threats act independently using shared simulation
infrastructure.

### SIM-039 --- Implement threat definitions and runtime state

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-010, SIM-030

**Purpose:** Add threats without duplicating the agent architecture.

**Implementation details:** - Implement `ThreatDefinition` and
`ThreatState`. - Reuse shared agent identity, location, knowledge and
decision infrastructure. - Define threat-specific capabilities,
attributes, senses and behaviour configuration. - Keep immutable threat
definitions separate from mutable threat state. - Avoid one hard-coded
subclass per monster archetype.

**Acceptance criteria:** - Threats use shared agent infrastructure. -
Different threat types can be configured through data. - Threat-specific
capabilities are represented explicitly. - Character and threat state
can coexist in the same world.

### SIM-040 --- Implement threat perception

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-039, SIM-013

**Purpose:** Allow threats to detect characters according to their own
senses.

**Implementation details:** - Reuse perception interfaces. - Support
vision, hearing hooks, detection range and target recognition. - Allow
threat definitions to configure sensory capabilities. - Produce
observations with time and confidence. - Keep detection distinct from
target selection and pursuit.

**Acceptance criteria:** - Threats detect characters according to their
capabilities. - Detection is not omniscient. - Different threat types
can have different sensory capabilities. - Observations are available to
threat knowledge systems.

### SIM-041 --- Implement threat knowledge

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-040, SIM-014

**Purpose:** Give threats independent and potentially incomplete
information.

**Implementation details:** - Give each threat a `KnowledgeBase`. -
Track detected characters, last-known positions and heard
disturbances. - Support stale information and uncertainty. - Allow
threats to investigate remembered locations after losing a target. - Do
not expose authoritative character locations directly to threat AI.

**Acceptance criteria:** - Threats can lose track of characters. -
Threats can investigate last-known positions. - Threats cannot act on
information they have not acquired. - Knowledge updates are testable
independently.

### SIM-042 --- Implement threat objective generation

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-039, SIM-041, SIM-020

**Purpose:** Give threats their own goals using the shared objective
framework.

**Implementation details:** - Add initial objectives: investigate
disturbance, approach detected character, pursue target, search
last-known location, guard location, hide and retreat. - Define
threat-specific candidate-generation rules. - Base objective generation
on threat definition, current state and threat knowledge. - Reuse
objective lifecycle and utility evaluation where possible. - Keep
threat-specific preferences configurable.

**Acceptance criteria:** - Threats generate objectives independently. -
Objectives use the shared objective architecture. - Objective generation
respects threat knowledge. - Different threat definitions can produce
different objective candidates.

### SIM-043 --- Implement threat planning and movement

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-042, SIM-025, SIM-012

**Purpose:** Allow threats to plan and execute pursuit, search and other
movement.

**Implementation details:** - Define threat-specific actions using the
common action model. - Reuse navigation and movement systems. - Support
pursuit, search, guarding, hiding and retreat where supported by
capabilities. - Replan when a target is lost or a route becomes
invalid. - Ensure threats obey the same physical world constraints as
characters.

**Acceptance criteria:** - Threats plan and execute movement
independently. - Threats can change plans when circumstances change. -
Threat movement respects doors, paths and other world constraints. -
Threats can search a last-known location.

### SIM-044 --- Implement attacks

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-043, SIM-032, SIM-024

**Purpose:** Allow threats to harm characters through explicit, testable
actions.

**Implementation details:** - Define attack action data, preconditions,
range/position requirements and resolution rules. - Implement attack
resolution and damage application. - Support duration, interruption and
relevant costs. - Keep attack capabilities configurable by threat
definition. - Record attack outcomes and relevant causes.

**Acceptance criteria:** - Threats can attack characters when conditions
are satisfied. - Attacks require appropriate range and state. - Damage
modifies physical condition. - Attack resolution is deterministic given
the same inputs and random seed. - Invalid attacks fail with an
explainable reason.

### SIM-045 --- Implement hiding and detection interactions

-   **Difficulty:** hard
-   **Priority:** medium
-   **Dependencies:** SIM-040, SIM-043, SIM-036

**Purpose:** Support concealment and searching as a contest between
agent capabilities and perception.

**Implementation details:** - Define concealment state and relevant
environmental modifiers. - Implement hiding actions and search
behaviour. - Apply stealth to concealment/noise and awareness to
detection. - Use perception rules rather than direct target visibility
checks in AI. - Ensure a threat may fail to find a hidden character even
when the simulation knows their location.

**Acceptance criteria:** - Characters can hide. - Threats can search for
hidden characters. - Stealth and awareness affect detection. - Threats
do not automatically know hidden character positions. - Detection
outcomes can be explained.

### SIM-046 --- Implement complete survival encounter

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-044, SIM-045, SIM-038

**Purpose:** Validate the complete character-versus-threat simulation
loop.

**Implementation details:** - Construct an automated encounter with
several characters, one threat, connected rooms and doors. - Give
characters different attributes and a player-issued movement order. -
Allow perception, fear, planning, pursuit, attacks and escape/hiding to
interact. - Capture a full diagnostic trace. - Run repeatable seeds and
include both successful and failed escape outcomes where appropriate.

**Acceptance criteria:** - Characters and threats act independently. -
Characters can detect and respond to threats. - Threats can investigate,
pursue and attack. - Characters can escape or hide. - The encounter can
be reproduced from its seed and initial conditions.

**M4 exit criteria:** - Threats share the agent architecture. - Threat
perception and knowledge are non-omniscient. - Threat objectives and
planning work. - Attacks and hiding/detection work. - A complete
encounter runs reproducibly.

------------------------------------------------------------------------

## M5 --- Social and environmental systems

**Goal:** Create complex encounters in which communication, cooperation,
physical condition and environmental systems interact.

**Milestone deliverable:** Several agents can communicate, cooperate and
manipulate their environment while sound, light, equipment and hazards
influence outcomes.

### SIM-047 --- Implement communication system

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-014, SIM-005, SIM-010

**Purpose:** Make communication a simulation mechanic with range and
consequences.

**Implementation details:** - Implement `CommunicationSystem`. -
Represent messages/signals and their sender, intended recipients,
content category, delivery mode and time. - Support speaking, shouting
and whispering initially; radios/intercoms can be added through the same
interface later. - Deliver information only to agents that can receive
the signal. - Generate sound events for audible communication modes. -
Keep message content/knowledge transfer separate from sound detection.

**Acceptance criteria:** - Characters can transmit information. -
Information is not automatically shared with all characters. - Speaking
modes have different transmission characteristics. - Audible
communication can create detectable signals. - Delivery and knowledge
updates are testable.

### SIM-048 --- Implement sound propagation

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-008, SIM-009, SIM-005, SIM-013

**Purpose:** Model how sounds travel through the environment and can be
detected.

**Implementation details:** - Implement `SoundSystem` and sound event
definitions. - Calculate attenuation by distance and connected spaces. -
Account for doors and walls using the available environmental
topology. - Deliver sound observations to agents with appropriate
hearing capability. - Keep sound propagation separate from the decision
to investigate a sound. - Support configurable sound intensity and event
categories.

**Acceptance criteria:** - Sounds propagate through connected spaces. -
Doors and structures affect attenuation. - Agents detect sounds
according to hearing rules. - Sound events can attract threats through
their objective-generation rules. - Propagation is deterministic for
fixed inputs.

### SIM-049 --- Implement cooperation

-   **Difficulty:** hard
-   **Priority:** medium
-   **Dependencies:** SIM-035, SIM-037, SIM-047, SIM-019

**Purpose:** Allow characters to assist each other without requiring
direct player control of every action.

**Implementation details:** - Add cooperative objective generation and
shared task representations where required. - Support assistance, group
movement and helping injured characters as initial cases. - Use
relationships, trust, fear and physical capability when evaluating
cooperation. - Define how agents request, accept, refuse or abandon
cooperative tasks. - Preserve individual agency; group membership must
not imply automatic compliance.

**Acceptance criteria:** - Characters can cooperate without explicit
control of every action. - Cooperation is influenced by relationships
and circumstances. - Characters can refuse or fail to cooperate for
explainable reasons. - Cooperative task state remains consistent when a
participant is interrupted.

### SIM-050 --- Implement group cohesion

-   **Difficulty:** hard
-   **Priority:** medium
-   **Dependencies:** SIM-035, SIM-034, SIM-049, SIM-030

**Purpose:** Model group cohesion as an emergent result of social and
emotional conditions.

**Implementation details:** - Calculate cohesion from relationships,
trust, shared experiences, fear, leadership, recent conflicts and
physical proximity. - Keep cohesion as a derived or maintained
group-level value with clear update rules. - Allow cohesion to influence
cooperation and emotional stability. - Keep leadership distinct from
bravery. - Avoid using cohesion as a universal multiplier that overrides
individual decisions.

**Acceptance criteria:** - Cohesion reflects underlying social state. -
Cohesion influences cooperation and emotional stability. - Leadership
and bravery remain distinct. - Group cohesion does not guarantee
obedience.

### SIM-051 --- Implement injuries and medical interactions

-   **Difficulty:** hard
-   **Priority:** medium
-   **Dependencies:** SIM-032, SIM-024, SIM-027

**Purpose:** Expand physical condition into an actionable injury and
treatment system.

**Implementation details:** - Define data-driven injury types, severity
and effects. - Model injury impact on movement, action feasibility and
exertion. - Add medical actions with appropriate preconditions,
resources and durations. - Support treatment and recovery. - Keep injury
definitions separate from per-character injury state.

**Acceptance criteria:** - Injuries affect physical capabilities. -
Characters can treat injuries through actions. - Treatment requires
appropriate conditions/resources. - Injury state influences planning and
decision-making.

### SIM-052 --- Implement inventory and equipment

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-010, SIM-024, SIM-027

**Purpose:** Represent items and resource possession as simulation
state.

**Implementation details:** - Implement immutable `ItemDefinition` and
runtime `Inventory`. - Support item quantities, properties,
capacity/weight constraints where required, transfer and equipment
state. - Allow actions to require, consume or produce items. - Keep
inventory mutation within controlled simulation operations. - Avoid
embedding item-specific rules in generic agent code.

**Acceptance criteria:** - Characters can carry items. - Actions can
require or consume items. - Inventory constraints are enforced. - Item
definitions are data-driven. - Item transfers are atomic and tested.

### SIM-053 --- Implement weapon system

-   **Difficulty:** medium
-   **Priority:** medium
-   **Dependencies:** SIM-052, SIM-044, SIM-024

**Purpose:** Add weapons as configurable equipment and action
capabilities.

**Implementation details:** - Define weapon data, capabilities,
ammunition/resource requirements and handling constraints. - Connect
equipped weapons to available attack actions. - Support ammunition
consumption and reload requirements where relevant. - Keep weapon
definitions separate from attack resolution. - Allow threats and
characters to have different weapon capabilities.

**Acceptance criteria:** - Weapons can be carried and equipped. - Weapon
capabilities influence available actions. - Ammunition and resource
constraints are respected. - Weapon behaviour is data-driven.

### SIM-054 --- Implement lighting system

-   **Difficulty:** hard
-   **Priority:** medium
-   **Dependencies:** SIM-008, SIM-013, SIM-036

**Purpose:** Make illumination affect perception and detection.

**Implementation details:** - Represent light sources and room/area
illumination as simulation state. - Support light source activation and
deactivation. - Calculate visibility modifiers for perception queries. -
Provide a clear interface for environmental geometry/occlusion inputs,
without implementing rendering. - Keep visual presentation outside the
simulation core.

**Acceptance criteria:** - Areas can have different illumination
levels. - Light sources can be switched on and off through simulation
operations. - Lighting affects perception/detection. - Lighting
calculations can be tested without rendering.

### SIM-055 --- Implement environmental interactions

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-009, SIM-024, SIM-027

**Purpose:** Provide a reusable interaction model for doors, machinery
and other world objects.

**Implementation details:** - Define object capabilities and available
interactions. - Implement reusable interaction preconditions, durations,
costs and effects. - Support doors, windows, machinery, switches and
generic scenario objects. - Route interactions through the action
system. - Ensure object state changes update authoritative world state
and emit relevant events.

**Acceptance criteria:** - Environmental objects expose explicit
capabilities and interaction rules. - Characters interact through
actions. - Object state changes are reflected in authoritative world
state. - Interactions can be interrupted where appropriate. - New
interactable object types can be added without changing unrelated
systems.

### SIM-056 --- Implement barricades

-   **Difficulty:** medium
-   **Priority:** medium
-   **Dependencies:** SIM-055, SIM-011, SIM-024

**Purpose:** Allow agents to alter traversal and defensive properties of
the environment.

**Implementation details:** - Define barricade types, construction
requirements and structural properties. - Implement construction,
removal and destruction operations as actions. - Make barricade state
affect navigation/passability. - Define how threats interact with
barricades according to their capabilities. - Emit events when
barricades are created, damaged or removed.

**Acceptance criteria:** - Characters can construct barricades. -
Barricades affect navigation and access. - Threats interact with
barricades according to capabilities. - Barricade state is represented
in authoritative world state.

### SIM-057 --- Implement security systems and environmental hazards

-   **Difficulty:** hard
-   **Priority:** medium
-   **Dependencies:** SIM-005, SIM-003, SIM-013, SIM-055

**Purpose:** Add autonomous environmental systems that detect events and
affect agents.

**Implementation details:** - Define security system state and detection
rules. - Support alarm generation and event reporting. - Define
data-driven hazards, exposure conditions and effects. - Apply hazard
effects through simulation systems rather than direct agent-specific
code. - Allow environmental systems to operate independently of
character AI.

**Acceptance criteria:** - Environmental systems can generate simulation
events. - Hazards can affect characters and threats. - Security systems
can detect and report relevant events. - Environmental logic does not
require direct dependencies on character decision-making.

### SIM-058 --- Implement integrated encounter tests

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-047, SIM-048, SIM-049, SIM-050, SIM-051,
    SIM-052, SIM-054, SIM-055, SIM-056, SIM-057

**Purpose:** Verify that the expanded systems interact correctly.

**Implementation details:** - Create repeatable scenarios combining
communication, sound, lighting, threat detection, fear, relationships,
injuries, inventory and environmental interactions. - Include situations
where a character warns others, creates noise, attracts a threat,
barricades a route or helps an injured companion. - Capture decision
traces and event histories. - Test both expected outcomes and
failure/interruption cases.

**Acceptance criteria:** - Systems interact through defined interfaces
and events. - Integrated tests demonstrate emergent interactions rather
than scripted outcomes. - Unexpected behaviour can be traced. - Tests
are repeatable from recorded initial state and seed.

**M5 exit criteria:** - Agents communicate with realistic delivery
constraints. - Sound propagates through the environment. - Cooperation
and cohesion emerge from individual state. - Injuries, inventory and
weapons work through actions. - Lighting affects perception. -
Environmental objects and hazards participate in simulation.

------------------------------------------------------------------------

## M6 --- Scenario framework

**Goal:** Demonstrate that different scenarios can reuse the same
simulation framework.

**Milestone deliverable:** At least two substantially different
scenarios can be initialised, simulated and evaluated using the same
core systems.

### SIM-059 --- Implement scenario definitions

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-003, SIM-008, SIM-039

**Purpose:** Define scenario content independently of simulation
implementation.

**Implementation details:** - Implement `ScenarioDefinition` and
scenario metadata. - Describe environment configuration, starting
conditions, available entities and scenario-specific rules. - Reference
reusable room, object, character and threat definitions. - Keep scenario
content data-driven wherever practical. - Avoid embedding
scenario-specific assumptions in core systems.

**Acceptance criteria:** - Scenarios are represented independently of
the simulation engine. - A scenario can specify its initial world
configuration. - Scenario data can be validated before initialisation. -
Multiple scenarios can use the same underlying systems.

### SIM-060 --- Implement scenario initialisation

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-059, SIM-010, SIM-039, SIM-052

**Purpose:** Construct a complete simulation from a scenario definition.

**Implementation details:** - Build rooms and connections. - Create and
place world objects. - Spawn characters and threats. - Assign initial
knowledge, relationships, inventories and other runtime state. -
Validate references and placement constraints. - Make initialisation
deterministic and report invalid scenario data clearly.

**Acceptance criteria:** - A scenario can construct a complete initial
simulation state. - Initialisation is repeatable. - Invalid references
or placements are reported. - Different scenarios reuse the same
initialisation pipeline.

### SIM-061 --- Implement scenario objectives

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-059, SIM-018, SIM-003

**Purpose:** Define scenario-level completion and failure conditions
independently of individual agent objectives.

**Implementation details:** - Implement scenario objectives, completion
conditions, optional objectives and failure conditions. - Evaluate
conditions against authoritative simulation state and scenario-defined
knowledge rules as appropriate. - Keep scenario-level goals distinct
from individual character objectives. - Support multiple simultaneous
conditions and explicit outcome precedence.

**Acceptance criteria:** - Scenarios can define victory and failure
conditions. - Conditions can be evaluated from simulation state. -
Scenario objectives are distinct from character objectives. -
Completion/failure evaluation is deterministic and testable.

### SIM-062 --- Implement scenario-specific systems

-   **Difficulty:** hard
-   **Priority:** medium
-   **Dependencies:** SIM-059, SIM-004, SIM-005

**Purpose:** Allow unusual scenario rules without contaminating core
systems.

**Implementation details:** - Define a registration/extension mechanism
for scenario-specific simulation systems and rules. - Support special
environmental hazards, unusual machinery and unique scenario
conditions. - Define system lifecycle and update ordering. - Restrict
extensions to documented simulation interfaces. - Ensure scenario
extensions can be enabled or disabled by scenario configuration.

**Acceptance criteria:** - Scenario-specific functionality can be added
without modifying unrelated core systems. - Extensions use established
simulation interfaces. - Update ordering remains explicit. - Extension
behaviour is testable independently.

### SIM-063 --- Implement multiple threat types

-   **Difficulty:** medium
-   **Priority:** medium
-   **Dependencies:** SIM-039, SIM-042, SIM-043, SIM-045

**Purpose:** Demonstrate that the threat architecture supports
meaningfully different archetypes.

**Implementation details:** - Create several data-driven threat
definitions with different senses, capabilities and objective
preferences. - Example archetypes: slow persistent pursuer, threat that
avoids light, sound-investigating threat and hiding/ambush threat. -
Reuse common perception, knowledge, objective, planning and action
infrastructure. - Add specialised behaviour only where a capability or
rule genuinely differs.

**Acceptance criteria:** - Threat types behave differently in repeatable
tests. - Shared systems are reused. - New threat definitions do not
require duplicating the full AI architecture. - Behavioural differences
are explainable through configuration and capabilities.

### SIM-064 --- Implement scenario regression suite

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-060, SIM-061, SIM-062, SIM-063, SIM-058

**Purpose:** Protect simulation behaviour as scenarios and content
expand.

**Implementation details:** - Build a suite of automated scenario
runs. - Record scenario version, initial conditions, seed and player
inputs. - Capture key events, outcomes and diagnostic traces. - Add
assertions for important invariants and expected scenario outcomes. -
Avoid brittle tests that depend on incidental internal update ordering
unless that ordering is part of the contract.

**Acceptance criteria:** - Every supported scenario can be run
automatically. - Important events and outcomes can be inspected. -
Regression tests detect changes to established behaviour. - Runs can be
reproduced from recorded scenario data, seed and inputs.

**M6 exit criteria:** - Scenario definitions and initialisation are
data-driven. - Scenario-level objectives and outcomes work. -
Scenario-specific extensions are supported. - Multiple threat types
reuse the shared architecture. - At least two distinct scenarios pass
the regression suite.

------------------------------------------------------------------------

# 4. Cross-cutting engineering tickets

These tickets support quality and maintainability across milestones.
They should be implemented incrementally rather than postponed until all
gameplay systems are complete.

### SIM-065 --- Implement simulation replay

-   **Difficulty:** hard
-   **Priority:** high
-   **Dependencies:** SIM-006, SIM-007, SIM-016

**Purpose:** Reproduce a simulation run from its initial state and
recorded inputs.

**Implementation details:** - Record the initial random seed and
scenario/setup identifier. - Record player orders and other external
simulation inputs in order. - Define a replay format that is independent
of rendering and UI. - Reconstruct and replay the simulation from the
recorded inputs. - Extend the replay record as new systems introduce
relevant inputs. - Document any remaining nondeterministic sources.

**Acceptance criteria:** - A problematic encounter can be reproduced. -
Replay produces the same decisions, events and outcomes for
deterministic runs. - Replay data identifies the scenario/setup and
seed. - A regression test verifies replay consistency.

### SIM-066 --- Implement decision explanation model

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-022, SIM-023, SIM-025, SIM-027

**Purpose:** Provide structured explanations for agent behaviour.

**Implementation details:** - Define `DecisionExplanation` and
supporting evaluation records. - Capture selected objective, candidate
evaluations, important factors and summary. - Include references to
relevant knowledge, constraints and psychological modifiers where
available. - Record planning failure and action interruption
explanations. - Keep structured data separate from any later UI wording
or presentation.

**Acceptance criteria:** - Objective selection can be explained from
structured data. - Planning failures identify relevant missing
conditions or constraints. - Action interruption reasons are
available. - Explanations can be inspected and asserted in automated
tests.

### SIM-067 --- Implement simulation performance profiling

-   **Difficulty:** medium
-   **Priority:** medium
-   **Dependencies:** SIM-007, SIM-016

**Purpose:** Identify expensive systems before premature optimisation.

**Implementation details:** - Measure per-system execution time. -
Measure agent decision-making, pathfinding, perception and event
processing costs. - Support profiling representative repeatable
scenarios. - Record agent counts and relevant workload sizes alongside
timings. - Establish baselines and compare future changes against them.

**Acceptance criteria:** - Expensive systems can be identified. -
Performance can be measured with repeatable scenarios. - Profiling can
be enabled without changing simulation behaviour. - Results include
enough workload context to be useful.

### SIM-068 --- Implement simulation invariant checks

-   **Difficulty:** medium
-   **Priority:** high
-   **Dependencies:** SIM-003, SIM-007, SIM-018, SIM-026, SIM-027

**Purpose:** Detect invalid state close to the point where it is
introduced.

**Implementation details:** - Add development-time validation for
invalid character locations, references to destroyed entities, plans
referencing nonexistent objectives, actions running without valid
preconditions and invalid inventory quantities. - Define invariant
checks per subsystem. - Run checks at useful simulation phase boundaries
and optionally after relevant mutations. - Make failures identify the
entity/system and violated condition. - Allow checks to be disabled or
reduced in performance-sensitive builds.

**Acceptance criteria:** - Invalid state is detected close to its
origin. - Diagnostics identify the violated invariant. - Checks can be
enabled during development and automated testing. - Tests deliberately
create invalid states and verify detection.

------------------------------------------------------------------------

# 5. Dependency map and scheduling guidance

## 5.1 High-level dependency flow

``` text
M0: Foundations
  SIM-001 -> SIM-002 -> SIM-003 -> SIM-004
       |          |         |        |
       |          |         +------ SIM-005
       |          +---------------- SIM-006
       +--------------------------- SIM-007
                                      |
M1: Core simulation                   |
  SIM-008 -> SIM-009 -> SIM-011       |
      |          |         |          |
      +------ SIM-010 -> SIM-012      |
                  |         |         |
             SIM-013 -> SIM-014       |
                           |          |
                       SIM-015 -> SIM-016
                                      |
M2: Objectives and decisions
  SIM-017 -> SIM-018 -> SIM-019 -> SIM-020 -> SIM-021
                                  SIM-021 -> SIM-022 -> SIM-023
  SIM-024 -> SIM-025 -> SIM-026 -> SIM-027
                       \_____________________/
                                  |
                              SIM-028 -> SIM-029

M3: Attributes and psychology
  SIM-030 -> SIM-031
     |          |
     +------ SIM-032
     |          |
  SIM-033 -> SIM-034
     |          |
  SIM-035      SIM-036 -> SIM-037 -> SIM-038

M4: Threat AI
  SIM-039 -> SIM-040 -> SIM-041 -> SIM-042 -> SIM-043 -> SIM-044
                |                                      |
                +---------------- SIM-045 -------------+
                                                       |
                                                   SIM-046

M5: Social and environmental
  SIM-047      SIM-048
      \          /
       SIM-049 -> SIM-050
  SIM-051  SIM-052 -> SIM-053
  SIM-054  SIM-055 -> SIM-056
                  \-> SIM-057
  All M5 system tickets -> SIM-058

M6: Scenario framework
  SIM-059 -> SIM-060
      |  \-> SIM-061
      |  \-> SIM-062
  SIM-039/SIM-042/SIM-043/SIM-045 -> SIM-063
  SIM-058/SIM-060/SIM-061/SIM-062/SIM-063 -> SIM-064
```

The diagram is a navigation aid; the explicit dependency list on each
ticket is authoritative.

## 5.2 Choosing the next ticket

Use this scheduling procedure:

1.  Mark completed tickets.
2.  Identify all tickets whose dependencies are all complete.
3.  From those unblocked tickets, select the highest priority (`high`
    before `medium` before `low`).
4.  If multiple tickets share the same priority, prefer:
    -   tickets on the active milestone's critical path;
    -   tickets that unblock the most downstream work;
    -   tickets that reduce architectural uncertainty;
    -   then lower difficulty, where the above considerations are equal.
5.  Do not start a dependent ticket merely because it appears more
    interesting or has a higher priority.

Priority is deliberately not a substitute for dependency order. For
example, a high-priority ticket that depends on an unfinished hard
ticket remains blocked.

## 5.3 Parallel work

Parallelise work where interfaces are stable:

-   M0: core identifiers, event model and test harness can be developed
    in parallel after their prerequisites.
-   M1: room topology and character state can be developed in parallel;
    movement waits for both navigation and character state.
-   M2: objective lifecycle and action definitions can be developed in
    parallel; planner integration waits for their contracts.
-   M3: attributes, personality and physical condition can be developed
    in parallel after the basic character model.
-   M4: threat definitions and perception integration can proceed in
    parallel once shared agent/perception interfaces are stable.
-   M5: communication, sound, inventory and lighting can be separate
    workstreams, provided their event and environment interfaces are
    agreed.
-   M6: scenario definitions and scenario objective definitions can
    proceed in parallel; initialisation and regression integration
    follow.

Avoid parallel edits to shared interfaces without first agreeing the
interface contract.

------------------------------------------------------------------------

# 6. Suggested development sequence

The following is a practical order, not a requirement to work serially
when independent tickets are available.

  ---------------------------------------------------------------------------
  Order                   Work                    Reason
  ----------------------- ----------------------- ---------------------------
  1                       SIM-001 to SIM-007      Establish testable
                                                  foundations

  2                       SIM-008 to SIM-016      Prove world, movement,
                                                  perception and basic orders

  3                       SIM-017 to SIM-029      Build the defining
                                                  objective/planning/action
                                                  loop

  4                       SIM-030 to SIM-038      Make character behaviour
                                                  individual and
                                                  psychologically meaningful

  5                       SIM-039 to SIM-046      Add autonomous threats and
                                                  validate survival
                                                  encounters

  6                       SIM-047 to SIM-058      Add social and
                                                  environmental complexity

  7                       SIM-059 to SIM-064      Demonstrate reusable
                                                  scenarios

  Ongoing                 SIM-065 to SIM-068      Replay, explanation,
                                                  profiling and invariants
  ---------------------------------------------------------------------------

## 6.1 Do not overbuild early milestones

The first prototype should prove a small number of behaviours reliably.
Resist adding content before the simulation foundations are validated.

In particular: - Do not implement multiple threat archetypes before one
complete threat encounter works. - Do not implement elaborate
personality models before the basic objective/decision pipeline works. -
Do not implement sophisticated group behaviour before individual fear
and relationships are testable. - Do not build scenario-specific
mechanics directly into core systems. - Do not optimise based on
assumptions; use the profiling ticket and representative workloads.

## 6.2 Definition of done for all tickets

Unless a ticket specifies otherwise, a ticket is complete when:

-   Its public interfaces and ownership responsibilities are documented.
-   Its core behaviour is covered by automated tests.
-   Invalid inputs and failure paths are handled explicitly.
-   It does not introduce a dependency on rendering, UI or
    platform-specific I/O.
-   It respects the separation between definitions and runtime state.
-   It does not give AI access to information outside its decision
    context.
-   Its events and state changes follow the simulation update rules.
-   Relevant diagnostics are available for non-obvious decisions or
    failures.

------------------------------------------------------------------------

# 7. Scope boundaries and deferred design questions

The specification identifies several design questions that should remain
open until a prototype provides evidence:

1.  **Turn duration:** fixed game-time turns versus variable time
    advancement.
2.  **Action resolution:** fixed internal time steps, event-driven
    resolution or a hybrid.
3.  **Player information:** how much tactical information is available
    beyond individual character knowledge.
4.  **Character progression:** whether attributes change during a
    scenario or only psychological and physical states change.

The early architecture should avoid making these choices unnecessarily
difficult to change. M0 and M1 should establish a simple, documented
timing model; more detailed decisions can be made after movement and
action execution have been tested.

------------------------------------------------------------------------

# 8. Ticket count

  Group                                       Tickets
  ----------------------------------------- ---------
  M0 --- Architecture and foundations               7
  M1 --- Core simulation                            9
  M2 --- Objectives and decision-making            13
  M3 --- Attributes and psychology                  9
  M4 --- Threat AI                                  8
  M5 --- Social and environmental systems          12
  M6 --- Scenario framework                         6
  Cross-cutting engineering                         4
  **Total**                                    **68**
