#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/histogram.h"
#include "engine/metrics.h"
#include "model/config.h"
#include "model/world.h"

namespace basin {

enum class Trend {
  Steady,     // goodput and backlog have both stopped changing
  Diverging,  // backlog grew throughout while goodput did not improve
  Moving,     // still changing in some other way
};

// The state a run ended in, judged over its last K one-second windows.
// Plain data on purpose: the explainer sends it across a pipe as bytes.
struct FinalState {
  double goodput_ratio = 0;  // goodput / offered
  double retry_rate = 0;     // retries / offered
  double p99 = 0;            // seconds, successful requests only
  double goodput_drift = 0;  // change between the two halves of the K windows, as a fraction of the offered rate
  double backlog_drift = 0;  // same, for requests inside the system
  Trend trend = Trend::Moving;
  bool healthy = false;
  bool recovering = false;   // unhealthy, but measurably on its way back
};

struct RunResult {
  std::vector<Window> windows;
  std::vector<std::string> tiers;
  FinalState state;
  // Seconds after the end of the shock from which every window met the
  // goodput threshold; negative if that never happened.
  double recovery_time = -1;
  std::uint64_t trace_hash = 0;
  std::uint64_t events = 0;
};

FinalState assess(const std::vector<Window>& windows, const Histogram& recent_latency, const Scenario& scenario);

// Runs `world` from wherever its clock is until the system settles or the
// horizon is reached, and reports what it settled into.
RunResult finish(World& world);

// Builds a world for `scenario` and runs it to the end.
RunResult run(const Scenario& scenario, bool with_shock, std::ostream* trace = nullptr);

const char* to_string(Trend trend);

}  // namespace basin
