#pragma once

#include <cstddef>
#include <deque>
#include <memory>
#include <string>

#include "packetmux/sdk/Errors.h"
#include "packetmux/sdk/EventLoop.h"
#include "packetmux/sdk/Signal.h"
#include "packetmux/sdk/Task.h"

namespace packetmux::sdk {

/**
 * The one thing a consumer implements: a connection that delivers whole
 * messages, reliably and in order.
 *
 * After it closes, for any reason, send, recv and waitBufferBelow throw
 * TransportClosed. A message that arrives before recv is called must not be
 * lost. For a source that calls back, such as a socket thread, derive from
 * PushTransport instead.
 *
 * The SDK keeps the Transport alive while one of its tasks is running, and it
 * may cancel any of them except close.
 */
class Transport {
 public:
  static constexpr size_t DEFAULT_MAX_MESSAGE_SIZE = 1U << 20U;

  Transport() = default;
  virtual ~Transport() = default;
  Transport(const Transport&) = delete;
  Transport& operator=(const Transport&) = delete;

  virtual size_t maxMessageSize() const { return DEFAULT_MAX_MESSAGE_SIZE; }

  // Hands over one message. Accepted does not mean delivered. May wait. Throws
  // std::length_error for a message over maxMessageSize.
  virtual Task<void> send(Bytes i_message) = 0;
  // The next whole message.
  virtual Task<Bytes> recv() = 0;
  // Bytes accepted by send and not yet on the wire.
  virtual size_t bufferedAmount() const = 0;
  // Waits until bufferedAmount is below i_limit. This one polls, so override it
  // where the connection has an event for it.
  virtual Task<void> waitBufferBelow(const size_t i_limit);
  // Idempotent.
  virtual Task<void> close() = 0;
};

/**
 * For sources that call back, usually from their own thread. It keeps the queue
 * behind recv, so a message that arrives early waits there.
 *
 * A derived class implements the protected virtual methods, which run on the
 * loop's thread. It calls the handle methods, which are safe from any thread,
 * and must stop calling them before the loop is destroyed.
 */
class PushTransport : public Transport {
 public:
  explicit PushTransport(EventLoop& i_loop);

  Task<void> send(Bytes i_message) override;
  Task<Bytes> recv() override;
  Task<void> waitBufferBelow(const size_t i_limit) override;
  // Reading fails at once. After a close by the peer, what has already arrived
  // is read first.
  Task<void> close() override;

 protected:
  // Must not block: queue the message for the source's own thread.
  virtual void sendMessage(Bytes i_message) = 0;
  // Called once, by close(), even if the peer closed first.
  virtual void closeSource() = 0;

  // Call with each whole message from the source.
  void handleMessage(Bytes i_message) const;
  // Call when the source closes.
  void handleClose(const std::string& i_reason = "transport closed") const;
  // Call when the send buffer drains. Optional: waiting also polls.
  void handleBufferLow() const;

 private:
  // Shared with the callbacks that are still on their way to the loop.
  struct State {
    std::deque<Bytes> inbox;
    Signal received;
    Signal drained;
    std::string closeReason;
    bool closed = false;
    bool sourceClosed = false;
  };

  static void shut(State* const o_state, const std::string& i_reason);
  void throwIfClosed() const;

  EventLoop& m_loop;
  const std::shared_ptr<State> m_state;
};

}  // namespace packetmux::sdk
