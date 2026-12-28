#include "packetmux/sdk/Server.h"

#include <utility>

#include "SessionHost.h"
#include "packetmux/Codec.h"
#include "packetmux/sdk/Log.h"

namespace packetmux::sdk {

// --- ServerSession -----------------------------------------------------------

ServerSession::ServerSession(EventLoop& i_loop,
                             const std::shared_ptr<Server>& i_server,
                             const std::string& i_sessionId, std::any i_data)
    : PeerSession(i_sessionId),
      m_loop(i_loop),
      m_server(i_server),
      m_data(std::move(i_data)) {}

ServerSession::~ServerSession() { cancelGrace(); }

bool ServerSession::connected() const { return m_host->connected(); }

Task<std::shared_ptr<Stream>> ServerSession::open(const std::string& i_kind,
                                                  Bytes i_params) {
  return openNow(m_host, i_kind, std::move(i_params));
}

Task<void> ServerSession::close(const ReasonCode i_code) {
  return closeAndWait(m_host, i_code);
}

Task<std::shared_ptr<Stream>> ServerSession::openNow(
    const std::shared_ptr<SessionHost> i_host, const std::string i_kind,
    const Bytes i_params) {
  co_return i_host->open(i_kind, i_params);
}

Task<void> ServerSession::closeAndWait(
    const std::shared_ptr<SessionHost> i_host, const ReasonCode i_code) {
  i_host->close(i_code);
  co_await i_host->closed().wait();
}

void ServerSession::onLost(const bool i_replaced) {
  if (!i_replaced) {  // otherwise the new connection is already here
    startGrace();
  }
}

void ServerSession::onClosed(const ReasonCode i_code,
                             const std::shared_ptr<Connection>&) {
  cancelGrace();
  if (const std::shared_ptr<Server> server = m_server.lock()) {
    server->onSessionClosed(
        std::static_pointer_cast<ServerSession>(shared_from_this()), i_code);
  }
}

void ServerSession::startGrace() {
  cancelGrace();
  const std::shared_ptr<Server> server = m_server.lock();
  if (!server) {
    return;
  }
  m_graceTimer = m_loop.startTimer(
      server->m_options.gracePeriodMs, [weak = weak_from_this()] {
        if (const std::shared_ptr<PeerSession> session = weak.lock()) {
          ServerSession& self = static_cast<ServerSession&>(*session);
          self.m_graceTimer.reset();
          self.m_host->close(REASON_CODE_TIMEOUT);
        }
      });
}

void ServerSession::cancelGrace() {
  if (m_graceTimer.has_value()) {
    m_loop.cancelTimer(*m_graceTimer);
    m_graceTimer.reset();
  }
}

// --- Server ------------------------------------------------------------------

std::shared_ptr<Server> Server::create(const ServerOptions& i_options) {
  return std::shared_ptr<Server>(new Server(i_options));
}

Task<void> Server::serve(const std::shared_ptr<Transport>& i_transport,
                         const std::any& i_context) {
  return serveOne(shared_from_this(), i_transport, i_context);
}

Task<void> Server::close(const ReasonCode i_code) {
  return closeAll(shared_from_this(), i_code);
}

std::vector<std::shared_ptr<ServerSession>> Server::sessions() const {
  std::vector<std::shared_ptr<ServerSession>> sessions;
  for (const auto& [sessionId, session] : m_sessions) {
    sessions.push_back(session);
  }
  return sessions;
}

Task<void> Server::serveOne(const std::shared_ptr<Server> i_self,
                            const std::shared_ptr<Transport> i_transport,
                            const std::any i_context) {
  Bytes first;
  try {
    first = co_await Async::timeout(i_transport->recv(),
                                    i_self->m_options.session.helloTimeoutMs);
  } catch (const TimedOut&) {
  } catch (const TransportClosed&) {
  }
  const std::optional<Hello> hello = i_self->decodeHello(first);
  if (!hello.has_value()) {  // no session has been touched
    co_await i_transport->close();
    co_return;
  }

  // co_await is not allowed in a catch block, so each one only takes a note.
  std::shared_ptr<ServerSession> session;
  std::shared_ptr<Connection> connection;
  std::optional<ReasonCode> refusal;
  std::exception_ptr failure;
  try {
    SessionHost::checkMessageSize(*i_transport,
                                  i_self->m_options.session.limits);
    session = co_await admit(i_self, *hello, i_context);
    session->cancelGrace();
    connection = session->m_host->attach(i_transport, &first);
  } catch (const Refuse& refused) {
    refusal = refused.code();
  } catch (const SessionClosed&) {  // it ended while this one was arriving
    refusal = REASON_CODE_SESSION_NOT_FOUND;
  } catch (...) {
    failure = std::current_exception();
    if (session) {  // its settings are not valid, so it can never connect
      session->m_host->close(REASON_CODE_OK);
    }
  }

  if (refusal.has_value()) {
    co_await refuse(i_self, i_transport, hello->sessionId, *refusal);
  } else if (failure) {
    co_await i_transport->close();
    std::rethrow_exception(failure);
  } else {
    co_await connection->closed().wait();
  }
}

Task<std::shared_ptr<ServerSession>> Server::admit(
    const std::shared_ptr<Server> i_self, const Hello i_hello,
    const std::any i_context) {
  std::any data;
  if (i_self->m_options.authorize) {
    ConnectRequest request;
    request.sessionId = i_hello.sessionId;
    request.capabilities = i_hello.capabilities;
    request.resuming = i_hello.resuming;
    request.context = i_context;
    request.session = i_self->findSession(i_hello.sessionId);
    data = co_await i_self->m_options.authorize(request);
  }

  // Looked up again, because authorize may have waited.
  if (std::shared_ptr<ServerSession> existing =
          i_self->findSession(i_hello.sessionId)) {
    co_return existing;
  }
  if (i_hello.resuming) {
    throw Refuse(REASON_CODE_SESSION_NOT_FOUND);
  }
  if (i_self->m_sessions.size() >= i_self->m_options.maxSessions) {
    throw Refuse(REASON_CODE_LIMIT_EXCEEDED);
  }
  EventLoop& loop = co_await Async::currentLoop();
  const std::shared_ptr<ServerSession> session(
      new ServerSession(loop, i_self, i_hello.sessionId, std::move(data)));
  SessionConfig config = i_self->m_options.session;
  config.role = ROLE_SERVER;
  config.sessionId = i_hello.sessionId;
  session->m_host = std::make_shared<SessionHost>(
      loop, session, config, i_self->m_options.handlers,
      i_self->m_options.inflightLimit);
  i_self->m_sessions.emplace(i_hello.sessionId, session);
  co_return session;
}

Task<void> Server::refuse(const std::shared_ptr<Server> i_self,
                          const std::shared_ptr<Transport> i_transport,
                          const std::string i_sessionId,
                          const ReasonCode i_code) {
  const SessionConfig& config = i_self->m_options.session;
  FrameView hello;  // first, because anything before it is a protocol error
  hello.type = FRAME_TYPE_HELLO;
  hello.sessionId = i_sessionId;
  hello.capabilities = config.capabilities;
  hello.receiveWindow = config.receiveWindow;
  FrameView goaway;
  goaway.type = FRAME_TYPE_GOAWAY;
  goaway.code = i_code;
  try {
    for (const FrameView& frame : {hello, goaway}) {
      Bytes message;
      if (Codec::encode(frame, config.limits, &message) != CODEC_STATUS_OK) {
        throw std::invalid_argument("this reason code cannot be sent");
      }
      co_await i_transport->send(std::move(message));
    }
  } catch (const TransportClosed&) {
  } catch (const std::exception& error) {
    Log::instance().error(std::string("refusing failed: ") + error.what());
  }
  co_await Connection::flush(i_transport, config.drainTimeoutMs);
  co_await i_transport->close();
}

Task<void> Server::closeAll(const std::shared_ptr<Server> i_self,
                            const ReasonCode i_code) {
  const std::vector<std::shared_ptr<ServerSession>> sessions =
      i_self->sessions();
  for (const std::shared_ptr<ServerSession>& session : sessions) {
    session->m_host->close(i_code);
  }
  for (const std::shared_ptr<ServerSession>& session : sessions) {
    co_await session->m_host->closed().wait();
  }
}

std::optional<Server::Hello> Server::decodeHello(const Bytes& i_message) const {
  FrameView frame;
  if (Codec::decode(i_message, m_options.session.limits, &frame) !=
          CODEC_STATUS_OK ||
      frame.type != FRAME_TYPE_HELLO) {
    return std::nullopt;
  }
  Hello hello;
  hello.sessionId = std::string(frame.sessionId);
  hello.capabilities.assign(frame.capabilities.begin(),
                            frame.capabilities.end());
  hello.resuming = frame.resuming;
  return hello;
}

std::shared_ptr<ServerSession> Server::findSession(
    const std::string& i_sessionId) const {
  const auto found = m_sessions.find(i_sessionId);
  return found == m_sessions.end() ? nullptr : found->second;
}

void Server::onSessionClosed(const std::shared_ptr<ServerSession>& i_session,
                             const ReasonCode i_code) {
  m_sessions.erase(i_session->sessionId());
  if (!m_options.onSessionClosed) {
    return;
  }
  try {
    m_options.onSessionClosed(i_session, i_code);
  } catch (const std::exception& error) {
    Log::instance().error(std::string("onSessionClosed failed: ") +
                          error.what());
  }
}

}  // namespace packetmux::sdk
