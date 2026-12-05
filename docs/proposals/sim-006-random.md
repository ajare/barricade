# Implementation Proposal — SIM-006: Deterministic random number generation

**Ticket:** [#6 — SIM-006](https://github.com/ajare/barricade/issues/6) · **Milestone:** M0 — Architecture and foundations
**Status:** Implemented. The engine question was settled by user direction
(STL, §4.2); the remaining open questions in §10 were resolved with the
proposed defaults (sign-off by approval to implement).
**Depends on:** SIM-001 (done), SIM-003 (done) · **Blocks:** SIM-007 (#7), SIM-065 (#65)

---

## 1. Scope

From the ticket:

> Make simulation variation reproducible and diagnosable.

**Acceptance criteria (verbatim):**

1. The same seed and sequence of random requests produces the same results.
2. Systems do not depend on uncontrolled global randomness.
3. Tests can reproduce a random sequence from its seed.

Ticket requirements mapped: seeded random-number service → §4.1–§4.2;
separate/stable per-system/per-agent streams so unrelated execution-order
changes do not alter all outcomes → §4.3 (stream independence is the core
design property); RNG as explicit dependency of systems → §4.4 (reached
through `WorldState&`, stream key named at the call site); seed recorded in
setup and diagnostics → §4.5 (`WorldState` constructor seed + `seed()`
accessor); no hidden global randomness → §4.6 (no `<random>` engines, no
`random_device`).

**Out of scope (deliberately):** gameplay systems *using* the RNG (movement
noise, AI jitter, loot — later tickets; SIM-006 delivers the mechanism);
distribution generators beyond the small basic set (gaussians, weighted
picks — add when a system needs one, §10 Q6); harness-level seed plumbing
(SIM-007 builds on this); full replay state serialization and RNG state
snapshots (SIM-065 — deferred, §4.7); threads
(single-threaded like everything else); any event emission (the RNG emits
nothing — drawing is a pure state mutation, no phase-5 involvement).

## 2. Ground rules inherited

- **Access contract (SIM-003):** state is passed in, never owned; no globals
  or singletons. The RNG service follows the same shape as `EventBus`: a
  value member of `WorldState`, reached through `world.random()`.
- **Ownership docs (SIM-003):** `WorldState`'s ownership table gains a
  "random streams" row when this lands.
- **Status:** `kOk`/`kFailure` only; nothing in this ticket can fail —
  drawing is `void`-returning value APIs, no `Status` anywhere.
- **Types (SIM-001):** raw `std::uint64_t` stream keys interoperate with
  typed ids via `.raw()` where a system keys streams by entity (§4.3);
  geometry stays `float`, so float draws are first-class (§4.4).
- **SIM-005 posture:** mechanisms ship with tests and golden traces, but
  without producers — no gameplay system draws yet.

## 3. The one design property everything follows from

The ticket's stream requirement is the crux: *"unrelated execution-order
changes do not unnecessarily alter all random outcomes."* A single global
generator fails this — inserting one new draw anywhere shifts every later
outcome everywhere. The guarantee we build instead:

> **Stream independence:** the contents of a stream depend only on
> (master seed, stream key, number of draws made *from that stream*).
> Draws from other streams — in any amount, in any interleaving, in any
> order — never affect it.

Consequence: a new system that draws from its own stream changes nothing
for existing systems; removing or reordering unrelated draws changes
nothing; only *the stream's own* draw sequence matters. This is what makes
the mechanism diagnosable (a wrong outcome localizes to one stream) and
what SIM-007's "deterministic seed selection" and SIM-065's replay will
build on.

## 4. Architecture

### 4.1 The service: owner and layering

`RandomService` is a new ownership category inside `WorldState`, held by
value alongside `EntityRegistry`, `Environment` and `EventBus` — a **state**
category (it owns the master seed and every stream's generator state, which
mutates on each draw). Same reasoning as SIM-005 §4.1 for the bus:

```cpp
class WorldState {
  // ... existing API untouched ...
  RandomService &random() noexcept;         // new accessor
  const RandomService &random() const noexcept;
private:
  // ... existing members ...
  RandomService random_;
};
```

- Systems already receive `WorldState&`; `world.random().stream(key).next()`
  adds no new access path — same integration story as `world.events()`.
- One service per world matches simulation semantics: two services would be
  two inconsistent sources of variation for one world.
- Layering stays acyclic and splits cleanly: the **generator engine** is
  pure math in `core` (no world knowledge, reusable anywhere), the
  **service** (streams and the master seed) is world-owned state. Direction
  remains strictly `world → core`.

### 4.2 The engine: `std::mt19937` (decided — user direction)

**Decision: use the STL.** `std::mt19937` from `<random>` — the
standard-specified Mersenne Twister — is the bit source for every stream,
and the draw helpers come from `<random>` too
(`uniform_real_distribution`, `uniform_int_distribution`) rather than
hand-rolled conversions. Rationale:

- The engine's algorithm and seeding are fully specified by the standard:
  same seed → same raw bit stream on any conforming toolchain.
- Battle-tested, zero in-repo generator code to write, test or maintain —
  a bespoke generator would be re-inventing the wheel for no ticket-required
  gain.
- Quality is ample for gameplay variation; not cryptographic (documented —
  nothing security-sensitive will ever draw from this).

Portability note (accepted, documented once): the *distributions* in
`<random>` are implementation-defined by the standard — exact values for a
given (seed, range) may differ between standard libraries. Determinism
within a single build/toolchain — which is what the ticket's acceptance
criteria require — is unaffected. Consequently, golden-vector tests (§9)
pin the raw `next()` stream (engine-level portability), while distribution
tests assert ranges and loose frequency bounds rather than exact values.

Two consequences recorded here because they shaped the design:

- `std::mt19937` carries 624 × 32 bits ≈ 2.5 KB of state per stream — fine
  at expected scale (dozens of streams, not millions).
- There is no standard way to serialize a `std::mt19937`'s state, so the
  capture/restore primitive the earlier draft planned is deferred to
  SIM-065 (§4.7, §10 Q7).

### 4.3 Streams: keyed, lazy, order-independent

```cpp
/// One independent random stream. Value semantics: copyable, and copying
/// copies its position (the underlying engine state).
class RandomStream {
public:
  std::uint32_t next() noexcept;             ///< raw 32 bits
  float uniform01() noexcept;                ///< [0, 1)
  float uniform(float lo, float hi) noexcept;
  int uniformInt(int lo, int hi) noexcept;   ///< inclusive (§4.4)
  bool chance(float p) noexcept;             ///< uniform01() < p
};

class RandomService {
public:
  explicit RandomService(std::uint64_t masterSeed) noexcept;

  /// The stream identified by \c key, created on first use. Keys are
  /// arbitrary uint64 values chosen by callers (system constants, entity
  /// ids, scenario-assigned numbers). Contents depend only on
  /// (masterSeed, key, draws-from-this-stream) — never on other streams.
  RandomStream &stream(std::uint64_t key);

  std::uint64_t seed() const noexcept;                 ///< the master seed
  void reseed(std::uint64_t masterSeed) noexcept;      ///< restart from scratch

private:
  std::uint64_t masterSeed_;
  std::map<std::uint64_t, RandomStream> streams_;   // ordered iteration
};
```

Mechanics:

- **Derivation:** each stream is seeded from `std::seed_seq{masterSeed,
  key}` feeding a fresh `std::mt19937`. The properties that matter all
  hold: a stream's contents depend only on `(masterSeed, key, draws from
  that stream)` — never on other streams or on creation order — and
  different keys yield effectively uncorrelated streams. The whole chain
  is standard-specified: `seed_seq` ([rand.util.seedseq]: `result_type`
  is `uint_least32_t`, constructor and `generate()` algorithms fixed)
  and `mt19937` seeding are both fully specified, so the derivation is
  portable across conforming implementations. One standard-mandated
  consequence: each `uint64` input is stored as a 32-bit `result_type`,
  so only the low 32 bits participate — inputs agreeing in their low 32
  bits derive identical streams. (Contrast the distributions, §4.2, whose
  bit-to-value mappings are implementation-defined.)
- **No implicit default stream.** Every draw names its stream. This is the
  ticket's "explicit dependencies" requirement made structural: a stream's
  provenance is visible at the call site (`world.random().stream(kLootStream)`),
  and an unauditable "just draw something" path does not exist. Systems own
  their key constants (e.g. `inline constexpr std::uint64_t kAiJitterStream =
  0x4149...;` next to the system — proposed convention, documented).
- **Per-agent streams:** a system keys a stream by an agent's stable
  identity — typically `characterId.raw()`. Caveat, documented: registry ids
  are stable within one scripted run (creation order is deterministic) but
  shift if the script itself changes; scenarios that need agent streams
  stable across *different* scenarios should assign explicit semantic keys
  at spawn (e.g. `"zombie-3"` hashed by the scenario, or a spawn-table
  index). Key *policy* belongs to the caller; the service just guarantees
  independence per key. §10 Q4.

### 4.4 The draw surface

Minimal set, chosen against SIM-001 conventions:

| Method | Semantics | Implementation |
|---|---|---|
| `next()` | raw 32 bits | `std::mt19937::operator()` — the escape hatch; everything else is built from it |
| `uniform01()` | `[0, 1)` float | `std::uniform_real_distribution<float>(0.0f, 1.0f)` — matches float geometry |
| `uniform(lo, hi)` | `[lo, hi)` float | `std::uniform_real_distribution<float>(lo, hi)` |
| `uniformInt(lo, hi)` | `[lo, hi]` int, inclusive | `std::uniform_int_distribution<int>(lo, hi)` — unbiased by construction (implementation-defined exact values, §4.2) |
| `chance(p)` | `uniform01() < p` | one comparison, kept hand-rolled for trivial portability |

Deliberately absent until a system needs them (§10 Q6): gaussian, weighted
picks, shuffles, dice syntax. Adding one later is an additive method on
`RandomStream` — no service change.

### 4.5 Seed recording: setup and diagnostics

- **Setup:** `WorldState` gains a constructor parameter —
  `explicit WorldState(std::uint64_t seed = kDefaultSimulationSeed)` —
  forwarded to the service. The default is a fixed, documented constant.
  Default construction keeps working (existing tests untouched); the seed is
  now *part of world setup*, as the ticket requires, and the harness
  (SIM-007) gets a first-class place to inject test seeds.
- **Diagnostics:** `world.random().seed()` exposes the master seed — with
  the draw scripts, enough to reproduce any run from scratch (criterion 3).
  Mid-run resume is not offered here (§4.7); full diagnostics *reporting*
  (logging seeds alongside runs) belongs to SIM-007/SIM-065.
- **Never `std::random_device`:** that is precisely the uncontrolled global
  randomness the ticket bans; even as a default-seed source it would make
  runs irreproducible. Documented in the header.

### 4.6 No hidden global randomness (criterion 2)

- The service uses no global functions. There is no code path in this
  library that draws from anything but an explicit `RandomStream`.
- **Confinement is by convention, not by test.** A source-scan guard test
  was implemented, hardened during review, and then **removed before
  commit at the owner's direction**. The guarantee therefore rests on the
  design (the service is the only randomness entry point) plus review
  discipline: new code that instantiates a `<random>` engine or calls a
  global `rand()`-family function outside `random_service.*` is a review
  violation, not a build failure. Criterion 2 still holds — the library
  contains no global randomness today — but nothing mechanically prevents
  future regressions; if that trade-off ever stops being acceptable, the
  test can be reinstated (the review history in §12.5 records what a
  hardened version must handle: word-boundary global-call matching, the
  `#include <random>` ban, all source extensions, and exemptions for the
  sanctioned `WorldState::random()` accessor forms).

