// Tests for binary mode: real programs under ptrace. They are skipped,
// loudly, where the environment does not allow tracing.

#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#include "binary/binary_service.h"
#include "engine/calibrate.h"
#include "engine/oracle.h"
#include "model/config.h"
#include "test.h"

using namespace basin;

namespace {

bool tracing_works() {
  static const bool works = [] {
    try {
      Tracee probe({"/bin/true"}, Tracee::Progress::Auto);
      return true;
    } catch (const std::exception& error) {
      std::printf("    binary-mode tests skipped: %s\n", error.what());
      return false;
    }
  }();
  return works;
}

struct Bench {
  Scenario scenario;
  Simulator sim{1};
  Network network{sim, LinkConfig{.latency = kMillisecond, .jitter = 0}};
  Rpc rpc{sim, network, scenario.network};
  Env env{sim, network, rpc, scenario.cost};
  NodeId caller = network.add_node("caller");
};

Task<> call(Bench& bench, Endpoint& to, std::vector<Status>& statuses, std::vector<Time>& times) {
  const Reply reply = co_await bench.rpc.call(bench.caller, to, Request{.id = 7}, 5 * kSecond);
  statuses.push_back(reply.status);
  times.push_back(bench.sim.now());
}

Scenario binary_storm() {
  Scenario s = load_scenario(std::string(BASIN_SCENARIO_DIR) + "/server_retry_storm.toml");
  s.run.topology = "binary";
  // The right cost depends on the machine and on the progress source, so
  // it is measured here rather than taken from the file.
  s.binary.ns_per_progress = fit_binary_cost(s);
  return s;
}

}  // namespace

TEST(binary_program_sees_virtual_time_threads_and_sockets) {
  if (!tracing_works()) return;
  Bench bench;
  ServiceConfig tier;
  tier.cores = 2;
  tier.workers = 1;
  BinaryConfig binary;
  binary.command = "probe";
  binary.ns_per_progress = 0;  // only sleeping moves the clock: makes the program's own checks exact

  const auto started = std::chrono::steady_clock::now();
  BinaryService service(bench.env, "probe", tier, binary);
  service.start();
  std::vector<Status> statuses;
  std::vector<Time> times;
  bench.sim.at(10 * kSecond, [&] { bench.sim.spawn(call(bench, service, statuses, times)); });
  bench.sim.run_until(20 * kSecond);
  const std::chrono::duration<double> real = std::chrono::steady_clock::now() - started;

  // The probe only answers if its clock, sleep, lock and join checks passed.
  CHECK_EQ(statuses.size(), 1u);
  CHECK(!statuses.empty() && statuses[0] == Status::Ok);
  CHECK(!times.empty() && times[0] >= 10 * kSecond && times[0] < 10 * kSecond + 10 * kMillisecond);
  // It slept 3.3 virtual seconds on the way. None of that was real waiting.
  CHECK(real.count() < 2.0);
}

TEST(binary_retry_storm_is_caught_and_its_mitigation_holds) {
  if (!tracing_works()) return;
  Scenario s = binary_storm();
  CHECK(std::string(to_string(judge(s).verdict)) == "metastable");
  s.client.retry_budget = 0.1;
  CHECK(std::string(to_string(judge(s).verdict)) == "stable");
}

TEST(binary_and_model_agree_on_capacity) {
  if (!tracing_works()) return;
  Scenario s = binary_storm();
  const double binary_capacity = saturation_throughput(s, 0.05);
  s.run.topology = "single";
  const double model_capacity = saturation_throughput(s, 0.05);
  CHECK_NEAR(binary_capacity, model_capacity, 0.15 * model_capacity);
}
