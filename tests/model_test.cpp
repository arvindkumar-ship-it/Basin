// Tests for the model layer: config, RPC, tiers, clients, and the logic
// that judges a run.

#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "engine/oracle.h"
#include "engine/run.h"
#include "model/balancer.h"
#include "model/config.h"
#include "model/tiers.h"
#include "model/world.h"
#include "test.h"

using namespace basin;

namespace {

template <class Fn>
std::string error_of(Fn fn) {
  try {
    fn();
  } catch (const std::runtime_error& error) {
    return error.what();
  }
  return "";
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// A simulator, a network and an RPC layer with nothing else in it.
struct Bench {
  Scenario scenario;
  Simulator sim{1};
  Network network{sim, LinkConfig{.latency = kMillisecond, .jitter = 0}};
  Rpc rpc{sim, network, scenario.network};
  Env env{sim, network, rpc, scenario.cost};
  NodeId caller = network.add_node("caller");
};

// Replies Ok after a fixed delay, and counts what it saw.
class SlowEndpoint : public Endpoint {
 public:
  SlowEndpoint(Bench& bench, Duration delay) : bench_(bench), delay_(delay), node_(bench.network.add_node("slow")) {}
  NodeId node() const override { return node_; }
  void receive(const Request&, ReplyFn reply) override {
    ++received;
    bench_.sim.after(delay_, [reply = std::move(reply)] { reply(Reply{}); });
  }
  int received = 0;

 private:
  Bench& bench_;
  Duration delay_;
  NodeId node_;
};

Task<> call_and_record(Bench& bench, Endpoint& to, Request request, Duration timeout, std::vector<Status>& statuses,
                       std::vector<Time>& times) {
  const Reply reply = co_await bench.rpc.call(bench.caller, to, request, timeout);
  statuses.push_back(reply.status);
  times.push_back(bench.sim.now());
}

}  // namespace

// ---- Config -----------------------------------------------------------------

TEST(config_set_field_parses_each_type_and_rejects_nonsense) {
  Scenario s;
  set_field(s, "client.max_retries", "5");
  set_field(s, "load.rho", " 0.25 ");
  set_field(s, "frontend.coalesce", "true");
  set_field(s, "client.backoff", "\"jitter\"");
  set_field(s, "disk.bandwidth", "1e6");
  CHECK_EQ(s.client.max_retries, 5);
  CHECK_NEAR(s.load.rho, 0.25, 1e-12);
  CHECK(s.frontend.coalesce);
  CHECK(s.client.backoff == "jitter");
  CHECK_NEAR(s.disk.bandwidth, 1e6, 1e-6);

  CHECK(contains(error_of([&] { set_field(s, "client.retries", "1"); }), "unknown setting"));
  CHECK(contains(error_of([&] { set_field(s, "client.max_retries", "many"); }), "expected a number"));
  CHECK(contains(error_of([&] { set_field(s, "client.max_retries", "1.5"); }), "expected a number"));
  CHECK(contains(error_of([&] { set_field(s, "frontend.coalesce", "yes"); }), "true or false"));
  CHECK(contains(error_of([&] { set_field(s, "rho", "1"); }), "section.key"));
}

TEST(config_file_loads_and_errors_carry_the_line_number) {
  const std::string path = "basin_config_test.toml";
  {
    std::ofstream file(path);
    file << "# comment\n[load]\nrho = 0.4   # trailing comment\n\n[shock]\ntype = \"pause\"  \ntarget = \"a#b\"\n";
  }
  const Scenario s = load_scenario(path);
  CHECK_NEAR(s.load.rho, 0.4, 1e-12);
  CHECK(s.shock.type == "pause");
  CHECK(s.shock.target == "a#b");  // '#' inside quotes is not a comment

  {
    std::ofstream file(path);
    file << "[load]\nrho = 0.4\nrhoo = 1\n";
  }
  CHECK(contains(error_of([&] { load_scenario(path); }), path + ":3: unknown setting 'load.rhoo'"));
  std::remove(path.c_str());
  CHECK(contains(error_of([] { load_scenario("does/not/exist.toml"); }), "cannot open"));
}

TEST(config_every_dumped_field_can_be_set_back) {
  Scenario original;
  original.client.max_retries = 9;
  original.shock.type = "cache_flush";
  Scenario copy;
  for (const auto& [key, value] : dump_fields(original)) set_field(copy, key, value);
  CHECK(dump_fields(copy) == dump_fields(original));
  CHECK_EQ(copy.client.max_retries, 9);
}

TEST(validate_names_the_bad_setting) {
  Scenario s;
  s.client.backoff = "sometimes";
  CHECK(contains(error_of([&] { validate(s); }), "client.backoff"));
  s = Scenario{};
  s.shock.start = 500;
  CHECK(contains(error_of([&] { validate(s); }), "run.horizon"));
  s = Scenario{};
  s.shock.type = "pause";
  s.shock.target = "nowhere";
  CHECK(contains(error_of([&] { World world(s, true); }), "nowhere"));
}

// ---- Rpc --------------------------------------------------------------------

TEST(rpc_returns_the_reply_or_the_timeout_whichever_is_first) {
  Bench bench;
  SlowEndpoint slow(bench, 50 * kMillisecond);
  std::vector<Status> statuses;
  std::vector<Time> times;
  bench.sim.spawn(call_and_record(bench, slow, Request{}, 100 * kMillisecond, statuses, times));
  bench.sim.spawn(call_and_record(bench, slow, Request{}, 20 * kMillisecond, statuses, times));
  bench.sim.run_until(kSecond);

  // The second call times out first; its late reply is silently dropped.
  CHECK_EQ(statuses.size(), 2u);
  CHECK(statuses[0] == Status::Timeout);
  CHECK_EQ(times[0], 20 * kMillisecond);
  CHECK(statuses[1] == Status::Ok);
  CHECK_EQ(times[1], 52 * kMillisecond);  // 1 ms there, 50 ms of work, 1 ms back
  CHECK_EQ(slow.received, 2);
}

// ---- Service ----------------------------------------------------------------

namespace {

// A tier whose handler does nothing: all the time goes into CPU work.
class Plain : public Service {
 public:
  Plain(Env& env, const ServiceConfig& config) : Service(env, "plain", config) {}
  std::vector<std::uint64_t> served;

