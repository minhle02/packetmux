#pragma once

#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include "packetmux/sdk/Errors.h"
#include "packetmux/sdk/Params.h"
#include "packetmux/sdk/Stream.h"
#include "packetmux/sdk/Task.h"
#include "packetmux/sdk/Transport.h"

namespace packetmux::sdk {

class Connection;
class SessionHost;

/**
 * One session with one peer, from either side. It lives across reconnects.
 */
class PeerSession : public std::enable_shared_from_this<PeerSession> {
 public:
  virtual ~PeerSession() = default;
  PeerSession(const PeerSession&) = delete;
  PeerSession& operator=(const PeerSession&) = delete;

  const std::string& sessionId() const { return m_sessionId; }

  // Does not wait for the peer to accept, so you can write at once.
  Task<std::shared_ptr<Stream>> openStream(const std::string& i_kind,
                                           Bytes i_params = {}) {
    return open(i_kind, std::move(i_params));
  }
  // Fails with InvalidParams, and sends nothing, if the params do not match.
  template <typename T>
  Task<std::shared_ptr<Stream>> openStream(
      const StreamType<T>& i_type, const std::type_identity_t<T>& i_params) {
    Bytes encoded;
    try {
      encoded = i_type.encode(i_params);
    } catch (const InvalidParams&) {
      return failOpen(std::current_exception());
    }
    return open(i_type.kind(), std::move(encoded));
  }

  std::vector<StreamInfo> streams() const;
  // The last round trip, or nullopt before the first.
  std::optional<uint64_t> rttMs() const;
  // The active Transport. Null until the handshake finishes, and while
  // disconnected.
  std::shared_ptr<Transport> transport() const;

  // Ends the session on both sides. Calling it twice is safe.
  virtual Task<void> close(const ReasonCode i_code = REASON_CODE_OK) = 0;

 protected:
  explicit PeerSession(const std::string& i_sessionId)
      : m_sessionId(i_sessionId) {}

  virtual Task<std::shared_ptr<Stream>> open(const std::string& i_kind,
                                             Bytes i_params) = 0;

  std::shared_ptr<SessionHost> m_host;

 private:
  friend class SessionHost;

  static Task<std::shared_ptr<Stream>> failOpen(
      const std::exception_ptr i_error);

  // From the host, inside the drain, so these cannot wait.
  virtual void onConnected() = 0;
  virtual void onLost(const bool i_replaced) = 0;
  virtual void onClosed(const ReasonCode i_code,
                        const std::shared_ptr<Connection>& i_connection) = 0;

  const std::string m_sessionId;
};

}  // namespace packetmux::sdk
