#include "packetmux/sdk/Signal.h"

#include <algorithm>
#include <utility>

namespace packetmux::sdk {

void Signal::set() {
  m_state->isSet = true;
  const std::vector<SignalAwaiter*> waiters =
      std::exchange(m_state->waiters, {});
  for (SignalAwaiter* const waiter : waiters) {
    waiter->wake();
  }
}

void SignalAwaiter::suspend(TaskContext* const i_context,
                            const std::coroutine_handle<> i_handle) {
  m_context = i_context;
  m_handle = i_handle;
  m_state->waiters.push_back(this);
  if (m_timeoutMs.has_value()) {
    m_timerId =
        m_context->loop().startTimer(*m_timeoutMs, [this] { onTimeout(); });
  }
}

void SignalAwaiter::wake() {
  TaskContext* const context = m_context;
  detach();
  context->resumeLater(m_handle);
}

void SignalAwaiter::onTimeout() {
  m_timerId.reset();
  m_timedOut = true;
  wake();
}

void SignalAwaiter::detach() {
  if (m_context == nullptr) {
    return;
  }
  if (m_timerId.has_value()) {
    m_context->loop().cancelTimer(*m_timerId);
    m_timerId.reset();
  }
  std::erase(m_state->waiters, this);
  m_context = nullptr;
}

}  // namespace packetmux::sdk
