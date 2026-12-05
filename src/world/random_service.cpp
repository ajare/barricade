// SIM-006: RandomService implementation. By convention (proposal §4.6)
// this file is the *only* place in include/ or src/ that may instantiate a
// <random> engine; see random_service.hpp for the model and the
// determinism guarantees.

#include "barricade/world/random_service.hpp"

namespace barricade {

RandomStream::RandomStream(std::uint64_t masterSeed, std::uint64_t key)
    : engine_() {
  // Stream derivation: seed_seq over (masterSeed, key) feeding a fresh
  // mt19937. Fully standard-specified ([rand.util.seedseq] + the mt19937
  // seeding rules): deterministic on any conforming implementation, and
  // dependent only on the two inputs, so streams are independent of
  // creation order and of each other's draws. Note: seed_seq stores each
  // input as uint_least32_t (its result_type), so only the low 32 bits
  // of each uint64 participate — standard-mandated, not a library quirk.
  std::seed_seq seq{masterSeed, key};
  engine_.seed(seq);
}

std::uint32_t RandomStream::next() noexcept {
  // mt19937::result_type is uint_fast32_t (8 bytes on this platform);
  // Mersenne Twister outputs are < 2^32 by construction, so the cast is
  // lossless — made explicit so the intent is auditable.
  return static_cast<std::uint32_t>(engine_());
}

float RandomStream::uniform01() noexcept {
  std::uniform_real_distribution<float> dist(0.0F, 1.0F);
  return dist(engine_);
}

float RandomStream::uniform(float lo, float hi) noexcept {
  std::uniform_real_distribution<float> dist(lo, hi);
  return dist(engine_);
}

int RandomStream::uniformInt(int lo, int hi) noexcept {
  std::uniform_int_distribution<int> dist(lo, hi);
  return dist(engine_);
}

bool RandomStream::chance(float p) noexcept { return uniform01() < p; }

RandomService::RandomService(std::uint64_t masterSeed) noexcept
    : masterSeed_(masterSeed) {}

RandomStream &RandomService::stream(std::uint64_t key) {
  // Lazy creation: first use derives the stream from (masterSeed_, key).
  // try_emplace does nothing when the key already exists, so existing
  // positions are never disturbed.
  auto it = streams_.try_emplace(key, masterSeed_, key);
  return it.first->second;
}

void RandomService::reseed(std::uint64_t masterSeed) noexcept {
  masterSeed_ = masterSeed;
  streams_.clear(); // re-derived from the new seed on next stream() call
}

} // namespace barricade