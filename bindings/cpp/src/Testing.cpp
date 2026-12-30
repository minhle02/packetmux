#include "packetmux/sdk/Testing.h"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <utility>

#include "packetmux/sdk/Async.h"

namespace packetmux::sdk {

// --- MemoryTransport ---------------------------------------------------------

MemoryTransport::Pair MemoryTransport::createPair() {
  const std::shared_ptr<MemoryTransport> a(new MemoryTransport());
  const std::shared_ptr<MemoryTransport> b(new MemoryTransport());
  a->m_peer = b;
  b->m_peer = a;
  return {a, b};
}

size_t MemoryTransport::bufferedAmount() const {
  size_t total = 0U;
  for (const Bytes& message : m_held) {
    total += message.size();
  }
  return total;
}

Task<void> MemoryTransport::send(Bytes i_message) {
  if (m_closed) {
    throw TransportClosed();
  }
  if (i_message.size() > m_maxMessageSize) {
    throw std::length_error("the message is over maxMessageSize");
  }
  if (m_stalled) {
    m_held.push_back(std::move(i_message));
  } else {
    deliver(std::move(i_message));
  }
  co_return;
}

Task<Bytes> MemoryTransport::recv() {
  while (true) {
    if (m_closed) {
      throw TransportClosed();
    }
    if (!m_inbox.empty()) {
      Bytes message = std::move(m_inbox.front());
      m_inbox.pop_front();
      co_return message;
    }
    if (m_peerClosed) {
      throw TransportClosed();
    }
    m_received.clear();
    co_await m_received.wait();
  }
}

Task<void> MemoryTransport::waitBufferBelow(const size_t) {
  while (m_stalled && !m_closed) {
    m_released.clear();
    co_await m_released.wait();
  }
  if (m_closed) {
    throw TransportClosed();
  }
}

Task<void> MemoryTransport::close() {
  breakConnection();
  co_return;
}

void MemoryTransport::release() {
  m_stalled = false;
  while (!m_held.empty()) {
    deliver(std::move(m_held.front()));
    m_held.pop_front();
  }
  m_released.set();
}

void MemoryTransport::breakConnection() {
  if (m_closed) {
    return;
  }
  failLocally();
  if (const std::shared_ptr<MemoryTransport> peer = m_peer.lock()) {
    peer->onPeerClosed();
  }
}

void MemoryTransport::failLocally() {
  m_closed = true;
  m_received.set();
  m_released.set();
}

void MemoryTransport::inject(Bytes i_message) {
  m_inbox.push_back(std::move(i_message));
  m_received.set();
}

void MemoryTransport::deliver(Bytes i_message) const {
  const std::shared_ptr<MemoryTransport> peer = m_peer.lock();
  if (peer && !peer->m_closed) {
    peer->inject(std::move(i_message));
  }
}

void MemoryTransport::onPeerClosed() {
  m_peerClosed = true;  // what has already arrived is still read first
  m_received.set();
}

// --- MemoryNetwork -----------------------------------------------------------

std::shared_ptr<MemoryNetwork> MemoryNetwork::create(
    const std::shared_ptr<Server>& i_server) {
  return std::shared_ptr<MemoryNetwork>(new MemoryNetwork(i_server));
}

Task<std::shared_ptr<Transport>> MemoryNetwork::dial() {
  return dialOnce(shared_from_this());
}

Task<std::shared_ptr<Transport>> MemoryNetwork::dialOnce(
    const std::shared_ptr<MemoryNetwork> i_self) {
  ++i_self->m_dials;
  if (i_self->m_givingUp) {
    throw GiveUp("refused for good");
  }
  if (i_self->m_failures > 0U) {
    --i_self->m_failures;
    throw std::runtime_error("no route to host");
  }
  co_await i_self->m_flowing.wait();
  const MemoryTransport::Pair link = MemoryTransport::createPair();
  link.first->setMaxMessageSize(i_self->m_maxMessageSize);
  i_self->m_links.push_back(link);
  EventLoop& loop = co_await Async::currentLoop();
  Async::spawn(loop, i_self->m_server->serve(link.second, i_self->m_context));
  co_return link.first;
}

// --- TransportChecks ---------------------------------------------------------

namespace {

using Peer = std::shared_ptr<Transport>;
using Check = std::function<Task<void>(Peer, Peer)>;

constexpr uint64_t CHECK_TIMEOUT_MS = 10'000U;
constexpr uint64_t BULK_TIMEOUT_MS = 30'000U;
constexpr size_t BULK_CHUNK_SIZE = 16'000U;
constexpr size_t BULK_CHUNKS = 320U;  // about 5 MB
constexpr size_t BULK_BUFFER = 1U << 20U;

void require(const bool i_condition, const std::string& i_problem) {
  if (!i_condition) {
    throw std::runtime_error(i_problem);
  }
}

Task<void> expectMessage(const Peer i_transport, const Bytes i_expected) {
  const Bytes message =
      co_await Async::timeout(i_transport->recv(), CHECK_TIMEOUT_MS);
  require(message == i_expected, "a message arrived changed or out of order");
}

template <typename T>
Task<void> expectClosed(Task<T> i_call) {
  bool failed = false;
  try {
    co_await Async::timeout(std::move(i_call), CHECK_TIMEOUT_MS);
  } catch (const TransportClosed&) {
    failed = true;
  }
  require(failed, "a closed transport did not throw TransportClosed");
}

Task<void> checkOrder(const Peer i_a, const Peer i_b) {
  const size_t largest = std::min<size_t>(i_a->maxMessageSize(), 60'000U);
  std::vector<Bytes> messages;
  for (size_t index = 0U; index < 80U; ++index) {
    messages.push_back(
        Bytes(1U + index * 37U % largest, static_cast<uint8_t>(index)));
  }
  for (const Bytes& message : messages) {
    co_await i_a->send(message);
  }
  for (const Bytes& message : messages) {
    co_await expectMessage(i_b, message);
  }
}

Task<void> checkBothDirections(const Peer i_a, const Peer i_b) {
  const Bytes ping(4U, 1U);
  const Bytes pong(4U, 2U);
  EventLoop& loop = co_await Async::currentLoop();
  const JoinHandle<void> first = Async::spawn(loop, i_a->send(ping));
  const JoinHandle<void> second = Async::spawn(loop, i_b->send(pong));
  co_await first.join();
  co_await second.join();
  co_await expectMessage(i_b, ping);
  co_await expectMessage(i_a, pong);
}

Task<void> checkOversize(const Peer i_a, const Peer) {
  bool refused = false;
  try {
    co_await i_a->send(Bytes(i_a->maxMessageSize() + 1U));
  } catch (const std::length_error&) {
    refused = true;
  }
  require(refused, "an oversize message was accepted");
}

Bytes bulkChunk() {
  Bytes chunk;
  for (size_t index = 0U; index < BULK_CHUNK_SIZE; ++index) {
    chunk.push_back(static_cast<uint8_t>(index % 251U));
  }
  return chunk;
}

Task<void> sendBulk(const Peer i_transport) {
  const Bytes chunk = bulkChunk();
  for (size_t count = 0U; count < BULK_CHUNKS; ++count) {
    co_await i_transport->waitBufferBelow(BULK_BUFFER);
    co_await i_transport->send(chunk);
  }
}

Task<void> receiveBulk(const Peer i_transport) {
  const Bytes chunk = bulkChunk();
  for (size_t count = 0U; count < BULK_CHUNKS; ++count) {
    require(co_await i_transport->recv() == chunk, "bulk data was damaged");
  }
}

Task<void> checkBulk(const Peer i_a, const Peer i_b) {
  EventLoop& loop = co_await Async::currentLoop();
  const JoinHandle<void> sending = Async::spawn(loop, sendBulk(i_a));
  co_await Async::timeout(receiveBulk(i_b), BULK_TIMEOUT_MS);
  co_await sending.join();
  co_await Async::timeout(i_a->waitBufferBelow(1U), CHECK_TIMEOUT_MS);
  require(i_a->bufferedAmount() == 0U, "the buffer did not drain");
}

Task<void> checkBufferWait(const Peer i_a, const Peer i_b) {
  const Bytes message(1000U, 7U);
  co_await i_a->send(message);
  co_await Async::timeout(i_a->waitBufferBelow(BULK_BUFFER), CHECK_TIMEOUT_MS);
  co_await expectMessage(i_b, message);
  co_await Async::timeout(i_a->waitBufferBelow(1U), CHECK_TIMEOUT_MS);
}

Task<void> checkEarlyMessages(const Peer i_a, const Peer i_b) {
  const Bytes message(5U, 9U);
  co_await i_a->send(message);
  co_await Async::sleep(50U);  // nobody is in recv while it arrives
  co_await expectMessage(i_b, message);
}

Task<void> checkCloseFailsOperations(const Peer i_a, const Peer) {
  co_await i_a->close();
  co_await expectClosed(i_a->send(Bytes(1U)));
  co_await expectClosed(i_a->recv());
}

Task<void> checkPeerClose(const Peer i_a, const Peer i_b) {
  co_await i_a->close();
  co_await expectClosed(i_b->recv());
}

Task<void> checkCloseIsIdempotent(const Peer i_a, const Peer) {
  co_await i_a->close();
  co_await i_a->close();
}

const std::map<std::string, Check>& checks() {
  static const std::map<std::string, Check> CHECKS = {
      {"order", checkOrder},
      {"both-directions", checkBothDirections},
      {"oversize", checkOversize},
      {"bulk", checkBulk},
      {"buffer-wait", checkBufferWait},
      {"early-messages", checkEarlyMessages},
      {"close-fails-operations", checkCloseFailsOperations},
      {"peer-close", checkPeerClose},
      {"close-is-idempotent", checkCloseIsIdempotent},
  };
  return CHECKS;
}

}  // namespace

std::vector<std::string> TransportChecks::names() {
  std::vector<std::string> names;
  for (const auto& [name, check] : checks()) {
    names.push_back(name);
  }
  return names;
}

Task<void> TransportChecks::run(const std::string i_name,
                                const PairFactory i_factory) {
  const Pair pair = co_await i_factory();
  std::exception_ptr failure;
  try {
    co_await checks().at(i_name)(pair.first, pair.second);
  } catch (...) {
    failure = std::current_exception();
  }
  co_await pair.first->close();
  co_await pair.second->close();
  if (failure) {
    std::rethrow_exception(failure);
  }
}

Task<void> TransportChecks::runAll(const PairFactory i_factory) {
  for (const std::string& name : names()) {
    co_await run(name, i_factory);
  }
}

}  // namespace packetmux::sdk
