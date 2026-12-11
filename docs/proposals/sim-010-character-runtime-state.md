# Implementation Proposal — SIM-010: Implement character runtime state

| | |
|---|---|
| **Ticket** | [#10 — SIM-010](https://github.com/ajare/barricade/issues/10) |
| **Milestone** | M1 — Core simulation |
| **Status** | Implemented. See docs/systems/characters.md. |
| **Depends on** | SIM-002 (#2, entity registry) ✅, SIM-003 (#3, world state) ✅, SIM-008 (#8, room definitions) ✅ |
| **Blocks** | #12, #13, #14, #17, #19, #30, #31, #32, #34, #35, #39, #47, #52, #60 |

## 1. Scope

Ticket purpose, verbatim:

> Establish the initial runtime representation of characters.

Ticket implementation details, verbatim:

> - Implement shared `AgentState` identity and location fields, with `CharacterState` as the character-specific composition/extension.
> - Store current position and room association.
> - Reference an immutable character definition rather than copying definition data into mutable state.
> - Add only the minimal physical state required for movement at this stage.
> - Keep character behaviour in systems rather than methods that directly run the simulation.

Acceptance criteria, verbatim:

> - Characters can be spawned into a valid room/position.
> - Character location can be queried and updated through controlled operations.
> - Character definitions and runtime state are separate.
> - Invalid location assignments are rejected.

### 1.1 Requirement mapping

| Acceptance criterion | Where it lands |
|---|---|
| Characters can be spawned into a valid room/position | `spawnCharacter(world, defId, room, pos, out)` validates definition, room and position *before* minting the entity, then creates identity via `EntityRegistry::create()` and attaches `CharacterState` (§3.5) |
| Character location can be queried and updated through controlled operations | `setLocation` is the only mutation path; `findCharacter`/`findAgent` are the read paths (§3.6, §3.7). No raw component mutation is offered |
| Character definitions and runtime state are separate | `CharacterDefinition` is immutable and lives only in the `AgentCatalog`; runtime state stores an `AgentDefinitionId` **by value** — never definition data, never a pointer into the catalog (§3.2, §3.3) |
| Invalid location assignments are rejected | Unknown room, unknown definition, and any position not **strictly inside** the room ring are `kFailure` with no state change (§3.5, §3.6) |

### 1.2 Deviations from the ticket text

- **"Shared `AgentState` identity … fields" — identity is not a field.** The
  entity token minted by `EntityRegistry` *is* the shared identity mechanism;
  storing an `EntityId` inside `AgentState` would create a second source of
  truth that could drift from the registry. The component is attached *to*
  the entity, so identity is implicit and structurally consistent.
- **No `AgentDefinition` base type.** The ticket names only
  `CharacterDefinition`-style content; SIM-039 will add `ThreatDefinition`.
  The agent-level generality lives in the shared **id domain**
  (`AgentDefinitionId`), the shared **store** (`AgentCatalog`) and the shared
  **component** (`AgentState`) — not in a definition base class, which would
  contradict the plan's "composition over deep inheritance" principle (§1.3)
  and the codebase's no-inheritance precedent (`RoomDefinition` has no base).
  A composed-in shared header can be extracted in SIM-039 with two concrete
  types in hand.
- **The catalog is agent-level, the definition type is character-level.**
  `AgentCatalog` stores `std::variant<CharacterDefinition, …>` so SIM-039
  adds `ThreatDefinition` to the variant without renaming ids, components or
  tests ("add threats without duplicating the agent architecture", SIM-039).

### 1.3 Out of scope

- Movement progress, path segments, arrival/interruption — SIM-012's
  `MovementSystem` owns those; `AgentState` carries no movement flags.
- Goals, objectives, knowledge, perception — SIM-013/014/017+.
- Attributes, personality, physical condition content — SIM-030/031/032 fill
  `CharacterProperties`; SIM-010 ships it empty.
- Threats — SIM-039.
- Location-change events on the bus. `EntityCreated`/`EntityDestroyed` already
  fire via `WorldState`'s lifecycle bridge; a `CharacterMoved` event is not
  required by this ticket and waits for a consumer (likely SIM-012/016).
- Door/room mutation effects on existing characters (e.g. a room being removed
  under an agent) — the blueprint is immutable once compiled in this
  milestone; revisit if editability arrives.

## 2. Ground rules inherited

From SIM-001…SIM-009, unchanged:

- `Status` (`kOk` / `kFailure`) with out-parameters for *operations*;
  read-only queries return values or null pointers.
- Determinism: every backing store is ordered (`std::map` keyed by id);
  iteration follows key order; no hash order, no pointer values.
- Validate-before-mutate: failed operations change nothing and fire no
  callbacks (precedent: `EntityRegistry::destroy`, `Environment::compile`).
- Fail-safe defaults: unknown/stale/foreign tokens answer null/`kFailure`,
  never throw and never UB (precedent: registry validity semantics).
- Systems own behaviour: state types are inert data; operations are free
  functions taking `WorldState&` (SIM-003 access contract).
- `Vec2` is world-space, metres, float precision (SIM-001 review decision).

## 3. Design

### 3.1 Two stores, two lifecycles

| | `AgentCatalog` (definitions) | entt registry (instances) |
|---|---|---|
| Holds | immutable authored definitions | runtime identity + components |
| Key | `AgentDefinitionId` (new, from 1) | `EntityId` token (entt generational handle) |
| Lifecycle | outlives all instances; append-only this milestone | per spawn/destroy |
| In entt? | **no** — SIM-002 scope rule: only characters, threats and world objects are entities | yes |
| Mutability | immutable once added | mutable via controlled operations only |

The only bridge between the two is the `AgentDefinitionId` stored **by value**
inside the component. No pointer into the catalog is stored, so component
lifetime is independent of catalog internals and entt pools stay trivially
copyable.

### 3.2 `AgentDefinitionId` — new id domain (`ids.hpp`)

```cpp
struct AgentDefinitionTag {};
using AgentDefinitionId = Id<AgentDefinitionTag>;
```

- **No upcast trait to `EntityTag`.** A definition id is not an entity id;
  the type system prevents the mix-up at compile time (same discipline as
  `RoomId` staying unrelated to entt).
- Issued by `AgentCatalog` from 1, never the invalid sentinel (precedent:
  `Blueprint`'s `RoomId` issuance).

### 3.3 Definitions: `CharacterProperties`, `CharacterDefinition`, `AgentCatalog`

```cpp
/// Deliberately empty placeholder — named home for M2/M3 content
/// (SIM-030 attributes, SIM-031 personality, …) without changing the
/// definition's shape. Precedent: RoomProperties.
struct CharacterProperties {};

/// Immutable definition of a character type. Plain value: no tryCreate
/// (nothing to validate yet — a name and an empty struct cannot be
/// invalid), copyable, no identity, no behaviour.
struct CharacterDefinition {
  std::string name;        ///< diagnostic label; never identity, duplicates allowed
  CharacterProperties properties;
};

class AgentCatalog {
public:
  /// Append a definition; issues the next AgentDefinitionId.
  template <typename Def>
  Status add(Def def, AgentDefinitionId &out);

  /// The definition, or nullptr on unknown id or type mismatch.
  template <typename Def>
  const Def *get(AgentDefinitionId id) const noexcept;

  /// True iff the id resolves to a stored definition of any type.
  bool has(AgentDefinitionId id) const noexcept;

private:
  std::map<AgentDefinitionId,
           std::variant<CharacterDefinition>> defs_;
};
```

Design notes:

- **Variant storage** keeps the sum type-safe: a `CharacterState` holding
  `AgentDefinitionId(7)` can only be read back as `CharacterDefinition` via
  `get<CharacterDefinition>`; asking for another type returns null rather
  than misinterpreting fields. In SIM-010 the variant has one alternative —
  SIM-039 adds `ThreatDefinition` with a one-line change.
- **`name` describes the type, not the instance** ("Guard"), because two
  spawned characters share one definition id. Per-instance naming, if ever
  needed, is a separate concern.
- **No `tryCreate` validation factory** (unlike `RoomDefinition`, whose ring
  can be geometrically invalid). Revisit when `CharacterProperties` grows
  validated content — e.g. SIM-030's 0–100 attribute range is exactly the
  kind of rule that would justify it.

### 3.4 State: `AgentState`, `CharacterState` (entt components)

```cpp
/// Shared by every agent: characters now, threats from SIM-039.
struct AgentState {
  RoomId room;      ///< room the agent currently occupies
  Vec2  position;   ///< world-space location inside that room (strict interior)
};

/// Character-specific runtime state (M1: the definition reference).
struct CharacterState {
  AgentDefinitionId definition;  ///< reference into the AgentCatalog; immutable for life
  AgentState        agent;       ///< composition, not inheritance
};
```

- **Position is global world-space**, not room-local. The environment is one
  shared coordinate plane (adjacent rooms reference the same walls; doors are
  authored against ring geometry; `pointInPolygon` tests positions against
  ring vertices). No per-room frame exists anywhere, and cross-room movement
  (SIM-012), perception distances (SIM-013) and geometry queries all need one
  space. Room association is the *semantic* layer over the same space:
  navigation and same-room perception are room-granular (SIM-011/013), exact
  location is coordinate-granular.
- **The invariant** `pointInPolygon(position, room.vertices())` holds at all
  times, enforced by every write path (§3.5, §3.6). `room` and `position`
  update atomically or not at all.
- **`CharacterState` is the character-specific extension** the ticket asks
  for: in M1 it adds exactly the definition reference. SIM-039 composes a
  parallel `ThreatState` beside it — shared agent infrastructure, no
  duplication, no inheritance.
- Components are attached to registry entities through the documented
  `enttRegistry()` seam (SIM-002); identity never routes through it.

### 3.5 Spawn: `spawnCharacter` — validate first, then create

Free function (system-side behaviour, not a `WorldState` method — SIM-003
access contract; `WorldState` stays a data container):

```cpp
Status spawnCharacter(WorldState &world,
                      AgentDefinitionId definition,
                      RoomId room,
                      const Vec2 &position,
                      CharacterId &out);
```

Sequence:

1. **Validate (reads only; nothing mutated yet):**
   - `world.catalog().get<CharacterDefinition>(definition)` → null ⇒ `kFailure`;
   - `world.blueprint().hasRoom(room)` → false ⇒ `kFailure`;
   - `pointInPolygon(position, world.blueprint().room(room)->vertices())`
     → false ⇒ `kFailure` (strict-interior semantics: on a wall, on a vertex
     or outside is rejected — consistent with `pointInPolygon`'s documented
     semantics and `RoomDefinition`'s validate-once invariant, which spawn
     checks are documented to trust).
2. **Create identity:** `world.entities().create()` mints the entity and
   token; fires `EntityCreated` via the lifecycle bridge.
3. **Attach state:** `world.entities().enttRegistry().emplace<CharacterState>(
   entity, CharacterState{definition, {room, position}})`.
4. `out = CharacterId(token)` — explicit construction (the `EntityId →
   CharacterId` direction does not compile implicitly; the raw values are
   identical).

**Validate-before-create means a failed spawn never mints an entity**: no
rollback, no orphan `EntityCreated` events, no leaked slots. Non-finite
coordinates (`NaN`/`inf`) are rejected by the same containment test (SIM-009
hardening precedent in `rooms.md`).

### 3.6 Location update: `setLocation` — the only mutation path

```cpp
Status setLocation(WorldState &world,
                   CharacterId id,
                   RoomId room,
                   const Vec2 &position);
```

- Validates exactly as spawn step 1 (definition is irrelevant here); the
  component must exist and the token must be live, else `kFailure`.
- On success, `agent.room` and `agent.position` are replaced **atomically**;
  on failure, nothing changes.
- `definition` is never rewritable: an agent's kind does not change
  mid-simulation. No API exposes it for mutation.
- SIM-012's movement system must move agents through this operation (or
  uphold the same invariant itself) — noted here so the obligation is on
  record for that ticket.

### 3.7 Queries: read-only, fail-safe

```cpp
const CharacterState *findCharacter(const WorldState &world, CharacterId id);
const AgentState      *findAgent(const WorldState &world, EntityId id);
```

- Null for invalid, stale, foreign or garbage tokens and for live entities
  without the component — same safety posture as `EntityRegistry::valid`.
  After `destroy`, the component is gone and queries answer null; no dangling.
- `findAgent` serves cross-kind queries (SIM-013 perception iterates
  characters *and* threats through the shared `AgentState`); `findCharacter`
  is the character-typed read.
- Convenience `roomOf`/`positionOf` wrappers are trivial and may be added if
  tests want them; not committed API surface yet.

### 3.8 Ownership wiring

`WorldState` gains one member and accessors, following the existing pattern
(`blueprint()`, `environment()`, …):

```cpp
AgentCatalog &catalog() noexcept;
const AgentCatalog &catalog() const noexcept;
```

Declaration order places `catalog_` before any future consumer; the catalog
holds no references back to the world, so there is no lifecycle coupling.

### 3.9 Guarantees

- **Definition/runtime separation is structural:** state stores an id by
  value; definition data is unreachable for mutation through any API.
- **No silent disagreement:** `room` and `position` change only together,
  only through validating operations; the containment invariant holds after
  every successful operation.
- **Determinism:** catalog is `std::map`-ordered; spawn returns
  caller-provided output; no randomness, no iteration-order dependence.
- **Forward compatibility:** SIM-039 adds `ThreatDefinition` to the variant,
  `ThreatState` beside `CharacterState`, `spawnThreat` beside
  `spawnCharacter` — all sharing this id domain, catalog and `AgentState`.

## 4. Files

| File | Change |
|---|---|
| `include/barricade/core/ids.hpp` | add `AgentDefinitionTag` / `AgentDefinitionId` (no upcast trait) |
| `include/barricade/world/character.hpp`, `src/world/character.cpp` | new — `CharacterProperties`, `CharacterDefinition`, `AgentCatalog`, `AgentState`, `CharacterState`, `spawnCharacter`, `setLocation`, `findCharacter`, `findAgent` |
| `include/barricade/world/world_state.hpp`, `src/world/world_state.cpp` | hold `AgentCatalog catalog_`; add `catalog()` accessors |
| `CMakeLists.txt` | add `src/world/character.cpp` |
| `tests/test_characters.cpp` | new — tag `[character]` |
| `tests/CMakeLists.txt` | register `test_characters.cpp` |
| `docs/systems/characters.md` | new system doc (doors.md template) |
| `CONTEXT.md` | add `Character` / `Agent` domain terms (done with this proposal) |

## 5. Resolved questions

| Question | Resolution |
|---|---|
| Where do definitions live? | `AgentCatalog`, owned by `WorldState` — the character-side analogue of `Blueprint` for rooms. Rejected: definitions passed by reference from an external scenario layer (no stable ownership; fails the separation criterion). |
| One catalog or per-kind catalogs? | One agent-level catalog with variant storage; per-kind stores sharing an id counter would lose the single lookup surface and force a rename in SIM-039. |
| `AgentDefinition` base type? | No — generalisation lives in the id domain, the catalog and `AgentState`. Revisit extraction in SIM-039 with two concrete types. |
| Definition reference in state: id, pointer or copy? | Id by value. Copy is forbidden by the ticket; pointer couples component lifetime to catalog internals and breaks trivial copyability. |
| Identity as a component field? | No — the entity token is the identity; a stored copy could drift. |
| Component attachment: entt or a `WorldState` map? | entt components via the `enttRegistry()` seam — the documented SIM-002 mechanism; characters are entities per the scope rule. |
| Spawn failure handling | Validate-before-create: no entity is minted for a failed spawn; no rollback path exists. |
| Position coordinate space | Global world-space (`Vec2`, metres) — the environment is one shared plane; room-local frames would need transforms for every cross-room operation and none exist. |
| Location validation rule | `pointInPolygon` strict-interior semantics: walls, vertices and exterior rejected; non-finite coordinates rejected by the same test. |
| `CharacterDefinition` validation | None yet (name + empty properties cannot be invalid); no `tryCreate`. Revisit with SIM-030 content. |
| Location-change events | Not in this ticket; no consumer yet. |

## 6. Verification

- Build clean: `cmake --build build -j$(nproc)`; all existing tests pass
  (no behaviour change to existing categories).
- New `tests/test_characters.cpp` (tag `[character]`), covering at least:
  - spawn into a valid room succeeds; entity valid in the registry;
    `findCharacter` returns the room and position;
  - spawn with unknown definition id, unknown room id, or position on a
    wall / on a vertex / outside the ring / non-finite ⇒ `kFailure`,
    `aliveCount()` unchanged, no `EntityCreated` event recorded;
  - `setLocation` happy path updates room and position together; invalid
    target ⇒ `kFailure` with both fields unchanged;
  - definition separation: two characters share one definition id; state
    exposes no definition data; catalog entries immutable;
  - queries on destroyed / foreign / garbage tokens return null (no UB);
    after `destroy`, `findCharacter` is null and the entity is gone;
  - `findAgent` resolves characters through the shared `AgentState`;
  - determinism: identical operation sequences produce identical catalog
    and component state (ordered stores; no reliance on iteration order).
- Sanitizer pass (repo convention — sanitizers are enabled via flags, there
  is no CMake option). Canonical recipe:
  `cmake -S . -B build-sim010-asan -DCMAKE_BUILD_TYPE=Debug
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
  && cmake --build build-sim010-asan -j$(nproc)
  && ctest --test-dir build-sim010-asan`.
  **Container caveat (Debian 12, glibc 2.36, gcc 12.2):** the *ASAN*
  runtime intermittently segfaults during its own initialization, before
  `main()` — backtraces land entirely inside `ld.so`/libasan
  (`do_lookup_x` via dlsym/PLT for dynamic libasan;
  `ReservedAddressRange::Init → internal_mmap` even with
  `-static-libasan`). It is address-layout dependent (roughly 10–30% of
  runs; deterministic with ASLR disabled), affects no project code, and is
  an environment/toolchain bug, not a code defect. Verified workarounds:
  - `-static-libasan` removes the dlsym crash path but not the mmap one
    (still flaky here);
  - **UBSAN-only is stable in this container** (0/10 failures): use
    `-DCMAKE_CXX_FLAGS="-fsanitize=undefined -fno-omit-frame-pointer"`
    for the local sanitizer lane;
  - ASAN crashes happen at startup, so a retry loop is safe (a crashed
    run executes zero tests); clang's runtime is not an option — clang 14
    cannot compile this codebase.
  On developer machines where ASAN initialises reliably, the canonical
  recipe above applies unchanged.
- `docs/systems/characters.md` written alongside implementation.