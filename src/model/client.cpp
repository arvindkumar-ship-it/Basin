#include "model/client.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace basin {

ClientFleet::ClientFleet(Env& env, const ClientConfig& config, const LoadConfig& load, Metrics& metrics, Router route,
                         std::uint64_t keys)
    : env_(env),
      config_(config),
      load_(load),
      metrics_(metrics),
      route_(std::move(route)),
      keys_(std::max<std::uint64_t>(keys, 1)),
      node_(env.network.add_node("clients")),
      retry_rng_(env.sim.rng("clients:retry")),
      sessions_(static_cast<std::size_t>(std::max(config.connections, 0))) {}

void ClientFleet::start() {
  env_.sim.spawn(arrivals(env_.sim.rng("clients:base"), load_.rate(), std::numeric_limits<Time>::max(), 0));
}

void ClientFleet::surge(double extra_rate, Duration length) {
  if (extra_rate <= 0) return;
  ++surges_;
  Rng rng = env_.sim.rng("clients:surge" + std::to_string(surges_));
  // Ids of surge requests live in their own range so the base flow keeps
  // the ids it would have had without the surge.
  const std::uint64_t first_id = static_cast<std::uint64_t>(surges_) << 40;
  env_.sim.spawn(arrivals(rng, extra_rate, env_.sim.now() + length, first_id));
}

Task<> ClientFleet::arrivals(Rng rng, double rate, Time until, std::uint64_t first_id) {
  const double mean_gap = 1.0 / rate;
  for (std::uint64_t id = first_id;; ++id) {
    co_await env_.sim.sleep(seconds(rng.exponential(mean_gap)));
    if (env_.sim.now() >= until) co_return;

    // Everything random about a request is drawn here, from the flow's own
    // stream, so it does not depend on what other requests are doing.
    Arrival arrival;
    arrival.id = id;
    arrival.key = rng.below(keys_);
    arrival.is_write = rng.chance(load_.write_ratio);
    arrival.session = sessions_.empty() ? 0 : rng.below(sessions_.size());
    env_.sim.spawn(request(arrival));
  }
}

Task<> ClientFleet::request(Arrival arrival) {
  const Time started = env_.sim.now();
  metrics_.offered();
  env_.sim.trace("arrive", arrival.id, arrival.key);
  if (config_.retry_budget > 0) {
    // Token bucket holding at most one second's worth of retries.
    const double cap = std::max(1.0, config_.retry_budget * load_.rate());
    retry_tokens_ = std::min(retry_tokens_ + config_.retry_budget, cap);
  }

  const Request request{arrival.id, arrival.key, arrival.is_write ? Op::Write : Op::Serve};
  for (int failures = 0;; ++failures) {
    const Reply reply = co_await attempt(request, arrival.session);
    if (reply.status == Status::Ok) {
      metrics_.success(env_.sim.now() - started);
      env_.sim.trace("done", arrival.id, static_cast<std::uint64_t>(failures));
      co_return;
    }
    if (failures >= config_.max_retries || !take_retry_token()) break;
    metrics_.retry();
    co_await env_.sim.sleep(backoff(failures));
  }
  metrics_.failure();
  env_.sim.trace("gave-up", arrival.id);
}

Task<Reply> ClientFleet::attempt(Request request, std::size_t session_index) {
  Endpoint* target = route_();
  if (target == nullptr) co_return Reply{Status::Unavailable};
  const Duration timeout = seconds(config_.timeout);

  if (sessions_.empty()) co_return co_await env_.rpc.call(node_, *target, request, timeout);

  Session& session = sessions_[session_index];
  if (!session.connected) {
    const bool connected = co_await connect(session, *target);
    if (!connected) co_return Reply{Status::Unavailable};
  }
  const Reply reply = co_await env_.rpc.call(node_, *target, request, timeout);
  // A request that timed out leaves the connection in an unknown state,
  // so the client tears it down and the next request has to reconnect.
  if (reply.status == Status::Timeout) session.connected = false;
  co_return reply;
}

Task<bool> ClientFleet::connect(Session& session, Endpoint& target) {
  if (session.connecting) {
    // Someone else is already connecting this session; share the outcome.
    auto outcome = std::make_shared<Completion<bool>>(env_.sim);
    session.waiters.push_back(outcome);
    co_return co_await *outcome;
  }
  if (env_.sim.now() < session.retry_at) co_return false;

  session.connecting = true;
  const Reply reply =
      co_await env_.rpc.call(node_, target, Request{.op = Op::Handshake}, seconds(config_.connect_timeout));
  session.connecting = false;

  const bool connected = reply.status == Status::Ok;
  if (connected) {
    session.connected = true;
    session.failures = 0;
  } else {
    ++session.failures;
    if (config_.reconnect_backoff) {
      const double ceiling = std::min(config_.backoff_cap, config_.backoff_base * std::exp2(session.failures));
      session.retry_at = env_.sim.now() + seconds(retry_rng_.uniform() * ceiling);
    }
  }
  for (const auto& waiter : std::exchange(session.waiters, {})) waiter->set(connected);
  co_return connected;
}

bool ClientFleet::take_retry_token() {
  if (config_.retry_budget <= 0) return true;
  if (retry_tokens_ < 1.0) return false;
  retry_tokens_ -= 1.0;
  return true;
}

Duration ClientFleet::backoff(int failures) {
  const double ceiling = std::min(config_.backoff_cap, config_.backoff_base * std::exp2(failures));
  if (config_.backoff == "fixed") return seconds(config_.backoff_base);
  if (config_.backoff == "exponential") return seconds(ceiling);
  if (config_.backoff == "jitter") return seconds(retry_rng_.uniform() * ceiling);
  return 0;
}

int ClientFleet::connected_sessions() const {
  int count = 0;
  for (const Session& s : sessions_) count += s.connected;
  return count;
}

}  // namespace basin
