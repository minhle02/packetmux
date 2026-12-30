// The example's Transport, over real sockets.
#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "../example/TcpTransport.h"
#include "packetmux/Sdk.h"
#include "packetmux/sdk/Testing.h"

namespace packetmux::sdk {
namespace {

TEST(TcpTransportTest, PassesTheTransportChecks) {
  RunLoop loop;
  std::shared_ptr<TcpTransport> accepted;
  Signal arrived;
  const TcpListener listener(loop, 0U,
                             [&](std::shared_ptr<TcpTransport> i_transport) {
                               accepted = std::move(i_transport);
                               arrived.set();
                             });
  const auto factory = [&]() -> Task<TransportChecks::Pair> {
    arrived.clear();
    const std::shared_ptr<TcpTransport> dialed =
        TcpTransport::connect(loop, "127.0.0.1", listener.port());
    co_await arrived.wait();
    co_return TransportChecks::Pair(dialed, std::move(accepted));
  };
  loop.runUntilComplete(TransportChecks::runAll(factory));
}

TEST(TcpTransportTest, AFailedConnectionIsRetried) {
  RunLoop loop;
  uint16_t unused = 0U;
  {
    const TcpListener listener(loop, 0U, [](std::shared_ptr<TcpTransport>) {});
    unused = listener.port();
  }
  uint32_t dials = 0U;
  const Dial dial = [&](const std::string) -> Task<std::shared_ptr<Transport>> {
    if (++dials == 2U) {
      throw GiveUp("retried");
    }
    co_return TcpTransport::connect(loop, "127.0.0.1", unused);
  };
  ClientOptions options;
  // Windows takes about 2 s to report a refused connection.
  options.connectTimeoutMs = 20'000U;
  options.reconnectBackoffMs = {10U};
  EXPECT_THROW(loop.runUntilComplete(Client::connect(dial, options)), GiveUp);
  EXPECT_EQ(dials, 2U);
}

}  // namespace
}  // namespace packetmux::sdk
