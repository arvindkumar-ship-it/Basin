#pragma once

#include <coroutine>
#include <exception>
#include <optional>
#include <utility>

namespace basin {

template <class T = void>
class Task;

namespace detail {

// State shared by every Task promise.
//
// A task is either awaited by a parent coroutine (continuation is set) or
// detached via Simulator::spawn. Detached tasks have no owner, so they sit
// on an intrusive list in the simulator; that is how teardown finds frames
// that are still suspended when the run ends.
struct PromiseBase {
  std::coroutine_handle<> continuation;
  std::coroutine_handle<> self;  // non-null only for detached tasks
  PromiseBase* prev = nullptr;
  PromiseBase* next = nullptr;

  void unlink() {
    prev->next = next;
    next->prev = prev;
  }

  struct FinalAwaiter {
    bool await_ready() const noexcept { return false; }

    template <class Promise>
    std::coroutine_handle<> await_suspend(std::coroutine_handle<Promise> finished) const noexcept {
      PromiseBase& promise = finished.promise();
      if (promise.self) {
        promise.unlink();
        finished.destroy();
        return std::noop_coroutine();
      }
      // Symmetric transfer back to the awaiting coroutine: no stack growth
      // however deep the chain of co_awaits is.
      return promise.continuation ? promise.continuation : std::noop_coroutine();
    }

    void await_resume() const noexcept {}
  };

  std::suspend_always initial_suspend() const noexcept { return {}; }
  FinalAwaiter final_suspend() const noexcept { return {}; }

  // Simulated code reports failure through return values. An exception
  // escaping a task is a bug in the model, and continuing would leave the
  // world half-updated, so stop right here.
  [[noreturn]] void unhandled_exception() const noexcept { std::terminate(); }
};

template <class T>
struct Promise : PromiseBase {
  std::optional<T> value;

  Task<T> get_return_object();
  void return_value(T v) { value.emplace(std::move(v)); }
  T take() { return std::move(*value); }
};

template <>
struct Promise<void> : PromiseBase {
  Task<void> get_return_object();
  void return_void() const noexcept {}
  void take() const noexcept {}
};

}  // namespace detail

// A lazily started coroutine. Nothing runs until the task is co_awaited or
// handed to Simulator::spawn.
template <class T>
class [[nodiscard]] Task {
 public:
  using promise_type = detail::Promise<T>;
  using Handle = std::coroutine_handle<promise_type>;

  explicit Task(Handle handle) : handle_(handle) {}
  Task(Task&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  Task& operator=(Task&&) = delete;
  Task(const Task&) = delete;
  ~Task() {
    if (handle_) handle_.destroy();
  }

  bool await_ready() const noexcept { return false; }
  std::coroutine_handle<> await_suspend(std::coroutine_handle<> caller) noexcept {
    handle_.promise().continuation = caller;
    return handle_;
  }
  T await_resume() { return handle_.promise().take(); }

  // Gives up ownership of the frame. Used by Simulator::spawn.
  Handle release() { return std::exchange(handle_, nullptr); }

 private:
  Handle handle_;
};

namespace detail {

template <class T>
Task<T> Promise<T>::get_return_object() {
  return Task<T>(std::coroutine_handle<Promise<T>>::from_promise(*this));
}

inline Task<void> Promise<void>::get_return_object() {
  return Task<void>(std::coroutine_handle<Promise<void>>::from_promise(*this));
}

}  // namespace detail
}  // namespace basin
