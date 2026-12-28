#pragma once

#include <memory>

#include "packetmux/sdk/Async.h"
#include "packetmux/sdk/Signal.h"
#include "packetmux/sdk/Task.h"
#include "packetmux/sdk/Transport.h"

namespace packetmux::sdk {

class SessionHost;

/**
 * One Transport, plus the loops that move messages between it and the host.
 */
class Connection : public std::enable_shared_from_this<Connection> {
 public:
  Connection(const std::shared_ptr<SessionHost>& i_host,
             const std::shared_ptr<Transport>& i_transport)
      : m_host(i_host), m_transport(i_transport) {}
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;

  void start();
  // There may be frames to send.
  void wakeSender() { m_work.set(); }
  // The session is done with this connection. The sender may still be holding a
  // GOAWAY, so the Transport closes later.
  void finish();

  const std::shared_ptr<Transport>& transport() const { return m_transport; }
  // The handshake finished, or the connection ended.
  Signal& settled() { return m_settled; }
  // The Transport has closed.
  const Signal& closed() const { return m_closed; }

  // Waits for the Transport to put everything on the wire, or for the time to
  // run out, or for it to close.
  static Task<void> flush(const std::shared_ptr<Transport> i_transport,
                          const uint64_t i_timeoutMs);

 private:
  static Task<void> receiveLoop(const std::shared_ptr<Connection> i_self);
  static Task<void> sendLoop(const std::shared_ptr<Connection> i_self);
  static Task<void> shutDown(const std::shared_ptr<Connection> i_self);

  const std::shared_ptr<SessionHost> m_host;
  const std::shared_ptr<Transport> m_transport;
  bool m_finished = false;
  Signal m_settled;
  Signal m_closed;
  Signal m_work;
  JoinHandle<void> m_receiver;
  JoinHandle<void> m_sender;
};

}  // namespace packetmux::sdk