### 4.7 Capture/restore: deferred to SIM-065

The earlier draft of this proposal included a capture/restore primitive for
mid-run resume. With the STL engine that primitive has no standard basis:
`std::mt19937` exposes no portable state serialization, and a
toolchain-specific snapshot would be exactly the kind of hidden coupling
this ticket exists to avoid. So: **not built here.** Seed-only reproduction
(criterion 3) is complete without it — a run is reproducible from its master
seed plus its draw scripts, and SIM-065 (replay via state snapshots) can
decide then how RNG state participates in replay, if at all. §10 Q7.

## 5. Access-pattern compliance

- The service is reached through `WorldState&` like every other category —
  no globals, no singletons, no stored world references (the service stores
  seed and streams only; it never sees `WorldState`).
- Explicit dependency: systems call `world.random().stream(<named key>)`;
  the key constant lives with the system, so "who draws randomness" is
  greppable per stream key.
- No interaction with events or the scheduler: drawing emits nothing and
  touches no phase. A system that wants to announce a random outcome
  publishes an event (SIM-005) — the two mechanisms stay orthogonal, as
  documented for events-vs-tasks.

## 6. Module layout

```
include/barricade/world/random_service.hpp # RandomService + RandomStream + Doxygen
src/world/random_service.cpp               # service implementation (the only <random> user)
tests/test_random.cpp                      # unit tests (§9), tag [rng]
```

