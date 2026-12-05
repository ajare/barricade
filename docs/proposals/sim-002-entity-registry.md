# Implementation Proposal — SIM-002: Entity registry (entt-based)

**Ticket:** [#2 — SIM-002](https://github.com/ajare/barricade/issues/2) · **Milestone:** M0 — Architecture and foundations
**Status:** Open questions resolved (§14); implementation not started.
**Depends on:** SIM-001 (done) · **Blocks:** SIM-003 (#3), SIM-010 (#10)

---

## 1. Background: decisions from review

1. **entt is adopted** (https://github.com/skypjack/entt, MIT, v4.0.0 —
   pinned) as the entity backbone, instead of a hand-rolled registry.
2. **Scope rule:** entt is used **only for characters, threats and world
   objects**. Rooms, doors, the navigation graph and environment definitions
   are **not entities** — they are explicit data structures owned by
   `WorldState` (SIM-003) and later tickets.
3. **Vendoring, not fetching:** entt is vendored like Catch2 — no network at
   build time. FetchContent/vcpkg rejected (project convention from SIM-001).
4. **SIM-001's types survive untouched.** The entt bridge lives in the
   registry layer (see §4).

## 2. Scope

From the ticket:

> Provide stable identity and lookup for runtime entities.

**Acceptance criteria (verbatim):**

1. Entities can be registered, retrieved and destroyed.
2. Invalid and stale IDs are detected safely.
3. An ID cannot silently refer to a different entity after destruction and
   reuse.
4. Registry operations have unit tests.

Ticket requirements mapped: identity/registration/lookup/destruction →
§5; ID scheme decision → §4.2 (generational, supplied by entt); safe stale
handling → §5.2; identity separate from state → §4.3; lifecycle hooks →
§5.3.

## 3. Why entt satisfies the ID-scheme decision

The ticket asks us to "decide and document whether IDs are monotonically
allocated, generational handles or another stable scheme." With entt the
decision is: **entt's packed generational handles** — `entt::entity` is a
32-bit value (20-bit index + 12-bit version). `entt::registry::valid()`
checks the version, so:

- a handle to a destroyed entity never resolves again (criterion 2), and
- slot reuse can never make an old handle refer to the new entity
  (criterion 3) — structurally guaranteed by the library, not by our
  discipline.

This replaces the hand-rolled `index + 32-bit generation` design from the
earlier plan at the cost of narrower fields (see §7).

## 4. Architecture

### 4.1 Ownership

`EntityRegistry` (our class) owns an `entt::registry`. It is the **only**
place in the codebase that creates, destroys or resolves entity identity.
`WorldState` (SIM-003) will own an `EntityRegistry`; character/object state
will live as entt components on those entities; rooms/doors/nav stay outside
entt per the scope rule.

### 4.2 The id bridge — SIM-001 is unchanged

SIM-001's `EntityId`/`CharacterId`/`ThreatId` remain `Id<Tag>` over a
`uint64` sentinel design. The registry uses the raw value as an **opaque
token carrying entt's packed handle**:

```
create():  entt::entity e = reg_.create();
           return EntityId(static_cast<std::uint64_t>(e));   // entity→uint32→uint64

valid(t):  std::uint32_t raw = static_cast<std::uint32_t>(t.raw());
           return reg_.valid(static_cast<entt::entity>(raw)); // version-checked
```

- entt handles occupy the low 32 bits; SIM-001's sentinel
  (`uint64` max) can never collide with a real handle.
- SIM-001's "registry never allocates the sentinel" contract holds: every
  issued token is a packed entt handle.
- **Rejected alternative:** redefining `EntityId` etc. to wrap
  `entt::entity` directly. It would couple `ids.hpp` to entt, reopen
  SIM-001's shipped tests, and buy little — the registry already gates all
  identity operations. Recorded here so the choice is deliberate.
- Consequence (accepted): typed ids remain forgeable tokens
  (`EntityId(5)` compiles). The registry rejects unissued/foreign tokens at
  every operation; tokens are only meaningful through the registry. This
  matches SIM-001's documented "explicit escape hatch" semantics.

### 4.3 Identity vs state separation

The registry exposes **identity only**: no components, no payloads, no type
tags. Entity state (position, movement, knowledge, …) is attached by later
systems as entt components via the controlled seam in §5.4. Rooms/doors are
never entities, so they never touch this layer.

## 5. API

```cpp
namespace barricade {

/// Lifecycle observer (gameplay-free); SIM-005 may wire these to its queue.
class EntityLifecycleObserver {
public:
  virtual ~EntityLifecycleObserver() = default;
  virtual void onEntityCreated(EntityId) = 0;
  virtual void onEntityDestroyed(EntityId) = 0;
};

class EntityRegistry {
public:
  EntityId create();                    // never returns an invalid token
  Status destroy(EntityId);             // kOk, or kFailure if not live
  bool valid(EntityId) const;           // resolves to a live entity
  std::size_t aliveCount() const noexcept;

  void addObserver(EntityLifecycleObserver&);
  void removeObserver(EntityLifecycleObserver&);

  /// Controlled seam: component storage for state-owning systems (SIM-003+).
  /// Identity operations MUST NOT go through this; it exists so WorldState
  /// can emplace/view components without re-implementing identity.
  entt::registry &enttRegistry() noexcept;

private:
  entt::registry registry_;
  std::vector<EntityLifecycleObserver *> observers_;
};

} // namespace barricade
```

### 5.1 Semantics

- `create()` allocates via entt, wraps the handle into an `EntityId` token,
  fires `onEntityCreated` to observers **after** the registry state change.
- `destroy(t)`: if `valid(t)` → destroy via entt, fire
  `onEntityDestroyed`, return `kOk`; otherwise `kFailure`, no state change,
  no callbacks (idempotent safety).
- Observers are synchronous; the registry does not queue. Queued event
  resolution belongs to SIM-005 — an observer implementation can enqueue.

### 5.2 Stale vs invalid (documented deviation — confirmed)

`valid(t)` returns `false` for **every** non-live token: default/invalid,
stale (destroyed, version mismatched), never-issued, foreign or garbage —
all detected safely, no UB. The earlier plan's `stale()` distinction
("was allocated once") is **dropped** (confirmed in review): entt does not
expose ever-existed information, and criterion 2 only requires safe
detection, which `valid()` provides. This deviation is recorded in the
header docs.

### 5.3 Lifecycle hooks

Observer callbacks fire inside `create`/`destroy` (entity-level). Chosen
over entt's `on_construct`/`on_destroy`, which are *component*-level and
would not fire for bare entity create/destroy without marker-component
tricks. Two virtual methods, no gameplay behaviour — the ticket's "hooks
needed by later systems" requirement.

### 5.4 The `enttRegistry()` seam (confirmed)

Deliberate, documented escape hatch, **public on `EntityRegistry`**
(confirmed in review — SIM-003 needs it), for state-owning systems to store
components. Guardrails: identity ops never route through it; systems receive
it via `WorldState`, not globals.

## 6. Vendoring and build

- Vendor the **module tree** `src/entt/` (~873 KB, all modules, structure
  preserved) into `third_party/entt/entt/`, pinned to tag **v4.0.0** (commit
  SHA recorded in `third_party/entt/VERSION`). Only
  `<entt/entity/registry.hpp>` is included for now; other modules (e.g.
  `signal`, should SIM-005 choose entt's dispatcher) are already present.
  Single-header amalgamation (3.6 MB) rejected as heavier with no benefit.
- CMake: new `entt` INTERFACE target (`third_party/entt` on the include
  path); `barricade_core` switches **INTERFACE → STATIC** with an explicit
  source list (`src/core/entity_registry.cpp`) — the first `.cpp` in the
  project. entt's own CMake (min 3.28) is not used; our CMake floor (3.24)
  is unaffected because we consume headers only.
- entt v4 requires C++20 — already the project standard.

## 7. Limits and determinism (accept + document)

| Property | Value | Note |
|---|---|---|
| Entity index | 20 bits (~1M live entities) | Far beyond this game's scale |
| Version | 12 bits (slot reuse wraps after 4096) | Accepted; a wrapped version could in theory alias — documented |
| Determinism | entt is single-threaded, no internal RNG | Same operation sequence ⇒ same state |
| Iteration order | Deterministic but history-dependent | **Obligation:** code that needs order must sort explicitly (e.g. by token); tests must not assume creation order. Carried into SIM-016's reproducibility criterion |

## 8. Deliverables

```
third_party/entt/entt/...               # vendored src/entt tree @ v4.0.0 + VERSION file
third_party/entt/VERSION                # tag + commit SHA + sha256 manifest
include/barricade/core/entity_registry.hpp   # API + Doxygen docs (scheme, bridge, deviations)
src/core/entity_registry.cpp                 # implementation
tests/test_entity_registry.cpp               # unit/integration tests (§9)
CMakeLists.txt                               # entt INTERFACE target; barricade_core → STATIC
tests/CMakeLists.txt                         # link entt + static lib; add test file
docs/types/core-types.md                     # update: bridge summary + scope rule
docs/proposals/sim-002-entity-registry.md    # this document
```

## 9. Test plan (`tests/test_entity_registry.cpp`)

| Area | Cases |
|---|---|
| Registration | `create()` yields valid distinct tokens; `aliveCount` tracks; tokens fit 32 bits (bridge invariant) |
| Retrieval | `valid()` true for live; false for default/invalid tokens |
| Destruction | `destroy(live)` → `kOk` + stale; second `destroy` → `kFailure`; `destroy(default)` → `kFailure`, no state change |
| Reuse safety (criterion 3) | destroy → create: old token `valid()==false`, new token `valid()==true`, old ≠ new token; repeated churn |
| Garbage safety | forged/foreign/garbage tokens (incl. sentinel, values above 32 bits) → `valid()` false, `destroy()` `kFailure`, no crash |
| Hooks | observers fire exactly once per successful op, in registration order; failed destroy fires nothing; removeObserver stops delivery |
| Seam | components emplaced via `enttRegistry()` round-trip on the same entity |
| Scale | thousands of interleaved create/destroy; aliveCount consistent |

## 10. Acceptance-criteria mapping

| Criterion | How met |
|---|---|
| 1. Registered, retrieved, destroyed | `create`/`valid`/`destroy` + tests |
| 2. Invalid and stale IDs detected safely | `valid()` total over all inputs; entt version check; garbage-safety tests |
| 3. No silent re-reference after reuse | entt's generational handles — structural; proven by churn test |
| 4. Unit tests | §9, via ctest |

## 11. Verification

Same bar as SIM-001: GCC Debug `-Wall -Wextra` zero warnings; ctest green;
ASan+UBSan clean; clang++ clean; independent review sub-agent.

## 12. Downstream impact (context, not scope)

- **SIM-003:** `WorldState` owns an `EntityRegistry`; environment (rooms,
  doors, nav) lives beside it as explicit data per the scope rule.
- **SIM-005:** entt's `signal` dispatcher (vendored, unused so far) becomes
  an option for the event system; the observer hooks here are the natural
  bridge. Decision deferred to SIM-005.
- **M1:** per the impact analysis in review — no ticket descoped; SIM-010
  becomes component-shaped; SIM-016 carries the iteration-order
  obligation from §7.

## 13. Risks

- **API coupling:** all remaining tickets inherit entt. Mitigation: usage
  confined behind `EntityRegistry` + typed ids + the documented seam.
- **Narrower handle fields** than the hand-rolled design (12-bit version,
  20-bit index) — accepted in §7.
- **Learning curve** for contributors; mitigated by the seam being small
  and the docs update (§8).
- **Vendored dependency drift:** updates are manual (copy new tag, bump
  VERSION). Accepted, same policy as Catch2.

## 14. Resolved decisions (review, 2026-12-05)

1. **Seam exposure:** `enttRegistry()` stays public on `EntityRegistry`.
2. **`stale()`:** dropped — entt cannot distinguish stale from
   never-existed; `valid()` covers the criterion.
3. **Vendor layout:** full module tree (`src/entt/` → `third_party/entt/`),
   not the single-header amalgamation.