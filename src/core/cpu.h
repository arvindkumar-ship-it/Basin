#pragma once

#include <coroutine>
#include <deque>

#include "core/rng.h"
#include "core/sim.h"
#include "core/time.h"

namespace basin {

// N virtual cores shared by every task on one machine.
//
// This is the piece ordinary deterministic simulators leave out. There,
// computation is free: a handler that would burn 8 ms of CPU finishes in
// zero virtual time, so no amount of load can saturate anything. Here a
// task has to hold a core for as long as its work takes, and when there
// are more runnable tasks than cores the rest wait. Saturation, queueing
// and the latency that comes with them are not modelled anywhere else in
// Basin; they fall out of this class.
class Cpu {
 public:
  enum class Policy {
    RoundRobin,  // preempted tasks go to the back of the run queue
    Random,      // next task is drawn from the run queue by the seed
  };

  Cpu(Simulator& sim, int cores, Duration quantum, Policy policy = Policy::RoundRobin);

  struct RunAwaiter {
    Cpu& cpu;
    Duration cpu_time;
    bool await_ready() const noexcept { return cpu_time <= 0; }
    void await_suspend(std::coroutine_handle<> task) const { cpu.submit(task, cpu_time); }
    void await_resume() const noexcept {}
  };

  // Suspends the calling task until it has received `cpu_time` of core
  // time. With an idle core that takes exactly cpu_time; under contention
  // it takes longer, in slices of at most one quantum.
  RunAwaiter run(Duration cpu_time) { return {*this, cpu_time}; }

  // Stop-the-world pause, as in a GC cycle. Slices already on a core run
  // to their boundary (a safepoint); nothing new is scheduled until the
  // pause is over.
  void pause(Duration length);

  bool paused() const { return sim_.now() < paused_until_; }
  int cores() const { return cores_; }
  std::size_t runnable() const { return run_queue_.size(); }

  // Total core time handed out so far. Utilisation over an interval is the
  // difference of two readings divided by (cores * interval).
  Duration busy_time() const { return busy_time_; }

 private:
  struct Job {
    std::coroutine_handle<> owner;
    Duration remaining;
  };

  void submit(std::coroutine_handle<> owner, Duration cpu_time);
  void dispatch();
  Job take_next();
  void end_slice(Job job, Duration slice);

  Simulator& sim_;
  int cores_;
  int idle_cores_;
  Duration quantum_;
  Policy policy_;
  Rng rng_;
  std::deque<Job> run_queue_;
  Time paused_until_ = 0;
  Duration busy_time_ = 0;
};

}  // namespace basin
