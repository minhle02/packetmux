#include "packetmux/sdk/EventLoop.h"

#include "packetmux/sdk/Task.h"

namespace packetmux::sdk {

EventLoop::~EventLoop() = default;

void EventLoop::destroyTasks() {
  m_destroying = true;  // a destructor may spawn, and that ends at once
  while (!m_tasks.empty()) {
    const std::shared_ptr<TaskContext> context = m_tasks.begin()->second;
    context->cancelNow();
    m_tasks.erase(context.get());
  }
}

}  // namespace packetmux::sdk
