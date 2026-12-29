#pragma once

/// \file
/// \brief RandomService: deterministic, stream-isolated random number
/// generation (SIM-006).
///
/// \par What this is
/// The simulation's one source of randomness: a \c RandomService owned by
/// value inside \c WorldState, holding a master seed and a set of
/// independent \c RandomStream generators. Systems that need variation
/// reach it through the world — \c world.random().stream(key) — the same
/// access pattern as every other state category (SIM-003 contract).
///
/// \par The stream-independence property (the ticket's crux)
/// A stream's contents depend only on (master seed, stream key, number of
/// draws made *from that stream*). Draws from other streams — in any
/// amount, in any interleaving, in any order — never affect it. A new
/// system that draws from its own stream therefore changes nothing for
/// existing systems, and reordering unrelated draws changes nothing. This
/// is what makes runs diagnosable (a wrong outcome localizes to one stream)
/// and what reproducible seeds build on.
///
/// \par Engine
/// Every stream is a standard \c std::mt19937 (Mersenne Twister), whose
/// algorithm and seeding the C++ standard fully specifies: the same seed
/// yields the same raw bit stream on any conforming toolchain. The
/// distribution helpers used here (\c uniform_real_distribution,
/// \c uniform_int_distribution) are implementation-defined by the standard:
/// exact values for a given (seed, range) may differ between standard
/// libraries, while determinism within one build/toolchain — which the
/// simulation's reproducibility criteria require — is unaffected. Tests
/// therefore pin the raw \c next() stream with golden vectors and test the
/// distributions by range and frequency, not exact values.
///
/// This service is **not** cryptographic. Nothing security-sensitive will
/// ever draw from it.
///
/// \par No global randomness
/// There are no global RNG functions and no ambient entropy source — not
/// even for default seeds, which would make runs irreproducible — and no
/// implicit default stream: every draw names its stream, so a stream's
/// provenance is visible at the call site. The library contains no global
/// rand-family calls, and \c <random> is instantiated only here; that
/// confinement is kept by convention and review, not by a test (§4.6 of
/// the proposal).
///
/// \par Determinism, capture, replay
/// A run is reproducible from its master seed plus its draw scripts
/// (\c seed() exposes the seed; \c WorldState(seed) records it at setup).
/// Mid-run state capture/restore is deliberately *not* provided:
/// \c std::mt19937 has no standard state serialization, and SIM-065
/// (replay) decides how RNG state participates in world snapshots.
///
/// \par Layering
/// The service stores the master seed and the streams only; it never sees
/// \c WorldState. It depends on nothing in \c core (standard headers
/// only); \c world_state.hpp includes this header — the dependency is
/// strictly one-way and acyclic.

#include <cstdint>
#include <map>
#include <random>

namespace barricade {

/// \brief The default master seed for default-constructed worlds.
///
/// A fixed, arbitrary constant chosen once and documented. It is the
/// 64-bit golden-ratio fraction with its top bit cleared, so it fits a
/// *signed* 64-bit integer: the scenario format reads the seed back as
/// signed (scenario_loader.cpp), and the default must round-trip. It is
/// deliberately *not* derived from any randomness: default construction
/// must stay reproducible (SIM-006 acceptance criteria). Production and
/// tests pass explicit seeds; this value only keeps \c WorldState{} a
/// valid, deterministic empty world.
inline constexpr std::uint64_t kDefaultSimulationSeed = 0x1E3779B97F4A7C15ULL;

/// \brief One independent random stream.
///
/// Value semantics: copyable, and copying copies the generator's position
/// (the underlying \c std::mt19937 state). Streams are constructed by
/// \c RandomService; the seed derivation depends only on (master seed,
/// stream key), never on creation order or other streams.
///
/// All draw methods advance the stream — the draw *is* the state mutation.
class RandomStream {
public:
  /// \brief Construct a stream seeded from \c (masterSeed, key).
  ///
  /// Seeding goes through \c std::seed_seq, which the standard fully
  /// specifies ([rand.util.seedseq]): the same inputs derive the same
  /// stream on any conforming implementation. Two consequences follow
  /// from the specified algorithm: \c seed_seq's \c result_type is
  /// \c uint_least32_t and its constructor stores each input as one, so
  /// only the low 32 bits of each \c uint64 input participate — a master
  /// seed and a stream key that agree in their low 32 bits derive
  /// identical streams. Different keys yield effectively uncorrelated
  /// streams.
  ///
  /// Not \c noexcept: \c std::seed_seq may allocate (\c std::bad_alloc on
  /// exhaustion). The other throwing paths in this class are
  /// \c RandomService::stream() (map allocation plus the same derivation)
  /// and the copy/move operations (map copying).
  RandomStream(std::uint64_t masterSeed, std::uint64_t key);

