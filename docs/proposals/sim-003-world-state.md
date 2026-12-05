# Implementation Proposal — SIM-003: Establish simulation state

**Ticket:** [#3 — SIM-003](https://github.com/ajare/barricade/issues/3) · **Milestone:** M0 — Architecture and foundations
**Status:** Implemented. The open questions in §10 were resolved with the
proposed defaults (sign-off by approval to implement).
**Depends on:** SIM-001 (done), SIM-002 (done) · **Blocks:** SIM-004 (#4), SIM-007 (#7), SIM-008 (#8), SIM-009 (#9)

---

## 1. Scope

From the ticket:

> Define the authoritative owner and access boundary for simulation state.

**Acceptance criteria (verbatim):**

1. Every authoritative state category has a clear owner.
2. Systems can access required state without owning it.
3. A test world can be constructed programmatically.
4. There are no circular module dependencies.

Ticket requirements mapped: `WorldState` root container → §4; ownership
boundaries (registry, environment, world objects, time) → §3; read/write
access patterns → §5; test-world construction → §6; UI independence → §7;
module layering → §8.

**Out of scope (deliberately):** the scheduler and update phases (SIM-004),
the event system (SIM-005), room/door/nav data (SIM-008/009/011 — they only
*fill* the environment owner defined here), the test harness (SIM-007 — it
*builds on* the construction support defined here), snapshots/replay
(SIM-065).

## 2. Ground rules inherited

- **Scope rule (SIM-002):** entt is used only for characters, threats and
  world objects. Rooms, doors, nav and environment definitions are explicit
  data structures, never entities.
- **Identity seam (SIM-002):** all entity identity goes through
  `EntityRegistry`; component state goes through its `enttRegistry()` seam.
  `WorldState` re-exports neither path as a new mechanism — it only owns the
  registry.
- **SIM-001 types:** `SimClock`/`SimTimePoint`/`SimDuration` (time.hpp),
  `Status`, ids — used as-is.

## 3. Ownership table (criterion 1)

Every authoritative state category named by the ticket gets exactly one
owner, held **by value** inside `WorldState`:

| State category | Owner | Held by | Notes |
|---|---|---|---|
| Entity identity (characters, threats, world objects) | `EntityRegistry` | `WorldState::entities_` | SIM-002, unchanged |
| Entity component state (position, health, …) | entt storages on registry entities | via `entities().enttRegistry()` | No separate owner; systems emplace/view components through the existing seam |
| Environment (rooms, doors, connectivity) | `Environment` (new, minimal) | `WorldState::environment_` | Explicit data structures per the scope rule; SIM-008/009 add members here — see §4.2 |
| World objects | `EntityRegistry` + components | as row 1–2 | World objects *are* entities per the scope rule; no parallel object store |
| Simulation time | `WorldState` | `WorldState::now_` | `SimTimePoint`; advanced only via `WorldState::advance()` — see §5.2 |

Rule: **one owner per category, no shared mutable state outside the owner.**
Nothing else in the library may hold a reference to another module's state
except through the accessors in §5.

## 4. Architecture

### 4.1 `WorldState` — the root container

```cpp
namespace barricade {

/// Minimal ownership boundary for environment data (rooms, doors,
/// connectivity). Deliberately empty in SIM-003: SIM-008 (room
/// definitions) and SIM-009 (doors and environment-side object data)
/// add members here. World-object *entity instances* remain
/// registry-backed per the scope rule — no parallel object store.
/// No navigation algorithms here (that constraint is SIM-008's).
class Environment {
};

/// Root container for authoritative simulation state. Non-copyable,
/// non-movable: identity tokens and component references are only
/// meaningful within one world instance.
class WorldState {
public:
  WorldState();                       ///< empty world; time at epoch

  EntityRegistry& entities() noexcept;
  const EntityRegistry& entities() const noexcept;

  Environment& environment() noexcept;
  const Environment& environment() const noexcept;

  SimTimePoint now() const noexcept;
  Status advance(SimDuration delta);  ///< kOk, or kFailure on negative delta

private:
  EntityRegistry entities_;
  Environment environment_;
  SimTimePoint now_{};
};

} // namespace barricade
```

- Default construction **is** the programmatic test-world entry point
  (criterion 3): an empty world that tests populate via `entities()` and
  `advance()`. A separate builder class is deferred to SIM-007, which owns
  harness helpers (spawn/advance/inspect fixtures). See §10 Q4.
- Non-copyable/non-movable because entt handles and observer pointers are
  instance-bound. Snapshot/restore for replay (SIM-065) will use entt's
  snapshot facilities at that point, not a copy here.

### 4.2 Why `Environment` exists now, even empty

Criterion 1 says *every* authoritative state category has a clear owner.
Without the type, "environment" would have no owner until SIM-008, leaving
the criterion unmet at SIM-003. The placeholder is deliberately empty —
one class, no members, no methods — so it adds no speculative API while
pinning the ownership decision. SIM-008/009 extend it; they never invent a
second environment owner.

### 4.3 What `WorldState` does **not** own

- No scheduler, event queue, RNG or knowledge state — those are SIM-004/005/
  006/014 and will attach to `WorldState` (or to contexts built from it)
  when their tickets land. The ownership table above is extended, never
  bypassed.
- No rendering/UI state of any kind (§7).

## 5. Access patterns (criterion 2)

### 5.1 Systems receive state, never own it

The access contract, to be followed by every system from SIM-010 onward:

- A system's entry point takes `WorldState&` (or `const WorldState&` for
  read-only phases) **as a parameter**. Systems are free functions or
  stateless objects; they never store a `WorldState` they outlive, and
  there are **no global or singleton state holders** — the ticket's
  "unrestricted global mutable access" is ruled out structurally, not by
  convention alone.
- Reads go through `const` accessors; writes go through the owning category's
  accessor (`entities()`, `advance()`). There is no generic "mutate anything"
  handle.
- Component access for state-owning systems uses the existing SIM-002 seam:
  `world.entities().enttRegistry()`. `WorldState` does not add a second
  seam.
- Who invokes systems, and in what order, is SIM-004's scheduler — SIM-003
  only guarantees the state is reachable and its ownership is unambiguous.

### 5.2 Time

- `now()` returns the current `SimTimePoint`; `advance(delta)` moves it.
- `advance()` with a negative delta returns `kFailure` and changes nothing
  (time never runs backwards). Zero delta is `kOk` and a no-op. A delta
  that would push `now()` past the duration range is also rejected with
  `kFailure` (overflow guard added in review — avoids signed-overflow UB
  for extreme inputs).
- In production the sole advancer will be SIM-004's scheduler; tests advance
  directly. This is documented, not enforced yet — enforcement (e.g. a
  friend/lock) would presuppose the scheduler's design and is deferred.

## 6. Test-world construction (criterion 3)

- `WorldState()` gives an empty world: `aliveCount() == 0`,
  `now() == SimTimePoint{}` (epoch).
- Tests populate it programmatically: spawn entities via `entities()`,
  emplace components via the seam, advance time — all without rendering or
  external I/O.
- SIM-007 later wraps this in harness fixtures (spawn helpers, event
  capture, seeded runs); SIM-003 provides the substrate, not the fixtures.

## 7. UI independence

- `world_state.hpp` includes only `core/` headers and `<cstddef>`-class
  standard headers. No rendering, windowing, input or asset types anywhere
  in the `world` layer.
- The CMake dependency direction (§8) makes a UI layer impossible to satisfy
  without a new target that depends *downward* on `world`, never the reverse.

## 8. Module layout and dependency rule (criterion 4)

New layer above `core`:

```
include/barricade/world/world_state.hpp
src/world/world_state.cpp
```

- Dependencies point strictly downward: `world` → `core` (ids, time,
  status, entity_registry). Nothing in `core` includes or links `world`.
  No future M0/M1 module may create a cycle: systems depend on `world`,
  `world` depends on `core`, `core` depends on nothing local.
- Kept in the existing `barricade_core` static library for now (one new
  `.cpp`); a separate `barricade_world` target is unnecessary churn at this
  size. Revisit if the world layer grows.
- The acyclicity is checkable mechanically: `grep -r "barricade/world"
  include/barricade/core src/core` must return nothing (added as a test-
  adjacent convention, not a CI gate yet).

## 9. Deliverables

```
include/barricade/world/world_state.hpp   # API + Doxygen docs (ownership, access contract)
src/world/world_state.cpp                 # implementation
tests/test_world_state.cpp                # unit tests (§10 test plan)
CMakeLists.txt                            # add new source to barricade_core
tests/CMakeLists.txt                      # add test file
docs/systems/world-state.md               # brief doc: ownership table, access contract
docs/proposals/sim-003-world-state.md     # this document
```

## 10. Test plan (`tests/test_world_state.cpp`) and open questions

| Area | Cases |
|---|---|
| Empty world | default-construct: `aliveCount()==0`, `now()` at epoch |
| Entity access | spawn/destroy through `world.entities()`; tokens valid via the world's registry; two `WorldState`s are independent (no shared state) |
| Time | `advance(1s)` moves `now()`; zero delta no-op; negative delta `kFailure`, `now()` unchanged; overflow-range delta rejected (added in review) |
| Programmatic test world (criterion 3) | build a small multi-entity world in a test, emplace a component via the seam, assert readable state |
| Determinism | identical operation sequences on two worlds produce identical observable state |

**Open questions for sign-off:**

1. **`Environment` placeholder now vs deferred** — proposal: add the empty
   class now (§4.2) so criterion 1 holds at SIM-003. Alternative: defer to
   SIM-008 and record the ownership decision in docs only.
2. **Negative `advance()`** — proposal: `kFailure`, no change (§5.2).
3. **Read-only world view** — proposal: defer; a `const WorldState&`
   parameter already gives read-only systems what they need, and a separate
   view type is speculative machinery until a phase-based scheduler (SIM-004)
   exists.
4. **`WorldBuilder`** — proposal: none in SIM-003; default construction plus
   tests demonstrates criterion 3, and SIM-007 owns harness helpers.
   Alternative: add a minimal builder now.
5. **Library target** — proposal: stay in `barricade_core` (§8).

## 11. Acceptance-criteria mapping

| Criterion | How met |
|---|---|
| 1. Clear owner per state category | Ownership table §3; one owner per category, held by value |
| 2. Systems access state without owning it | §5.1 contract: parameter-passed `WorldState&`, no globals, no mutate-everything handle |
| 3. Test world constructed programmatically | §6: default ctor + registry/seam/time access; proven by tests |
| 4. No circular module dependencies | §8: strict `world → core` layering, mechanically checkable |

## 12. Verification

Same bar as SIM-001/SIM-002: GCC Debug `-Wall -Wextra` zero warnings; ctest
green; ASan+UBSan clean; clang++ clean; independent read-only review
sub-agent.