#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "packetmux/Frames.h"

namespace packetmux::sdk {

using Bytes = std::vector<uint8_t>;

/**
 * Every error the SDK throws, and the ones a consumer throws to steer it.
 */
class PacketMuxError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/**
 * A Transport has closed. Only code that implements a Transport sees this.
 */
class TransportClosed : public PacketMuxError {
 public:
  explicit TransportClosed(const std::string& i_reason = "transport closed")
      : PacketMuxError(i_reason) {}
};

/**
 * Async::timeout ran out of time.
 */
class TimedOut : public PacketMuxError {
 public:
  TimedOut() : PacketMuxError("timed out") {}
};

/**
 * Joining a task that was cancelled.
 */
class Cancelled : public PacketMuxError {
 public:
  Cancelled() : PacketMuxError("cancelled") {}
};

/**
 * An error that carries a reason code.
 */
class ReasonError : public PacketMuxError {
 public:
  ReasonCode code() const { return m_code; }
  static const char* nameOf(const ReasonCode i_code);

 protected:
  ReasonError(const std::string& i_what, const ReasonCode i_code)
      : PacketMuxError(i_what + ": " + nameOf(i_code)), m_code(i_code) {}

 private:
  ReasonCode m_code;
};

/**
 * Using a stream that was reset, by either side or by a lost connection.
 */
class StreamReset : public ReasonError {
 public:
  explicit StreamReset(const ReasonCode i_code)
      : ReasonError("stream reset", i_code) {}
};

/**
 * Writing after sendEof, or after a clean close.
 */
class StreamClosed : public PacketMuxError {
 public:
  StreamClosed() : PacketMuxError("the stream is closed for writing") {}
};

/**
 * No connection within connectTimeoutMs, or a server session is disconnected.
 */
class NoConnection : public PacketMuxError {
 public:
  explicit NoConnection(const std::string& i_reason = "no connection")
      : PacketMuxError(i_reason) {}
};

class SessionClosed : public ReasonError {
 public:
  explicit SessionClosed(const ReasonCode i_code = REASON_CODE_OK)
      : ReasonError("session closed", i_code) {}
};

/**
 * The server no longer has this session. Connect again for a new one.
 */
class SessionNotFound : public SessionClosed {
 public:
  SessionNotFound() : SessionClosed(REASON_CODE_SESSION_NOT_FOUND) {}
};

/**
 * maxStreams is reached, or stream IDs are exhausted.
 */
class LimitExceeded : public PacketMuxError {
 public:
  LimitExceeded() : PacketMuxError("stream limit exceeded") {}
};

/**
 * Typed params do not match their declared fields, or a kind is not a valid
 * identifier.
 */
class InvalidParams : public PacketMuxError {
 public:
  using PacketMuxError::PacketMuxError;
};

/**
 * Throw from a dial function to stop reconnecting. The client closes with this
 * error.
 */
class GiveUp : public PacketMuxError {
 public:
  using PacketMuxError::PacketMuxError;
};

/**
 * Throw from a handler to reject the stream.
 */
class Reject : public ReasonError {
 public:
  explicit Reject(const ReasonCode i_code, const std::string& i_message = "")
      : ReasonError("rejected", i_code),
        m_message(i_message.begin(), i_message.end()) {}
  const Bytes& message() const { return m_message; }

 private:
  Bytes m_message;
};

/**
 * Throw from authorize to refuse the connection.
 */
class Refuse : public ReasonError {
 public:
  explicit Refuse(const ReasonCode i_code = REASON_CODE_POLICY_DENIED)
      : ReasonError("refused", i_code) {}
};

}  // namespace packetmux::sdk
