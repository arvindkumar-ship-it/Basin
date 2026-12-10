#include "core/cpu.h"

#include <algorithm>
#include <cassert>

namespace basin {

Cpu::Cpu(Simulator& sim, int cores, Duration quantum, Policy policy)
    : sim_(sim), cores_(cores), idle_cores_(cores), quantum_(quantum), policy_(policy), rng_(sim.rng("cpu")) {
  assert(cores > 0 && quantum > 0);
}

void Cpu::submit(std::coroutine_handle<> owner, Duration cpu_time) {
  run_queue_.push_back(Job{owner, cpu_time});
  dispatch();
}

void Cpu::pause(Duration length) {
  paused_until_ = std::max(paused_until_, sim_.now() + length);
  sim_.at(paused_until_, [this] { dispatch(); });
}

Cpu::Job Cpu::take_next() {
  if (policy_ == Policy::Random && run_queue_.size() > 1) {
    std::swap(run_queue_.front(), run_queue_[rng_.below(run_queue_.size())]);
  }
  Job job = run_queue_.front();
  run_queue_.pop_front();
  return job;
}

void Cpu::dispatch() {
  if (sim_.now() < paused_until_) return;  // the pause's own event re-dispatches
  while (idle_cores_ > 0 && !run_queue_.empty()) {
    Job job = take_next();
    const Duration slice = std::min(job.remaining, quantum_);
    --idle_cores_;
    sim_.after(slice, [this, job, slice] { end_slice(job, slice); });
  }
}

void Cpu::end_slice(Job job, Duration slice) {
  busy_time_ += slice;
  ++idle_cores_;
  job.remaining -= slice;
  if (job.remaining > 0) {
    run_queue_.push_back(job);
    dispatch();
    return;
  }
  // Hand the core to the next task before resuming the finished one, so
  // that if it immediately asks for more CPU it queues behind the others.
  dispatch();
  job.owner.resume();
}

}  // namespace basin
