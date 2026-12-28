#pragma once

#include <coroutine>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include "packetmux/sdk/Errors.h"
#include "packetmux/sdk/EventLoop.h"
#include "packetmux/sdk/Signal.h"
#include "packetmux/sdk/Task.h"

namespace packetmux::sdk {

/**
 * The result of a spawned task, without its value.
 */
class JoinStateBase : public TaskObserver,
                      public std::enable_shared_from_this<JoinStateBase> {
 public:
  void onTaskFinished(const bool i_cancelled) override;
  void throwIfFailed() const;

  Signal finished;
  std::exception_ptr error;
  bool cancelled = false;
  std::weak_ptr<TaskContext> context;
};

template <typename T>
class JoinState : public JoinStateBase {
 public:
  std::optional<T> value;
};

template <>
class JoinState<void> : public JoinStateBase {};

/**
 * A running task. Dropping the handle leaves the task running, and logs its
 * error if it fails.
 */
template <typename T = void>
class JoinHandle {
 public:
  JoinHandle() = default;
  explicit JoinHandle(std::shared_ptr<JoinState<T>> i_state)
      : m_state(std::move(i_state)) {}

  bool done() const { return !m_state || m_state->finished.isSet(); }
  // Set once the task has ended, however it ended. Not for an empty handle.
  const Signal& finished() const { return m_state->finished; }

  void cancel() const {
    if (const std::shared_ptr<TaskContext> context = lockContext()) {
      context->cancel();
    }
  }
  void cancelNow() const {
    if (const std::shared_ptr<TaskContext> context = lockContext()) {
      context->cancelNow();
    }
  }

  // Returns what the task returned, or throws what it threw. Throws Cancelled
  // if it was cancelled. Moves the value out, so call it once. Cancelling the
  // caller does not cancel the task.
  Task<T> join() const { return joinState(m_state); }
  // The same, for a task that is already done.
  T takeResult() const { return takeResult(*m_state); }

 private:
  static Task<T> joinState(const std::shared_ptr<JoinState<T>> i_state) {
    co_await i_state->finished.wait();
    co_return takeResult(*i_state);
  }
  static T takeResult(JoinState<T>& i_state) {
    i_state.throwIfFailed();
    if constexpr (!std::is_void_v<T>) {
      return std::move(*i_state.value);
    }
  }
  std::shared_ptr<TaskContext> lockContext() const {
    return m_state ? m_state->context.lock() : nullptr;
  }

  std::shared_ptr<JoinState<T>> m_state;
};

/**
 * What co_await Async::currentLoop() waits on. It never suspends.
 */
class CurrentLoopAwaiter : public Awaitable {
 public:
  bool await_ready() const noexcept { return false; }
  template <typename P>
  bool await_suspend(const std::coroutine_handle<P> i_handle) noexcept {
    m_loop = &i_handle.promise().context()->loop();
    return false;
  }
  EventLoop& await_resume() const noexcept { return *m_loop; }

 private:
  EventLoop* m_loop = nullptr;
};

/**
 * Starting tasks, and waiting with a limit.
 */
class Async {
 public:
  Async() = delete;

  // Starts a task on its own. It first runs after the caller returns to the
  // loop. Call it on the loop's thread, or before the loop runs.
  template <typename T>
  static JoinHandle<T> spawn(EventLoop& i_loop, Task<T> i_task) {
    const auto state = std::make_shared<JoinState<T>>();
    const auto context = std::make_shared<TaskContext>(i_loop);
    state->context = context;
    Task<void> root = runRoot<T>(std::move(i_task), state.get());
    root.handle().promise().bind(context.get(), {});
    TaskContext::start(context, root.release(), state);
    return JoinHandle<T>(state);
  }

  static CurrentLoopAwaiter currentLoop() { return {}; }

  static Task<void> sleep(const uint64_t i_delayMs);

  // Cancels the task and throws TimedOut if it takes longer. Cancelling the
  // caller cancels the task too.
  template <typename T>
  static Task<T> timeout(Task<T> i_task, const uint64_t i_timeoutMs) {
    EventLoop& loop = co_await currentLoop();
    const Child<T> child(spawn(loop, std::move(i_task)));
    if (!co_await child.handle.finished().waitFor(i_timeoutMs) &&
        !child.handle.done()) {
      throw TimedOut();
    }
    co_return child.handle.takeResult();
  }

 private:
  // The task may borrow from the caller, so it must not outlive it.
  template <typename T>
  class Child {
   public:
    explicit Child(JoinHandle<T> i_handle) : handle(std::move(i_handle)) {}
    ~Child() { handle.cancelNow(); }
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    const JoinHandle<T> handle;
  };

  // The state outlives this coroutine: the context holds it as its observer.
  template <typename T>
  static Task<void> runRoot(Task<T> i_task, JoinState<T>* const o_state) {
    try {
      if constexpr (std::is_void_v<T>) {
        co_await std::move(i_task);
      } else {
        o_state->value.emplace(co_await std::move(i_task));
      }
    } catch (...) {
      o_state->error = std::current_exception();
    }
  }
};

}  // namespace packetmux::sdk
