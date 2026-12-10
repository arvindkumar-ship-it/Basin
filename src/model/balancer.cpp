#include "model/balancer.h"

namespace basin {

Balancer::Balancer(Env& env, NodeId home, const BalancerConfig& config, std::vector<Service*> backends)
    : env_(env), home_(home), config_(config) {
  for (Service* replica : backends) backends_.push_back(Backend{replica});
}

void Balancer::start() {
  for (std::size_t i = 0; i < backends_.size(); ++i) env_.sim.spawn(probe_loop(i));
}

Endpoint* Balancer::pick() {
  for (std::size_t tried = 0; tried < backends_.size(); ++tried) {
    Backend& candidate = backends_[next_];
    next_ = (next_ + 1) % backends_.size();
    if (candidate.healthy) return candidate.replica;
  }
  return nullptr;
}

int Balancer::healthy_count() const {
  int count = 0;
  for (const Backend& b : backends_) count += b.healthy;
  return count;
}

Task<> Balancer::probe_loop(std::size_t index) {
  // Offset the probes so the replicas are not all checked at the same
  // instant; real checkers drift apart the same way.
  const Duration interval = seconds(config_.check_interval);
  co_await env_.sim.sleep(interval * static_cast<Duration>(index) / static_cast<Duration>(backends_.size()));

  for (;;) {
    co_await env_.sim.sleep(seconds(config_.check_interval));
    Backend& backend = backends_[index];
    const Reply reply =
        co_await env_.rpc.call(home_, *backend.replica, Request{.op = Op::Health}, seconds(config_.check_timeout));
    const bool passed = reply.status == Status::Ok;

    if (passed == backend.healthy) {
      backend.streak = 0;
      continue;
    }
    if (++backend.streak < (backend.healthy ? config_.fall : config_.rise)) continue;
    backend.healthy = passed;
    backend.streak = 0;
    env_.sim.trace(passed ? "readmit" : "eject", index);
    if (passed) continue;

    ++ejections_;
    if (config_.restart_time > 0 && !backend.replica->down()) {
      Service* replica = backend.replica;
      replica->crash();
      env_.sim.after(seconds(config_.restart_time), [replica] { replica->restart(); });
    }
  }
}

}  // namespace basin
