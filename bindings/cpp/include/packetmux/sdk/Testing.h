#pragma once

#include <any>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "packetmux/sdk/Server.h"
#include "packetmux/sdk/Signal.h"
#include "packetmux/sdk/Task.h"
#include "packetmux/sdk/Transport.h"

namespace packetmux::sdk {

/**
 * One side of a memory link. Tests can stall it, release it and break it.
 */
class MemoryTransport final : public Transport {
 public:
  using Pair = std::pair<std::shared_ptr<MemoryTransport>,
                         std::shared_ptr<MemoryTransport>>;

  static Pair createPair();

  size_t maxMessageSize() const override { return m_maxMessageSize; }
  void setMaxMessageSize(const size_t i_size) { m_maxMessageSize = i_size; }
  Task<void> send(Bytes i_message) override;
  Task<Bytes> recv() override;
  size_t bufferedAmount() const override;
  Task<void> waitBufferBelow(const size_t i_limit) override;
  Task<void> close() override;

  // The link is full: the sender waits, and nothing is delivered.
  void stall() { m_stalled = true; }
  void release();
  // The link dies, on both sides.
  void breakConnection();
  // This side sees the link die. The peer still thinks it is alive.
  void failLocally();
  // A message arrives on this side, from nobody.
  void inject(Bytes i_message);

 private:
  MemoryTransport() = default;

  void deliver(Bytes i_message) const;
  void onPeerClosed();

  std::weak_ptr<MemoryTransport> m_peer;
  std::deque<Bytes> m_inbox;
  std::deque<Bytes> m_held;
  Signal m_received;
  Signal m_released;
  size_t m_maxMessageSize = DEFAULT_MAX_MESSAGE_SIZE;
  bool m_stalled = false;
  bool m_closed = false;
  bool m_peerClosed = false;
};

/**
 * Connects clients to a Server over memory transports. Every link's client side
 * is first, and its server side second.
 */
class MemoryNetwork : public std::enable_shared_from_this<MemoryNetwork> {
 public:
  static std::shared_ptr<MemoryNetwork> create(
      const std::shared_ptr<Server>& i_server);

  // Use it as, or inside, a dial function.
  Task<std::shared_ptr<Transport>> dial();

  // The next dials fail.
  void failNext(const uint64_t i_count) { m_failures = i_count; }
  // Every later dial throws GiveUp.
  void giveUp() { m_givingUp = true; }
  // Dials wait until resume().
  void hang() { m_flowing.clear(); }
  void resume() { m_flowing.set(); }
  // What serve() is given for later connections.
  void setContext(const std::any& i_context) { m_context = i_context; }
  const std::any& context() const { return m_context; }
  // For later links.
  void setMaxMessageSize(const size_t i_size) { m_maxMessageSize = i_size; }

  uint64_t dials() const { return m_dials; }
  const std::vector<MemoryTransport::Pair>& links() const { return m_links; }

 private:
  explicit MemoryNetwork(const std::shared_ptr<Server>& i_server)
      : m_server(i_server) {
    m_flowing.set();
  }

  static Task<std::shared_ptr<Transport>> dialOnce(
      const std::shared_ptr<MemoryNetwork> i_self);

  const std::shared_ptr<Server> m_server;
  std::vector<MemoryTransport::Pair> m_links;
  std::any m_context;
  Signal m_flowing;
  size_t m_maxMessageSize = Transport::DEFAULT_MAX_MESSAGE_SIZE;
  uint64_t m_dials = 0U;
  uint64_t m_failures = 0U;
  bool m_givingUp = false;
};

/**
 * The checks every Transport has to pass. Run them on your own.
 */
class TransportChecks {
 public:
  using Pair =
      std::pair<std::shared_ptr<Transport>, std::shared_ptr<Transport>>;
  // Returns two new transports, connected to each other.
  using PairFactory = std::function<Task<Pair>()>;

  TransportChecks() = delete;

  static std::vector<std::string> names();
  // Throws std::runtime_error with what went wrong.
  static Task<void> run(const std::string i_name, const PairFactory i_factory);
  static Task<void> runAll(const PairFactory i_factory);
};

}  // namespace packetmux::sdk
