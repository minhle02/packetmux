#include "Connection.h"

#include <optional>
#include <string>

#include "SessionHost.h"
#include "packetmux/sdk/Log.h"

namespace packetmux::sdk {

void Connection::start() {
  m_receiver = Async::spawn(m_host->loop(), receiveLoop(shared_from_this()));
  m_sender = Async::spawn(m_host->loop(), sendLoop(shared_from_this()));
}

void Connection::finish() {
  if (m_finished) {
    return;
  }
  m_finished = true;
  m_settled.set();
  m_work.set();
  Async::spawn(m_host->loop(), shutDown(shared_from_this()));
}

Task<void> Connection::flush(const std::shared_ptr<Transport> i_transport,
                             const uint64_t i_timeoutMs) {
  try {
    co_await Async::timeout(i_transport->waitBufferBelow(1U), i_timeoutMs);
  } catch (const TimedOut&) {
  } catch (const TransportClosed&) {
  }
}

Task<void> Connection::receiveLoop(const std::shared_ptr<Connection> i_self) {
  try {
    while (!i_self->m_finished) {
      const Bytes message = co_await i_self->m_transport->recv();
      i_self->m_host->feed(*i_self, message);
    }
  } catch (const TransportClosed&) {
  } catch (const std::exception& error) {
    Log::instance().error(std::string("receiving failed: ") + error.what());
  }
  i_self->m_host->onTransportLost(*i_self);
}

Task<void> Connection::sendLoop(const std::shared_ptr<Connection> i_self) {
  const size_t limit = i_self->m_host->inflightLimit();
  try {
    while (true) {
      co_await i_self->m_transport->waitBufferBelow(limit);
      if (i_self->m_finished) {
        co_return;  // replaced meanwhile: what is queued is for the new one
      }
      std::optional<Bytes> message = i_self->m_host->pollTransmit();
      if (message.has_value()) {
        // Taking a GOAWAY finishes this connection, and it still goes out.
        co_await i_self->m_transport->send(std::move(*message));
      } else if (!i_self->m_finished) {
        i_self->m_work.clear();
        co_await i_self->m_work.wait();
      }
    }
  } catch (const TransportClosed&) {
  } catch (const std::exception& error) {
    Log::instance().error(std::string("sending failed: ") + error.what());
  }
  i_self->m_host->onTransportLost(*i_self);
}

Task<void> Connection::shutDown(const std::shared_ptr<Connection> i_self) {
  const uint64_t drainTimeoutMs = i_self->m_host->drainTimeoutMs();
  try {
    co_await i_self->m_sender.finished().waitFor(drainTimeoutMs);
    co_await flush(i_self->m_transport, drainTimeoutMs);
  } catch (const std::exception& error) {
    Log::instance().error(std::string("flushing failed: ") + error.what());
  }
  i_self->m_sender.cancel();
  i_self->m_receiver.cancel();
  try {
    co_await i_self->m_transport->close();
  } catch (const std::exception& error) {
    Log::instance().error(std::string("closing failed: ") + error.what());
  }
  i_self->m_closed.set();
}

}  // namespace packetmux::sdk
