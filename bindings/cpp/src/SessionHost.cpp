#include "SessionHost.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "Clock.h"
#include "packetmux/sdk/Log.h"

namespace packetmux::sdk {

SessionHost::SessionHost(EventLoop& i_loop,
                         const std::weak_ptr<PeerSession>& i_owner,
                         const SessionConfig& i_config,
                         const Handlers& i_handlers,
                         const size_t i_inflightLimit)
    : m_loop(i_loop),
      m_owner(i_owner),
      m_handlers(i_handlers),
      m_inflightLimit(i_inflightLimit),
      m_maxWriteCall(i_config.maxQueuedBytesPerStream),
      m_drainTimeoutMs(i_config.drainTimeoutMs),
      m_core(std::make_unique<Session>(i_config)) {}

SessionHost::~SessionHost() { cancelTimer(); }

std::optional<uint64_t> SessionHost::rttMs() const {
  uint64_t rttMs = 0U;
  if (m_core && m_core->getRttMs(&rttMs)) {
    return rttMs;
  }
  return std::nullopt;
}

std::shared_ptr<Transport> SessionHost::activeTransport() const {
  return m_connected && m_connection ? m_connection->transport() : nullptr;
}

void SessionHost::checkMessageSize(const Transport& i_transport,
                                   const FrameLimits& i_limits) {
  const size_t largest = HEADER_SIZE + std::max(i_limits.maxDataPayload,
                                                i_limits.maxControlPayload);
  if (i_transport.maxMessageSize() < largest) {
    throw GiveUp("the transport carries " +
                 std::to_string(i_transport.maxMessageSize()) +
                 " bytes, and frames can reach " + std::to_string(largest));
  }
}

// --- The one path into the core --------------------------------------------

void SessionHost::check(const SessionStatus i_status) {
  if (i_status != SESSION_STATUS_OK) {
    throw std::logic_error("the core refused a call, with status " +
                           std::to_string(static_cast<uint32_t>(i_status)));
  }
}

void SessionHost::drain() {
  const std::shared_ptr<SessionHost> self = shared_from_this();
  // A listener can call back into this host, so check m_core every time.
  Event event;
  while (m_core && m_core->pollEvent(&event)) {
    onEvent(event);
  }
  if (m_coreEnded) {
    cancelTimer();
    m_core.reset();
    return;
  }
  armTimer();
  if (m_connection) {
    m_connection->wakeSender();
  }
}

void SessionHost::armTimer() {
  const uint64_t deadlineMs = m_core->nextDeadlineMs();
  if (deadlineMs == NO_DEADLINE) {
    cancelTimer();
    return;
  }
  // A later deadline can wait: an early tick is harmless, and sets the timer
  // for the rest.
  if (m_timerId.has_value() && deadlineMs >= m_timerDeadlineMs) {
    return;
  }
  cancelTimer();
  const uint64_t nowMs = Clock::nowMs();
  m_timerDeadlineMs = deadlineMs;
  m_timerId = m_loop.startTimer(
      deadlineMs > nowMs ? deadlineMs - nowMs : 0U, [weak = weak_from_this()] {
        if (const std::shared_ptr<SessionHost> self = weak.lock()) {
          self->onTimer();
        }
      });
}

void SessionHost::cancelTimer() {
  if (m_timerId.has_value()) {
    m_loop.cancelTimer(*m_timerId);
    m_timerId.reset();
  }
}

void SessionHost::onTimer() {
  m_timerId.reset();
  if (m_core) {
    check(m_core->onTick(Clock::nowMs()));
    drain();
  }
}

// --- Connections -------------------------------------------------------------

std::shared_ptr<Connection> SessionHost::attach(
    const std::shared_ptr<Transport>& i_transport,
    const Bytes* const i_firstMessage) {
  if (m_core && m_connection) {  // re-dialed before the old one died
    m_replacing = true;
    check(m_core->onConnectionLost());
    drain();
    m_replacing = false;
  }
  if (!m_core) {  // or it was closing, and that was its connection
    throw SessionClosed();
  }
  const SessionStatus status = m_core->attachConnection(Clock::nowMs());
  if (status == SESSION_STATUS_INVALID_ARGUMENT) {
    throw GiveUp("the session settings are not valid");
  }
  check(status);
  const auto connection =
      std::make_shared<Connection>(shared_from_this(), i_transport);
  m_connection = connection;
  connection->start();
  if (i_firstMessage != nullptr) {
    check(m_core->onMessage(*i_firstMessage, Clock::nowMs()));
  }
  drain();
  return connection;
}

void SessionHost::close(const ReasonCode i_code) {
  if (!m_core) {
    return;
  }
  const SessionStatus status = m_core->close(i_code, Clock::nowMs());
  if (status == SESSION_STATUS_INVALID_ARGUMENT) {
    throw std::invalid_argument("this reason code cannot be sent");
  }
  if (status != SESSION_STATUS_CLOSED) {  // which is only "already closing"
    check(status);
  }
  drain();
}

void SessionHost::feed(const Connection& i_connection, const Bytes& i_message) {
  if (&i_connection == m_connection.get()) {
    check(m_core->onMessage(i_message, Clock::nowMs()));
    drain();
  }
}

void SessionHost::onTransportLost(const Connection& i_connection) {
  if (&i_connection == m_connection.get()) {
    check(m_core->onConnectionLost());
    drain();
  }
}

std::optional<Bytes> SessionHost::pollTransmit() {
  std::span<const uint8_t> frame;
  if (!m_core || !m_core->pollTransmit(&frame)) {
    return std::nullopt;
  }
  Bytes message(frame.begin(), frame.end());  // valid until the next call
  drain();
  return message;
}

// --- Events. They only buffer and wake ---------------------------------------

void SessionHost::onEvent(const Event& i_event) {
  switch (i_event.type) {
    case EVENT_TYPE_CONNECTED:
      m_connected = true;
      if (m_connection) {
        m_connection->settled().set();
      }
      if (const std::shared_ptr<PeerSession> session = owner()) {
        session->onConnected();
      }
      break;
    case EVENT_TYPE_DISCONNECTED:
      onDisconnected();
      break;
    case EVENT_TYPE_SESSION_CLOSED:
      onSessionClosed(i_event.code);
      break;
    case EVENT_TYPE_STREAM_OPENED:
      onStreamOpened(i_event);
      break;
    case EVENT_TYPE_STREAM_ACCEPTED:
    case EVENT_TYPE_DATA:
    case EVENT_TYPE_EOF:
    case EVENT_TYPE_WRITABLE:
    case EVENT_TYPE_STREAM_CLOSED:
      onStreamEvent(i_event);
      break;
    case EVENT_TYPE_UNKNOWN:
    case EVENT_TYPE_MAX:
      break;
  }
}

void SessionHost::onStreamEvent(const Event& i_event) {
  const auto found = m_streams.find(i_event.streamId);
  if (found == m_streams.end()) {
    return;
  }
  const std::shared_ptr<Stream> stream = found->second;
  if (i_event.type == EVENT_TYPE_DATA) {
    stream->onData(i_event.data);
  } else if (i_event.type == EVENT_TYPE_EOF) {
    stream->onEof();
  } else if (i_event.type == EVENT_TYPE_WRITABLE) {
    stream->m_writable.set();
  } else if (i_event.type == EVENT_TYPE_STREAM_ACCEPTED) {
    stream->m_accepted.set();
  } else {
    m_streams.erase(found);
    stream->onClosed(i_event.code);
  }
}

void SessionHost::onStreamOpened(const Event& i_event) {
  const std::string kind(i_event.kind);
  const Handlers::Factory* const factory = m_handlers.find(kind);
  if (factory == nullptr) {
    check(m_core->rejectStream(i_event.streamId, REASON_CODE_UNSUPPORTED_KIND,
                               {}));
    return;
  }
  Handler handler;
  try {
    handler = (*factory)(i_event.params);
  } catch (const InvalidParams& error) {
    const std::string reason = error.what();
    check(m_core->rejectStream(i_event.streamId, REASON_CODE_PROTOCOL_ERROR,
                               Bytes(reason.begin(), reason.end())));
    return;
  }
  const std::shared_ptr<Stream> stream(
      new Stream(weak_from_this(), i_event.streamId, kind));
  m_streams[i_event.streamId] = stream;
  const IncomingStream request(
      stream, Bytes(i_event.params.begin(), i_event.params.end()));
  const uint64_t taskId = m_nextTaskId++;
  m_handlerTasks[taskId] = Async::spawn(
      m_loop, runHandler(shared_from_this(), handler, request, taskId));
}

std::shared_ptr<Connection> SessionHost::detachConnection() {
  m_connected = false;
  std::shared_ptr<Connection> connection = std::exchange(m_connection, nullptr);
  if (connection) {
    connection->finish();
  }
  return connection;
}

void SessionHost::onDisconnected() {
  detachConnection();
  if (const std::shared_ptr<PeerSession> session = owner()) {
    session->onLost(m_replacing);
  }
}

void SessionHost::onSessionClosed(const ReasonCode i_code) {
  const std::shared_ptr<Connection> connection = detachConnection();
  for (const auto& [taskId, task] : m_handlerTasks) {
    task.cancel();
  }
  m_handlerTasks.clear();
  m_coreEnded = true;
  m_closed.set();
  if (const std::shared_ptr<PeerSession> session = owner()) {
    session->onClosed(i_code, connection);
  }
}

Task<void> SessionHost::runHandler(const std::shared_ptr<SessionHost> i_self,
                                   const Handler i_handler,
                                   const IncomingStream i_request,
                                   const uint64_t i_taskId) {
  // i_handler stays alive here, because a coroutine lambda uses its captures.
  bool returned = false;
  try {
    co_await i_handler(i_request);
    returned = true;
  } catch (const Reject& rejected) {
    i_request.onHandlerRejected(rejected.code(), rejected.message());
  } catch (const std::exception& error) {
    Log::instance().error("the handler for " + i_request.kind() +
                          " failed: " + error.what());
    i_request.onHandlerFailed();
  } catch (...) {
    Log::instance().error("the handler for " + i_request.kind() + " failed");
    i_request.onHandlerFailed();
  }
  if (returned) {
    co_await IncomingStream::onHandlerReturned(i_request);
  }
  i_self->m_handlerTasks.erase(i_taskId);
}

// --- Streams -----------------------------------------------------------------

std::shared_ptr<Stream> SessionHost::open(const std::string& i_kind,
                                          const Bytes& i_params) {
  if (!m_core) {
    throw SessionClosed();
  }
  uint32_t streamId = 0U;
  switch (m_core->openStream(i_kind, i_params, Clock::nowMs(), &streamId)) {
    case SESSION_STATUS_OK:
      break;
    case SESSION_STATUS_NOT_CONNECTED:
      throw NoConnection();
    case SESSION_STATUS_CLOSED:
      throw SessionClosed();
    case SESSION_STATUS_LIMIT_EXCEEDED:
    case SESSION_STATUS_IDS_EXHAUSTED:
      throw LimitExceeded();
    default:
      throw InvalidParams("the kind is not valid, or the params are too large");
  }
  const std::shared_ptr<Stream> stream(
      new Stream(weak_from_this(), streamId, i_kind));
  m_streams[streamId] = stream;
  drain();
  return stream;
}

void SessionHost::accept(Stream* const o_stream) {
  if (!o_stream->isClosed()) {
    check(m_core->acceptStream(o_stream->id()));
    o_stream->m_accepted.set();
    drain();
  }
}

void SessionHost::reject(const Stream& i_stream, const ReasonCode i_code,
                         const Bytes& i_message) {
  if (!i_stream.isClosed()) {
    check(m_core->rejectStream(i_stream.id(), i_code, i_message));
    drain();
  }
}

size_t SessionHost::write(const uint32_t i_streamId,
                          const std::span<const uint8_t> i_data) {
  size_t accepted = 0U;
  check(m_core->write(i_streamId, i_data, Clock::nowMs(), &accepted));
  drain();
  return accepted;
}

void SessionHost::sendEof(const uint32_t i_streamId) {
  check(m_core->sendEof(i_streamId));
  drain();
}

void SessionHost::reset(const uint32_t i_streamId, const ReasonCode i_code) {
  check(m_core->resetStream(i_streamId, i_code));
  drain();
}

void SessionHost::consume(const uint32_t i_streamId, const size_t i_size) {
  if (m_core) {
    check(m_core->consume(i_streamId, i_size));
    drain();
  }
}

std::vector<StreamInfo> SessionHost::listStreams() const {
  std::vector<packetmux::StreamInfo> streams;
  if (m_core) {
    m_core->listStreams(&streams);
  }
  std::vector<StreamInfo> infos;
  for (const packetmux::StreamInfo& stream : streams) {
    const auto found = m_streams.find(stream.streamId);
    StreamInfo info;
    static_cast<packetmux::StreamInfo&>(info) = stream;
    info.readHighWater =
        found == m_streams.end() ? 0U : found->second->readHighWater();
    infos.push_back(info);
  }
  return infos;
}

}  // namespace packetmux::sdk
