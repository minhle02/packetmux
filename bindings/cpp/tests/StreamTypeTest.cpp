#include <gtest/gtest.h>

#include <clocale>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "packetmux/Sdk.h"
#include "packetmux/sdk/Testing.h"

namespace packetmux::sdk {
namespace {

struct Tunnel {
  std::string host;
  uint16_t port = 0U;
  std::optional<double> ratio;
  bool fast = false;
};

const StreamType<Tunnel> TUNNEL = StreamType<Tunnel>("tunnel")
                                      .field("host", &Tunnel::host)
                                      .field("port", &Tunnel::port)
                                      .field("ratio", &Tunnel::ratio)
                                      .field("fast", &Tunnel::fast, true);

Bytes bytesOf(const std::string_view i_text) {
  return Bytes(i_text.begin(), i_text.end());
}

std::string textOf(const Bytes& i_bytes) {
  return std::string(i_bytes.begin(), i_bytes.end());
}

TEST(StreamTypeTest, EncodesAsAFlatObject) {
  Tunnel tunnel;
  tunnel.host = "a\"\n\xC3\xA9";
  tunnel.port = 7U;
  tunnel.ratio = 1.5;
  EXPECT_EQ(textOf(TUNNEL.encode(tunnel)),
            "{\"host\":\"a\\\"\\u000a\xC3\xA9\",\"port\":7,\"ratio\":1.5,"
            "\"fast\":false}");
}

TEST(StreamTypeTest, DecodesWithDefaultsAndNull) {
  const Tunnel tunnel =
      TUNNEL.decode(bytesOf(R"({"host":"h","port":65535,"ratio":null})"));
  EXPECT_EQ(tunnel.host, "h");
  EXPECT_EQ(tunnel.port, 65535U);
  EXPECT_FALSE(tunnel.ratio.has_value());
  EXPECT_TRUE(tunnel.fast);
}

TEST(StreamTypeTest, RejectsWhatTheMemberCannotHold) {
  EXPECT_THROW(TUNNEL.decode(bytesOf(R"({"host":"h","port":65536,"ratio":1})")),
               InvalidParams);
  EXPECT_THROW(TUNNEL.decode(bytesOf(R"({"host":"h","port":-1,"ratio":1})")),
               InvalidParams);
}

TEST(StreamTypeTest, RejectsAStringThatIsNotUtf8) {
  Tunnel tunnel;
  tunnel.host = "\xFF";
  EXPECT_THROW(TUNNEL.encode(tunnel), InvalidParams);
}

TEST(StreamTypeTest, RejectsDeepNestingInsteadOfOverflowing) {
  const std::string deep = R"({"x":)" + std::string(100'000U, '[');
  EXPECT_THROW(TUNNEL.decode(bytesOf(deep)), InvalidParams);
}

TEST(StreamTypeTest, ReadsSurrogatePairsAndRefusesHalves) {
  EXPECT_EQ(
      TUNNEL.decode(bytesOf(R"({"host":"\ud83d\ude00","port":1,"ratio":null})"))
          .host,
      "\xF0\x9F\x98\x80");
  EXPECT_THROW(
      TUNNEL.decode(bytesOf(R"({"host":"\ud83d","port":1,"ratio":null})")),
      InvalidParams);
}

TEST(StreamTypeTest, IgnoresTheLocale) {
  if (std::setlocale(LC_NUMERIC, "de_DE.UTF-8") == nullptr) {
    GTEST_SKIP() << "there is no German locale here";
  }
  Tunnel tunnel;
  tunnel.ratio = 1.5;
  const std::string encoded = textOf(TUNNEL.encode(tunnel));
  const Tunnel decoded = TUNNEL.decode(bytesOf(encoded));
  std::setlocale(LC_NUMERIC, "C");
  EXPECT_NE(encoded.find("1.5"), std::string::npos);
  EXPECT_EQ(decoded.ratio, 1.5);
}

TEST(StreamTypeTest, ReachesTheHandler) {
  RunLoop loop;
  ServerOptions options;
  options.handlers.add(
      TUNNEL,
      [](const IncomingStream i_request, const Tunnel i_tunnel) -> Task<void> {
        co_await i_request.accept()->write(i_tunnel.host + ":" +
                                           std::to_string(i_tunnel.port));
      });
  const std::shared_ptr<Server> server = Server::create(options);
  const std::shared_ptr<MemoryNetwork> network = MemoryNetwork::create(server);
  const auto body = [&]() -> Task<void> {
    const std::shared_ptr<Client> client = co_await Client::connect(
        [&network](const std::string) { return network->dial(); });
    const std::shared_ptr<Stream> stream =
        co_await client->openStream(TUNNEL, {.host = "h", .port = 9U});
    const std::optional<Bytes> reply = co_await stream->read();
    EXPECT_EQ(textOf(reply.value()), "h:9");

    bool refused = false;
    try {
      co_await client->openStream(TUNNEL, {.host = "\xFF", .port = 9U});
    } catch (const InvalidParams&) {
      refused = true;
    }
    EXPECT_TRUE(refused);
    co_await client->close();
  };
  loop.runUntilComplete(body());
}

}  // namespace
}  // namespace packetmux::sdk
