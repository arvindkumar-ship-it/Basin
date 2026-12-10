#pragma once

#include <cstdint>
#include <deque>
#include <string>

#include "core/cpu.h"
#include "core/sync.h"
#include "model/rpc.h"

namespace basin {

// What the rest of Basin needs from a tier, however it is implemented: a
// simulated Service below, or a real process under BinaryService.
class Tier : public Endpoint {
 public:
  virtual void start() = 0;
  virtual const std::string& name() const = 0;
  virtual Cpu& cpu() = 0;
  virtual std::size_t queue_depth() const = 0;
  // Requests inside the tier: waiting plus being worked on.
  virtual std::size_t backlog() const = 0;
  // Forgets every waiting request without replying.
  virtual void drop_queue() = 0;
};

// One tier of a system: a machine with its own cores, a queue of incoming
// requests and a pool of worker tasks that serve them.
//
// A worker takes a request, burns the CPU it costs, then runs the tier's
// handle(), which may call other tiers and block on them. The worker is
// occupied for the whole of that time. Queue growth, wasted work on
// requests nobody is waiting for, and every mitigation that acts on the
// queue (bounding it, LIFO, deadline shedding) live here.
class Service : public Tier {
 public:
  struct Stats {
    std::uint64_t accepted = 0;
    std::uint64_t rejected = 0;   // turned away because the queue was full
    std::uint64_t shed = 0;       // dropped at dequeue: deadline unreachable
    std::uint64_t completed = 0;
  };

  // The tier reads `config` on every request, so it must outlive the tier.
  Service(Env& env, std::string name, const ServiceConfig& config);
  Service(Env&, std::string, ServiceConfig&&) = delete;

  // Starts the worker pool. Call once, after construction.
  void start() override;

  NodeId node() const override { return node_; }
  void receive(const Request& request, ReplyFn reply) override;

  const std::string& name() const override { return name_; }
  Cpu& cpu() override { return cpu_; }
  const Stats& stats() const { return stats_; }
  std::size_t queue_depth() const override { return queue_.size(); }
  std::size_t backlog() const override { return queue_.size() + static_cast<std::size_t>(busy_workers_); }
  void drop_queue() override;

  // Process crash: the queue and all in-flight work are lost, and incoming
  // requests vanish until restart().
  void crash();
  void restart() { down_ = false; }
  bool down() const { return down_; }

 protected:
  virtual Task<Reply> handle(Request request) = 0;
  virtual double work_units(const Request&) const { return config_.work_units; }
  // Requests answered on arrival, without a worker.
  virtual bool bypasses_queue(const Request&) const { return false; }
  virtual void on_crash() {}

  // CPU cost of one send plus one receive: what calling another tier costs
  // the caller on top of the network time.
  Cpu::RunAwaiter round_trip_cost() { return cpu_.run(seconds(env_.cost.sys_send + env_.cost.sys_recv)); }

  Env& env_;

 private:
  struct Pending {
    Request request;
    ReplyFn reply;
  };

  Task<> worker();
  Duration cpu_cost(const Request& request);
  bool can_meet_deadline(const Request& request) const;

  std::string name_;
  const ServiceConfig& config_;
  NodeId node_;
  Cpu cpu_;
  Rng rng_;
  std::deque<Pending> queue_;
  ParkingLot idle_workers_;
  int busy_workers_ = 0;
  // Moving average of how long a worker spends on one request, in
  // seconds, from dequeue to reply. Feeds the deadline check.
  static constexpr double kServiceTimeGain = 0.05;
  double service_time_;
  Time last_served_ = 0;
  bool down_ = false;
  // Bumped on every crash. Work that started in an earlier epoch belongs
  // to a process that no longer exists, so its reply is suppressed.
  std::uint64_t epoch_ = 0;
  Stats stats_;
};

}  // namespace basin
