#pragma once

#include <coroutine>
#include <deque>
#include <optional>
#include <utility>

#include "core/sim.h"
#include "core/task.h"

namespace basin {

// A FIFO list of suspended tasks. The building block for everything that
// blocks: worker pools, locks, device queues.
//
// Waking is not a hand-off. Between unpark and the moment the woken task
// actually runs, another task may take whatever it was waiting for, so
// callers park in a loop:  while (!ready()) co_await lot.park();
//
// A parked task's virtual clock does not advance on its own. It observes
// whatever time it is when it is woken, which is how waiting on a lock or
// an empty queue costs wall time but no CPU.
class ParkingLot {
 public:
  explicit ParkingLot(Simulator& sim) : sim_(sim) {}

  struct Awaiter {
    ParkingLot& lot;
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> task) const { lot.waiters_.push_back(task); }
    void await_resume() const noexcept {}
  };
  Awaiter park() { return {*this}; }

  bool unpark_one() {
    if (waiters_.empty()) return false;
    sim_.wake(waiters_.front());
    waiters_.pop_front();
    return true;
  }

  void unpark_all() {
    while (unpark_one()) {
    }
  }

  std::size_t waiting() const { return waiters_.size(); }

 private:
  Simulator& sim_;
  std::deque<std::coroutine_handle<>> waiters_;
};

class Mutex {
 public:
  explicit Mutex(Simulator& sim) : waiters_(sim) {}

  Task<> lock() {
    while (locked_) co_await waiters_.park();
    locked_ = true;
  }

  void unlock() {
    locked_ = false;
    waiters_.unpark_one();
  }

  bool locked() const { return locked_; }
  std::size_t contenders() const { return waiters_.waiting(); }

 private:
  bool locked_ = false;
  ParkingLot waiters_;
};

// A value that is set once and awaited by at most one task.
//
// The first set() wins and later ones are ignored. That is exactly the
// shape of an RPC racing its timeout: both the reply and the timer call
// set(), and the caller sees whichever came first.
template <class T>
class Completion {
 public:
  explicit Completion(Simulator& sim) : sim_(sim) {}

  bool set(T value) {
    if (value_) return false;
    value_.emplace(std::move(value));
    if (waiter_) sim_.wake(std::exchange(waiter_, nullptr));
    return true;
  }

  bool done() const { return value_.has_value(); }

  bool await_ready() const noexcept { return value_.has_value(); }
  void await_suspend(std::coroutine_handle<> task) noexcept { waiter_ = task; }
  T await_resume() { return *value_; }

 private:
  Simulator& sim_;
  std::optional<T> value_;
  std::coroutine_handle<> waiter_;
};

}  // namespace basin
