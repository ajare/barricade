# Randomness

SIM-006 (M0 — Architecture and foundations) establishes the
`RandomService`: the simulation's one source of randomness — deterministic,
stream-isolated, and reached by systems through the world.

## The idea

Simulation needs variation: jitter, loot, detection noise, spawn scatter.
That variation must be **reproducible** — the same seed and the same
sequence of random requests must produce the same results — and it must be
**diagnosable**: when a run goes wrong, you need to know which random
decision went wrong, and be able to replay it.

The world owns one `RandomService` (SIM-006), seeded at construction:

```cpp
WorldState world(seed);                       // seed recorded at setup
float jitter = world.random().stream(kAiStream).uniform01();
```

Every draw names its **stream**. There is no implicit default stream and
no global RNG anywhere in the library — a stream's provenance is visible
at the call site, which is what makes "who drew randomness" greppable.

## Stream independence (the core property)

A stream's contents depend only on **(master seed, stream key, number of
draws made from that stream)**. Draws from other streams — in any amount,
in any interleaving, in any order — never affect it.

Why this matters: with a single global generator, inserting one new draw
anywhere shifts *every* later outcome *everywhere*, so adding an unrelated
system would silently change every existing run. With per-stream
generators:

- A new system that draws from its own stream changes nothing for existing
  systems.
- Reordering unrelated draws changes nothing.
- A wrong outcome localizes to one stream — the unit of diagnosis.

Streams are created lazily on first use and seeded from
`(masterSeed, key)` via `std::seed_seq`, so derivation depends on nothing
else — not creation order, not which streams exist.

## The API surface

`RandomService` (one per world, via `world.random()`):

| Member | Purpose |
|---|---|
| `stream(key)` | the stream identified by `key`, created on first use |
| `seed()` | the master seed (diagnostics; replay input) |
| `reseed(seed)` | restart from scratch — clears all streams (tests/diagnostics) |

`RandomStream` (per key):

| Method | Semantics |
|---|---|
| `next()` | raw 32 bits — the escape hatch |
| `uniform01()` | uniform float in `[0, 1)` |
| `uniform(lo, hi)` | uniform float in `[lo, hi)` |
| `uniformInt(lo, hi)` | uniform integer in `[lo, hi]`, inclusive |
| `chance(p)` | `uniform01() < p` — the readability primitive |

The engine is `std::mt19937` (standard-specified: same seed → same raw bit
stream on any conforming toolchain). The distribution helpers are
implementation-defined by the standard, so exact distribution values may
differ between standard libraries while determinism within one build —
which the reproducibility criteria require — holds. Tests therefore pin
the raw `next()` stream with golden vectors and test distributions by
range and frequency.

## Choosing stream keys

Keys are arbitrary `uint64` values chosen by the caller:

- **Per-system:** an `inline constexpr` key constant declared next to the
  system that draws (proposed convention — SIM-044 landed its first
  production instance: the executor's `kAttackStreamKey`, the codebase's
  first production draw, the attack's seeded hit check). One key per
  independent source of variation.
- **Per-agent, within one scripted run:** an entity's `Id::raw()` is
  stable while the script is stable (creation order is deterministic), so
  `characterId.raw()` works as a key.
- **Per-agent, across scenarios:** registry ids shift if the script
  changes, so scenarios that need agent streams stable across *different*
  scenarios should assign explicit semantic keys at spawn (e.g. a
  scenario-table index). Key *policy* belongs to the caller; the service
  only guarantees independence per key.

## Determinism, seeds, replay

- The seed is **recorded at setup**: `WorldState(seed)`; the default
  (`kDefaultSimulationSeed`) is a fixed constant so default construction
  stays valid and reproducible.
- A run is reproducible from its master seed plus its draw scripts —
  `seed()` exposes the seed, and a fresh service seeded with it replays
  any stream exactly.
- Mid-run state capture/restore is deliberately **not** provided:
  `std::mt19937` has no standard state serialization, and a
  toolchain-specific snapshot would be the kind of hidden coupling this
  service exists to avoid. SIM-065 (replay) decides how RNG state
  participates in world snapshots when it designs them.

## Boundaries

- **Not cryptographic.** Nothing security-sensitive will ever draw from
  this service.
- **No global randomness, by construction.** No global RNG functions, no
  ambient entropy source, no default stream. The library contains no
  global `rand()`-family calls, and `#include <random>` — which subsumes
  every `<random>` engine, not just the one used here — is instantiated
  only in the service's files. This confinement is kept by convention and
  code review rather than by a source-scan test (proposal §4.6).
- **Drawing emits nothing.** The RNG touches no phase and publishes no
  events; a system that wants to announce a random *outcome* publishes an
  event (SIM-005) — the two mechanisms stay orthogonal (SIM-044's
  `AttackResolved` is the worked example: the hit check draws, the
  resolution announces).
- **Single-threaded**, like everything else: no synchronisation, and no
  thread-safety claim.

## References

- `docs/proposals/sim-006-random.md` — the implementation proposal and
  its resolved decisions.
- `include/barricade/world/random_service.hpp` — API Doxygen (the
  independence property, engine and portability notes).
- `docs/systems/world-state.md` — ownership model (random streams row).
- `docs/systems/event-system.md` — why outcomes are announced by events,
  not by the RNG.