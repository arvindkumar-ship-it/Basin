#include "core/sim.h"

#include <algorithm>
#include <cassert>
#include <ostream>

namespace basin {

Simulator::Simulator(std::uint64_t seed) : seed_(seed) {
  detached_.prev = detached_.next = &detached_;
}

Simulator::~Simulator() { shutdown(); }

void Simulator::at(Time when, std::function<void()> fn) {
  assert(when >= now_ && "events cannot be scheduled in the past");
  heap_.push_back(Event{when, next_seq_++, std::move(fn)});
  std::push_heap(heap_.begin(), heap_.end(), Later{});
}

void Simulator::wake(std::coroutine_handle<> task) {
  at(now_, [task] { task.resume(); });
}

void Simulator::spawn(Task<> task) {
  auto handle = task.release();
  detail::PromiseBase& promise = handle.promise();
  promise.self = handle;
  promise.prev = detached_.prev;
  promise.next = &detached_;
  detached_.prev->next = &promise;
  detached_.prev = &promise;
  handle.resume();
}

void Simulator::run_until(Time deadline) {
  while (!heap_.empty() && heap_.front().when <= deadline) {
    std::pop_heap(heap_.begin(), heap_.end(), Later{});
    Event event = std::move(heap_.back());
    heap_.pop_back();
    now_ = event.when;
    ++events_run_;
    event.fn();
  }
  now_ = std::max(now_, deadline);
}

void Simulator::shutdown() {
  // Pending events may hold handles into the frames destroyed below; drop
  // them first so nothing can be resumed afterwards.
  heap_.clear();
  while (detached_.next != &detached_) {
    detail::PromiseBase* promise = detached_.next;
    promise->unlink();
    promise->self.destroy();
  }
}

void Simulator::trace(std::string_view what, std::uint64_t a, std::uint64_t b) {
  auto fold = [this](std::uint64_t word) {
    for (int shift = 0; shift < 64; shift += 8) {
      trace_hash_ = (trace_hash_ ^ ((word >> shift) & 0xff)) * 0x100000001b3ULL;
    }
  };
  fold(static_cast<std::uint64_t>(now_));
  for (char c : what) trace_hash_ = (trace_hash_ ^ static_cast<unsigned char>(c)) * 0x100000001b3ULL;
  fold(a);
  fold(b);
  if (trace_sink_) *trace_sink_ << now_ << ' ' << what << ' ' << a << ' ' << b << '\n';
}

}  // namespace basin
