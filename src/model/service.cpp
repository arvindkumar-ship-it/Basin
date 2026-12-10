#include "model/service.h"

#include <algorithm>

namespace basin {

Service::Service(Env& env, std::string name, const ServiceConfig& config)
    : env_(env),
      name_(std::move(name)),
      config_(config),
      node_(env.network.add_node(name_)),
      cpu_(env.sim, config.cores, seconds(env.cost.quantum),
           env.cost.random_scheduling ? Cpu::Policy::Random : Cpu::Policy::RoundRobin),
      rng_(env.sim.rng("service:" + name_)),
      idle_workers_(env.sim),
      service_time_(config.work_units * env.cost.ns_per_unit / 1e9) {}

void Service::start() {
  for (int i = 0; i < config_.workers; ++i) env_.sim.spawn(worker());
}

void Service::receive(const Request& request, ReplyFn reply) {
  if (down_) return;
  if (bypasses_queue(request)) {
    // No worker and no queue, but still this process: a paused one is silent.
    if (!cpu_.paused()) reply(Reply{});
    return;
  }
  if (config_.queue_limit > 0 && queue_.size() >= static_cast<std::size_t>(config_.queue_limit)) {
    // Rejecting is deliberately free: the point of a bounded queue is that
    // saying no costs far less than doing the work.
    ++stats_.rejected;
    reply(Reply{Status::Rejected});
    return;
  }
  ++stats_.accepted;
  queue_.push_back(Pending{request, std::move(reply)});
  idle_workers_.unpark_one();
}

Task<> Service::worker() {
  for (;;) {
    while (queue_.empty()) co_await idle_workers_.park();

    Pending job;
    if (config_.lifo) {
      job = std::move(queue_.back());
      queue_.pop_back();
    } else {
      job = std::move(queue_.front());
      queue_.pop_front();
    }
    // The service-time estimate is corrected by requests that get served.
    // If it ever exceeded every caller's timeout, a tier that trusted it
    // blindly would shed everything, serve nothing, and never learn that
    // the estimate had gone stale. So when nothing has been served for
    // longer than the estimate itself, the next request is served no
    // matter what, and its measured time replaces the estimate outright.
    const bool starved = env_.sim.now() - last_served_ > seconds(service_time_);
    if (config_.shed_expired && !starved && !can_meet_deadline(job.request)) {
      ++stats_.shed;
      continue;
    }

    const std::uint64_t epoch = epoch_;
    const Time began = env_.sim.now();
    ++busy_workers_;
    co_await cpu_.run(cpu_cost(job.request));
    const Reply reply = co_await handle(job.request);
    --busy_workers_;

    const double took = to_seconds(env_.sim.now() - began);
    service_time_ = starved ? took : service_time_ + (took - service_time_) * kServiceTimeGain;
    last_served_ = env_.sim.now();

    if (epoch == epoch_) {
      ++stats_.completed;
      env_.sim.trace(name_, job.request.id, static_cast<std::uint64_t>(reply.status));
      job.reply(reply);
    }
  }
}

Duration Service::cpu_cost(const Request& request) {
  double units = work_units(request);
  if (config_.pressure_threshold > 0) {
    const double excess = static_cast<double>(queue_.size()) - config_.pressure_threshold;
    if (excess > 0) units *= 1.0 + config_.pressure_slope * excess / config_.pressure_threshold;
  }
  if (config_.exponential_work) units = rng_.exponential(units);
  const double syscalls = env_.cost.sys_recv + env_.cost.sys_send;
  return static_cast<Duration>(units * env_.cost.ns_per_unit) + seconds(syscalls);
}

bool Service::can_meet_deadline(const Request& request) const {
  // "Not expired yet" is the wrong test. Under overload a FIFO queue hands
  // out requests that are a moment away from their deadline, and they
  // expire while being served. The request must have room for the work,
  // and how long the work takes is measured, not assumed: with more
  // workers than cores, or a slow dependency, it is far more than the
  // request's own CPU cost.
  return env_.sim.now() + seconds(service_time_) <= request.deadline;
}

void Service::drop_queue() { queue_.clear(); }

void Service::crash() {
  // Workers that are mid-request keep running to the end of that request;
  // the epoch check discards what they produce. They stand in for the CPU
  // a restarting process spends before it is useful again.
  ++epoch_;
  down_ = true;
  queue_.clear();
  on_crash();
}

}  // namespace basin