 protected:
  Task<Reply> handle(Request request) override {
    served.push_back(request.id);
    co_return Reply{};
  }
};

ServiceConfig one_worker(double work_ms) {
  ServiceConfig config;
  config.cores = 1;
  config.workers = 1;
  config.work_units = work_ms;
  config.exponential_work = false;
  return config;
}

}  // namespace

TEST(service_bounded_queue_rejects_instead_of_waiting) {
  Bench bench;
  ServiceConfig config = one_worker(10);
  config.queue_limit = 2;
  Plain tier(bench.env, config);
  tier.start();

  std::vector<Status> statuses;
  std::vector<Time> times;
  for (std::uint64_t id = 0; id < 5; ++id) {
    bench.sim.spawn(call_and_record(bench, tier, Request{.id = id}, kSecond, statuses, times));
  }
  bench.sim.run_until(kSecond);

  // The worker is parked until the event loop runs, so the first arrivals
  // fill the queue and the rest are turned away at once.
  int ok = 0, rejected = 0;
  for (Status s : statuses) (s == Status::Ok ? ok : rejected) += 1;
  CHECK_EQ(ok, 2);
  CHECK_EQ(rejected, 3);
  CHECK_EQ(tier.stats().rejected, 3u);
  CHECK(times.front() < 5 * kMillisecond);  // rejections come back immediately
}

TEST(service_lifo_serves_the_newest_request_first) {
  Bench bench;
  ServiceConfig config = one_worker(10);
  config.lifo = true;
  Plain tier(bench.env, config);
  tier.start();
  std::vector<Status> statuses;
  std::vector<Time> times;
  for (std::uint64_t id = 0; id < 4; ++id) {
    bench.sim.spawn(call_and_record(bench, tier, Request{.id = id}, kSecond, statuses, times));
  }
  bench.sim.run_until(kSecond);
  CHECK(tier.served == (std::vector<std::uint64_t>{3, 2, 1, 0}));
}

TEST(service_sheds_requests_that_cannot_make_their_deadline) {
  Bench bench;
  ServiceConfig config = one_worker(10);
  config.shed_expired = true;
  Plain tier(bench.env, config);
  tier.start();
  std::vector<Status> statuses;
  std::vector<Time> times;
  // Ten requests, each needing 10 ms, all due within 35 ms: only the first
  // three can be done in time. The rest must not be worked on at all.
  for (std::uint64_t id = 0; id < 10; ++id) {
    bench.sim.spawn(call_and_record(bench, tier, Request{.id = id}, 35 * kMillisecond, statuses, times));
  }
  bench.sim.run_until(kSecond);
  CHECK(tier.served == (std::vector<std::uint64_t>{0, 1, 2}));
  CHECK_EQ(tier.stats().shed, 7u);
  CHECK_NEAR(to_seconds(tier.cpu().busy_time()), 0.030, 0.001);
}

TEST(service_without_shedding_wastes_work_on_abandoned_requests) {
  Bench bench;
  const ServiceConfig config = one_worker(10);
  Plain tier(bench.env, config);
  tier.start();
  std::vector<Status> statuses;
  std::vector<Time> times;
  for (std::uint64_t id = 0; id < 10; ++id) {
    bench.sim.spawn(call_and_record(bench, tier, Request{.id = id}, 35 * kMillisecond, statuses, times));
  }
  bench.sim.run_until(kSecond);
  int ok = 0;
  for (Status s : statuses) ok += s == Status::Ok;
  CHECK_EQ(ok, 3);
  CHECK_EQ(tier.served.size(), 10u);  // all ten were processed, seven for nobody
}

TEST(service_memory_pressure_makes_a_long_queue_slower_to_serve) {
  auto time_to_drain = [](double slope) {
    Bench bench;
    ServiceConfig config = one_worker(1);
    config.pressure_threshold = 10;
    config.pressure_slope = slope;
    Plain tier(bench.env, config);
    tier.start();
    for (int i = 0; i < 200; ++i) tier.receive(Request{}, [](Reply) {});
    Time drained = 0;
    while (tier.backlog() > 0) {
      bench.sim.run_until(bench.sim.now() + kMillisecond);
      drained = bench.sim.now();
    }
    return to_seconds(drained);
  };
  CHECK_NEAR(time_to_drain(0), 0.200, 0.005);
  CHECK(time_to_drain(1) > 1.0);
}

TEST(service_crash_loses_the_queue_and_ignores_requests_until_restart) {
  Bench bench;
  const ServiceConfig config = one_worker(10);
  Plain tier(bench.env, config);
  tier.start();
  int replies = 0;
  for (int i = 0; i < 5; ++i) tier.receive(Request{}, [&](Reply) { ++replies; });
  bench.sim.run_until(15 * kMillisecond);  // one done, one in progress
  tier.crash();
  tier.receive(Request{}, [&](Reply) { ++replies; });
  bench.sim.run_until(kSecond);
  CHECK_EQ(replies, 1);
  tier.restart();
  tier.receive(Request{}, [&](Reply) { ++replies; });
  bench.sim.run_until(2 * kSecond);
  CHECK_EQ(replies, 2);
}

// ---- Cache and balancer -------------------------------------------------------

TEST(cache_entries_expire_after_their_ttl) {
  Bench bench;
  CacheConfig config;
  config.ttl = 1.0;
  CacheNode cache(bench.env, config);
  cache.start();
  std::vector<Status> statuses;
  std::vector<Time> times;
  auto get_at = [&](Time when) {
    bench.sim.at(when, [&] {
      bench.sim.spawn(call_and_record(bench, cache, Request{.key = 7, .op = Op::Get}, kSecond, statuses, times));
    });
  };
  get_at(0);
  bench.sim.at(100 * kMillisecond, [&] { bench.rpc.notify(bench.caller, cache, Request{.key = 7, .op = Op::Put}); });
  get_at(500 * kMillisecond);
  get_at(1500 * kMillisecond);
  bench.sim.run_until(3 * kSecond);
  CHECK(statuses == (std::vector<Status>{Status::Miss, Status::Ok, Status::Miss}));
}

TEST(balancer_ejects_a_replica_that_stops_answering_and_readmits_it) {
  Bench bench;
  ReplicaConfig replica_config;
  BalancerConfig balancer_config;
  Replica a(bench.env, "a", replica_config), b(bench.env, "b", replica_config);
  a.start();
  b.start();
  Balancer balancer(bench.env, bench.caller, balancer_config, {&a, &b});
  balancer.start();

  bench.sim.run_until(5 * kSecond);
  CHECK_EQ(balancer.healthy_count(), 2);

  a.cpu().pause(10 * kSecond);
  bench.sim.run_until(10 * kSecond);
  CHECK_EQ(balancer.healthy_count(), 1);
  for (int i = 0; i < 4; ++i) CHECK(balancer.pick() == &b);

  bench.sim.run_until(25 * kSecond);
  CHECK_EQ(balancer.healthy_count(), 2);
  CHECK_EQ(balancer.ejections(), 1u);
}

// ---- Judging a run ------------------------------------------------------------

namespace {

std::vector<Window> windows_of(int count, std::uint64_t offered, std::uint64_t good, std::uint64_t retries,
                               std::uint64_t backlog_start, std::int64_t backlog_step) {
  std::vector<Window> windows;
  for (int i = 0; i < count; ++i) {
    Window w;
    w.end = i + 1;
    w.offered = offered;
    w.good = good;
    w.retries = retries;
    w.backlog = static_cast<std::uint64_t>(static_cast<std::int64_t>(backlog_start) + backlog_step * i);
    windows.push_back(w);
  }
  return windows;
}

Histogram latencies_around(Duration value) {
  Histogram h;
  for (int i = 0; i < 100; ++i) h.record(value);
  return h;
}

}  // namespace

TEST(assess_applies_all_three_health_conditions) {
  Scenario s;  // 700 req/s, goodput >= 0.9, retries <= 0.05, slo 1 s
  const Histogram fast = latencies_around(50 * kMillisecond);

  FinalState ok = assess(windows_of(20, 700, 700, 0, 5, 0), fast, s);
  CHECK(ok.healthy && ok.trend == Trend::Steady && !ok.recovering);

  CHECK(!assess(windows_of(20, 700, 600, 0, 5, 0), fast, s).healthy);   // goodput 0.86
  CHECK(!assess(windows_of(20, 700, 700, 70, 5, 0), fast, s).healthy);  // retry rate 0.10
  CHECK(!assess(windows_of(20, 700, 700, 0, 5, 0), latencies_around(2 * kSecond), s).healthy);  // p99 over SLO
}

TEST(assess_tells_stuck_from_draining_from_diverging) {
  Scenario s;
  const Histogram none;
  const FinalState diverging = assess(windows_of(20, 700, 0, 2100, 1000, 500), none, s);
  CHECK(diverging.trend == Trend::Diverging && !diverging.recovering);

  const FinalState draining = assess(windows_of(20, 700, 100, 0, 20000, -300), none, s);
  CHECK(!draining.healthy && draining.recovering);

  const FinalState stuck = assess(windows_of(20, 700, 100, 0, 900, 0), none, s);
  CHECK(!stuck.healthy && !stuck.recovering && stuck.trend == Trend::Steady);
}

TEST(classify_only_calls_it_metastable_when_the_baseline_is_healthy) {
  FinalState healthy, degraded, recovering;
  healthy.healthy = true;
  recovering.recovering = true;
  CHECK(classify(healthy, healthy) == Verdict::Stable);
  CHECK(classify(healthy, degraded) == Verdict::Metastable);
  CHECK(classify(healthy, recovering) == Verdict::Recovering);
  CHECK(classify(degraded, degraded) == Verdict::Overloaded);
}
