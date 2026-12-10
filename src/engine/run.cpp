#include "engine/run.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace basin {
namespace {

struct Mean {
  double good = 0;
  double backlog = 0;
};

Mean mean_of(std::span<const Window> windows) {
  Mean m;
  for (const Window& w : windows) {
    m.good += static_cast<double>(w.good);
    m.backlog += static_cast<double>(w.backlog);
  }
  const auto n = static_cast<double>(windows.size());
  return {m.good / n, m.backlog / n};
}

// True if the backlog was higher at every point in the second half of the
// windows than at any point in the first half. Comparing means is not
// enough to call a backlog divergent: one that swings up and down can have
// a higher mean in the later half purely by where the swings fall.
bool grew_throughout(std::span<const Window> windows) {
  const auto by_backlog = [](const Window& a, const Window& b) { return a.backlog < b.backlog; };
  const auto early = windows.first(windows.size() / 2);
  const auto late = windows.subspan(windows.size() / 2);
  return std::ranges::min_element(late, by_backlog)->backlog > std::ranges::max_element(early, by_backlog)->backlog;
}

double recovery_time(const std::vector<Window>& windows, const Scenario& scenario) {
  // Walk backwards to the last window that missed the threshold. Recovery
  // is the moment after it, provided at least one good window follows.
  const double shock_end = scenario.shock.end();
  double recovered_at = -1;
  for (auto w = windows.rbegin(); w != windows.rend() && w->end > shock_end; ++w) {
    const bool ok = static_cast<double>(w->good) >= scenario.oracle.goodput_min * static_cast<double>(w->offered);
    if (!ok) break;
    recovered_at = w->end - 1.0;
  }
  return recovered_at < 0 ? -1 : std::max(0.0, recovered_at - shock_end);
}

}  // namespace

const char* to_string(Trend trend) {
  switch (trend) {
    case Trend::Steady: return "steady";
    case Trend::Diverging: return "diverging";
    case Trend::Moving: return "moving";
  }
  return "?";
}

FinalState assess(const std::vector<Window>& windows, const Histogram& recent_latency, const Scenario& scenario) {
  FinalState state;
  const auto k = std::min<std::size_t>(windows.size(), static_cast<std::size_t>(scenario.oracle.windows));
  if (k < 2) return state;
  const std::span<const Window> tail(windows.data() + windows.size() - k, k);

  double offered = 0, good = 0, retries = 0;
  for (const Window& w : tail) {
    offered += static_cast<double>(w.offered);
    good += static_cast<double>(w.good);
    retries += static_cast<double>(w.retries);
  }
  if (offered > 0) {
    state.goodput_ratio = good / offered;
    state.retry_rate = retries / offered;
  }
  state.p99 = to_seconds(recent_latency.quantile(0.99));

  // One-second windows of a Poisson workload are noisy, so drift is
  // measured between the means of the two halves of the tail rather than
  // window to window.
  const Mean early = mean_of(tail.first(k / 2));
  const Mean late = mean_of(tail.subspan(k / 2));
  const double rate = scenario.load.rate();
  state.goodput_drift = (late.good - early.good) / rate;
  state.backlog_drift = (late.backlog - early.backlog) / rate;

  const double eps = scenario.oracle.epsilon;
  if (std::abs(state.goodput_drift) < eps && std::abs(state.backlog_drift) < eps) {
    state.trend = Trend::Steady;
  } else if (state.backlog_drift >= eps && state.goodput_drift < eps && grew_throughout(tail)) {
    state.trend = Trend::Diverging;
  }

  state.healthy = state.goodput_ratio >= scenario.oracle.goodput_min &&
                  state.retry_rate <= scenario.oracle.retry_max && state.p99 <= scenario.client.slo;
  state.recovering = !state.healthy && (state.backlog_drift <= -eps || state.goodput_drift >= eps);
  return state;
}

RunResult finish(World& world) {
  const Scenario& scenario = world.scenario();
  const Time horizon = seconds(scenario.run.horizon);
  // Runs with and without a shock use the same earliest stopping time, so
  // their steady states are measured over comparable stretches.
  const Time earliest_stop = seconds(scenario.shock.end() + scenario.oracle.settle);

  FinalState state;
  while (world.sim().now() < horizon) {
    world.advance_window();
    if (world.sim().now() < earliest_stop) continue;
    state = assess(world.metrics().windows(), world.metrics().recent_latency(), scenario);
    // Only a healthy steady state ends a run early. It is tempting to stop
    // as soon as a degraded run "looks stuck" too, but every cheap test for
    // stuck was wrong somewhere: replicas being ejected and readmitted in
    // turn average out flat for a minute and then resynchronise, and a
    // backlog of stale handshakes keeps growing for a while before backoff
    // lets it drain. A false "metastable" is the costliest mistake this
    // tool can make, so degraded runs are always watched to the horizon.
    if (state.trend == Trend::Steady && state.healthy) break;
  }

  RunResult result;
  result.windows = world.metrics().windows();
  result.tiers = world.metrics().tiers();
  result.state = assess(result.windows, world.metrics().recent_latency(), scenario);
  result.recovery_time = recovery_time(result.windows, scenario);
  result.trace_hash = world.sim().trace_hash();
  result.events = world.sim().events_run();
  return result;
}

RunResult run(const Scenario& scenario, bool with_shock, std::ostream* trace) {
  World world(scenario, with_shock);
  world.sim().trace_to(trace);
  return finish(world);
}

}  // namespace basin
