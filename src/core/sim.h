#pragma once

#include <coroutine>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string_view>
#include <vector>

#include "core/rng.h"
#include "core/task.h"
#include "core/time.h"

namespace basin {

// The event loop and the clock. Everything that happens in a simulated
// world happens because an event scheduled here fired.
//
// Determinism rests on two rules enforced in this class:
//   1. events run in (time, sequence number) order, so ties are broken by
//      the order in which they were scheduled, never by heap layout;
//   2. the only randomness comes from rng(), which is a pure function of
//      the seed and a stream name.
class Simulator {
 public:
  explicit Simulator(std::uint64_t seed);
  ~Simulator();
  Simulator(const Simulator&) = delete;
  Simulator& operator=(const Simulator&) = delete;

  Time now() const { return now_; }
  std::uint64_t seed() const { return seed_; }
  Rng rng(std::string_view stream) const { return Rng::stream(seed_, stream); }

  void at(Time when, std::function<void()> fn);
  void after(Duration delay, std::function<void()> fn) { at(now_ + delay, std::move(fn)); }

  // Resumes a coroutine from the event loop rather than from the caller's
  // stack. Whoever wakes a task (a queue push, an unlock, a reply) can
  // finish what it was doing before the woken task observes any state.
  void wake(std::coroutine_handle<> task);

  struct SleepAwaiter {
    Simulator& sim;
    Duration delay;
    bool await_ready() const noexcept { return delay <= 0; }
    void await_suspend(std::coroutine_handle<> task) const { sim.at(sim.now_ + delay, [task] { task.resume(); }); }
    void await_resume() const noexcept {}
  };
  SleepAwaiter sleep(Duration delay) { return {*this, delay}; }

  // Starts a task that nobody awaits. It runs until its first suspension
  // before spawn returns, and frees itself when it finishes.
  void spawn(Task<> task);

  // Runs every event scheduled at or before `deadline`, then sets the clock
  // to `deadline`.
  void run_until(Time deadline);

  // Destroys coroutines that are still suspended. Must be called while the
  // objects those coroutines reference are alive; the destructor calls it
  // as a last resort.
  void shutdown();

  // Appends a record to the event log. The log is always folded into a
  // running hash; it is only written out if a sink was set. Two runs are
  // the same run exactly when their hashes match.
  void trace(std::string_view what, std::uint64_t a = 0, std::uint64_t b = 0);
  void trace_to(std::ostream* sink) { trace_sink_ = sink; }
  std::uint64_t trace_hash() const { return trace_hash_; }
  std::uint64_t events_run() const { return events_run_; }

 private:
  struct Event {
    Time when;
    std::uint64_t seq;
    std::function<void()> fn;
  };
  // Orders the heap so the earliest (time, seq) is on top.
  struct Later {
    bool operator()(const Event& a, const Event& b) const {
      return a.when != b.when ? a.when > b.when : a.seq > b.seq;
    }
  };

  std::uint64_t seed_;
  Time now_ = 0;
  std::uint64_t next_seq_ = 0;
  std::uint64_t events_run_ = 0;
  std::vector<Event> heap_;
  detail::PromiseBase detached_;  // sentinel of the detached-task list
  std::uint64_t trace_hash_ = 0xcbf29ce484222325ULL;
  std::ostream* trace_sink_ = nullptr;
};

}  // namespace basin
