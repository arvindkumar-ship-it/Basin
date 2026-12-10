// End-to-end tests: whole simulated systems, run through the oracle. These
// are the Phase 1 gate from the project blueprint, kept as tests so that
// it cannot quietly stop being true.

#include <initializer_list>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "engine/calibrate.h"
#include "engine/explain.h"
#include "engine/oracle.h"
#include "model/config.h"
#include "test.h"

using namespace basin;

namespace {

using Overrides = std::initializer_list<std::pair<const char*, const char*>>;

Scenario scenario(const std::string& name, Overrides overrides = {}) {
  Scenario s = load_scenario(std::string(BASIN_SCENARIO_DIR) + "/" + name + ".toml");
  for (const auto& [key, value] : overrides) set_field(s, key, value);
  return s;
}

std::string verdict(const std::string& name, Overrides overrides = {}) {
  return to_string(judge(scenario(name, overrides)).verdict);
}

#define CHECK_VERDICT(expected, ...)                                                        \
  do {                                                                                      \
    const std::string got = verdict(__VA_ARGS__);                                           \
    if (got != (expected)) {                                                                \
      testing::fail(__FILE__, __LINE__, "verdict(" #__VA_ARGS__ "): got " + got + ", expected " + (expected)); \
    }                                                                                       \
  } while (false)

// A small, fast system that still goes through a full retry storm.
Scenario tiny_storm(std::uint64_t seed) {
  Scenario s = scenario("retry_storm");
  s.frontend.cores = 1;
  s.frontend.workers = 8;
  s.load.capacity = 125;
  s.run.warmup = 5;
  s.run.horizon = 40;
  s.shock.start = 10;
  s.shock.duration = 5;
  s.oracle.settle = 5;
  s.run.seed = seed;
  return s;
}

}  // namespace

// ---- Gate 1: same seed, same run, every time ----------------------------------

TEST(gate_same_seed_gives_identical_event_log_100_times) {
  std::ostringstream first_log;
  const RunResult first = run(tiny_storm(11), true, &first_log);
  CHECK(first.events > 100000);       // a real run, not an empty one
  CHECK(!first.state.healthy);        // and it did go through the storm

  for (int i = 0; i < 3; ++i) {
    std::ostringstream log;
    run(tiny_storm(11), true, &log);
    CHECK(log.str() == first_log.str());  // byte for byte
  }
  int identical = 0;
  for (int i = 0; i < 100; ++i) {
    const RunResult again = run(tiny_storm(11), true);
    identical += again.trace_hash == first.trace_hash && again.events == first.events;
  }
  CHECK_EQ(identical, 100);
}

TEST(a_different_seed_gives_a_different_run) {
  CHECK(run(tiny_storm(11), true).trace_hash != run(tiny_storm(12), true).trace_hash);
}

TEST(baseline_traffic_is_identical_with_and_without_the_shock) {
  // The flush changes what happens to requests, never which requests
  // arrive: both runs must see the same number of arrivals every second.
  const OracleResult result = judge(scenario("cache_stampede"));
  const auto& a = result.baseline.windows;
  const auto& b = result.shocked.windows;
  std::size_t differing = 0;
  for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) differing += a[i].offered != b[i].offered;
  CHECK_EQ(differing, 0u);
  CHECK(a.size() > 60);
}

// ---- Gate 2: the known patterns are caught -------------------------------------

TEST(gate_retry_storm_is_metastable) { CHECK_VERDICT("metastable", "retry_storm"); }
TEST(gate_cache_stampede_is_metastable) { CHECK_VERDICT("metastable", "cache_stampede"); }
TEST(gate_gc_spiral_is_metastable) { CHECK_VERDICT("metastable", "gc_spiral"); }
TEST(gate_health_flapping_is_metastable) { CHECK_VERDICT("metastable", "health_flapping"); }
TEST(gate_connection_storm_is_metastable) { CHECK_VERDICT("metastable", "connection_storm"); }

// ---- Gate 3: the known mitigations make it healthy ------------------------------

