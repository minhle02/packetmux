#pragma once

#include <concepts>
#include <coroutine>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "packetmux/sdk/EventLoop.h"

namespace packetmux::sdk {

/**
 * Hears about the end of a spawned task, once its coroutine has been freed.
 */
class TaskObserver {
 public:
  virtual ~TaskObserver() = default;
  virtual void onTaskFinished(const bool i_cancelled) = 0;
};

/**
 * One spawned task: a coroutine, and everything it awaits. Only one coroutine
 * of a task runs at a time.
 *
 * Every wake-up goes through the loop, so setting a Signal never runs a waiter
 * inside the caller. Cancelling frees the coroutines instead of resuming them:
 * their destructors run, and nothing after the current co_await does.
 */
class TaskContext : public std::enable_shared_from_this<TaskContext> {
 public:
  // Takes ownership of i_root, which must have this context in its promise.
  static void start(const std::shared_ptr<TaskContext>& i_context,
                    const std::coroutine_handle<> i_root,
                    const std::shared_ptr<TaskObserver>& i_observer);

  explicit TaskContext(EventLoop& i_loop) : m_loop(i_loop) {}
  TaskContext(const TaskContext&) = delete;
  TaskContext& operator=(const TaskContext&) = delete;

  EventLoop& loop() const { return m_loop; }

  // Runs i_handle once the coroutine that is running now has suspended. This
  // keeps the call stack flat, however many tasks finish without waiting.
  void runNext(const std::coroutine_handle<> i_handle) { m_next = i_handle; }
  void resumeLater(const std::coroutine_handle<> i_handle);

  // Takes effect at the next co_await if the task is running now.
  void cancel();
  // The same, but frees the coroutine before returning where possible. Used
  // when the task borrows from the caller.
  void cancelNow();

 private:
  void run(const std::coroutine_handle<> i_handle);
  void finish();

  EventLoop& m_loop;
  std::coroutine_handle<> m_root;
  std::coroutine_handle<> m_next;
  std::shared_ptr<TaskObserver> m_observer;
  bool m_running = false;
  bool m_cancelled = false;
  bool m_finished = false;
};

/**
 * Base of everything a Task can co_await, other than another Task. A foreign
 * awaitable would resume the coroutine behind TaskContext's back, so co_await
 * refuses it at compile time. To bridge a callback API, use a Signal.
 */
class Awaitable {};

template <typename T>
class Task;

template <typename T>
class TaskAwaiter;

class TaskPromiseBase {
 public:
  class FinalAwaiter {
   public:
    bool await_ready() const noexcept { return false; }
    template <typename P>
    void await_suspend(const std::coroutine_handle<P> i_handle) const noexcept {
      TaskPromiseBase& promise = i_handle.promise();
      if (promise.m_continuation) {
        promise.m_context->runNext(promise.m_continuation);
      }
    }
    void await_resume() const noexcept {}
  };

  std::suspend_always initial_suspend() const noexcept { return {}; }
  FinalAwaiter final_suspend() const noexcept { return {}; }
  void unhandled_exception() noexcept { m_error = std::current_exception(); }

  template <typename A>
    requires std::derived_from<std::remove_cvref_t<A>, Awaitable>
  A&& await_transform(A&& i_awaitable) const noexcept {
    return static_cast<A&&>(i_awaitable);
  }
  template <typename U>
  TaskAwaiter<U> await_transform(Task<U>&& i_task) const {
    return TaskAwaiter<U>(i_task);
  }

  TaskContext* context() const { return m_context; }
  void bind(TaskContext* const i_context,
            const std::coroutine_handle<> i_continuation) {
    m_context = i_context;
    m_continuation = i_continuation;
  }

 protected:
  void rethrowError() const {
    if (m_error) {
      std::rethrow_exception(m_error);
    }
  }

 private:
  TaskContext* m_context = nullptr;
  std::coroutine_handle<> m_continuation;
  std::exception_ptr m_error;
};

template <typename T>
class TaskPromise : public TaskPromiseBase {
 public:
  Task<T> get_return_object() noexcept;
  template <typename U>
    requires std::convertible_to<U&&, T>
  void return_value(U&& i_value) {
    m_value.emplace(std::forward<U>(i_value));
  }
  T takeResult() {
    rethrowError();
    return std::move(*m_value);
  }

 private:
  std::optional<T> m_value;
};

template <>
class TaskPromise<void> : public TaskPromiseBase {
 public:
  Task<void> get_return_object() noexcept;
  void return_void() const noexcept {}
  void takeResult() const { rethrowError(); }
};

/**
 * A coroutine that returns T. It does nothing until it is awaited, or given to
 * Async::spawn, and it can be used once.
 *
 * A coroutine keeps copies of its parameters, but not of what a reference or a
 * lambda capture points to. Take parameters by value.
 */
template <typename T = void>
class [[nodiscard]] Task {
 public:
  using promise_type = TaskPromise<T>;
  using Handle = std::coroutine_handle<promise_type>;

  Task() = default;
  explicit Task(const Handle i_handle) : m_handle(i_handle) {}
  Task(Task&& i_other) noexcept
      : m_handle(std::exchange(i_other.m_handle, Handle{})) {}
  Task& operator=(Task&& i_other) noexcept {
    if (this != &i_other) {
      destroy();
      m_handle = std::exchange(i_other.m_handle, Handle{});
    }
    return *this;
  }
  ~Task() { destroy(); }

  Handle handle() const { return m_handle; }
  Handle release() { return std::exchange(m_handle, Handle{}); }

 private:
  void destroy() {
    if (m_handle) {
      std::exchange(m_handle, Handle{}).destroy();
    }
  }

  Handle m_handle;
};

template <typename T>
class TaskAwaiter {
 public:
  explicit TaskAwaiter(const Task<T>& i_task) : m_handle(i_task.handle()) {
    if (!m_handle || m_handle.promise().context() != nullptr) {
      throw std::logic_error("a Task can be awaited once");
    }
  }

  bool await_ready() const noexcept { return false; }
  template <typename P>
  void await_suspend(const std::coroutine_handle<P> i_parent) const {
    TaskContext* const context = i_parent.promise().context();
    m_handle.promise().bind(context, i_parent);
    context->runNext(m_handle);
  }
  T await_resume() const { return m_handle.promise().takeResult(); }

 private:
  typename Task<T>::Handle m_handle;
};

template <typename T>
Task<T> TaskPromise<T>::get_return_object() noexcept {
  return Task<T>(std::coroutine_handle<TaskPromise<T>>::from_promise(*this));
}

inline Task<void> TaskPromise<void>::get_return_object() noexcept {
  return Task<void>(
      std::coroutine_handle<TaskPromise<void>>::from_promise(*this));
}

}  // namespace packetmux::sdk
