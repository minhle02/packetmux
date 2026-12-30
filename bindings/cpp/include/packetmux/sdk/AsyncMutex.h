#pragma once

#include <deque>
#include <memory>

#include "packetmux/sdk/Signal.h"
#include "packetmux/sdk/Task.h"

namespace packetmux::sdk {

/**
 * Lets one task at a time through, in the order they asked. It is not for
 * threads.
 */
class AsyncMutex {
 private:
  // The front of the queue holds the lock. Its Signal is set.
  using Queue = std::deque<std::shared_ptr<Signal>>;

 public:
  /**
   * A place in the queue. Destroying it gives the place up, whether or not the
   * lock was reached.
   */
  class Guard {
   public:
    explicit Guard(std::shared_ptr<Queue> i_queue);
    Guard(Guard&& i_other) noexcept = default;
    Guard& operator=(Guard&&) = delete;
    ~Guard();

    const Signal& reached() const { return *m_ticket; }

   private:
    std::shared_ptr<Queue> m_queue;
    std::shared_ptr<Signal> m_ticket;
  };

  AsyncMutex() : m_queue(std::make_shared<Queue>()) {}

  Task<Guard> lock() const { return waitInQueue(m_queue); }

 private:
  static Task<Guard> waitInQueue(const std::shared_ptr<Queue> i_queue);

  std::shared_ptr<Queue> m_queue;
};

}  // namespace packetmux::sdk
