// Runs the language-neutral SDK layers in conformance/: params, transport and
// async.
#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

#include "packetmux/Codec.h"
#include "packetmux/Sdk.h"
#include "packetmux/sdk/Testing.h"

namespace packetmux::sdk {
namespace {

using Json = nlohmann::json;

constexpr uint64_t TIMEOUT_MS = 5'000U;
constexpr uint64_t SCENARIO_TIMEOUT_MS = 20'000U;

Json readJson(const std::string& i_path) {
  std::ifstream file(std::string(PACKETMUX_CONFORMANCE_DIR) + "/" + i_path);
  return Json::parse(file);
}

// Every entry of i_key, from every file of a layer in the manifest.
std::vector<Json> loadLayer(const std::string& i_layer,
                            const std::string& i_key) {
  std::vector<Json> entries;
  const Json manifest = readJson("manifest.json");
  for (const Json& path : manifest.at(i_layer)) {
    const Json suite = readJson(path.get<std::string>());
    for (Json entry : suite.at(i_key)) {
      if (suite.contains("fields")) {
        entry["fields"] = suite.at("fields");
      }
      entries.push_back(entry);
    }
  }
  return entries;
}

std::string testName(const std::string& i_name) {
  std::string name = i_name;
  std::replace(name.begin(), name.end(), '-', '_');
  return name;
}

std::string scenarioName(const testing::TestParamInfo<Json>& i_info) {
  return testName(i_info.param.at("name").get<std::string>());
}

std::string checkName(const testing::TestParamInfo<Json>& i_info) {
  return testName(i_info.param.get<std::string>());
}

void require(const bool i_condition, const std::string& i_problem) {
  if (!i_condition) {
    throw std::runtime_error(i_problem);
  }
}

Bytes fromHex(const std::string& i_hex) {
  Bytes bytes;
  for (size_t index = 0U; index + 1U < i_hex.size(); index += 2U) {
    bytes.push_back(
        static_cast<uint8_t>(std::stoul(i_hex.substr(index, 2U), nullptr, 16)));
  }
  return bytes;
}

Bytes dataOf(const Json& i_value) {
  if (i_value.is_string()) {
    return fromHex(i_value.get<std::string>());
  }
  const Bytes unit = fromHex(i_value.at("repeat").get<std::string>());
  Bytes data;
  for (size_t count = i_value.at("count").get<size_t>(); count > 0U; --count) {
    data.insert(data.end(), unit.begin(), unit.end());
  }
  return data;
}

ReasonCode reasonOf(const std::string& i_name) {
  for (uint8_t code = 0U; code < REASON_CODE_MAX; ++code) {
    if (i_name == ReasonError::nameOf(static_cast<ReasonCode>(code))) {
      return static_cast<ReasonCode>(code);
    }
  }
  throw std::runtime_error("unknown reason " + i_name);
}

// --- params ------------------------------------------------------------------

ParamValue paramOf(const Json& i_value) {
  if (i_value.is_boolean()) {
    return i_value.get<bool>();
  }
  if (i_value.is_number_integer()) {
    return i_value.get<int64_t>();
  }
  if (i_value.is_number()) {
    return i_value.get<double>();
  }
  if (i_value.is_string()) {
    return i_value.get<std::string>();
  }
  return {};
}

ParamValues paramsOf(const Json& i_values) {
  ParamValues values;
  for (const auto& [name, value] : i_values.items()) {
    values[name] = paramOf(value);
  }
  return values;
}

std::vector<ParamField> fieldsOf(const Json& i_fields) {
  const std::map<std::string, ParamType> types = {{"string", PARAM_TYPE_STRING},
                                                  {"bool", PARAM_TYPE_BOOL},
                                                  {"float", PARAM_TYPE_FLOAT},
                                                  {"int", PARAM_TYPE_INT}};
  std::vector<ParamField> fields;
  for (const auto& [name, spec] : i_fields.items()) {
    std::string type = spec.is_object() ? spec.at("type").get<std::string>()
                                        : spec.get<std::string>();
    ParamField field;
    field.name = name;
    field.nullable = type.back() == '?';
    if (field.nullable) {
      type.pop_back();
    }
    field.type = types.at(type);
    if (spec.is_object() && spec.contains("default")) {
      field.defaultValue = paramOf(spec.at("default"));
    }
    fields.push_back(field);
  }
  return fields;
}

Json jsonOf(const ParamValues& i_values) {
  Json result = Json::object();
  for (const auto& [name, value] : i_values) {
    std::visit(
        [&result, &key = name](const auto& i_held) {
          if constexpr (std::is_same_v<std::decay_t<decltype(i_held)>,
                                       std::monostate>) {
            result[key] = nullptr;
          } else {
            result[key] = i_held;
          }
        },
        value);
  }
  return result;
}

class ParamsTest : public testing::TestWithParam<Json> {};

TEST_P(ParamsTest, Decodes) {
  const Json& test = GetParam();
  const std::vector<ParamField> fields = fieldsOf(test.at("fields"));
  const Bytes input = fromHex(test.at("input").get<std::string>());
  if (test.value("rejected", false)) {
    EXPECT_THROW(ParamsCodec::decode(fields, input), InvalidParams);
    return;
  }
  const ParamValues decoded = ParamsCodec::decode(fields, input);
  EXPECT_EQ(jsonOf(decoded), test.at("result"));
  // What this side writes, it also reads.
  EXPECT_EQ(ParamsCodec::decode(fields, ParamsCodec::encode(fields, decoded)),
            decoded);
}

INSTANTIATE_TEST_SUITE_P(Conformance, ParamsTest,
                         testing::ValuesIn(loadLayer("params", "cases")),
                         scenarioName);

class OutgoingParamsTest : public testing::TestWithParam<Json> {};

TEST_P(OutgoingParamsTest, Rejects) {
  ParamValues values = paramsOf(GetParam().at("value"));
  values["enabled"] =
      true;  // these have defaults, and the case leaves them out
  values["timeout"] = {};
  EXPECT_THROW(ParamsCodec::encode(fieldsOf(GetParam().at("fields")), values),
               InvalidParams);
}

INSTANTIATE_TEST_SUITE_P(Conformance, OutgoingParamsTest,
                         testing::ValuesIn(loadLayer("params",
                                                     "encode_rejected")),
                         scenarioName);

// --- transport ---------------------------------------------------------------

Task<TransportChecks::Pair> memoryPair() {
  const MemoryTransport::Pair pair = MemoryTransport::createPair();
  co_return TransportChecks::Pair(pair.first, pair.second);
}

TEST(TransportChecksTest, MatchTheManifest) {
  std::vector<std::string> expected;
  for (const Json& name : loadLayer("transport", "checks")) {
    expected.push_back(name.get<std::string>());
  }
  std::sort(expected.begin(), expected.end());
  EXPECT_EQ(TransportChecks::names(), expected);
}

class MemoryTransportTest : public testing::TestWithParam<Json> {};

TEST_P(MemoryTransportTest, Passes) {
  RunLoop loop;
  loop.runUntilComplete(
      TransportChecks::run(GetParam().get<std::string>(), memoryPair));
}

INSTANTIATE_TEST_SUITE_P(Conformance, MemoryTransportTest,
                         testing::ValuesIn(loadLayer("transport", "checks")),
                         checkName);

// --- async -------------------------------------------------------------------

struct Target {
  std::string host;
  int64_t port = 0;
};

StreamType<Target> targetType(const std::string& i_kind) {
  return StreamType<Target>(i_kind)
      .field("host", &Target::host)
      .field("port", &Target::port);
}

/**
 * A server and its clients, over a memory network. The scenario drives them.
 */
class Harness {
 public:
  explicit Harness(const Json& i_scenario) {
    const Json& options = i_scenario.at("options");
    for (const auto& [kind, spec] : i_scenario.at("handlers").items()) {
      addHandler(kind, spec);
    }
    clientOptions.handlers = handlers;
    clientOptions.connectTimeoutMs =
        options.at("connect_timeout_ms").get<uint64_t>();
    clientOptions.reconnectBackoffMs =
        options.at("reconnect_backoff_ms").get<std::vector<uint64_t>>();

    ServerOptions serverOptions;
    serverOptions.handlers = handlers;
    serverOptions.gracePeriodMs = options.value("grace_period_ms", 120'000U);
    serverOptions.maxSessions = options.value("max_sessions", 1024U);
    const Json session = options.value("session", Json::object());
    for (const auto& [name, value] : session.items()) {
      require(name == "hello_timeout_ms", "unknown session option " + name);
      serverOptions.session.helloTimeoutMs = value.get<uint64_t>();
    }
    const std::string rule = i_scenario.value("authorize", "");
    if (!rule.empty()) {
      serverOptions.authorize = [rule](const ConnectRequest i_request) {
        return authorize(rule, i_request);
      };
    }
    const bool hookThrows = i_scenario.value("session_hook", "") == "raise";
    serverOptions.onSessionClosed =
        [this, hookThrows](const std::shared_ptr<ServerSession>& i_session,
                           const ReasonCode i_code) {
          for (const auto& session : server->sessions()) {
            EXPECT_NE(session, i_session);
          }
          sessionsClosed.push_back(i_code);
          if (hookThrows) {
            throw std::runtime_error("hook failed");
          }
        };
    server = Server::create(serverOptions);
    network = MemoryNetwork::create(server);
    network->setContext(std::string());
  }

  Dial dial() {
    return [this](const std::string i_sessionId) {
      dialIds.push_back(i_sessionId);
      return network->dial();
    };
  }

  std::shared_ptr<Client> client(const Json& i_step) const {
    return clients.at(i_step.value("client", "client"));
  }
  std::shared_ptr<ServerSession> session() const {
    require(!server->sessions().empty(), "there is no session");
    return server->sessions().front();
  }
  std::shared_ptr<Stream> stream(const Json& i_step) const {
    return streams.at(i_step.at("stream").get<std::string>());
  }
  MemoryTransport::Pair link(const Json& i_step) const {
    const size_t back = i_step.value("link", "current") == "previous" ? 2U : 1U;
    return network->links().at(network->links().size() - back);
  }
  std::shared_ptr<MemoryTransport> side(const Json& i_step) const {
    const MemoryTransport::Pair pair = link(i_step);
    return i_step.value("side", "client") == "client" ? pair.first
                                                      : pair.second;
  }

  Handlers handlers;
  ClientOptions clientOptions;
  std::shared_ptr<Server> server;
  std::shared_ptr<MemoryNetwork> network;
  std::map<std::string, std::shared_ptr<Client>> clients;
  std::map<std::string, std::shared_ptr<Stream>> streams;
  std::map<std::string, JoinHandle<void>> tasks;
  std::vector<std::string> dialIds;
  std::vector<std::string> states;
  std::vector<ReasonCode> handlerSaw;
  std::vector<ReasonCode> sessionsClosed;
  std::shared_ptr<MemoryTransport> raw;
  uint64_t dialsSeen = 0U;

 private:
  static Task<std::any> authorize(const std::string i_rule,
                                  const ConnectRequest i_request) {
    if (i_rule.starts_with("refuse:")) {
      throw Refuse(reasonOf(i_rule.substr(7U)));
    }
    const std::string user = std::any_cast<std::string>(i_request.context);
    if (i_request.session &&
        std::any_cast<std::string>(i_request.session->data()) != user) {
      throw Refuse(REASON_CODE_AUTH_REVOKED);
    }
    co_return user;
  }

  void addHandler(const std::string& i_kind, const Json& i_spec) {
    if (i_spec.is_object()) {
      const Json expected = {{"host", "string"}, {"port", "int"}};
      require(i_spec.at("behaviour") == "reply-params" &&
                  i_spec.at("fields") == expected,
              "a typed handler this runner does not know");
      handlers.add(targetType(i_kind), replyParams);
      return;
    }
    const std::string name = i_spec.get<std::string>();
    const size_t colon = name.find(':');
    const std::string action = name.substr(0U, colon);
    const std::string argument =
        colon == std::string::npos ? "" : name.substr(colon + 1U);
    handlers.add(i_kind, [this, action, argument](const IncomingStream i_in) {
      return handle(this, action, argument, i_in);
    });
  }

  static Task<void> replyParams(const IncomingStream i_request,
                                const Target i_target) {
    co_await i_request.accept()->write(i_target.host + ":" +
                                       std::to_string(i_target.port));
  }

  static Task<void> handle(Harness* const o_harness, const std::string i_action,
                           const std::string i_argument,
                           const IncomingStream i_request) {
    if (i_action == "echo") {
      const std::shared_ptr<Stream> stream = i_request.accept();
      while (std::optional<Bytes> chunk = co_await stream->read()) {
        co_await stream->write(std::move(*chunk));
      }
      co_await stream->sendEof();
    } else if (i_action == "reject") {
      throw Reject(reasonOf(i_argument));
    } else if (i_action == "fail") {
      throw std::runtime_error("handler failed");
    } else if (i_action == "accept-then-fail") {
      i_request.accept();
      throw std::runtime_error("handler failed");
    } else if (i_action == "reply") {
      co_await i_request.accept()->write(fromHex(i_argument));
    } else if (i_action == "reply-then-reset") {
      const std::shared_ptr<Stream> stream = i_request.accept();
      co_await stream->write(fromHex(i_argument));
      co_await Async::sleep(20U);
      stream->reset(REASON_CODE_KILLED);
    } else if (i_action == "flood") {
      co_await i_request.accept()->write(Bytes(std::stoul(i_argument), 'x'));
      const Signal never;
      co_await never.wait();
    } else if (i_action == "record-close") {
      const ReasonCode code = co_await i_request.accept()->waitClosed();
      o_harness->handlerSaw.push_back(code);
    } else if (i_action == "reply-raw-params") {
      co_await i_request.accept()->write(i_request.params());
    } else if (i_action != "return") {
      throw std::logic_error("unknown behaviour " + i_action);
    }
  }
};

void requireError(const std::exception_ptr& i_error, const std::string& i_name,
                  const std::optional<std::string>& i_code) {
  require(i_error != nullptr, "nothing failed, and expected " + i_name);
  std::optional<ReasonCode> code;
  bool matches = false;
  try {
    std::rethrow_exception(i_error);
  } catch (const SessionNotFound& error) {
    matches = i_name == "SessionNotFound" || i_name == "SessionClosed";
    code = error.code();
  } catch (const SessionClosed& error) {
    matches = i_name == "SessionClosed";
    code = error.code();
  } catch (const StreamReset& error) {
    matches = i_name == "StreamReset";
    code = error.code();
  } catch (const StreamClosed&) {
    matches = i_name == "StreamClosed";
  } catch (const NoConnection&) {
    matches = i_name == "NoConnection";
  } catch (const GiveUp&) {
    matches = i_name == "GiveUp";
  } catch (const InvalidParams&) {
    matches = i_name == "InvalidParams";
  }
  require(matches, "a different error than " + i_name);
  require(!i_code.has_value() || code == reasonOf(*i_code),
          "a different code than " + i_code.value_or(""));
}

std::optional<std::string> textField(const Json& i_step,
                                     const std::string& i_name) {
  return i_step.contains(i_name)
             ? std::optional(i_step.at(i_name).get<std::string>())
             : std::nullopt;
}

Task<void> expectOutcome(Task<void> i_call,
                         const std::optional<std::string> i_error,
                         const std::optional<std::string> i_code) {
  std::exception_ptr failure;
  try {
    co_await std::move(i_call);
  } catch (const PacketMuxError&) {
    failure = std::current_exception();
  }
  if (i_error.has_value()) {
    requireError(failure, *i_error, i_code);
  } else if (failure) {
    std::rethrow_exception(failure);
  }
}

Task<void> until(const std::function<bool()> i_condition,
                 const std::string i_what) {
  for (uint64_t waitedMs = 0U; waitedMs < TIMEOUT_MS; waitedMs += 2U) {
    if (i_condition()) {
      co_return;
    }
    co_await Async::sleep(2U);
  }
  throw std::runtime_error("timed out waiting for " + i_what);
}

std::string stateName(const ClientState i_state) {
  const std::vector<std::string> names = {"connecting", "connected",
                                          "reconnecting", "closed"};
  return names.at(i_state);
}

Task<void> connectAs(Harness& i_harness, const std::string i_name) {
  i_harness.clients[i_name] =
      co_await Client::connect(i_harness.dial(), i_harness.clientOptions);
}

Task<void> openStream(Harness& i_harness, const Json i_step) {
  const std::string on = i_step.value("on", "client");
  const std::shared_ptr<PeerSession> owner =
      on == "server" ? std::shared_ptr<PeerSession>(i_harness.session())
                     : i_harness.clients.at(on);
  const std::string kind = i_step.at("kind").get<std::string>();
  const Bytes params = i_step.contains("fields")
                           ? ParamsCodec::encode(fieldsOf(i_step.at("fields")),
                                                 paramsOf(i_step.at("value")))
                           : fromHex(i_step.value("params", ""));
  i_harness.streams[i_step.at("as").get<std::string>()] =
      co_await owner->openStream(kind, params);
}

Task<void> readExactly(const std::shared_ptr<Stream> i_stream,
                       const size_t i_size, Bytes* const o_received) {
  while (o_received->size() < i_size) {
    const std::optional<Bytes> chunk =
        co_await Async::timeout(i_stream->read(), TIMEOUT_MS);
    require(chunk.has_value(), "end of stream too early");
    o_received->insert(o_received->end(), chunk->begin(), chunk->end());
  }
}

Task<void> readOnce(const std::shared_ptr<Stream> i_stream) {
  co_await i_stream->read();
}

Task<void> readUntilClosed(const std::shared_ptr<Transport> i_transport) {
  try {
    while (true) {
      co_await i_transport->recv();
    }
  } catch (const TransportClosed&) {
  }
}

Task<void> rawConnect(Harness& i_harness, const Bytes i_wire) {
  const MemoryTransport::Pair pair = MemoryTransport::createPair();
  i_harness.raw = pair.first;
  if (!i_wire.empty()) {
    co_await pair.first->send(i_wire);
  }
  EventLoop& loop = co_await Async::currentLoop();
  i_harness.tasks["raw"] = Async::spawn(
      loop, i_harness.server->serve(pair.second, i_harness.network->context()));
}

Bytes helloFor(const std::string& i_sessionId, const bool i_resuming) {
  FrameView hello;
  hello.type = FRAME_TYPE_HELLO;
  hello.sessionId = i_sessionId;
  hello.resuming = i_resuming;
  Bytes wire;
  Codec::encode(hello, FrameLimits(), &wire);
  return wire;
}

void requireInfo(const std::optional<StreamInfo>& i_info, const Json& i_step) {
  require(i_info.has_value(), "the stream has no info");
  require(i_info->sendCredit == i_step.at("send_credit").get<uint64_t>(),
          "a different send credit");
  require(i_info->readHighWater == i_step.at("read_high_water").get<size_t>(),
          "a different high-water mark");
}

// Steps that can run in the background, or that are expected to fail.
Task<void> callOf(Harness& i_harness, const Json i_step) {
  const std::string op = i_step.at("op").get<std::string>();
  if (op == "connect") {
    return connectAs(i_harness, i_step.value("as", "client"));
  }
  if (op == "open" || op == "open_typed") {
    return openStream(i_harness, i_step);
  }
  if (op == "write") {
    return i_harness.stream(i_step)->write(dataOf(i_step.at("data")));
  }
  if (op == "eof") {
    return i_harness.stream(i_step)->sendEof();
  }
  if (op == "close") {
    return Async::timeout(
        i_harness.client(i_step)->close(reasonOf(i_step.value("code", "OK"))),
        TIMEOUT_MS);
  }
  throw std::runtime_error("unknown step " + op);
}

using Step = std::function<Task<void>(Harness&, Json)>;

const std::map<std::string, Step>& waitingSteps() {
  static const std::map<std::string, Step> STEPS = {
      {"write_concurrently",
       [](Harness& h, const Json s) -> Task<void> {
         EventLoop& loop = co_await Async::currentLoop();
         std::vector<JoinHandle<void>> writes;
         for (const Json& data : s.at("writes")) {
           writes.push_back(
               Async::spawn(loop, h.stream(s)->write(dataOf(data))));
         }
         for (const JoinHandle<void>& write : writes) {
           co_await write.join();
         }
       }},
      {"await",
       [](Harness& h, const Json s) -> Task<void> {
         co_await expectOutcome(
             Async::timeout(h.tasks.at(s.at("task").get<std::string>()).join(),
                            TIMEOUT_MS),
             textField(s, "error"), textField(s, "code"));
       }},
      {"wait_accepted",
       [](Harness& h, const Json s) -> Task<void> {
         co_await Async::timeout(h.stream(s)->waitAccepted(), TIMEOUT_MS);
       }},
      {"cancel_read",
       [](Harness& h, const Json s) -> Task<void> {
         EventLoop& loop = co_await Async::currentLoop();
         const JoinHandle<void> reading =
             Async::spawn(loop, readOnce(h.stream(s)));
         co_await Async::sleep(5U);
         reading.cancel();
         co_await reading.finished().wait();
       }},
      {"cancel_connect",
       [](Harness& h, const Json) -> Task<void> {
         EventLoop& loop = co_await Async::currentLoop();
         const JoinHandle<std::shared_ptr<Client>> connecting =
             Async::spawn(loop, Client::connect(h.dial(), h.clientOptions));
         co_await Async::sleep(5U);
         connecting.cancel();
         bool cancelled = false;
         try {
           co_await Async::timeout(connecting.join(), TIMEOUT_MS);
         } catch (const Cancelled&) {
           cancelled = true;
         }
         require(cancelled, "connect was not cancelled");
       }},
      {"settle",
       [](Harness&, const Json s) { return Async::sleep(s.value("ms", 20U)); }},
      {"close_session",
       [](Harness& h, const Json s) -> Task<void> {
         co_await Async::timeout(
             h.session()->close(reasonOf(s.at("code").get<std::string>())),
             TIMEOUT_MS);
       }},
      {"raw_connect",
       [](Harness& h, const Json s) {
         return rawConnect(h, fromHex(s.value("wire", "")));
       }},
      {"raw_hello",
       [](Harness& h, const Json s) {
         const std::string of = s.at("session_of").get<std::string>();
         return rawConnect(h, helloFor(h.clients.at(of)->sessionId(),
                                       s.at("resuming").get<bool>()));
       }},
      {"expect_state",
       [](Harness& h, const Json s) {
         return until(
             [&h, s] {
               return stateName(h.client(s)->state()) ==
                      s.at("state").get<std::string>();
             },
             s.dump());
       }},
      {"expect_closed",
       [](Harness& h, const Json s) -> Task<void> {
         const std::shared_ptr<Client> client = h.client(s);
         co_await Async::timeout(client->waitClosed(), TIMEOUT_MS);
         require(client->state() == CLIENT_STATE_CLOSED, "not closed");
         if (s.contains("error")) {
           requireError(client->closeError(), s.at("error").get<std::string>(),
                        textField(s, "code"));
         } else {
           require(client->closeError() == nullptr, "closed with an error");
         }
       }},
      {"expect_read",
       [](Harness& h, const Json s) -> Task<void> {
         const Bytes expected = dataOf(s.at("data"));
         Bytes received;
         co_await readExactly(h.stream(s), expected.size(), &received);
         require(received == expected, "different bytes were read");
       }},
      {"expect_bytes",
       [](Harness& h, const Json s) -> Task<void> {
         Bytes received;
         co_await readExactly(h.stream(s), s.at("count").get<size_t>(),
                              &received);
       }},
      {"expect_eof",
       [](Harness& h, const Json s) -> Task<void> {
         const std::optional<Bytes> chunk =
             co_await Async::timeout(h.stream(s)->read(), TIMEOUT_MS);
         require(!chunk.has_value(), "data after the end of stream");
       }},
      {"expect_error",
       [](Harness& h, const Json s) -> Task<void> {
         const std::map<std::string, Task<void> (*)(std::shared_ptr<Stream>)>
             calls = {
                 {"read",
                  [](std::shared_ptr<Stream> i) { return readOnce(i); }},
                 {"write",
                  [](std::shared_ptr<Stream> i) { return i->write("x"); }},
                 {"wait_accepted",
                  [](std::shared_ptr<Stream> i) { return i->waitAccepted(); }},
             };
         co_await expectOutcome(
             Async::timeout(
                 calls.at(s.at("call").get<std::string>())(h.stream(s)),
                 TIMEOUT_MS),
             textField(s, "error"), textField(s, "code"));
       }},
      {"expect_stream_closed",
       [](Harness& h, const Json s) -> Task<void> {
         const ReasonCode code =
             co_await Async::timeout(h.stream(s)->waitClosed(), TIMEOUT_MS);
         require(code == reasonOf(s.at("code").get<std::string>()),
                 std::string("closed with ") + ReasonError::nameOf(code));
       }},
      {"expect_handler_saw",
       [](Harness& h, const Json s) {
         return until(
             [&h, s] {
               return std::count(h.handlerSaw.begin(), h.handlerSaw.end(),
                                 reasonOf(s.at("code").get<std::string>())) > 0;
             },
             s.dump());
       }},
      {"expect_sessions",
       [](Harness& h, const Json s) {
         return until(
             [&h, s] { return h.server->sessions().size() == s.at("count"); },
             s.dump());
       }},
      {"expect_session_disconnected",
       [](Harness& h, const Json s) {
         return until([&h] { return !h.session()->connected(); }, s.dump());
       }},
      {"expect_session_closed",
       [](Harness& h, const Json s) -> Task<void> {
         co_await until([&h] { return !h.sessionsClosed.empty(); }, s.dump());
         require(h.sessionsClosed == std::vector<ReasonCode>{reasonOf(
                                         s.at("code").get<std::string>())},
                 "onSessionClosed did not run once, with that code");
       }},
      {"expect_session_transport",
       [](Harness& h, const Json s) {
         return until(
             [&h, s] {
               const std::shared_ptr<Transport> expected =
                   s.at("is") == "current" ? h.network->links().back().second
                                           : nullptr;
               return h.session()->transport() == expected;
             },
             s.dump());
       }},
      {"expect_dials",
       [](Harness& h, const Json s) {
         return until(
             [&h, s] {
               return h.network->dials() >= s.at("min").get<uint64_t>();
             },
             s.dump());
       }},
      {"expect_raw_closed",
       [](Harness& h, const Json) -> Task<void> {
         co_await Async::timeout(readUntilClosed(h.raw), TIMEOUT_MS);
       }},
  };
  return STEPS;
}

const std::map<std::string, std::function<void(Harness&, const Json&)>>&
immediateSteps() {
  static const std::map<std::string, std::function<void(Harness&, const Json&)>>
      STEPS = {
          {"reset",
           [](Harness& h, const Json& s) {
             h.stream(s)->reset(reasonOf(s.at("code").get<std::string>()));
           }},
          {"dial_fails",
           [](Harness& h, const Json& s) {
             h.network->failNext(s.at("count").get<uint64_t>());
           }},
          {"dial_gives_up",
           [](Harness& h, const Json&) { h.network->giveUp(); }},
          {"dial_hangs", [](Harness& h, const Json&) { h.network->hang(); }},
          {"dial_works", [](Harness& h, const Json&) { h.network->resume(); }},
          {"stall", [](Harness& h, const Json& s) { h.side(s)->stall(); }},
          {"release", [](Harness& h, const Json& s) { h.side(s)->release(); }},
          {"break", [](Harness& h,
                       const Json& s) { h.link(s).first->breakConnection(); }},
          {"drop", [](Harness& h, const Json& s) { h.side(s)->failLocally(); }},
          {"inject",
           [](Harness& h, const Json& s) {
             h.side(s)->inject(fromHex(s.at("wire").get<std::string>()));
           }},
          {"small_transport",
           [](Harness& h, const Json& s) {
             h.network->setMaxMessageSize(
                 s.at("max_message_size").get<size_t>());
           }},
          {"set_context",
           [](Harness& h, const Json& s) {
             h.network->setContext(s.at("value").get<std::string>());
           }},
          {"record_states",
           [](Harness& h, const Json& s) {
             h.client(s)->onStateChange([&h](const ClientState i_state) {
               h.states.push_back(stateName(i_state));
             });
           }},
          // onSessionClosed always records the code.
          {"record_server_close",
           [](Harness& h, const Json&) { h.sessionsClosed.clear(); }},
          {"dial_count",
           [](Harness& h, const Json&) { h.dialsSeen = h.network->dials(); }},
          {"expect_states",
           [](Harness& h, const Json& s) {
             require(Json(h.states) == s.at("states"), "different states");
           }},
          {"expect_connected",
           [](Harness& h, const Json& s) {
             require(h.client(s)->state() == CLIENT_STATE_CONNECTED,
                     "not connected");
           }},
          {"expect_pending",
           [](Harness& h, const Json& s) {
             require(!h.tasks.at(s.at("task").get<std::string>()).done(),
                     "the task has finished");
           }},
          {"expect_high_water",
           [](Harness& h, const Json& s) {
             require(h.stream(s)->readHighWater() == s.at("value"),
                     "a different high-water mark");
           }},
          {"expect_stream_info",
           [](Harness& h, const Json& s) {
             const std::shared_ptr<Stream> stream = h.stream(s);
             requireInfo(stream->info(), s);
             std::optional<StreamInfo> listed;
             for (const StreamInfo& info : h.client(s)->streams()) {
               if (info.streamId == stream->id()) {
                 listed = info;
               }
             }
             requireInfo(listed, s);
           }},
          {"expect_server_close",
           [](Harness& h, const Json& s) {
             require(h.sessionsClosed == std::vector<ReasonCode>{reasonOf(
                                             s.at("code").get<std::string>())},
                     "a different close code");
           }},
          {"expect_no_session_closed",
           [](Harness& h, const Json&) {
             require(h.sessionsClosed.empty(), "onSessionClosed ran");
           }},
          {"expect_no_new_dials",
           [](Harness& h, const Json&) {
             require(h.network->dials() == h.dialsSeen, "there were new dials");
           }},
          {"expect_session_ids_differ",
           [](Harness& h, const Json& s) {
             const std::string a =
                 h.clients.at(s.at("a").get<std::string>())->sessionId();
             const std::string b =
                 h.clients.at(s.at("b").get<std::string>())->sessionId();
             require(a != b && a.size() >= 16U, "bad session IDs");
           }},
          {"expect_dial_ids_match",
           [](Harness& h, const Json& s) {
             const std::string id =
                 h.clients.at(s.at("client").get<std::string>())->sessionId();
             require(std::count(h.dialIds.begin(), h.dialIds.end(), id) > 0,
                     "dial got a different ID");
           }},
      };
  return STEPS;
}

Task<void> runStep(Harness& i_harness, const Json i_step) {
  const std::string op = i_step.at("op").get<std::string>();
  const auto immediate = immediateSteps().find(op);
  const auto waiting = waitingSteps().find(op);
  if (immediate != immediateSteps().end()) {
    immediate->second(i_harness, i_step);
  } else if (waiting != waitingSteps().end()) {
    co_await waiting->second(i_harness, i_step);
  } else if (i_step.contains("background")) {
    EventLoop& loop = co_await Async::currentLoop();
    i_harness.tasks[i_step.at("background").get<std::string>()] =
        Async::spawn(loop, callOf(i_harness, i_step));
  } else {
    co_await expectOutcome(callOf(i_harness, i_step),
                           textField(i_step, "expect_error"),
                           textField(i_step, "expect_code"));
  }
}

Task<void> runScenario(Harness& i_harness, const Json i_scenario) {
  std::exception_ptr failure;
  try {
    for (const Json& step : i_scenario.at("steps")) {
      try {
        co_await runStep(i_harness, step);
      } catch (const std::exception& error) {
        throw std::runtime_error(step.dump() + ": " + error.what());
      }
      co_await Async::sleep(0U);  // a background step has started
    }
  } catch (...) {
    failure = std::current_exception();
  }
  i_harness.network->resume();
  for (const auto& [name, task] : i_harness.tasks) {
    task.cancel();
  }
  for (const auto& [name, client] : i_harness.clients) {
    if (client) {
      co_await Async::timeout(client->close(), TIMEOUT_MS);
    }
  }
  co_await Async::timeout(i_harness.server->close(), TIMEOUT_MS);
  if (failure) {
    std::rethrow_exception(failure);
  }
}

class AsyncScenarioTest : public testing::TestWithParam<Json> {};

TEST_P(AsyncScenarioTest, Passes) {
  RunLoop loop;
  Harness harness(GetParam());
  loop.runUntilComplete(
      Async::timeout(runScenario(harness, GetParam()), SCENARIO_TIMEOUT_MS));
}

INSTANTIATE_TEST_SUITE_P(Conformance, AsyncScenarioTest,
                         testing::ValuesIn(loadLayer("async", "scenarios")),
                         scenarioName);

}  // namespace
}  // namespace packetmux::sdk
