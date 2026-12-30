# Core types reference

SIM-001 (M0 — Architecture and foundations) defines the shared value types
used across the simulation core. This document is the human-readable
reference; the headers carry the same information as Doxygen-style comments
for code readers.

Headers live under `include/barricade/core/` and are header-only, with no
dependencies on rendering, UI or platform APIs.

## Overview

| Type | Header | Purpose |
|---|---|---|
| `Id<Tag>` | `ids.hpp` | Strongly typed identifier template |
| `EntityId`, `AgentId`, `CharacterId`, `ThreatId`, `RoomId`, `ObjectiveId`, `ActionId` | `ids.hpp` | The seven identifier domains |
| `invalidId<IdType>()` | `ids.hpp` | Factory for invalid identifiers, e.g. `invalidId<CharacterId>()` |
| `SimDuration` | `time.hpp` | Simulation duration: whole seconds |
| `SimClock`, `SimTimePoint` | `time.hpp` | Simulation clock tag and time instant |
| `Vec2`, `Position` | `vec2.hpp` | 2D float-precision vector / world position |
| `Direction`, `unitVector`, `opposite`, `turnLeft`, `turnRight` | `direction.hpp` | Eight-way facing directions |
| `Status`, `ok()` | `status.hpp` | Shared operation outcome (`kOk` / `kFailure`) |

## Semantics and invariants

### Identifiers (`ids.hpp`)

- **Invalid / null:** a default-constructed `Id` is invalid. The invalid
  representation is the all-ones bit pattern, `Id::kInvalidRaw`
  (`std::numeric_limits<std::uint64_t>::max()`). Explicitly constructing
  with `kInvalidRaw` also yields an invalid id.
- **Registry contract (SIM-002):** the entity registry must never allocate
  `kInvalidRaw`, so every id it hands out is valid. Ids are never implicitly
  reinterpreted: `valid()` / `operator bool` test validity, `raw()` is the
  explicit escape hatch (serialisation, registry lookups).
- **Domain separation:** each domain is a distinct `Id<Tag>` instantiation.
  Cross-domain construction/assignment does not compile, and raw
  conversions are explicit in both directions. This is a compile-time
  guarantee, verified by `static_assert`s in `tests/test_core_types.cpp`.
- **Ordering:** `operator<` gives a total order over raw values (the invalid
  sentinel orders as the maximum), usable for deterministic iteration and
  ordered containers.
- **Hashing:** `std::hash<Id<Tag>>` is specialised, so ids key
  `unordered_map` / `unordered_set` directly.
- **Allocation is out of scope:** monotonic vs generational handles is a
  SIM-002 decision. The 64-bit raw space accommodates either.

### Time (`time.hpp`)

- **Resolution:** whole seconds (`SimDuration = std::chrono::seconds`).
  All simulation time and scheduled events live on second boundaries.
- **No wall clock:** `SimClock` is a tag type with no `now()`. There is
  deliberately no route to host system time through these types;
  deterministic behaviour is a hard requirement. SIM-004 introduces the
  authoritative simulation clock.
- `SimTimePoint` is a standard `std::chrono::time_point`, so addition,
  subtraction and comparison come from `<chrono>`.

### Geometry (`vec2.hpp`, `direction.hpp`)

- **Precision:** `float` (explicit review decision). Sufficient for
  room-scale worlds in metres; very large coordinates would eventually lose
  precision, which no milestone currently requires.
- **Conventions:** North is +y, East is +x. `Position` is an alias of
  `Vec2`.
- **Comparison:** `==` is exact. Use `approxEqual` (default epsilon
  `1e-6f`) for tolerance-based geometric checks.
- **Directions:** eight-way compass enum; `unitVector` returns normalised
  vectors (diagonals are 1/√2 at float precision). `opposite` is a 180°
  turn, `turnRight`/`turnLeft` are ±45°.
- **Deliberately absent:** grid, snapping and collision logic — those belong
  to M1 movement/navigation, and M0 forbids premature gameplay commitments.

### Status (`status.hpp`)

- Only two values exist: `kFailure = 0` and `kOk` (explicit review
  decision).
- **Fail-safe convention:** `kFailure` is the zero value, so a
  zero-initialised `Status` is a failure.
- There is no `Result<T>` wrapper; systems needing richer errors carry
  diagnostic detail alongside the status or use `std::optional`. A wrapper
  can be added when a second consumer appears.

## Usage examples

