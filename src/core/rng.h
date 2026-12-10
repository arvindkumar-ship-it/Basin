#pragma once

#include <cmath>
#include <cstdint>
#include <random>
#include <string_view>

namespace basin {

// The only source of randomness in a simulation.
//
// std::mt19937_64 is specified bit-for-bit by the standard, so the raw
// stream is portable. The standard *distributions* are not: libstdc++ and
// libc++ turn the same engine output into different doubles. Everything
// below is therefore derived from next() by hand.
class Rng {
 public:
  explicit Rng(std::uint64_t seed) : engine_(seed) {}

  // An independent stream for one component, derived from the run's seed
  // and the component's name. Giving each component its own stream is what
  // makes A/B runs comparable: a shock that causes extra retries consumes
  // numbers from the client stream only, so the arrival sequence in run B
  // stays identical to run A.
  static Rng stream(std::uint64_t seed, std::string_view name) {
    std::uint64_t h = 0xcbf29ce484222325ULL;  // FNV-1a over the name
    for (char c : name) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ULL;
    return Rng(mix(seed ^ mix(h)));
  }

  std::uint64_t next() { return engine_(); }

  // Uniform in [0, 1) with 53 random bits.
  double uniform() { return static_cast<double>(next() >> 11) * 0x1.0p-53; }

  // Uniform integer in [0, n). Rejection sampling, so there is no modulo
  // bias even for n close to 2^64.
  std::uint64_t below(std::uint64_t n) {
    const std::uint64_t limit = UINT64_MAX - UINT64_MAX % n;
    std::uint64_t x = next();
    while (x >= limit) x = next();
    return x % n;
  }

  bool chance(double p) { return uniform() < p; }

  // Inverse-CDF exponential. 1 - u is in (0, 1], so the log is finite.
  double exponential(double mean) { return -mean * std::log(1.0 - uniform()); }

 private:
  // splitmix64 finaliser: spreads nearby seeds across the whole state space.
  static std::uint64_t mix(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
  }

  std::mt19937_64 engine_;
};

}  // namespace basin