- No `core/` header: with the STL engine there is no bespoke generator to
  house, so the service is the whole new module and lives in `world`
  (world-owned state), per §4.1.
- `CMakeLists.txt` gains `src/world/random_service.cpp`;
  `tests/CMakeLists.txt` gains the test file.
- Include direction: `random_service.hpp` → standard headers only
  (`<random>`, `<cstdint>`, `<map>`); `world_state.hpp` →
  `random_service.hpp`. Acyclic, mechanically checkable as before. By
  convention (§4.6), `<random>` stays confined to the service.

## 7. Deliverables

```
include/barricade/world/random_service.hpp # API + Doxygen (independence property, key policy, non-crypto note)
src/world/random_service.cpp               # implementation (sole <random> user)
tests/test_random.cpp                      # unit tests (§9)
include/barricade/world/world_state.hpp    # + random() accessors, + random_ member, seed ctor param
src/world/world_state.cpp                  # constructor wiring
CMakeLists.txt / tests/CMakeLists.txt      # add source + test
docs/systems/randomness.md                 # high-level conceptual doc
docs/proposals/sim-006-random.md           # this document
```

Existing files otherwise untouched: no scheduler, event bus, registry, core
types or `<random>`-adjacent changes anywhere else.

## 8. Acceptance-criteria mapping