```cpp
#include "barricade/core/ids.hpp"
#include "barricade/core/time.hpp"
#include "barricade/core/vec2.hpp"
#include "barricade/core/direction.hpp"
#include "barricade/core/status.hpp"

using namespace barricade;

// --- Identifiers ---
EntityId e;                    // invalid by default: e.valid() == false
EntityId e2(7);                // valid; raw value 7
if (e2) { /* ... */ }          // explicit bool: valid()
std::unordered_map<RoomId, int> occupancy;
occupancy[RoomId(1)] = 3;

// Cross-domain mixing does not compile:
// CharacterId c = EntityId(1);   // error (no downcast)
// std::uint64_t r = e2;          // error (conversion is explicit)
std::uint64_t r = e2.raw();       // explicit escape hatch

// Subtype upcasts DO compile (static polymorphism):
CharacterId charId(5);
EntityId asEntity = charId;       // implicit: character IS an entity
AgentId asAgent = charId;         // implicit: character IS an agent
ThreatId threatId(7);
EntityId asEntity2 = threatId;    // implicit: threat IS an entity
AgentId asAgent2 = threatId;      // implicit: threat IS an agent
AgentId anAgent(9);
EntityId asEntity3 = anAgent;     // implicit: agent IS an entity

// --- Time ---
SimTimePoint t{std::chrono::seconds(120)};
SimDuration d = t - SimTimePoint{std::chrono::seconds(90)}; // 30 seconds

// --- Geometry ---
Position a{0.0f, 0.0f};
Position b{3.0f, 4.0f};
float dist = distance(a, b);            // 5.0f
Vec2 facing = unitVector(Direction::Northeast); // (0.707..., 0.707...)
Direction d2 = turnRight(Direction::North);     // Northeast

// --- Status ---
Status s = doSomething();
if (!ok(s)) { /* handle failure */ }
```

## Design decisions

Recorded from the SIM-001 review (proposal:
`docs/proposals/sim-001-core-types.md`):

| Decision | Choice | Rationale |
|---|---|---|
| Invalid-id sentinel | `uint64` max (all-ones) | Never legitimately allocated; registry allocates from 0 upward |
| Time resolution | Seconds only | Review decision; sub-second pacing is not needed by any current milestone |
| Clock design | Tag type, no `now()` | No host wall-clock path; determinism preserved |
| Geometry precision | `float` | Review decision; room-scale worlds do not need double |
| Status values | `kFailure = 0`, `kOk` only | Minimal cross-module vocabulary; fail-safe zero value |
| Test framework | Vendored Catch2 v2.13.10 single header | Offline/hermetic builds; FetchContent rejected as overkill |

## Entity ids and the registry (SIM-002)

`EntityId`, `AgentId`, `CharacterId` and `ThreatId` are the domains backed
by the entity registry (SIM-002, built on vendored entt). Their `uint64` raw
value is an opaque **token carrying entt's packed 32-bit generational
handle**; the registry is the only code that mints or resolves them.
Consequences:

- Two validity notions exist: `Id::valid()` ("not the sentinel") vs
  `EntityRegistry::valid(id)` ("resolves to a live entity"). Use the latter
  for liveness.
- Tokens are forgeable by construction; always route them through the
  registry.
- **Subtype relationships:** `CharacterId` and `ThreatId` implicitly convert
  to `EntityId` (a character/threat *is* an entity) and to `AgentId`
  (SIM-042: a character/threat *is* an agent — the owner domain of objective
  holdings); `AgentId` converts to `EntityId` (an agent *is* an entity). The
  reverse never compiles. This is static polymorphism via `IdUpcastTraits`;
  the conversion is zero-cost type reinterpretation with no registry
  involvement. User-defined conversions do not chain, so the `Character →
  Entity` and `Threat → Entity` traits are declared directly rather than
  composed through `Agent`.
- `RoomId`, `ObjectiveId` and `ActionId` are unrelated to entt and remain
  plain typed ids (rooms/doors are deliberately not entities).

Full details: `docs/systems/entity-system.md`.

## Extension notes

- **Adding an identifier domain:** define a new empty tag struct in
  `ids.hpp` and a `using` alias, e.g.
  `struct ItemTag {}; using ItemId = Id<ItemTag>;`. If the domain sits in a
  subtype relationship, add the `IdUpcastTraits` specialisations too (see
  `AgentId`: `Character → Agent`, `Threat → Agent`, `Agent → Entity`); a
  plain domain needs no other file change — domain separation comes for
  free.
- **Changing time resolution or geometry precision:** localise the change to
  the `SimDuration` alias (`time.hpp`) or the `Vec2` member types
  (`vec2.hpp`), then fix call sites the compiler reports. Update the design
  decisions table above when doing so.
- **Adding status values:** only when a genuinely cross-module outcome
  exists. Prefer carrying diagnostic detail at the call site over growing
  this enum.