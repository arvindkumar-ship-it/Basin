// Tests for the runtime: clock, tasks, CPU scheduler, network, disk.

#include <cmath>
#include <vector>

#include "core/cpu.h"
#include "core/disk.h"
#include "core/histogram.h"
#include "core/network.h"
#include "core/rng.h"
#include "core/sim.h"
#include "core/sync.h"
#include "test.h"

using namespace basin;

// ---- Rng --------------------------------------------------------------------

TEST(rng_same_seed_same_sequence) {
  Rng a(42), b(42);
  for (int i = 0; i < 1000; ++i) CHECK(a.next() == b.next());
}

TEST(rng_stream_is_a_function_of_seed_and_name) {
  CHECK(Rng::stream(7, "clients").next() == Rng::stream(7, "clients").next());
  CHECK(Rng::stream(7, "clients").next() != Rng::stream(7, "network").next());
  CHECK(Rng::stream(7, "clients").next() != Rng::stream(8, "clients").next());
}

TEST(rng_exponential_has_the_requested_mean) {
  Rng rng(1);
  double sum = 0;
  const int n = 200000;
  for (int i = 0; i < n; ++i) sum += rng.exponential(3.0);
  CHECK_NEAR(sum / n, 3.0, 0.03);
}

TEST(rng_below_stays_in_range_and_covers_it) {
  Rng rng(1);
  std::vector<int> seen(7, 0);
  for (int i = 0; i < 7000; ++i) ++seen[rng.below(7)];
  for (int count : seen) CHECK(count > 800 && count < 1200);
}

// ---- Simulator --------------------------------------------------------------

TEST(sim_runs_events_in_time_order_and_breaks_ties_by_insertion) {
  Simulator sim(1);
  std::vector<int> order;
  sim.at(20, [&] { order.push_back(3); });
  sim.at(10, [&] { order.push_back(1); });
  sim.at(10, [&] { order.push_back(2); });
  sim.at(30, [&] { order.push_back(4); });
  sim.run_until(25);
  CHECK(order == (std::vector<int>{1, 2, 3}));
  CHECK_EQ(sim.now(), 25);
  sim.run_until(100);
  CHECK_EQ(order.size(), 4u);
}

TEST(sim_event_scheduled_for_now_runs_after_events_already_due) {
  Simulator sim(1);
  std::vector<int> order;
  sim.at(5, [&] {
    order.push_back(1);
    sim.at(5, [&] { order.push_back(3); });
  });
  sim.at(5, [&] { order.push_back(2); });
  sim.run_until(5);
  CHECK(order == (std::vector<int>{1, 2, 3}));
}

static Task<int> add_after(Simulator& sim, Duration delay, int a, int b) {
  co_await sim.sleep(delay);
  co_return a + b;
}

static Task<> record_sum(Simulator& sim, int& out, Time& finished_at) {
  const int first = co_await add_after(sim, 10, 1, 2);
  const int second = co_await add_after(sim, 5, first, 10);
  out = second;
  finished_at = sim.now();
}

TEST(task_awaits_nested_tasks_and_time_passes_only_in_sleep) {
  Simulator sim(1);
  int result = 0;
  Time finished_at = -1;
  sim.spawn(record_sum(sim, result, finished_at));
  CHECK_EQ(result, 0);  // suspended in the first sleep
  sim.run_until(100);
  CHECK_EQ(result, 13);
  CHECK_EQ(finished_at, 15);
}

struct Sentinel {
  int& destroyed;
  ~Sentinel() { ++destroyed; }
};

static Task<> sleep_forever(Simulator& sim, int& destroyed) {
  Sentinel sentinel{destroyed};
  co_await sim.sleep(1'000'000 * kSecond);
}

