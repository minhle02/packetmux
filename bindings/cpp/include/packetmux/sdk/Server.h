#pragma once

#include <any>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "packetmux/SessionTypes.h"
#include "packetmux/sdk/Handlers.h"
#include "packetmux/sdk/PeerSession.h"
#include "packetmux/sdk/Task.h"
#include "packetmux/sdk/Transport.h"

namespace packetmux::sdk {

class Server;

/**
 * The server side of one session.
 */
class ServerSession final : public PeerSession {
 public:
  ~ServerSession() override;

  bool connected() const;
  // What authorize returned.
  const std::any& data() const { return m_data; }

  Task<void> close(const ReasonCode i_code = REASON_CODE_OK) override;

 private:
  friend class Server;

  ServerSession(EventLoop& i_loop, const std::shared_ptr<Server>& i_server,
                const std::string& i_sessionId, std::any i_data);

  // Fails with NoConnection while disconnected: the client may never come back.
  Task<std::shared_ptr<Stream>> open(const std::string& i_kind,
                                     Bytes i_params) override;
  void onConnected() override {}
  void onLost(const bool i_replaced) override;
  void onClosed(const ReasonCode i_code,
                const std::shared_ptr<Connection>& i_connection) override;

  void startGrace();
  void cancelGrace();

  static Task<std::shared_ptr<Stream>> openNow(
      const std::shared_ptr<SessionHost> i_host, const std::string i_kind,
      const Bytes i_params);
  static Task<void> closeAndWait(const std::shared_ptr<SessionHost> i_host,
                                 const ReasonCode i_code);

  EventLoop& m_loop;
  const std::weak_ptr<Server> m_server;
  const std::any m_data;
  std::optional<uint64_t> m_graceTimer;
};

struct ConnectRequest {
  std::string sessionId;
  Bytes capabilities;
  bool resuming = false;
  std::any context;                        // what serve() was given
  std::shared_ptr<ServerSession> session;  // the existing one, or null
};

// Decides who may connect. What it returns becomes ServerSession::data(). Throw
// Refuse to turn the connection away.
using Authorize = std::function<Task<std::any>(ConnectRequest)>;
using SessionClosedCallback =
    std::function<void(std::shared_ptr<ServerSession>, ReasonCode)>;

struct ServerOptions {
  Handlers handlers;
  Authorize authorize;  // empty lets everyone in
  // Runs once for each session that ends, after it has left sessions().
  SessionClosedCallback onSessionClosed;
  // How long a disconnected session waits for its client.
  uint64_t gracePeriodMs = 120'000U;
  size_t maxSessions = 1024U;
  size_t inflightLimit = 64U * 1024U;  // how much to keep in the Transport
  // Core settings and capabilities. The SDK sets role and sessionId.
  SessionConfig session;
};

/**
 * Finds or creates the session for each Transport it is given. Call close()
 * before dropping it.
 */
class Server final : public std::enable_shared_from_this<Server> {
 public:
  static std::shared_ptr<Server> create(const ServerOptions& i_options = {});
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  // Runs one connection, and returns when it ends. Spawn one for each accepted
  // connection. Sessions stay on the loop that serve ran on.
  Task<void> serve(const std::shared_ptr<Transport>& i_transport,
                   const std::any& i_context = {});
  std::vector<std::shared_ptr<ServerSession>> sessions() const;
  Task<void> close(const ReasonCode i_code = REASON_CODE_OK);

 private:
  friend class ServerSession;

  struct Hello {
    std::string sessionId;
    Bytes capabilities;
    bool resuming = false;
  };

  explicit Server(const ServerOptions& i_options) : m_options(i_options) {}

  static Task<void> serveOne(const std::shared_ptr<Server> i_self,
                             const std::shared_ptr<Transport> i_transport,
                             const std::any i_context);
  // Throws Refuse if the connection may not have a session.
  static Task<std::shared_ptr<ServerSession>> admit(
      const std::shared_ptr<Server> i_self, const Hello i_hello,
      const std::any i_context);
  static Task<void> refuse(const std::shared_ptr<Server> i_self,
                           const std::shared_ptr<Transport> i_transport,
                           const std::string i_sessionId,
                           const ReasonCode i_code);
  static Task<void> closeAll(const std::shared_ptr<Server> i_self,
                             const ReasonCode i_code);

  std::optional<Hello> decodeHello(const Bytes& i_message) const;
  std::shared_ptr<ServerSession> findSession(
      const std::string& i_sessionId) const;
  void onSessionClosed(const std::shared_ptr<ServerSession>& i_session,
                       const ReasonCode i_code);

  const ServerOptions m_options;
  std::map<std::string, std::shared_ptr<ServerSession>> m_sessions;
};

}  // namespace packetmux::sdk
