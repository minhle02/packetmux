#pragma once

#include <coroutine>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "packetmux/sdk/Task.h"

namespace packetmux::sdk {

class SignalAwaiter;

struct SignalState {
  bool isSet = false;
  std::vector<SignalAwaiter*> waiters;
};

/**
 * What co_await Signal::wait() waits on.
 */
class SignalAwaiter : public Awaitable {
 public:
  SignalAwaiter(std::shared_ptr<SignalState> i_state,
                const std::optional<uint64_t> i_timeoutMs)
      : m_state(std::move(i_state)), m_timeoutMs(i_timeoutMs) {}
  ~SignalAwaiter() { detach(); }
  SignalAwaiter(const SignalAwaiter&) = delete;
  SignalAwaiter& operator=(const SignalAwaiter&) = delete;

  bool await_ready() const noexcept { return m_state->isSet; }
  template <typename P>
  void await_suspend(const std::coroutine_handle<P> i_handle) {
    suspend(i_handle.promise().context(), i_handle);
  }
  // False if the time ran out first.
  bool await_resume() const noexcept { return !m_timedOut; }

  void wake();

 private:
  void suspend(TaskContext* const i_context,
               const std::coroutine_handle<> i_handle);
  void detach();
  void onTimeout();

  std::shared_ptr<SignalState> m_state;
  std::optional<uint64_t> m_timeoutMs;
  std::optional<uint64_t> m_timerId;
  TaskContext* m_context = nullptr;
  std::coroutine_handle<> m_handle;
  bool m_timedOut = false;
};

/**
 * A flag that tasks can wait for. It stays set until clear(). Waiters that
 * set() has woken stay awake if clear() follows.
 *
 * Use it on the loop's thread. From another thread, post() a call to set().
 */
class Signal {
 public:
  Signal() : m_state(std::make_shared<SignalState>()) {}
  Signal(const Signal&) = delete;
  Signal& operator=(const Signal&) = delete;

  void set();
  void clear() { m_state->isSet = false; }
  bool isSet() const { return m_state->isSet; }

  SignalAwaiter wait() const { return SignalAwaiter(m_state, std::nullopt); }
  // co_await gives false if the time ran out first.
  SignalAwaiter waitFor(const uint64_t i_timeoutMs) const {
    return SignalAwaiter(m_state, i_timeoutMs);
  }

 private:
  std::shared_ptr<SignalState> m_state;
};

}  // namespace packetmux::sdk
