# Implementation Proposal — SIM-001: Establish core identifiers and types

**Ticket:** [#1 — SIM-001](https://github.com/ajare/barricade/issues/1) · **Milestone:** M0 — Architecture and foundations
**Status:** Implemented (pending review sign-off). 
**Depends on:** nothing (root of the M0 dependency chain) · **Blocks:** SIM-002, #8, #17, #24, #3, #5, #6

---

## 1. Scope

From the ticket:

> Establish common value types used across modules and prevent accidental
> mixing of identifiers.

**Acceptance criteria (verbatim):**

1. An identifier from one domain cannot be accidentally passed where another
   identifier type is expected.
2. Common types can be included by all core modules without circular
   dependencies.
3. Core types have unit tests for validity, comparison, hashing and
   conversion behaviour where applicable.

This proposal additionally covers **documentation of the created types**
(see §5), per review discussion.

## 2. Decisions settled during review

| Decision | Choice | Rationale |
|---|---|---|
| Language / standard | C++20, header-only for this ticket | No `.cpp` needed; header-only makes criterion 2 (no circular deps) trivially true |
| Typed-ID implementation | `template <typename Tag> class Id` over `std::uint64_t` | One implementation, distinct type per domain tag |
| Invalid-ID sentinel | `std::numeric_limits<std::uint64_t>::max()` | Never legitimately allocated; registry (SIM-002) allocates from 0 upward |
| Invalid-ID semantics | Default-constructed id is invalid | Well-defined null semantics |
| Time resolution | **Seconds only** — `std::chrono::seconds` | Review decision |
| Clock design | `SimClock` tag type, **no `now()`** | No host wall-clock path; determinism preserved; SIM-004 adds authoritative time |
| Geometry precision | **`float` only** | Review decision; sufficient for room-scale worlds |
| Status values | **`kFailure = 0`, `kOk` only** | Review decision; zero-initialised status is `kFailure` (fail-safe default) |
| Test framework | Vendored Catch2 v2.13.10 single header | Already present at `third_party/catch2/catch.hpp` (uncommitted); nothing fetched at build time; FetchContent rejected as overkill |
| Type documentation | In-header Doxygen-style comments **plus** `docs/types/core-types.md` | See §5 |

## 3. Deliverables

```
CMakeLists.txt                          # root build (new)
.gitignore                              # build/ etc. (new)
tests/CMakeLists.txt                    # test target + ctest wiring (new)
tests/test_main.cpp                     # CATCH_CONFIG_MAIN (new)
tests/test_core_types.cpp               # SIM-001 unit tests (new)
include/barricade/core/ids.hpp          # typed identifiers (new)
include/barricade/core/time.hpp         # seconds-resolution time types (new)
include/barricade/core/vec2.hpp         # float Vec2 / Position (new)
include/barricade/core/direction.hpp    # 8-way Direction enum (new)
include/barricade/core/status.hpp       # kOk / kFailure (new)
docs/types/core-types.md                # human-readable type reference (new)
third_party/catch2/catch.hpp            # already vendored, uncommitted
```

## 4. Design

### 4.1 Identifiers — `ids.hpp`

```cpp
template <typename Tag>
class Id {
public:
  static constexpr std::uint64_t kInvalidRaw =
      std::numeric_limits<std::uint64_t>::max();

  constexpr Id() noexcept = default;                    // invalid
  explicit constexpr Id(std::uint64_t raw) noexcept;    // explicit only
  constexpr bool valid() const noexcept;
  explicit constexpr operator bool() const noexcept;
  constexpr std::uint64_t raw() const noexcept;         // explicit escape hatch
  friend constexpr bool operator==(Id, Id) = default;
  friend constexpr bool operator!=(Id, Id) = default;
  friend constexpr bool operator<(Id, Id) noexcept;     // deterministic ordering
};

struct EntityTag {};  struct CharacterTag {}; struct ThreatTag {};
struct RoomTag {};    struct ObjectiveTag {}; struct ActionTag {};

using EntityId    = Id<EntityTag>;
using CharacterId = Id<CharacterTag>;
using ThreatId    = Id<ThreatTag>;
using RoomId      = Id<RoomTag>;
using ObjectiveId = Id<ObjectiveTag>;
using ActionId    = Id<ActionTag>;

template <typename IdType> constexpr IdType invalidId() noexcept; // factory
```

Plus `std::hash<Id<Tag>>` specialization so ids work in
`unordered_map`/`unordered_set`.

Properties:

- **Domain separation is a compile-time guarantee** (criterion 1): distinct
  tag types ⇒ distinct, mutually non-convertible types. Enforced in tests via
  `static_assert(!std::is_constructible_v<CharacterId, EntityId>)` and
  friends — not left to review.
- **Explicitness everywhere:** raw conversion is `explicit` in both
  directions; no implicit `EntityId` ↔ `uint64_t` conversions.
- The `uint64` raw space comfortably accommodates whatever handle scheme
  SIM-002 chooses (monotonic index, or index+generation handles).
- `operator<` gives a total order for deterministic iteration and ordered
  containers.

### 4.2 Time — `time.hpp` (seconds resolution)

```cpp
using SimDuration = std::chrono::seconds;

struct SimClock {
  using duration   = SimDuration;
  using rep        = SimDuration::rep;
  using period     = SimDuration::period;
  using time_point = std::chrono::time_point<SimClock>;
};

using SimTimePoint = SimClock::time_point;
```

- `SimClock` is a **tag only** — no `now()`. There is deliberately no route
  to host wall-clock time through these types; SIM-004 introduces the
  authoritative simulation clock.
- Consequence (accepted): all simulation time is whole seconds; scheduled
  events fire on second boundaries. If a later milestone needs sub-second
  pacing, the switch is a one-line change to `SimDuration`.

### 4.3 Geometry — `vec2.hpp`, `direction.hpp` (float precision)

```cpp
struct Vec2 {
  float x = 0.0f;
  float y = 0.0f;
  // +=, -=, *= ; binary +, -, unary -, scalar * (both sides)
  // exact ==/!= ; approxEqual(lhs, rhs, eps = 1e-6f)
};
using Position = Vec2;
// dot, length, distance — all float
```

```cpp
enum class Direction : unsigned char {
  North, Northeast, East, Southeast, South, Southwest, West, Northwest
};
constexpr std::size_t kDirectionCount = 8;
constexpr Vec2   unitVector(Direction);   // normalised; North = +y, East = +x
constexpr Direction opposite(Direction);
constexpr Direction turnRight(Direction); // +45°
constexpr Direction turnLeft(Direction);  // -45°
```

- **No grid, snapping or collision logic** — that is M1 movement/navigation
  territory; the M0 milestone forbids premature gameplay commitment.
- Note (accepted): float is fine for room-scale coordinates; very large
  worlds would eventually lose precision, but nothing in the plan needs it.

### 4.4 Status — `status.hpp` (minimal pair)

```cpp
enum class Status : std::uint8_t {
  kFailure = 0,
  kOk,
};
inline bool ok(Status status) noexcept { return status == Status::kOk; }
```

- Zero-initialised status is `kFailure` — the fail-safe default.
- No `Result<T>` wrapper: the ticket asks for shared status types only where
  genuinely cross-module; systems needing richer errors can use
  `std::optional` or a wrapper added when a second consumer appears.

## 5. Documentation of the created types

Two layers, both part of this ticket's deliverables:

### 5.1 In-header documentation (Doxygen-style)

Every public type, member function and non-obvious constant in the five
headers gets a `///`-style comment covering:

- purpose and domain semantics (e.g. "an `EntityId` identifies a runtime
  entity; invalid ids are the null representation");
- invariants and rules (sentinel value, default-is-invalid, explicit-conversion
  policy, no host-clock access);
- decisions with rationale, referenced to the ticket (seconds resolution,
  float precision, `kFailure = 0` fail-safe convention);
- guidance for downstream consumers where relevant (e.g. SIM-002 must never
  allocate `kInvalidRaw`; SIM-004 must provide time via `SimClock`).

### 5.2 `docs/types/core-types.md` — human-readable reference

Standalone document mirroring the headers for readers who want the overview
without reading code. Structure:

1. **Overview table** — each type, header, one-line purpose.
2. **Semantics and invariants** — invalid-id rules and sentinel; time model
   (seconds, tag clock, no wall clock); float geometry conventions
   (North = +y, normalised diagonals, epsilon comparison); status convention
   (fail-safe zero).
3. **Usage examples** — small, compilable snippets: creating/validating ids,
   using ids as map keys, time arithmetic, direction helpers, status checks.
4. **Design decisions** — the table from §2 with rationale and ticket
   references, so future contributors can see *why* the types look the way
   they do.
5. **Extension notes** — how to add a new id domain (new tag + alias), and
   what to touch if resolution/precision decisions are ever revisited.

### 5.3 Optional (needs approval): ADRs

The repo's domain-docs convention (`docs/agents/domain.md`) reserves
`docs/adr/` for recorded decisions. The choices above (seconds resolution,
float precision, sentinel, fail-safe status) are candidate ADRs. **Not
included in scope unless explicitly requested.**

## 6. Test plan — `tests/test_core_types.cpp`

Catch2 v2 (`TEST_CASE` / `REQUIRE`), mapped to acceptance criterion 3:

| Area | Coverage |
|---|---|
| Id validity | default id invalid; sentinel-constructed invalid; `kInvalidRaw == max()`; raw round-trip; zero is valid |
| Id comparison | `==`, `!=`, `<`; invalid sentinel orders as max |
| Id hashing | insert/dedup/count in `unordered_set`; use as `unordered_map` key |
| Id conversion | explicit raw round-trip; `static_assert`s: no cross-domain construct/assign, no implicit raw conversions (criterion 1, proven at compile time) |
| Time | seconds arithmetic (`t1 - t0`, `t0 + duration`), comparison, `duration_cast` |
| Vec2 | arithmetic ops, dot/length/distance, exact vs `approxEqual` with float epsilon |
| Direction | all unit vectors normalised (float tolerance), `opposite` involution, `turnRight`×4 identity, `turnLeft` inverse |
| Status | `ok(kOk)` true, `ok(kFailure)` false; `kFailure == 0` |

Test harness wiring:

- Root `CMakeLists.txt`: C++20; `barricade_core` INTERFACE library over
  `include/`; `catch2` INTERFACE library over `third_party/catch2/`;
  `enable_testing()` + `add_subdirectory(tests)`.
- `tests/CMakeLists.txt`: `barricade_tests` executable
  (`test_main.cpp` + `test_core_types.cpp`), links `barricade_core` +
  `catch2`, registered via `add_test` so `ctest` runs it.
- `.gitignore`: `build/` and editor/cache artefacts.
- Compiler flags: `-Wall -Wextra` (no `-Werror`).

## 7. Acceptance-criteria mapping

| Criterion | How it is met |
|---|---|
| 1. No accidental cross-domain identifier use | Distinct tag-parameterised types; all conversions explicit; enforced by compile-time `static_assert`s in tests |
| 2. Includeable by all core modules without circular deps | Five small independent headers (only dependency: `direction.hpp` → `vec2.hpp`); header-only; no platform/UI/rendering includes |
| 3. Unit tests for validity, comparison, hashing, conversion | §6 test plan, run via `ctest` |
| (+) Type documentation | §5: in-header Doxygen comments + `docs/types/core-types.md` |

## 8. Build and verification

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Expected: clean build with no warnings; all tests pass; `ctest` exit 0.

## 9. Explicitly out of scope

- ID allocation, registry, generational handles — SIM-002.
- Authoritative simulation time and scheduling — SIM-004.
- Grid/snapping/collision logic; `Result<T>` wrapper; wall-clock access.
- Any `.cpp` sources (ticket is header-only; CMake is prepared so switching
  `barricade_core` to STATIC later is mechanical).
- Committing to git or updating the GitHub ticket — separate explicit steps.

## 10. Risks / notes

- **Seconds resolution** forecloses sub-second event timing; accepted, and
  cheap to revisit (single typedef).
- **Catch2 v2 API** (`TEST_CASE`/`REQUIRE` macros, `CATCH_CONFIG_MAIN`); a
  future move to v3/FetchContent is possible but not planned.
- The vendored `third_party/catch2/catch.hpp` is currently **uncommitted**;
  this proposal's implementation should include committing it.