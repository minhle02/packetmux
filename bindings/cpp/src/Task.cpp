#include "packetmux/sdk/Task.h"

namespace packetmux::sdk {

void TaskContext::start(const std::shared_ptr<TaskContext>& i_context,
                        const std::coroutine_handle<> i_root,
                        const std::shared_ptr<TaskObserver>& i_observer) {
  i_context->m_root = i_root;
  i_context->m_observer = i_observer;
  EventLoop& loop = i_context->m_loop;
  if (loop.m_destroying) {
    i_context->cancelNow();
    return;
  }
  loop.m_tasks.emplace(i_context.get(), i_context);
  i_context->resumeLater(i_root);
}

void TaskContext::resumeLater(const std::coroutine_handle<> i_handle) {
  m_loop.post([self = shared_from_this(), i_handle] { self->run(i_handle); });
}

void TaskContext::run(const std::coroutine_handle<> i_handle) {
  if (m_cancelled || m_finished) {
    return;
  }
  const std::shared_ptr<TaskContext> self = shared_from_this();
  m_running = true;
  m_next = i_handle;
  while (m_next && !m_cancelled) {
    std::exchange(m_next, {}).resume();
  }
  m_running = false;
  if (m_cancelled || m_root.done()) {
    finish();
  }
}

void TaskContext::cancel() {
  if (m_cancelled || m_finished) {
    return;
  }
  m_cancelled = true;
  if (!m_running) {
    m_loop.post([self = shared_from_this()] { self->finish(); });
  }
}

void TaskContext::cancelNow() {
  if (m_finished) {
    return;
  }
  m_cancelled = true;
  if (!m_running) {
    finish();
  }
}

void TaskContext::finish() {
  if (m_finished) {
    return;
  }
  m_finished = true;
  const std::shared_ptr<TaskContext> self = shared_from_this();
  const bool cancelled = !m_root.done();
  std::exchange(m_root, {}).destroy();
  m_loop.m_tasks.erase(this);
  std::exchange(m_observer, nullptr)->onTaskFinished(cancelled);
}

}  // namespace packetmux::sdk
