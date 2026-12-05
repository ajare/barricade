// SIM-006: RandomService tests.
//
// Covers the ticket's acceptance criteria: same seed + same request
// sequence produces the same results, and tests reproduce a random
// sequence from its seed — plus the ticket's stream-independence
// requirement (unrelated draws never alter a stream). The "no uncontrolled
// global randomness" criterion holds by construction (the library contains
// no global RNG calls; randomness enters only through RandomService) but
// is not policed by a test — see docs/proposals/sim-006-random.md §4.6.
// See docs/proposals/sim-006-random.md §9.

#include "barricade/world/random_service.hpp"
#include "barricade/world/world_state.hpp"

#include <catch.hpp>

#include <cstdint>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

using namespace barricade;

// Copy semantics are part of the documented contract (copying duplicates
// the seed and every stream's position — pinned below).
static_assert(std::is_copy_constructible_v<RandomService>,
              "RandomService must remain copy-constructible");
static_assert(std::is_copy_assignable_v<RandomService>,
              "RandomService must remain copy-assignable");

namespace {

/// Draws \c n raw values from stream \c key of \c svc.
std::vector<std::uint32_t> drawRaw(RandomService &svc, std::uint64_t key,
                                   int n) {
  std::vector<std::uint32_t> out;
  out.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    out.push_back(svc.stream(key).next());
  }
  return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Determinism (criterion 1)
// ---------------------------------------------------------------------------

TEST_CASE("RandomService: same seed + same draw script -> same results",
          "[rng]") {
  RandomService a(20261205ULL);
  RandomService b(20261205ULL);

  // One fixed draw script across several streams and methods.
  auto script = [](RandomService &svc) {
    std::vector<std::uint32_t> trace;
    auto &s1 = svc.stream(1);
    auto &s2 = svc.stream(2);
    for (int i = 0; i < 25; ++i) {
      trace.push_back(s1.next());
      trace.push_back(s2.next());
      trace.push_back(static_cast<std::uint32_t>(s1.uniformInt(-3, 3)));
      trace.push_back(static_cast<std::uint32_t>(s2.chance(0.5F) ? 1 : 0));
    }
    return trace;
  };

  REQUIRE(script(a) == script(b));
}

TEST_CASE("RandomService: two worlds with the same seed produce identical "
          "streams",
          "[rng]") {
  WorldState wa(777ULL);
  WorldState wb(777ULL);

  auto script = [](WorldState &w) {
    std::vector<std::uint32_t> trace;
    for (int i = 0; i < 50; ++i) {
      trace.push_back(w.random().stream(9).next());
      trace.push_back(static_cast<std::uint32_t>(w.random().stream(3)
                                                     .uniformInt(0, 99)));
    }
    return trace;
  };

  REQUIRE(script(wa) == script(wb));

  // Different seeds diverge (sanity: the seed actually feeds the
  // streams). Compared from FRESH states — comparing an advanced stream
  // against a fresh one would diverge even for a seed-ignoring
  // implementation, so it would not pin seed sensitivity.
  RandomService x(777ULL), y(778ULL);
  REQUIRE(drawRaw(x, 9, 50) != drawRaw(y, 9, 50));
}

// ---------------------------------------------------------------------------
// Stream independence (the ticket's crux)
// ---------------------------------------------------------------------------

TEST_CASE("RandomStream: interleaving other streams never alters a stream",
          "[rng]") {
  // Baseline: stream 1's first 100 draws, drawn alone.
  RandomService alone(4242ULL);
  const std::vector<std::uint32_t> baseline = drawRaw(alone, 1, 100);

  // Same seed, but every draw of stream 1 is surrounded by draws from
  // other streams — before, between and after, in varying amounts.
  RandomService mixed(4242ULL);
  std::vector<std::uint32_t> interleaved;
  interleaved.reserve(100);
  for (int i = 0; i < 100; ++i) {
    for (int j = 0; j < i % 7; ++j) {
      mixed.stream(2).next();
    }
    interleaved.push_back(mixed.stream(1).next());
    for (int j = 0; j < (i + 3) % 11; ++j) {
      mixed.stream(3).uniform(0.0F, 1.0F);
      mixed.stream(1000 + static_cast<std::uint64_t>(j)).chance(0.25F);
    }
  }

  REQUIRE(interleaved == baseline);
}

TEST_CASE("RandomStream: distinct keys do not repeat each other's sequence",
          "[rng]") {
  RandomService svc(31337ULL);
  const std::vector<std::uint32_t> a = drawRaw(svc, 11, 32);
  const std::vector<std::uint32_t> b = drawRaw(svc, 12, 32);
  REQUIRE(a != b); // probability of collision is ~0; a hard failure if hit
}

// ---------------------------------------------------------------------------
// Reproduce from seed (criterion 3)
// ---------------------------------------------------------------------------

TEST_CASE("RandomService: a fresh service reproduces a recorded seed",
          "[rng]") {
  const std::uint64_t recordedSeed = 0xC0FFEEULL;
  RandomService original(recordedSeed);
  const std::vector<std::uint32_t> script = drawRaw(original, 5, 200);

  // Diagnostics recorded the seed; replaying it on a fresh service gives
  // the identical sequence.
  REQUIRE(original.seed() == recordedSeed);
  RandomService replay(original.seed());
  REQUIRE(drawRaw(replay, 5, 200) == script);
}

TEST_CASE("RandomService: reseed on a dirty service restarts from scratch",
          "[rng]") {
  RandomService svc(55ULL);
  drawRaw(svc, 1, 37); // dirty the streams
  drawRaw(svc, 2, 11);

  svc.reseed(55ULL); // same seed, clean state

  RandomService fresh(55ULL);
  REQUIRE(drawRaw(svc, 1, 37) == drawRaw(fresh, 1, 37));

  // After a reseed, existing keys re-derive from the NEW master seed.
  svc.reseed(56ULL);
  RandomService otherSeed(56ULL);
  REQUIRE(drawRaw(svc, 2, 9) == drawRaw(otherSeed, 2, 9));
}

// ---------------------------------------------------------------------------
// Golden vectors (pin the derivation + engine chain against refactors)
// ---------------------------------------------------------------------------

TEST_CASE("RandomService: golden vectors for fixed (seed, key) pairs",
          "[rng]") {
  // Generated from the reference implementation (libstdc++ mt19937 +
  // seed_seq). The chain is standard-specified end to end
  // ([rand.util.seedseq] + the mt19937 seeding rules), so any conforming
  // implementation must reproduce these vectors — they are portable
  // regression pins, and any future refactor that would shift a stream
  // fails here. Distribution *values* are implementation-defined and are
  // not golden-pinned (proposal §4.2). Note: seed_seq stores each uint64
  // input as uint_least32_t, so these vectors pin derivation from the
  // low 32 bits of each input.
  struct Golden {
    std::uint64_t seed;
    std::uint64_t key;
    std::vector<std::uint32_t> first8;
  };
  const Golden goldens[] = {
      {0x9E3779B97F4A7C15ULL, 0ULL,
       {3013469u, 2668028126u, 2524178561u, 966882412u, 2691675011u,
        3390021126u, 3983179800u, 3272132817u}},
      {0x9E3779B97F4A7C15ULL, 7ULL,
       {4103578380u, 3673712372u, 338709327u, 2961659722u, 3270070993u,
        2518302084u, 3376005815u, 2983523225u}},
      {0x9E3779B97F4A7C15ULL, 0xDEADBEEFULL,
       {2697870193u, 289058109u, 4163896509u, 892857763u, 1799551403u,
        1407339521u, 1661525196u, 680250263u}},
      {12345ULL, 0ULL,
       {2703005691u, 1574588925u, 1297187624u, 2654654178u, 2439732572u,
        902622461u, 3309287874u, 829723232u}},
      {12345ULL, 7ULL,
       {890799286u, 750449089u, 1386226038u, 3932721991u, 53465649u,
        1636758468u, 3595011573u, 1295976673u}},
      {12345ULL, 0xDEADBEEFULL,
       {3474298048u, 1729744829u, 3928869442u, 3297545409u, 1740759471u,
        1861149633u, 3870067576u, 3513197540u}},
  };

  for (const Golden &g : goldens) {
    RandomService svc(g.seed);
    auto &stream = svc.stream(g.key);
    std::vector<std::uint32_t> got;
    for (int i = 0; i < 8; ++i) {
      got.push_back(stream.next());
    }
    CAPTURE(g.seed, g.key);
    REQUIRE(got == g.first8);
  }
}

// ---------------------------------------------------------------------------
// Draw surface
// ---------------------------------------------------------------------------

TEST_CASE("RandomStream: uniform01 stays in [0, 1)", "[rng]") {
  RandomService svc(8ULL);
  auto &stream = svc.stream(1);
  for (int i = 0; i < 100000; ++i) {
    const float v = stream.uniform01();
    REQUIRE(v >= 0.0F);
    REQUIRE(v < 1.0F);
  }
}

TEST_CASE("RandomStream: uniform(lo, hi) stays in range", "[rng]") {
  RandomService svc(9ULL);
  auto &stream = svc.stream(1);
  for (int i = 0; i < 10000; ++i) {
    const float v = stream.uniform(-2.5F, 7.25F);
    REQUIRE(v >= -2.5F);
    REQUIRE(v < 7.25F);
  }
}

TEST_CASE("RandomStream: uniformInt covers endpoints and never exceeds",
          "[rng]") {
  RandomService svc(10ULL);
  auto &stream = svc.stream(1);
  bool sawLo = false;
  bool sawHi = false;
  for (int i = 0; i < 10000; ++i) {
    const int v = stream.uniformInt(-5, 5);
    REQUIRE(v >= -5);
    REQUIRE(v <= 5);
    sawLo = sawLo || (v == -5);
    sawHi = sawHi || (v == 5);
  }
  REQUIRE(sawLo); // 11 values over 10k draws: endpoints must appear
  REQUIRE(sawHi);
}

TEST_CASE("RandomStream: degenerate ranges return the single value",
          "[rng]") {
  // lo == hi satisfies the precondition; pin that it yields lo exactly
  // (a future hand-rolled replacement must not divide by zero on hi-lo).
  RandomService svc(12ULL);
  auto &stream = svc.stream(1);
  for (int i = 0; i < 100; ++i) {
    REQUIRE(stream.uniformInt(7, 7) == 7);
    REQUIRE(stream.uniform(2.5F, 2.5F) == 2.5F);
  }
}

TEST_CASE("RandomStream: chance(p) frequency tracks p (loose bounds)",
          "[rng]") {
  RandomService svc(11ULL);
  auto &stream = svc.stream(1);
  int hits = 0;
  const int n = 100000;
  for (int i = 0; i < n; ++i) {
    if (stream.chance(0.25F)) {
      ++hits;
    }
  }
  const float rate = static_cast<float>(hits) / static_cast<float>(n);
  // Std dev ~0.0014 at n=1e5; ±0.05 is ~36 sigma — cannot flake, yet
  // catches a badly broken chance().
  REQUIRE(rate > 0.20F);
  REQUIRE(rate < 0.30F);

  // Degenerate probabilities degrade naturally.
  REQUIRE_FALSE(stream.chance(0.0F));
  REQUIRE_FALSE(stream.chance(-1.0F));
  REQUIRE(stream.chance(1.0F));
  REQUIRE(stream.chance(2.0F));
}

// ---------------------------------------------------------------------------
// Seed recording (setup + diagnostics)
// ---------------------------------------------------------------------------

TEST_CASE("WorldState: records the seed at setup", "[rng]") {
  WorldState w(424242ULL);
  REQUIRE(w.random().seed() == 424242ULL);

  WorldState def; // default construction stays valid + reproducible
  REQUIRE(def.random().seed() == kDefaultSimulationSeed);
}

// ---------------------------------------------------------------------------
// Copy semantics
// ---------------------------------------------------------------------------

TEST_CASE("RandomService: copying duplicates seed and stream positions",
          "[rng]") {
  RandomService a(99ULL);
  drawRaw(a, 1, 3); // advance one draw per stream position
  RandomService copy = a; // copy-construct
  REQUIRE(copy.seed() == a.seed());
  // Same positions: the copy's next draw matches the original's next draw.
  REQUIRE(copy.stream(1).next() == a.stream(1).next());

  RandomService assigned(0ULL);
  assigned = a; // copy-assign
  REQUIRE(assigned.stream(1).next() == a.stream(1).next());
}

// ---------------------------------------------------------------------------
// Independence from world state
// ---------------------------------------------------------------------------

TEST_CASE("RandomService: drawing does not perturb the rest of the world",
          "[rng]") {
  WorldState w(5ULL);
  const auto timeBefore = w.now();
  const auto entitiesBefore = w.entities().aliveCount();
  const auto pendingBefore = w.events().pending();

  RandomService &rng = w.random();
  for (int i = 0; i < 10000; ++i) {
    rng.stream(static_cast<std::uint64_t>(i % 17)).uniform01();
    rng.stream(i % 5).uniformInt(0, 1000);
    rng.stream(99).chance(0.5F);
  }

  REQUIRE(w.now() == timeBefore);
  REQUIRE(w.entities().aliveCount() == entitiesBefore);
  REQUIRE(w.events().pending() == pendingBefore);
}