  /// \brief Raw 32 bits from the stream.
  ///
  /// The escape hatch; every other method is built from this or from the
  /// standard distributions over it.
  std::uint32_t next() noexcept;

  /// \brief Uniform float in \c [0, 1).
  float uniform01() noexcept;

  /// \brief Uniform float in \c [lo, hi).
  ///
  /// \pre \c lo <= \c hi (a violated precondition is undefined behaviour,
  /// as for the underlying standard distribution).
  float uniform(float lo, float hi) noexcept;

  /// \brief Uniform integer in \c [lo, hi], inclusive.
  ///
  /// Unbiased by construction (the standard distribution's contract); the
  /// exact mapping from bits to values is implementation-defined (file
  /// doc). \pre \c lo <= \c hi.
  int uniformInt(int lo, int hi) noexcept;

  /// \brief True with probability \c p: \c uniform01() < \c p.
  ///
  /// \c p <= 0 is always false, \c p >= 1 always true; out-of-range values
  /// need no special handling because the comparison degrades naturally.
  bool chance(float p) noexcept;

private:
  std::mt19937 engine_; ///< The stream's only state (SIM-006 file doc).
};

/// \brief The world's deterministic random-number service.
///
/// Owns the master seed and the set of live streams. Copyable like the
/// other state categories: copying duplicates the seed and every stream's
/// position (pinned by a \c static_assert in the tests).
///
/// Streams are created lazily by \c stream() and kept for the service's
/// lifetime (or until \c reseed() clears them). Held \c RandomStream&
/// references are invalidated by \c reseed() and by copy assignment into
/// a live service (see \c reseed()). There is no removal API:
/// a stream's position is part of the run's determinism, and dropping one
/// would silently re-derive it from scratch on next use — reseed() is the
/// explicit reset, if ever needed.
class RandomService {
public:
  /// \brief Construct the service with the given master seed.
  explicit RandomService(std::uint64_t masterSeed) noexcept;

  RandomService(const RandomService &) = default;
  RandomService &operator=(const RandomService &) = default;
  RandomService(RandomService &&) = default;
  RandomService &operator=(RandomService &&) = default;

  /// \brief The stream identified by \c key, created on first use.
  ///
  /// Keys are arbitrary \c uint64 values chosen by callers: system
  /// constants (proposed convention: an \c inline constexpr key declared
  /// next to the system that draws), entity ids via \c Id::raw() within
  /// one scripted run, or scenario-assigned numbers for cross-scenario
  /// agent stability. Contents depend only on (master seed, key, draws
  /// from this stream) — never on other streams or creation order.
  RandomStream &stream(std::uint64_t key);

  /// \brief The master seed this service was (re)seeded with.
  std::uint64_t seed() const noexcept { return masterSeed_; }

  /// \brief Restart from scratch with a new master seed.
  ///
  /// Clears every live stream: the next \c stream() call re-derives it
  /// from the new seed. Use in tests and diagnostics to replay a seed
  /// from a known-clean state; production code seeds once at setup.
  ///
  /// \warning Any \c RandomStream& obtained before this call is
  /// invalidated (its stream is destroyed) — re-obtain the reference
  /// after reseeding. Copy assignment into a live service invalidates
  /// held references the same way (the stream map is replaced).
  void reseed(std::uint64_t masterSeed) noexcept;

private:
  std::uint64_t masterSeed_; ///< Master seed; feeds every stream derivation.
  std::map<std::uint64_t, RandomStream> streams_; ///< Live streams, keyed.
};

} // namespace barricade