| Criterion | How met |
|---|---|
| 1. Same seed + same request sequence → same results | §4.2 standard-specified engine + §4.3 per-stream state; §9 twin-service and twin-world identical-trace tests + raw-stream golden vectors |
| 2. No uncontrolled global randomness | §4.6: no global RNG functions, no `random_device`, no default stream, engine confined to the service by convention (guard test removed — see §4.6/§12.5) |
| 3. Tests reproduce a sequence from its seed | §4.5 `seed()` + `WorldState(seed)`; §9 reseed-from-recorded-seed tests |

Plus the ticket's stream requirement (§3): §9 stream-independence test —
interleaving other streams in any amount leaves a stream's output
bit-identical.

## 9. Test plan (`tests/test_random.cpp`, tag `[rng]`)

| Area | Cases |
|---|---|
| Determinism (criterion 1) | two `RandomService`s, same seed, identical draw script → identical sequences; two `WorldState`s with same seed → identical stream outputs through `world.random()` |
| Stream independence (§3, the ticket's crux) | stream A's 100-draw sequence is bit-identical whether drawn alone or interleaved with 1 000 draws from other streams, before/between/after; two streams with different keys never repeat each other's sequence (short-sample check) |
| Reproduce from seed (criterion 3) | record seed + draw script, construct fresh service from the seed, replay → identical; `reseed(sameSeed)` on a dirty service reproduces the from-scratch sequence |
| Golden vectors | hard-coded expected first-8 raw `next()` outputs for fixed (seed, key) pairs — pins the full derivation + engine chain (`seed_seq` → `mt19937`), which is standard-specified end to end (§4.3), so any conforming implementation must reproduce them; catches any future refactor that would shift a stream (distribution values are implementation-defined, §4.2, so they are tested by range/frequency, not exact vectors) |
| Draw surface | `uniform01()` in `[0,1)` over 100k draws; `uniform(lo,hi)` in range; `uniformInt(lo,hi)` covers both endpoints and never exceeds; degenerate `lo == hi` returns `lo` exactly; `chance(p)` frequency within loose bounds of p |
| Seed recording | `world.random().seed()` equals the constructor seed; default-constructed world reports `kDefaultSimulationSeed` |
| Independence from world state | drawing does not perturb `entities()`, `events()` or `now()` (draw a lot, assert world untouched) |

Existing suites must stay green unchanged (additive API; the new
`WorldState` constructor parameter defaults to the current behavior).

## 10. Open questions for sign-off

1. **Service ownership** — proposal: `RandomService` is a `WorldState`
   member (§4.1), new ownership-category row, same pattern as `EventBus`.
   Alternative: standalone service constructed alongside the world and
   passed to systems — keeps `WorldState` untouched but gives every system
   a second constructor parameter and breaks the "everything through
   `WorldState&`" contract.
2. ~~**Engine**~~ — **RESOLVED (user direction): use the STL.**
   `std::mt19937` + `<random>` distributions (§4.2); no in-repo generator.
   The earlier in-repo PCG32 proposal is withdrawn — re-inventing the wheel
   for no ticket-required gain.
3. **Stream addressing** — proposal: raw `std::uint64_t` keys, lazy
   creation, `std::map` storage (§4.3). Alternative: string names — but
   `std::hash` is not portable across compilers/versions, so strings would
   need a fixed hash (FNV-1a) anyway; raw keys feed the `seed_seq`
   derivation directly and stay greppable. Scenario-side "names" can hash
   to keys if a later ticket wants them.
4. **Per-agent key policy** — proposal: mechanism-only; callers choose keys,
   with `characterId.raw()` documented as fine within one scripted run and
   semantic keys recommended across scenarios (§4.3 caveat). Alternative:
   the service assigns each entity a stream key at creation from a dedicated
   allocation stream — more automatic, but then creation-order changes still
   shift agent streams, so it does not actually buy the independence the
   ticket asks for.
5. **Seed at setup** — proposal: `WorldState(std::uint64_t seed =
   kDefaultSimulationSeed)` constructor parameter (§4.5), default seed a
   fixed documented constant. Alternative: default ctor + mandatory
   `reseed()` before use — fail-safe against forgetting, but breaks the
   "default construction is a valid empty world" property and adds a
   footgun instead of removing one.
6. **Draw surface** — proposal: the five methods of §4.4, nothing else.
   Add gaussian/weighted/shuffle when a named system needs one.
7. ~~**Capture/restore now**~~ — **RESOLVED by the engine decision (§4.7):
   deferred to SIM-065.** `std::mt19937` has no standard state
   serialization, so there is nothing portable to build here; seed-only
   reproduction meets criterion 3, and SIM-065 decides how RNG state
   participates in replay when it designs world snapshots.
8. **Guard test** — ~~proposal: yes, the source-scan test of §4.6/§9~~
   **RESOLVED: removed before commit at the owner's direction** (after
   review hardening). Confinement rests on review convention; §4.6 records
   the trade-off and what a reinstated test must handle.

