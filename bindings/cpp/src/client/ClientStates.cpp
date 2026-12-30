#include "client/ClientStates.h"

#include "SessionHost.h"

namespace packetmux::sdk {

void DialingClientState::onEnter() {
  m_dialing = Async::spawn(m_client.m_loop, Client::dialLoop(m_client.self()));
}

std::unique_ptr<ClientStateBase> DialingClientState::onConnected() {
  return std::make_unique<ConnectedClientState>(&m_client);
}

void ConnectedClientState::onEnter() {
  m_client.m_settled.set();
  m_client.m_firstOutcome.set();
}

void ConnectedClientState::onExit() { m_client.m_settled.clear(); }

std::unique_ptr<ClientStateBase> ConnectedClientState::onLost() {
  return std::make_unique<ReconnectingClientState>(&m_client);
}

std::shared_ptr<Stream> ConnectedClientState::openStream(
    const std::string& i_kind, const Bytes& i_params) {
  return m_client.m_host->open(i_kind, i_params);
}

void ClosedClientState::onEnter() {
  m_client.m_settled.set();  // waiters wake, and find this state
  m_client.m_firstOutcome.set();
}

std::shared_ptr<Stream> ClosedClientState::openStream(const std::string&,
                                                      const Bytes&) {
  if (m_client.m_closeError) {
    std::rethrow_exception(m_client.m_closeError);
  }
  throw SessionClosed();
}

}  // namespace packetmux::sdk