TEST(gate_retry_storm_mitigations) {
  CHECK_VERDICT("stable", "retry_storm", {{"client.retry_budget", "0.1"}});
  CHECK_VERDICT("stable", "retry_storm", {{"frontend.shed_expired", "true"}});
  CHECK_VERDICT("stable", "retry_storm", {{"frontend.queue_limit", "200"}});
}

TEST(backoff_alone_does_not_end_a_retry_storm) {
  // Open-loop clients keep arriving at the same rate however long each one
  // waits between attempts, so backoff delays the retries without removing
  // any. Kept as a test because it is the opposite of the usual advice.
  CHECK_VERDICT("metastable", "retry_storm", {{"client.backoff", "jitter"}});
}

TEST(gate_cache_stampede_mitigations) {
  CHECK_VERDICT("stable", "cache_stampede", {{"frontend.coalesce", "true"}});
  CHECK_VERDICT("stable", "cache_stampede", {{"database.queue_limit", "64"}});
}

TEST(gate_gc_spiral_mitigation) { CHECK_VERDICT("stable", "gc_spiral", {{"frontend.queue_limit", "150"}}); }

TEST(gate_health_flapping_mitigation) {
  CHECK_VERDICT("stable", "health_flapping", {{"replica.isolated_health", "true"}});
}

TEST(gate_connection_storm_mitigations) {
  CHECK_VERDICT("stable", "connection_storm", {{"client.reconnect_backoff", "true"}});
  CHECK_VERDICT("stable", "connection_storm", {{"frontend.queue_limit", "128"}});
}

// ---- Gate 4: no false positives where there is no feedback loop -----------------

TEST(gate_no_false_positives_without_a_feedback_loop) {
  // No retries and at most half load: whatever backlog a shock leaves
  // behind can only drain. Every one of these must come out stable.
  int wrong = 0;
  for (const char* rho : {"0.3", "0.5"}) {
    for (const char* magnitude : {"1.5", "3"}) {
      for (const char* duration : {"5", "30"}) {
        for (const char* seed : {"1", "2"}) {
          wrong += verdict("retry_storm", {{"client.max_retries", "0"},
                                           {"load.rho", rho},
                                           {"shock.magnitude", magnitude},
                                           {"shock.duration", duration},
                                           {"run.seed", seed}}) != "stable";
        }
      }
    }
  }
  CHECK_EQ(wrong, 0);
}

// ---- Explainer and calibration ---------------------------------------------------

TEST(explainer_finds_the_mechanism_behind_the_gc_spiral) {
  const Explanation explanation = explain(scenario("gc_spiral"));
  CHECK(!explanation.shocked.state.healthy);
  bool pressure_matters = false, coalescing_matters = true, tried_retries = false;
  for (const CounterfactualResult& r : explanation.results) {
    if (r.name == "no-memory-pressure") pressure_matters = r.state.healthy;
    if (r.name == "coalesce") coalescing_matters = r.state.healthy;
    if (r.name == "no-retries") tried_retries = true;
  }
  CHECK(pressure_matters);     // switching the pressure off lets it recover
  CHECK(!coalescing_matters);  // an unrelated change does not
  CHECK(!tried_retries);       // this scenario has no retries to switch off
}

TEST(explainer_replay_is_deterministic) {
  const Explanation a = explain(scenario("gc_spiral"));
  const Explanation b = explain(scenario("gc_spiral"));
  CHECK_EQ(a.results.size(), b.results.size());
  for (std::size_t i = 0; i < a.results.size(); ++i) {
    CHECK(a.results[i].state.goodput_ratio == b.results[i].state.goodput_ratio);
    CHECK(a.results[i].recovery_time == b.results[i].recovery_time);
  }
}

TEST(scenario_files_state_their_measured_capacity) {
  for (const char* name : {"retry_storm", "cache_stampede", "gc_spiral", "health_flapping", "connection_storm"}) {
    const Scenario s = scenario(name);
    CHECK_NEAR(saturation_throughput(s), s.load.capacity, 0.03 * s.load.capacity);
  }
}