## 11. Verification

Same bar as SIM-001–SIM-005: GCC Debug `-Wall -Wextra` zero warnings; ctest
green (existing suites unchanged); ASan+UBSan clean; clang++ clean;
independent read-only review sub-agent(s) — code + spec, as with SIM-005.

## 12. Implementation notes (recorded post-implementation)

Deviations from / additions to the plan above, all within the approved
scope:

1. **Q1, Q3–Q7 resolved with the proposed defaults** (sign-off by approval
   to implement): service owned by `WorldState` (`random()` accessor); raw
   `uint64` keys with lazy `std::map` storage; caller-chosen per-agent keys
   with the documented id-stability caveat; `WorldState(seed =
   kDefaultSimulationSeed)` constructor parameter; the five-method draw
   surface; capture/restore deferred to SIM-065. (Q8, the guard test, was
   later resolved the other way — removed before commit, item 3.)
2. **`RandomStream`'s constructor is not `noexcept`.** `std::seed_seq` may
   allocate (`std::bad_alloc`); `stream()` and the copy/move operations can
   throw for the same reason. This is documented on the constructor. Every
   draw method and the rest of the service remain `noexcept` where they can
   be.
3. **The guard test existed during development and was removed before
   commit** at the owner's direction (§10 Q8, §4.6). While it existed, its
   allowlist covered both service files (header *and* cpp): the scan could
   not distinguish documentation from instantiation, and the header
   legitimately documents `std::mt19937` / `std::seed_seq`. Its build seam
   (`BARRICADE_SOURCE_DIR` in `tests/CMakeLists.txt`) was removed with it.
4. **Golden vectors pin the full derivation chain**, `seed_seq` included.
   The chain is standard-specified end to end (corrected after review: an
   earlier revision called `seed_seq` implementation-defined, which is
   wrong — [rand.util.seedseq] specifies `result_type`, the constructor,
   and `generate()`), so the vectors are portable regression pins any
   conforming implementation must reproduce. Both the GCC and clang lanes
   here use libstdc++, so the vectors are identical across them.
5. **Review-round changes (uncommitted-work review).** A spec review and a
   code review of the first implementation pass produced: the `seed_seq`
   standard-specification correction (item 4) plus documentation of the
   standard-mandated low-32-bit truncation of `uint64` inputs (§4.3); a
   `reseed()`/copy-assignment reference-invalidation warning on the header;
   a degenerate-range (`lo == hi`) draw test; an explicit `static_cast` at
   the `next()` narrowing so the intent is auditable; and guard-test
   hardening (word-boundary global-call regex, `#include <random>` ban
   subsuming all engines, all C++ extensions scanned, exemptions for the
   sanctioned `WorldState::random()` accessor forms) — the hardened test
   was subsequently **removed before commit** at the owner's direction
   (item 3); §4.6 records what a reinstated version must handle.