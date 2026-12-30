// A PacketMux client over TCP. Start the server first.
//
//   packetmux_example_client [port]
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

#include "Greet.h"
#include "TcpTransport.h"
#include "packetmux/Sdk.h"

namespace packetmux::sdk {
namespace {

std::string textOf(const std::optional<Bytes>& i_chunk) {
  return i_chunk.has_value() ? std::string(i_chunk->begin(), i_chunk->end())
                             : "(end of stream)";
}

Task<void> runClient(const uint16_t i_port) {
  EventLoop& loop = co_await Async::currentLoop();

  // Called to connect, and again after every lost connection.
  const Dial dial =
      [&loop, i_port](const std::string) -> Task<std::shared_ptr<Transport>> {
    co_return TcpTransport::connect(loop, "127.0.0.1", i_port);
  };
  const std::string token = "token-1";
  ClientOptions options;
  options.connectTimeoutMs = 5'000U;
  options.session.capabilities = Bytes(token.begin(), token.end());

  const std::shared_ptr<Client> client =
      co_await Client::connect(dial, options);
  std::cout << "session " << client->sessionId() << '\n';

  const std::shared_ptr<Stream> echo = co_await client->openStream("echo");
  co_await echo->write("hello");
  co_await echo->sendEof();  // we are done writing, so the server's loop ends
  while (const std::optional<Bytes> chunk = co_await echo->read()) {
    std::cout << "echo: " << textOf(chunk) << '\n';
  }

  const Greet alice{.name = "alice", .shout = true};
  const std::shared_ptr<Stream> greet =
      co_await client->openStream(GREET, alice);
  std::cout << "greet: " << textOf(co_await greet->read()) << '\n';
  co_await greet->sendEof();

  co_await client->close();
}

}  // namespace
}  // namespace packetmux::sdk

int main(const int i_count, const char* const* const i_arguments) {
  const std::string port = i_count > 1 ? i_arguments[1] : "8765";
  try {
    packetmux::sdk::RunLoop loop;
    loop.runUntilComplete(
        packetmux::sdk::runClient(static_cast<uint16_t>(std::stoul(port))));
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
  return 0;
}
