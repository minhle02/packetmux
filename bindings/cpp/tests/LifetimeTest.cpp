// What happens to clients, streams and tasks that the application drops. The
// other languages have a garbage collector, so conformance/ does not cover it.
#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>

#include "packetmux/Sdk.h"
#include "packetmux/sdk/Testing.h"

namespace packetmux::sdk {
namespace {

constexpr uint64_t TIMEOUT_MS = 5'000U;

Task<void> echo(const IncomingStream i_request) {
  const std::shared_ptr<Stream> stream = i_request.accept();
  while (std::optional<Bytes> chunk = co_await stream->read()) {
    co_await stream->write(std::move(*chunk));
  }
}

Dial dialThrough(const std::shared_ptr<MemoryNetwork>& i_network) {
  return [i_network](const std::string) { return i_network->dial(); };
}

Task<void> untilNoSessions(const std::shared_ptr<Server> i_server) {
  while (!i_server->sessions().empty()) {
    co_await Async::sleep(1U);
  }
}

ServerOptions echoOptions() {
  ServerOptions options;
  options.handlers.add("echo", echo);
  return options;
}

TEST(LifetimeTest, DroppingTheClientClosesTheSession) {
  RunLoop loop;
  const std::shared_ptr<Server> server = Server::create(echoOptions());
  const std::shared_ptr<MemoryNetwork> network = MemoryNetwork::create(server);
  const auto body = [&]() -> Task<void> {
    std::shared_ptr<Client> client =
        co_await Client::connect(dialThrough(network));
    const std::weak_ptr<Client> weak = client;
    EXPECT_EQ(server->sessions().size(), 1U);
    client.reset();
    co_await Async::timeout(untilNoSessions(server), TIMEOUT_MS);
    EXPECT_TRUE(weak.expired());
  };
  loop.runUntilComplete(body());
}

TEST(LifetimeTest, DroppingAClientThatIsReconnectingStopsTheDialing) {
  RunLoop loop;
  const std::shared_ptr<Server> server = Server::create(echoOptions());
  const std::shared_ptr<MemoryNetwork> network = MemoryNetwork::create(server);
  const auto body = [&]() -> Task<void> {
    ClientOptions options;
    options.reconnectBackoffMs = {1U};
    std::shared_ptr<Client> client =
        co_await Client::connect(dialThrough(network), options);
    network->failNext(1'000'000U);
    network->links().back().first->breakConnection();
    co_await Async::sleep(10U);
    EXPECT_EQ(client->state(), CLIENT_STATE_RECONNECTING);
    client.reset();
    co_await Async::sleep(5U);
    const uint64_t dials = network->dials();
    co_await Async::sleep(20U);
    EXPECT_EQ(network->dials(), dials);
    co_await server->close();
  };
  loop.runUntilComplete(body());
}

TEST(LifetimeTest, AStreamOutlivesTheClientSafely) {
  RunLoop loop;
  const std::shared_ptr<Server> server = Server::create(echoOptions());
  const std::shared_ptr<MemoryNetwork> network = MemoryNetwork::create(server);
  const auto body = [&]() -> Task<void> {
    std::shared_ptr<Client> client =
        co_await Client::connect(dialThrough(network));
    const std::shared_ptr<Stream> stream = co_await client->openStream("echo");
    client.reset();
    bool failed = false;
    try {
      co_await Async::timeout(stream->read(), TIMEOUT_MS);
    } catch (const StreamReset&) {
      failed = true;
    }
    EXPECT_TRUE(failed);
    co_await Async::sleep(10U);
    EXPECT_EQ(stream->session(), nullptr);
    EXPECT_FALSE(stream->info().has_value());
    stream->reset();  // does nothing
  };
  loop.runUntilComplete(body());
}

// The coroutine keeps the stream, although nothing else does.
TEST(LifetimeTest, ASpawnedWriteKeepsItsStreamAndData) {
  RunLoop loop;
  const std::shared_ptr<Server> server = Server::create(echoOptions());
  const std::shared_ptr<MemoryNetwork> network = MemoryNetwork::create(server);
  const auto body = [&]() -> Task<void> {
    const std::shared_ptr<Client> client =
        co_await Client::connect(dialThrough(network));
    std::shared_ptr<Stream> stream = co_await client->openStream("echo");
    const JoinHandle<void> writing =
        Async::spawn(loop, stream->write(std::string(1'000U, 'x')));
    stream.reset();
    co_await Async::timeout(writing.join(), TIMEOUT_MS);
    co_await client->close();
  };
  loop.runUntilComplete(body());
}

TEST(LifetimeTest, AHandlerCanCloseItsOwnSession) {
  RunLoop loop;
  ServerOptions options;
  options.handlers.add("quit",
                       [](const IncomingStream i_request) -> Task<void> {
                         i_request.accept();
                         co_await i_request.session()->close();
                       });
  const std::shared_ptr<Server> server = Server::create(options);
  const std::shared_ptr<MemoryNetwork> network = MemoryNetwork::create(server);
  const auto body = [&]() -> Task<void> {
    const std::shared_ptr<Client> client =
        co_await Client::connect(dialThrough(network));
    co_await client->openStream("quit");
    co_await Async::timeout(client->waitClosed(), TIMEOUT_MS);
    EXPECT_TRUE(server->sessions().empty());
  };
  loop.runUntilComplete(body());
}

TEST(LifetimeTest, AListenerCanResetAStreamAndDropTheClient) {
  RunLoop loop;
  const std::shared_ptr<Server> server = Server::create(echoOptions());
  const std::shared_ptr<MemoryNetwork> network = MemoryNetwork::create(server);
  const auto body = [&]() -> Task<void> {
    std::shared_ptr<Client> client =
        co_await Client::connect(dialThrough(network));
    const std::shared_ptr<Stream> stream = co_await client->openStream("echo");
    client->onStateChange([&client, &stream](const ClientState) {
      stream->reset();
      client.reset();
    });
    network->links().back().first->breakConnection();
    co_await Async::sleep(20U);
    EXPECT_EQ(client, nullptr);
    co_await server->close();
  };
  loop.runUntilComplete(body());
}

TEST(LifetimeTest, StoppingTheLoopWithEverythingOpenIsSafe) {
  RunLoop loop;
  const std::shared_ptr<Server> server = Server::create(echoOptions());
  const std::shared_ptr<MemoryNetwork> network = MemoryNetwork::create(server);
  const auto body = [&]() -> Task<void> {
    const std::shared_ptr<Client> client =
        co_await Client::connect(dialThrough(network));
    const std::shared_ptr<Stream> stream = co_await client->openStream("echo");
    co_await stream->write("hello");
  };
  loop.runUntilComplete(body());
}

TEST(LifetimeTest, InvalidSettingsFailAtOnceOnBothSides) {
  RunLoop loop;
  ServerOptions serverOptions = echoOptions();
  serverOptions.session.receiveWindow = 1U;
  const std::shared_ptr<Server> server = Server::create(serverOptions);
  const auto body = [&]() -> Task<void> {
    const MemoryTransport::Pair pair = MemoryTransport::createPair();
    const Dial dial =
        [&](const std::string) -> Task<std::shared_ptr<Transport>> {
      co_return pair.first;
    };
    const JoinHandle<void> serving =
        Async::spawn(loop, server->serve(pair.second));
    ClientOptions options;
    options.connectTimeoutMs = 50U;
    bool clientFailed = false;
    try {
      co_await Client::connect(dial, options);
    } catch (const PacketMuxError&) {
      clientFailed = true;
    }
    EXPECT_TRUE(clientFailed);
    bool gaveUp = false;
    try {
      co_await serving.join();
    } catch (const GiveUp&) {
      gaveUp = true;
    }
    EXPECT_TRUE(gaveUp);
    EXPECT_TRUE(server->sessions().empty());

    options.session.receiveWindow = 1U;
    gaveUp = false;
    try {
      co_await Client::connect(dial, options);
    } catch (const GiveUp&) {
      gaveUp = true;
    }
    EXPECT_TRUE(gaveUp);
  };
  loop.runUntilComplete(body());
}

}  // namespace
}  // namespace packetmux::sdk
