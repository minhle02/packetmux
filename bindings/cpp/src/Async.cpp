#include "packetmux/sdk/Async.h"

#include "packetmux/sdk/AsyncMutex.h"
#include "packetmux/sdk/Log.h"

namespace packetmux::sdk {

void JoinStateBase::onTaskFinished(const bool i_cancelled) {
  cancelled = i_cancelled;
  const bool nobodyCanJoin = weak_from_this().use_count() <= 1;
  if (error && nobodyCanJoin) {
    try {
      std::rethrow_exception(error);
    } catch (const std::exception& failure) {
      Log::instance().error(std::string("a task failed: ") + failure.what());
    } catch (...) {
      Log::instance().error("a task failed");
    }
  }
  finished.set();
}

void JoinStateBase::throwIfFailed() const {
  if (error) {
    std::rethrow_exception(error);
  }
  if (cancelled) {
    throw Cancelled();
  }
}

Task<void> Async::sleep(const uint64_t i_delayMs) {
  const Signal never;
  co_await never.waitFor(i_delayMs);
}

AsyncMutex::Guard::Guard(std::shared_ptr<Queue> i_queue)
    : m_queue(std::move(i_queue)), m_ticket(std::make_shared<Signal>()) {
  if (m_queue->empty()) {
    m_ticket->set();
  }
  m_queue->push_back(m_ticket);
}

AsyncMutex::Guard::~Guard() {
  if (!m_ticket) {
    return;  // moved from
  }
  std::erase(*m_queue, m_ticket);
  if (!m_queue->empty()) {
    m_queue->front()->set();
  }
}

Task<AsyncMutex::Guard> AsyncMutex::waitInQueue(
    const std::shared_ptr<Queue> i_queue) {
  Guard guard(i_queue);
  co_await guard.reached().wait();
  co_return std::move(guard);
}

}  // namespace packetmux::sdk
