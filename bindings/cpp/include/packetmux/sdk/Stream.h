#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "packetmux/SessionTypes.h"
#include "packetmux/sdk/AsyncMutex.h"
#include "packetmux/sdk/Errors.h"
#include "packetmux/sdk/Signal.h"
#include "packetmux/sdk/Task.h"

namespace packetmux::sdk {

class PeerSession;
class SessionHost;

/**
 * What the core reports about a stream, plus the SDK's read buffer.
 */
struct StreamInfo : packetmux::StreamInfo {
  size_t readHighWater = 0U;
};

/**
 * One async byte stream. It ends with its connection, and not before: dropping
 * the pointer does not close it.
 */
class Stream : public std::enable_shared_from_this<Stream> {
 public:
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;

  uint32_t id() const { return m_id; }
  const std::string& kind() const { return m_kind; }
  // The Client or ServerSession this stream belongs to, or null once it has
  // gone.
  std::shared_ptr<PeerSession> session() const;

  // The next chunk, or nullopt once the peer has half-closed and everything has
  // been read. Throws StreamReset, even with data still buffered.
  Task<std::optional<Bytes>> read();

  // Returns once every byte is queued. Writes run in order, and do not
  // interleave. Cancelling leaves an unknown amount sent.
  Task<void> write(Bytes i_data);
  Task<void> write(const std::string_view i_text);
  // Says this side has finished writing. It goes after any write in progress.
  Task<void> sendEof();
  // Ends the stream in both directions. Does nothing if it has closed.
  void reset(const ReasonCode i_code = REASON_CODE_KILLED);

  Task<void> waitAccepted();
  // Returns the reason. OK means a clean close.
  Task<ReasonCode> waitClosed();

  bool isClosed() const { return m_closed; }
  size_t readHighWater() const { return m_readHighWater; }
  // Details from the core, or nullopt once the stream has closed.
  std::optional<StreamInfo> info() const;

 private:
  friend class IncomingStream;
  friend class SessionHost;

  Stream(const std::weak_ptr<SessionHost>& i_host, const uint32_t i_id,
         const std::string& i_kind);

  // From the host. These run inside the drain, so they only buffer and wake.
  void onData(const std::span<const uint8_t> i_data);
  void onEof();
  void onClosed(const ReasonCode i_code);

  static Task<std::optional<Bytes>> readNext(
      const std::shared_ptr<Stream> i_self);
  static Task<void> writeAll(const std::shared_ptr<Stream> i_self,
                             const Bytes i_data);
  static Task<void> finishWriting(const std::shared_ptr<Stream> i_self);
  static Task<void> awaitAccepted(const std::shared_ptr<Stream> i_self);
  static Task<ReasonCode> awaitClosed(const std::shared_ptr<Stream> i_self);

  Bytes takeChunk();
  void throwIfReset() const;
  void throwIfNotWritable() const;
  std::shared_ptr<SessionHost> host() const;

  const std::weak_ptr<SessionHost> m_host;
  const uint32_t m_id;
  const std::string m_kind;

  std::deque<Bytes> m_readBuffer;
  size_t m_readBytes = 0U;
  size_t m_readHighWater = 0U;
  bool m_remoteEof = false;
  bool m_eofSent = false;
  bool m_closed = false;
  ReasonCode m_closeCode = REASON_CODE_OK;

  Signal m_readable;
  Signal m_writable;
  Signal m_accepted;
  Signal m_finished;
  AsyncMutex m_writeLock;
};

/**
 * A stream the peer opened. The handler accepts it or rejects it. Copies refer
 * to the same request.
 */
class IncomingStream {
 public:
  const std::string& kind() const { return m_request->stream->kind(); }
  // As they came off the wire.
  const Bytes& params() const { return m_request->params; }
  std::shared_ptr<PeerSession> session() const {
    return m_request->stream->session();
  }

  // Only the first accept or reject counts.
  std::shared_ptr<Stream> accept() const;
  void reject(const ReasonCode i_code, const Bytes& i_message = {}) const;

 private:
  friend class SessionHost;

  struct Request {
    std::shared_ptr<Stream> stream;
    Bytes params;
    bool settled = false;
  };

  IncomingStream(const std::shared_ptr<Stream>& i_stream, Bytes i_params);

  // What the SDK does when the handler ends.
  void onHandlerRejected(const ReasonCode i_code, const Bytes& i_message) const;
  void onHandlerFailed() const;
  static Task<void> onHandlerReturned(const IncomingStream i_self);

  std::shared_ptr<Request> m_request;
};

}  // namespace packetmux::sdk
