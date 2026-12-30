#include "packetmux/sdk/Client.h"

#include <algorithm>
#include <random>
#include <stdexcept>
#include <utility>

#include "Clock.h"
#include "SessionHost.h"
#include "client/ClientStates.h"
#include "packetmux/sdk/Log.h"

namespace packetmux::sdk {
namespace {

constexpr size_t SESSION_ID_WORDS = 4U;

// std::random_device draws from the operating system on every desktop standard
// library: libc++, libstdc++ and Microsoft's.
std::string newSessionId() {
  constexpr std::string_view DIGITS = "0123456789abcdef";
  std::random_device source;
  std::string sessionId;
  for (size_t word = 0U; word < SESSION_ID_WORDS; ++word) {
    uint32_t bits = source();
    for (uint32_t digit = 0U; digit < 8U; ++digit) {
      sessionId.push_back(DIGITS[bits & 0xFU]);
      bits >>= 4U;
    }
  }
  return sessionId;
}

}  // namespace

Client::Client(EventLoop& i_loop, const std::string& i_sessionId,
               const Dial& i_dial, const ClientOptions& i_options)
    : PeerSession(i_sessionId),
      m_loop(i_loop),
      m_dial(i_dial),
      m_options(i_options) {
  if (m_options.reconnectBackoffMs.empty()) {
    throw std::invalid_argument("reconnectBackoffMs is empty");
  }
}

Client::~Client() = default;

Task<std::shared_ptr<Client>> Client::connect(const Dial i_dial,
                                              const ClientOptions i_options) {
  EventLoop& loop = co_await Async::currentLoop();
  const std::shared_ptr<Client> client(
      new Client(loop, newSessionId(), i_dial, i_options));
  SessionConfig config = i_options.session;
  config.role = ROLE_CLIENT;
  config.sessionId = client->sessionId();
  client->m_host = std::make_shared<SessionHost>(
      loop, client, config, i_options.handlers, i_options.inflightLimit);
  // The caller's pointer closes the client when it goes. The SDK's own copies
  // do not count, or the dial loop would keep a dropped client alive. This also
  // covers a connect that is cancelled.
  std::shared_ptr<Client> owned(client.get(), [client](Client*) {
    client->m_closingLocally = true;
    client->m_host->close(REASON_CODE_OK);
  });

  client->enter(std::make_unique<ConnectingClientState>(client.get()));
  co_await client->m_firstOutcome.waitFor(i_options.connectTimeoutMs);
  if (!client->m_firstOutcome.isSet()) {
    client->fail(std::make_exception_ptr(
        NoConnection("no connection in time. " + client->m_lastDialError)));
  }
  if (client->m_closeError) {  // refused: GOAWAY came right behind HELLO
    std::rethrow_exception(client->m_closeError);
  }
  co_return owned;
}

ClientState Client::state() const { return m_state->id(); }

std::function<void()> Client::onStateChange(StateListener i_listener) {
  const uint64_t listenerId = m_nextListenerId++;
  m_listeners.emplace(listenerId, std::move(i_listener));
  return [weak = weak_from_this(), listenerId] {
    if (const std::shared_ptr<PeerSession> client = weak.lock()) {
      static_cast<Client&>(*client).m_listeners.erase(listenerId);
    }
  };
}

std::shared_ptr<Client> Client::self() {
  return std::static_pointer_cast<Client>(shared_from_this());
}

Task<std::shared_ptr<Stream>> Client::open(const std::string& i_kind,
                                           Bytes i_params) {
  return openWhenConnected(self(), i_kind, std::move(i_params));
}

Task<void> Client::close(const ReasonCode i_code) {
  return closeAndWait(self(), i_code);
}

Task<void> Client::waitClosed() { return awaitClosed(self()); }

Task<std::shared_ptr<Stream>> Client::openWhenConnected(
    const std::shared_ptr<Client> i_self, const std::string i_kind,
    const Bytes i_params) {
  const uint64_t deadlineMs =
      Clock::nowMs() + i_self->m_options.connectTimeoutMs;
  while (true) {
    if (std::shared_ptr<Stream> stream =
            i_self->m_state->openStream(i_kind, i_params)) {
      co_return stream;
    }
    const uint64_t nowMs = Clock::nowMs();
    if (nowMs >= deadlineMs) {
      throw NoConnection();
    }
    co_await i_self->m_settled.waitFor(deadlineMs - nowMs);
  }
}

Task<void> Client::closeAndWait(const std::shared_ptr<Client> i_self,
                                const ReasonCode i_code) {
  i_self->m_closingLocally = true;
  i_self->m_host->close(i_code);
  co_await awaitClosed(i_self);
}

Task<void> Client::awaitClosed(const std::shared_ptr<Client> i_self) {
  co_await i_self->m_host->closed().wait();
  if (i_self->m_lastConnection) {
    co_await i_self->m_lastConnection->closed().wait();
  }
}

Task<void> Client::dialLoop(const std::shared_ptr<Client> i_self) {
  const std::vector<uint64_t>& backoffMs = i_self->m_options.reconnectBackoffMs;
  size_t attempt = 0U;
  while (true) {
    std::exception_ptr permanent;
    try {
      co_await dialOnce(i_self);
    } catch (const GiveUp&) {
      permanent = std::current_exception();
    } catch (const std::exception& error) {
      i_self->m_lastDialError = error.what();
    } catch (...) {
      i_self->m_lastDialError = "the dial function failed";
    }
    if (permanent) {
      i_self->fail(permanent);
      co_return;
    }
    co_await Async::sleep(backoffMs[std::min(attempt, backoffMs.size() - 1U)]);
    ++attempt;
  }
}

// Leaving the dialing state cancels this, so it only returns if the connection
// ended before the handshake did.
Task<void> Client::dialOnce(const std::shared_ptr<Client> i_self) {
  const std::shared_ptr<Transport> transport = co_await Async::timeout(
      i_self->m_dial(i_self->sessionId()), i_self->m_options.connectTimeoutMs);
  if (!transport) {
    throw NoConnection("the dial function returned null");
  }
  SessionHost::checkMessageSize(*transport, i_self->m_options.session.limits);
  const std::shared_ptr<Connection> connection =
      i_self->m_host->attach(transport);
  co_await connection->settled().wait();
}

// --- From the host -----------------------------------------------------------

void Client::onConnected() { enter(m_state->onConnected()); }

void Client::onLost(const bool) { enter(m_state->onLost()); }

void Client::onClosed(const ReasonCode i_code,
                      const std::shared_ptr<Connection>& i_connection) {
  m_lastConnection = i_connection;
  if (!m_closingLocally && !m_closeError) {
    m_closeError = i_code == REASON_CODE_SESSION_NOT_FOUND
                       ? std::make_exception_ptr(SessionNotFound())
                       : std::make_exception_ptr(SessionClosed(i_code));
  }
  enter(std::make_unique<ClosedClientState>(this));
}

void Client::enter(std::unique_ptr<ClientStateBase> i_next) {
  if (!i_next) {
    return;
  }
  // The old state may be what called this, so it lives until the end.
  const std::unique_ptr<ClientStateBase> previous =
      std::exchange(m_state, std::move(i_next));
  if (previous) {
    previous->onExit();
  }
  m_state->onEnter();
  const ClientState entered = m_state->id();
  const std::map<uint64_t, StateListener> listeners = m_listeners;
  for (const auto& [listenerId, listener] : listeners) {
    try {
      listener(entered);
    } catch (const std::exception& error) {
      Log::instance().error(std::string("a state listener failed: ") +
                            error.what());
    }
  }
}

void Client::fail(const std::exception_ptr& i_error) {
  m_closeError = i_error;
  m_host->close(REASON_CODE_OK);
}

}  // namespace packetmux::sdk
