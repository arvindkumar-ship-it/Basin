#include "engine/calibrate.h"

#include "engine/run.h"

namespace basin {
namespace {

bool sustains(Scenario probe, double rate) {
  probe.load.capacity = rate;
  probe.load.rho = 1.0;
  const FinalState state = run(probe, /*with_shock=*/false).state;
  return state.goodput_ratio >= 0.98 && state.trend != Trend::Diverging;
}

}  // namespace

double saturation_throughput(const Scenario& scenario, double tolerance) {
  Scenario probe = scenario;
  probe.client.max_retries = 0;
  probe.client.timeout = probe.client.slo;
  // No shock is scheduled, but the run loop still uses these to decide how
  // long to watch before trusting a steady state.
  probe.shock.start = probe.run.warmup;
  probe.shock.duration = 0;

  double low = 0;
  double high = scenario.load.capacity;
  while (sustains(probe, high)) {
    low = high;
    high *= 2;
  }
  while (high - low > tolerance * high) {
    const double middle = (low + high) / 2;
    (sustains(probe, middle) ? low : high) = middle;
  }
  return low;
}

double fit_binary_cost(const Scenario& scenario) {
  Scenario probe = scenario;
  probe.binary.ns_per_progress = 1;
  probe.load.rho = 0.2;
  probe.client.max_retries = 0;
  probe.frontend.exponential_work = false;
  probe.shock.start = probe.run.warmup;
  probe.shock.duration = 0;

  const RunResult result = run(probe, /*with_shock=*/false);
  double utilization = 0;
  int windows = 0;
  for (const Window& w : result.windows) {
    if (w.end <= probe.run.warmup) continue;  // leave out program start-up
    utilization += w.utilization.at(0);
    ++windows;
  }
  utilization /= windows;

  // utilization = rate * (progress per request * 1 ns) / cores
  const double progress_per_request = utilization * probe.frontend.cores / probe.load.rate() * 1e9;
  return probe.frontend.work_units * probe.cost.ns_per_unit / progress_per_request;
}

}  // namespace basin