TEST(sim_shutdown_destroys_tasks_that_never_finished) {
  int destroyed = 0;
  {
    Simulator sim(1);
    for (int i = 0; i < 3; ++i) sim.spawn(sleep_forever(sim, destroyed));
    sim.run_until(kSecond);
    CHECK_EQ(destroyed, 0);
  }
  CHECK_EQ(destroyed, 3);
}

TEST(sim_trace_hash_depends_on_content_and_time) {
  Simulator a(1), b(1), c(1);
  a.trace("x", 1, 2);
  b.trace("x", 1, 2);
  c.run_until(1);
  c.trace("x", 1, 2);
  CHECK(a.trace_hash() == b.trace_hash());
  CHECK(a.trace_hash() != c.trace_hash());
}

// ---- Sync -------------------------------------------------------------------

static Task<> critical_section(Simulator& sim, Mutex& mutex, Duration hold, std::vector<Time>& entered) {
  co_await mutex.lock();
  entered.push_back(sim.now());
  co_await sim.sleep(hold);
  mutex.unlock();
}

TEST(mutex_admits_one_task_at_a_time_in_arrival_order) {
  Simulator sim(1);
  Mutex mutex(sim);
  std::vector<Time> entered;
  for (int i = 0; i < 3; ++i) sim.spawn(critical_section(sim, mutex, 10, entered));
  sim.run_until(100);
  CHECK(entered == (std::vector<Time>{0, 10, 20}));
  CHECK(!mutex.locked());
}

static Task<> await_completion(Completion<int>& completion, int& out) { out = co_await completion; }

TEST(completion_first_set_wins) {
  Simulator sim(1);
  Completion<int> completion(sim);
  int seen = 0;
  sim.spawn(await_completion(completion, seen));
  sim.at(5, [&] { CHECK(completion.set(7)); });
  sim.at(6, [&] { CHECK(!completion.set(8)); });
  sim.run_until(10);
  CHECK_EQ(seen, 7);
}

// ---- Cpu --------------------------------------------------------------------

static Task<> burn(Simulator& sim, Cpu& cpu, Duration work, std::vector<Time>& finished) {
  co_await cpu.run(work);
  finished.push_back(sim.now());
}

TEST(cpu_idle_core_runs_work_in_exactly_its_cpu_time) {
  Simulator sim(1);
  Cpu cpu(sim, 1, kMillisecond);
  std::vector<Time> finished;
  sim.spawn(burn(sim, cpu, 7 * kMillisecond + 300, finished));
  sim.run_until(kSecond);
  CHECK_EQ(finished.at(0), 7 * kMillisecond + 300);
  CHECK_EQ(cpu.busy_time(), 7 * kMillisecond + 300);
}

TEST(cpu_more_tasks_than_cores_share_by_time_slicing) {
  Simulator sim(1);
  Cpu cpu(sim, 2, kMillisecond);
  std::vector<Time> finished;
  for (int i = 0; i < 4; ++i) sim.spawn(burn(sim, cpu, 10 * kMillisecond, finished));
  sim.run_until(kSecond);
  // 40 ms of work on 2 cores cannot finish before 20 ms, and with round
  // robin nobody finishes much earlier than everybody else.
  CHECK_EQ(finished.size(), 4u);
  CHECK_EQ(finished.back(), 20 * kMillisecond);
  CHECK(finished.front() >= 19 * kMillisecond);
  CHECK_EQ(cpu.busy_time(), 40 * kMillisecond);
}

TEST(cpu_pause_stalls_everything_for_its_length) {
  Simulator sim(1);
  Cpu cpu(sim, 1, kMillisecond);
  std::vector<Time> finished;
  sim.spawn(burn(sim, cpu, 10 * kMillisecond, finished));
  sim.at(5 * kMillisecond, [&] { cpu.pause(100 * kMillisecond); });
  sim.run_until(kSecond);
  CHECK(cpu.busy_time() == 10 * kMillisecond);
  CHECK_NEAR(finished.at(0), 110 * kMillisecond, kMillisecond);
}

