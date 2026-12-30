#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "packetmux/SessionTypes.h"
#include "packetmux/sdk/Handlers.h"
#include "packetmux/sdk/PeerSession.h"
#include "packetmux/sdk/Signal.h"
#include "packetmux/sdk/Task.h"
#include "packetmux/sdk/Transport.h"

namespace packetmux::sdk {

class ClientStateBase;

// Gets the session ID, and returns one newly opened Transport. Called to
// connect, and again after every lost connection.
using Dial =
    std::function<Task<std::shared_ptr<Transport>>(std::string i_sessionId)>;

enum ClientState : uint8_t {
  CLIENT_STATE_CONNECTING = 0U,
  CLIENT_STATE_CONNECTED,
  CLIENT_STATE_RECONNECTING,
  CLIENT_STATE_CLOSED,
  CLIENT_STATE_MAX,
};

struct ClientOptions {
  Handlers handlers;  // for streams the server opens
  // The limit for one dial, for connect, and for openStream to wait.
  uint64_t connectTimeoutMs = 10'000U;
  // Must not be empty. The last value repeats.
  std::vector<uint64_t> reconnectBackoffMs = {500U, 1000U, 2000U, 4000U, 8000U};
  size_t inflightLimit = 64U * 1024U;  // how much to keep in the Transport
  // Core settings and capabilities. The SDK sets role and sessionId.
  SessionConfig session;
};

/**
 * The client side of a session. It reconnects by itself until it is closed, the
 * server ends the session, or the dial function throws GiveUp.
 */
class Client final : public PeerSession {
 public:
  using StateListener = std::function<void(ClientState)>;

  // Returns once the handshake has finished. Throws NoConnection after
  // connectTimeoutMs. The client closes when the last copy of the pointer goes.
  static Task<std::shared_ptr<Client>> connect(
      const Dial i_dial, const ClientOptions i_options = {});
  ~Client() override;

  ClientState state() const;
  // Why it closed, or null if it is open or was closed by close().
  std::exception_ptr closeError() const { return m_closeError; }

  // Listeners run on the loop's thread, and must not block. Returns a function
  // that removes the listener.
  std::function<void()> onStateChange(StateListener i_listener);

  Task<void> close(const ReasonCode i_code = REASON_CODE_OK) override;
  Task<void> waitClosed();

 private:
  friend class ClosedClientState;
  friend class ConnectedClientState;
  friend class DialingClientState;

  Client(EventLoop& i_loop, const std::string& i_sessionId, const Dial& i_dial,
         const ClientOptions& i_options);

  Task<std::shared_ptr<Stream>> open(const std::string& i_kind,
                                     Bytes i_params) override;
  void onConnected() override;
  void onLost(const bool i_replaced) override;
  void onClosed(const ReasonCode i_code,
                const std::shared_ptr<Connection>& i_connection) override;

  std::shared_ptr<Client> self();
  // The only place that changes the state. Null keeps the current one.
  void enter(std::unique_ptr<ClientStateBase> i_next);
  void fail(const std::exception_ptr& i_error);

  static Task<void> dialLoop(const std::shared_ptr<Client> i_self);
  static Task<void> dialOnce(const std::shared_ptr<Client> i_self);
  static Task<std::shared_ptr<Stream>> openWhenConnected(
      const std::shared_ptr<Client> i_self, const std::string i_kind,
      const Bytes i_params);
  static Task<void> closeAndWait(const std::shared_ptr<Client> i_self,
                                 const ReasonCode i_code);
  static Task<void> awaitClosed(const std::shared_ptr<Client> i_self);

  EventLoop& m_loop;
  const Dial m_dial;
  const ClientOptions m_options;
  std::unique_ptr<ClientStateBase> m_state;
  Signal m_settled;  // connected or closed, so openStream need not wait
  Signal m_firstOutcome;
  std::exception_ptr m_closeError;
  bool m_closingLocally = false;
  std::string m_lastDialError;
  std::shared_ptr<Connection> m_lastConnection;
  std::map<uint64_t, StateListener> m_listeners;
  uint64_t m_nextListenerId = 0U;
};

}  // namespace packetmux::sdk
