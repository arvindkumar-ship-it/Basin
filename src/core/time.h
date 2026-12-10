#pragma once

#include <cmath>
#include <cstdint>

namespace basin {

// Virtual time is an integer count of nanoseconds since the simulation
// started. Integers keep event ordering exact; a floating-point clock would
// let rounding decide which of two near-simultaneous events runs first.
using Time = std::int64_t;
using Duration = std::int64_t;

inline constexpr Duration kMicrosecond = 1'000;
inline constexpr Duration kMillisecond = 1'000'000;
inline constexpr Duration kSecond = 1'000'000'000;

inline Duration seconds(double s) { return static_cast<Duration>(std::llround(s * 1e9)); }
inline double to_seconds(Duration d) { return static_cast<double>(d) / 1e9; }

}  // namespace basin