static Task<> job(Simulator& sim, Cpu& cpu, Duration work, double& total_sojourn, int& done) {
  const Time arrived = sim.now();
  co_await cpu.run(work);
  total_sojourn += to_seconds(sim.now() - arrived);
  ++done;
}

static Task<> poisson_jobs(Simulator& sim, Cpu& cpu, double rate, double mean_work, int count, double& total_sojourn,
                           int& done) {
  Rng rng(99);
  for (int i = 0; i < count; ++i) {
    co_await sim.sleep(seconds(rng.exponential(1.0 / rate)));
    sim.spawn(job(sim, cpu, seconds(rng.exponential(mean_work)), total_sojourn, done));
  }
}

// The capacity model has to produce the right amount of queueing, not just
// queueing. For Poisson arrivals and exponential work on c cores (M/M/c)
// the mean time in system is known in closed form (Erlang C), and it does
// not depend on whether the cores serve in order or time-slice.
TEST(cpu_queueing_delay_matches_erlang_c) {
  const int cores = 4;
  const double mean_work = 0.010;          // seconds
  const double rate = 0.8 * cores / mean_work;  // rho = 0.8

  Simulator sim(1);
  Cpu cpu(sim, cores, 500 * kMicrosecond);
  double total_sojourn = 0;
  int done = 0;
  const int jobs = 300000;
  sim.spawn(poisson_jobs(sim, cpu, rate, mean_work, jobs, total_sojourn, done));
  sim.run_until(seconds(jobs / rate * 2));
  CHECK_EQ(done, jobs);

  const double a = rate * mean_work;  // offered load in erlangs
  double sum = 0, term = 1;
  for (int k = 0; k < cores; ++k) {
    sum += term;
    term *= a / (k + 1);
  }
  const double tail = term * cores / (cores - a);          // a^c/c! * c/(c-a)
  const double wait_probability = tail / (sum + tail);     // Erlang C
  const double expected = wait_probability * mean_work / (cores - a) + mean_work;

  CHECK_NEAR(total_sojourn / done, expected, 0.04 * expected);
}

// ---- Network ----------------------------------------------------------------

TEST(network_delivers_after_latency_and_keeps_order_despite_jitter) {
  Simulator sim(3);
  Network net(sim, LinkConfig{.latency = kMillisecond, .jitter = 5 * kMillisecond});
  const NodeId a = net.add_node("a"), b = net.add_node("b");
  std::vector<int> arrived;
  Time first_arrival = -1;
  for (int i = 0; i < 200; ++i) {
    sim.at(i * 10 * kMicrosecond, [&, i] {
      net.send(a, b, 100, [&, i] {
        if (arrived.empty()) first_arrival = sim.now();
        arrived.push_back(i);
      });
    });
  }
  sim.run_until(kSecond);
  CHECK_EQ(arrived.size(), 200u);
  CHECK(first_arrival >= kMillisecond);
  for (std::size_t i = 0; i < arrived.size(); ++i) CHECK_EQ(arrived[i], static_cast<int>(i));
}

TEST(network_bandwidth_serialises_messages_and_full_queue_drops) {
  Simulator sim(1);
  // 1000 bytes/s, room for 3000 bytes in the send backlog, no latency.
  Network net(sim, LinkConfig{.latency = 0, .jitter = 0, .bandwidth = 1000, .queue_bytes = 3000});
  const NodeId a = net.add_node("a"), b = net.add_node("b");
  std::vector<Time> arrivals;
  int accepted = 0;
  for (int i = 0; i < 4; ++i) accepted += net.send(a, b, 1000, [&] { arrivals.push_back(sim.now()); });
  sim.run_until(10 * kSecond);
  CHECK_EQ(accepted, 3);  // the fourth does not fit behind the first three
  CHECK(arrivals == (std::vector<Time>{1 * kSecond, 2 * kSecond, 3 * kSecond}));
  CHECK_EQ(net.dropped(), 1u);
}

