#include "packetmux/sdk/PeerSession.h"

#include "SessionHost.h"

namespace packetmux::sdk {

std::vector<StreamInfo> PeerSession::streams() const {
  return m_host->listStreams();
}

std::optional<uint64_t> PeerSession::rttMs() const { return m_host->rttMs(); }

std::shared_ptr<Transport> PeerSession::transport() const {
  return m_host->activeTransport();
}

Task<std::shared_ptr<Stream>> PeerSession::failOpen(
    const std::exception_ptr i_error) {
  std::rethrow_exception(i_error);
  co_return nullptr;
}

}  // namespace packetmux::sdk
