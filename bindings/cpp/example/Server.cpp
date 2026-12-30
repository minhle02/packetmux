// A PacketMux server over TCP, for as long as it is left running.
//
//   packetmux_example_server [port]
#include <any>
#include <cctype>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "Greet.h"
#include "TcpTransport.h"
#include "packetmux/Sdk.h"

namespace packetmux::sdk {
namespace {

Task<void> echo(const IncomingStream i_request) {
  const std::shared_ptr<Stream> stream = i_request.accept();
  while (std::optional<Bytes> chunk = co_await stream->read()) {
    co_await stream->write(std::move(*chunk));
  }
}

Task<void> greet(const IncomingStream i_request, const Greet i_greet) {
  std::string greeting = "hello, " + i_greet.name;
  if (i_greet.shout) {
    for (char& character : greeting) {
      character = static_cast<char>(
          std::toupper(static_cast<unsigned char>(character)));
    }
  }
  co_await i_request.accept()->write(greeting);
}

// Runs before any existing session is touched. What it returns becomes
// ServerSession::data().
Task<std::any> authorize(const ConnectRequest i_request) {
  // Your real check goes here.
  const std::map<std::string, std::string> users = {{"token-1", "alice"}};
  const auto user = users.find(std::string(i_request.capabilities.begin(),
                                           i_request.capabilities.end()));
  if (user == users.end()) {
    throw Refuse(REASON_CODE_AUTH_REVOKED);
  }
  if (i_request.session &&
      std::any_cast<std::string>(i_request.session->data()) != user->second) {
    throw Refuse(REASON_CODE_AUTH_REVOKED);  // someone else's session
  }
  co_return user->second;
}

void runServer(const uint16_t i_port) {
  RunLoop loop;
  ServerOptions options;
  options.handlers.add("echo", echo).add(GREET, greet);
  options.authorize = authorize;
  const std::shared_ptr<Server> server = Server::create(options);
  const TcpListener listener(
      loop, i_port,
      [&loop, &server](const std::shared_ptr<TcpTransport> i_transport) {
        Async::spawn(loop, server->serve(i_transport));
      });
  std::cout << "listening on port " << listener.port() << std::endl;
  loop.run();
}

}  // namespace
}  // namespace packetmux::sdk

int main(const int i_count, const char* const* const i_arguments) {
  const std::string port = i_count > 1 ? i_arguments[1] : "8765";
  try {
    packetmux::sdk::runServer(static_cast<uint16_t>(std::stoul(port)));
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
  return 0;
}