TEST(network_partition_drops_both_directions_until_healed) {
  Simulator sim(1);
  Network net(sim, LinkConfig{});
  const NodeId a = net.add_node("a"), b = net.add_node("b"), c = net.add_node("c");
  net.set_partitioned(a, b, true);
  CHECK(!net.send(a, b, 1, [] {}));
  CHECK(!net.send(b, a, 1, [] {}));
  CHECK(net.send(a, c, 1, [] {}));
  net.set_partitioned(a, b, false);
  CHECK(net.send(a, b, 1, [] {}));
  net.set_isolated(c, true);
  CHECK(!net.send(a, c, 1, [] {}));
  CHECK_EQ(net.find("b"), b);
  CHECK_EQ(net.find("nobody"), Network::kNoNode);
}

// ---- Disk -------------------------------------------------------------------

static Task<> timed_read(Simulator& sim, Disk& disk, std::uint64_t page, std::vector<Time>& finished) {
  co_await disk.read(page, 0);
  finished.push_back(sim.now());
}

TEST(disk_second_read_of_a_page_is_served_from_cache) {
  Simulator sim(1);
  Disk disk(sim, DiskConfig{.read_latency = kMillisecond});
  std::vector<Time> finished;
  sim.spawn(timed_read(sim, disk, 5, finished));
  sim.run_until(10 * kMillisecond);
  sim.spawn(timed_read(sim, disk, 5, finished));
  sim.run_until(20 * kMillisecond);
  CHECK(finished == (std::vector<Time>{kMillisecond, 10 * kMillisecond}));
  CHECK_EQ(disk.cache_hits(), 1u);
  CHECK_EQ(disk.cache_misses(), 1u);
}

TEST(disk_queue_depth_limits_concurrency_and_slowdown_scales_latency) {
  Simulator sim(1);
  Disk disk(sim, DiskConfig{.read_latency = kMillisecond, .queue_depth = 2, .cache_pages = 0});
  std::vector<Time> finished;
  for (std::uint64_t page = 0; page < 4; ++page) sim.spawn(timed_read(sim, disk, page, finished));
  sim.run_until(kSecond);
  CHECK(finished == (std::vector<Time>{kMillisecond, kMillisecond, 2 * kMillisecond, 2 * kMillisecond}));

  disk.set_slowdown(10);
  finished.clear();
  sim.spawn(timed_read(sim, disk, 9, finished));
  sim.run_until(2 * kSecond);
  CHECK_EQ(finished.at(0), kSecond + 10 * kMillisecond);
}

static Task<> timed_fsync(Simulator& sim, Disk& disk, Time& finished) {
  co_await disk.fsync();
  finished = sim.now();
}

TEST(disk_fsync_pays_for_the_bytes_written_since_the_last_one) {
  Simulator sim(1);
  Disk disk(sim, DiskConfig{.fsync_latency = 2 * kMillisecond, .bandwidth = 1e6});
  disk.write(1, 4000);
  disk.write(2, 4000);
  Time finished = -1;
  sim.spawn(timed_fsync(sim, disk, finished));
  sim.run_until(kSecond);
  CHECK_EQ(finished, 2 * kMillisecond + 8 * kMillisecond);
}

// ---- Histogram --------------------------------------------------------------

TEST(histogram_quantiles_are_within_a_few_percent) {
  Histogram h;
  for (int v = 1; v <= 100000; ++v) h.record(v * 1000);
  CHECK_NEAR(h.quantile(0.50), 50'000'000, 0.04 * 50'000'000);
  CHECK_NEAR(h.quantile(0.99), 99'000'000, 0.04 * 99'000'000);
  CHECK_EQ(h.count(), 100000u);

  Histogram other;
  other.record(5);
  other.merge(h);
  CHECK_EQ(other.count(), 100001u);
  CHECK_EQ(Histogram{}.quantile(0.99), 0);
}
