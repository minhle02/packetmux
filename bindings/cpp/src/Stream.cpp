#include "packetmux/sdk/Stream.h"

#include <algorithm>
#include <utility>

#include "SessionHost.h"

namespace packetmux::sdk {

Stream::Stream(const std::weak_ptr<SessionHost>& i_host, const uint32_t i_id,
               const std::string& i_kind)
    : m_host(i_host), m_id(i_id), m_kind(i_kind) {}

std::shared_ptr<PeerSession> Stream::session() const {
  const std::shared_ptr<SessionHost> host = m_host.lock();
  return host ? host->owner() : nullptr;
}

std::shared_ptr<SessionHost> Stream::host() const {
  std::shared_ptr<SessionHost> host = m_host.lock();
  if (!host) {
    throw SessionClosed();
  }
  return host;
}

// The coroutines are static, and hold the stream, so that a spawned one is safe
// after the caller has dropped its pointer.

Task<std::optional<Bytes>> Stream::read() {
  return readNext(shared_from_this());
}

Task<void> Stream::write(Bytes i_data) {
  return writeAll(shared_from_this(), std::move(i_data));
}

Task<void> Stream::write(const std::string_view i_text) {
  return writeAll(shared_from_this(), Bytes(i_text.begin(), i_text.end()));
}

Task<void> Stream::sendEof() { return finishWriting(shared_from_this()); }

Task<void> Stream::waitAccepted() { return awaitAccepted(shared_from_this()); }

Task<ReasonCode> Stream::waitClosed() {
  return awaitClosed(shared_from_this());
}

void Stream::reset(const ReasonCode i_code) {
  if (!m_closed) {
    host()->reset(m_id, i_code);
  }
}

std::optional<StreamInfo> Stream::info() const {
  if (const std::shared_ptr<SessionHost> host = m_host.lock()) {
    for (const StreamInfo& info : host->listStreams()) {
      if (info.streamId == m_id && !m_closed) {
        return info;
      }
    }
  }
  return std::nullopt;
}

Task<std::optional<Bytes>> Stream::readNext(
    const std::shared_ptr<Stream> i_self) {
  while (true) {
    i_self->throwIfReset();  // a reset wins over buffered data
    if (!i_self->m_readBuffer.empty()) {
      co_return i_self->takeChunk();
    }
    if (i_self->m_remoteEof || i_self->m_closed) {
      co_return std::nullopt;
    }
    i_self->m_readable.clear();
    co_await i_self->m_readable.wait();
  }
}

Task<void> Stream::writeAll(const std::shared_ptr<Stream> i_self,
                            const Bytes i_data) {
  const AsyncMutex::Guard lock = co_await i_self->m_writeLock.lock();
  i_self->throwIfNotWritable();
  const std::shared_ptr<SessionHost> host = i_self->host();
  std::span<const uint8_t> rest(i_data);
  while (!rest.empty()) {
    i_self->m_writable.clear();  // before the call, or its WRITABLE is lost
    const std::span<const uint8_t> piece =
        rest.first(std::min(rest.size(), host->maxWriteCall()));
    const size_t accepted = host->write(i_self->m_id, piece);
    rest = rest.subspan(accepted);
    if (accepted < piece.size()) {
      co_await i_self->m_writable.wait();
      i_self->throwIfNotWritable();
    }
  }
}

Task<void> Stream::finishWriting(const std::shared_ptr<Stream> i_self) {
  const AsyncMutex::Guard lock = co_await i_self->m_writeLock.lock();
  i_self->throwIfReset();
  if (!i_self->m_eofSent && !i_self->m_closed) {
    i_self->m_eofSent = true;
    i_self->host()->sendEof(i_self->m_id);
  }
}

Task<void> Stream::awaitAccepted(const std::shared_ptr<Stream> i_self) {
  co_await i_self->m_accepted.wait();
  i_self->throwIfReset();
}

Task<ReasonCode> Stream::awaitClosed(const std::shared_ptr<Stream> i_self) {
  co_await i_self->m_finished.wait();
  co_return i_self->m_closeCode;
}

void Stream::onData(const std::span<const uint8_t> i_data) {
  if (m_closed) {
    return;
  }
  m_readBuffer.emplace_back(i_data.begin(), i_data.end());
  m_readBytes += i_data.size();
  m_readHighWater = std::max(m_readHighWater, m_readBytes);
  m_readable.set();
}

void Stream::onEof() {
  m_remoteEof = true;
  m_readable.set();
}

void Stream::onClosed(const ReasonCode i_code) {
  m_closed = true;
  m_closeCode = i_code;
  m_readable.set();
  m_writable.set();
  m_accepted.set();
  m_finished.set();
}

// The one path bytes leave by, so it is where credit goes back.
Bytes Stream::takeChunk() {
  Bytes chunk = std::move(m_readBuffer.front());
  m_readBuffer.pop_front();
  m_readBytes -= chunk.size();
  if (const std::shared_ptr<SessionHost> host = m_host.lock()) {
    host->consume(m_id, chunk.size());
  }
  return chunk;
}

void Stream::throwIfReset() const {
  if (m_closeCode != REASON_CODE_OK) {
    throw StreamReset(m_closeCode);
  }
}

void Stream::throwIfNotWritable() const {
  throwIfReset();
  if (m_closed || m_eofSent) {
    throw StreamClosed();
  }
}

IncomingStream::IncomingStream(const std::shared_ptr<Stream>& i_stream,
                               Bytes i_params)
    : m_request(std::make_shared<Request>()) {
  m_request->stream = i_stream;
  m_request->params = std::move(i_params);
}

std::shared_ptr<Stream> IncomingStream::accept() const {
  if (!std::exchange(m_request->settled, true)) {
    if (const auto host = m_request->stream->m_host.lock()) {
      host->accept(m_request->stream.get());
    }
  }
  return m_request->stream;
}

void IncomingStream::reject(const ReasonCode i_code,
                            const Bytes& i_message) const {
  if (!std::exchange(m_request->settled, true)) {
    if (const auto host = m_request->stream->m_host.lock()) {
      host->reject(*m_request->stream, i_code, i_message);
    }
  }
}

void IncomingStream::onHandlerRejected(const ReasonCode i_code,
                                       const Bytes& i_message) const {
  if (m_request->settled) {
    m_request->stream->reset(i_code);
  } else {
    reject(i_code, i_message);
  }
}

void IncomingStream::onHandlerFailed() const {
  onHandlerRejected(
      m_request->settled ? REASON_CODE_KILLED : REASON_CODE_CONNECT_FAILED, {});
}

Task<void> IncomingStream::onHandlerReturned(const IncomingStream i_self) {
  if (!i_self.m_request->settled) {
    i_self.reject(REASON_CODE_POLICY_DENIED);
    co_return;
  }
  try {  // the stream stays until the peer's EOF, so it can read the reply
    co_await i_self.m_request->stream->sendEof();
  } catch (const StreamReset&) {
  }
}

}  // namespace packetmux::sdk
