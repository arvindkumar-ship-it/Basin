#include "engine/explain.h"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <system_error>

namespace basin {
namespace {

struct Counterfactual {
  const char* name;
  const char* mechanism;
  // False when the scenario already has this change, or it does not apply
  // to the topology; replaying it would only repeat the baseline.
  std::function<bool(const Scenario&)> applies;
  std::function<void(World&)> apply;
};

// Calls fn on the config of every tier that exists in this topology.
template <class Fn>
void for_each_tier_config(Scenario& s, Fn fn) {
  if (s.run.topology == "tiered") {
    fn(static_cast<ServiceConfig&>(s.frontend));
    fn(static_cast<ServiceConfig&>(s.cache));
    fn(static_cast<ServiceConfig&>(s.database));
  } else if (s.run.topology == "replicated") {
    fn(static_cast<ServiceConfig&>(s.replica));
  } else {
    fn(static_cast<ServiceConfig&>(s.frontend));
  }
}

template <class Predicate>
bool any_tier(const Scenario& scenario, Predicate predicate) {
  Scenario copy = scenario;
  bool found = false;
  for_each_tier_config(copy, [&](ServiceConfig& c) { found = found || predicate(c); });
  return found;
}

std::vector<Counterfactual> counterfactuals() {
  return {
      {"no-retries", "clients re-send requests that timed out",
       [](const Scenario& s) { return s.client.max_retries > 0; },
       [](World& w) { w.scenario().client.max_retries = 0; }},

      {"retry-budget", "nothing limits retries relative to fresh traffic",
       [](const Scenario& s) { return s.client.max_retries > 0 && s.client.retry_budget == 0; },
       [](World& w) { w.scenario().client.retry_budget = 0.1; }},

      {"shed-expired", "tiers spend CPU on requests whose caller has already given up",
       [](const Scenario& s) {
         // A real program sheds or it does not; it is not ours to switch.
         return s.run.topology != "binary" && any_tier(s, [](ServiceConfig& c) { return !c.shed_expired; });
       },
       [](World& w) { for_each_tier_config(w.scenario(), [](ServiceConfig& c) { c.shed_expired = true; }); }},

      {"bounded-queues", "queues are unbounded, so time spent waiting can exceed every timeout",
       [](const Scenario& s) { return any_tier(s, [](ServiceConfig& c) { return c.queue_limit == 0; }); },
       [](World& w) {
         for_each_tier_config(w.scenario(), [](ServiceConfig& c) {
           if (c.queue_limit == 0) c.queue_limit = std::max(16, 2 * c.workers);
         });
       }},

      {"drop-backlog", "the backlog left behind by the shock (state, not behaviour)",
       [](const Scenario&) { return true; },
       [](World& w) {
         for (Tier* tier : w.tiers()) tier->drop_queue();
       }},

      {"longer-timeouts", "timeouts are shorter than the latency the backlog causes",
       [](const Scenario&) { return true; },
       [](World& w) {
         w.scenario().client.timeout *= 8;
         w.scenario().client.connect_timeout *= 8;
         w.scenario().frontend.db_timeout *= 8;
       }},

      {"coalesce", "every cache miss starts its own database fetch, and late answers are thrown away",
       [](const Scenario& s) { return s.run.topology == "tiered" && !s.frontend.coalesce; },
       [](World& w) { w.scenario().frontend.coalesce = true; }},

      {"no-memory-pressure", "each queued request makes every request more expensive",
       [](const Scenario& s) { return any_tier(s, [](ServiceConfig& c) { return c.pressure_slope > 0; }); },
       [](World& w) { for_each_tier_config(w.scenario(), [](ServiceConfig& c) { c.pressure_slope = 0; }); }},

      {"isolate-health", "health probes wait in the same queue as real work",
       [](const Scenario& s) { return s.run.topology == "replicated" && !s.replica.isolated_health; },
       [](World& w) { w.scenario().replica.isolated_health = true; }},

      {"reconnect-backoff", "clients reconnect immediately, all at once",
       [](const Scenario& s) { return s.client.connections > 0 && !s.client.reconnect_backoff; },
       [](World& w) { w.scenario().client.reconnect_backoff = true; }},
  };
}

// What a child sends back. Trivially copyable, so it crosses the pipe as
// raw bytes; parent and child are the same binary.
struct Report {
  FinalState state;
  double recovery_time;
};

struct Child {
  pid_t pid;
  int read_fd;
  const Counterfactual* counterfactual;
};

// Runs `work` in a forked child and returns the handle to collect it by.
template <class Work>
Child fork_child(const Counterfactual& counterfactual, Work work) {
  int fds[2];
  if (pipe(fds) != 0) throw std::system_error(errno, std::generic_category(), "pipe");
  const pid_t pid = fork();
  if (pid < 0) throw std::system_error(errno, std::generic_category(), "fork");

  if (pid == 0) {
    close(fds[0]);
    const RunResult result = work();
    const Report report{result.state, result.recovery_time};
    const ssize_t written = write(fds[1], &report, sizeof report);
    // _exit, not exit: the child must not flush stdio buffers or run
    // destructors that it inherited from the parent.
    _exit(written == static_cast<ssize_t>(sizeof report) ? EXIT_SUCCESS : EXIT_FAILURE);
  }

  close(fds[1]);
  return Child{pid, fds[0], &counterfactual};
}

void run_to_shock_end(World& world) {
  const Time shock_end = seconds(world.scenario().shock.end());
  // Stop on the first window boundary at or after the end of the shock, so
  // every child starts with a clean, shared metrics history.
  while (world.sim().now() < shock_end) world.advance_window();
}

CounterfactualResult collect(const Child& child) {
  Report report{};
  std::size_t received = 0;
  while (received < sizeof report) {
    const ssize_t n = read(child.read_fd, reinterpret_cast<char*>(&report) + received, sizeof report - received);
    if (n > 0) {
      received += static_cast<std::size_t>(n);
    } else if (n == 0 || errno != EINTR) {
      break;
    }
  }
  close(child.read_fd);
  int status = 0;
  waitpid(child.pid, &status, 0);
  if (received != sizeof report || !WIFEXITED(status) || WEXITSTATUS(status) != EXIT_SUCCESS) {
    throw std::runtime_error(std::string("counterfactual '") + child.counterfactual->name + "' did not finish");
  }
  return CounterfactualResult{child.counterfactual->name, child.counterfactual->mechanism, report.state,
                              report.recovery_time};
}

}  // namespace

Explanation explain(const Scenario& scenario) {
  const std::vector<Counterfactual> candidates = counterfactuals();
  std::vector<Child> children;
  Explanation explanation;

  if (scenario.run.topology == "binary") {
    // A traced process cannot be forked along with its supervisor, so the
    // snapshot is taken the other way: every child replays the run from
    // the seed up to the end of the shock and diverges there. With the
    // branch counter the replays are identical; with the CPU-time
    // fallback they are only statistically alike.
    for (const Counterfactual& c : candidates) {
      if (!c.applies(scenario)) continue;
      children.push_back(fork_child(c, [&] {
        World world(scenario, /*with_shock=*/true);
        run_to_shock_end(world);
        c.apply(world);
        return finish(world);
      }));
    }
    explanation.shocked = run(scenario, /*with_shock=*/true);
  } else {
    World world(scenario, /*with_shock=*/true);
    run_to_shock_end(world);
    for (const Counterfactual& c : candidates) {
      if (!c.applies(scenario)) continue;
      children.push_back(fork_child(c, [&] {
        world.sim().trace_to(nullptr);  // the log file belongs to the parent
        c.apply(world);
        return finish(world);
      }));
    }
    explanation.shocked = finish(world);
  }

  for (const Child& child : children) explanation.results.push_back(collect(child));
  return explanation;
}

}  // namespace basin
