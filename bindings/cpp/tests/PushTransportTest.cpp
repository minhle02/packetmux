#include <gtest/gtest.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "packetmux/Sdk.h"
#include "packetmux/sdk/Testing.h"

namespace packetmux::sdk {
namespace {

/**
 * Delivers to its peer from a thread of its own, as a socket library would.
 */
class ThreadTransport final : public PushTransport {
 public:
  explicit ThreadTransport(EventLoop& i_loop) : PushTransport(i_loop) {}
  ~ThreadTransport() override { stopThread(); }

  static TransportChecks::Pair connect(EventLoop& i_loop) {
    const auto a = std::make_shared<ThreadTransport>(i_loop);
    const auto b = std::make_shared<ThreadTransport>(i_loop);
    a->start(b);
    b->start(a);
    return {a, b};
  }

  size_t bufferedAmount() const override { return m_buffered; }

 protected:
  void sendMessage(Bytes i_message) override {
    m_buffered += i_message.size();
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_queue.push_back(std::move(i_message));
    m_wake.notify_one();
  }
  void closeSource() override { stopThread(); }

 private:
  void start(const std::weak_ptr<ThreadTransport>& i_peer) {
    m_thread = std::thread([this, i_peer] { deliverAll(i_peer); });
  }

  void deliverAll(const std::weak_ptr<ThreadTransport> i_peer) {
    while (true) {
      Bytes message;
      {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_wake.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
        if (m_queue.empty()) {
          break;
        }
        message = std::move(m_queue.front());
        m_queue.pop_front();
      }
      const size_t size = message.size();
      if (const std::shared_ptr<ThreadTransport> peer = i_peer.lock()) {
        peer->handleMessage(std::move(message));
      }
      m_buffered -= size;
      handleBufferLow();
    }
    if (const std::shared_ptr<ThreadTransport> peer = i_peer.lock()) {
      peer->handleClose("the peer closed");
    }
  }

  void stopThread() {
    {
      const std::lock_guard<std::mutex> lock(m_mutex);
      m_stopping = true;
    }
    m_wake.notify_one();
    if (m_thread.joinable()) {
      m_thread.join();
    }
  }

  std::atomic<size_t> m_buffered = 0U;
  std::mutex m_mutex;
  std::condition_variable m_wake;
  std::deque<Bytes> m_queue;
  bool m_stopping = false;
  std::thread m_thread;
};

TEST(PushTransportTest, PassesTheTransportChecks) {
  RunLoop loop;
  const auto factory = [&loop]() -> Task<TransportChecks::Pair> {
    co_return ThreadTransport::connect(loop);
  };
  loop.runUntilComplete(TransportChecks::runAll(factory));
}

TEST(PushTransportTest, CarriesASession) {
  RunLoop loop;
  ServerOptions options;
  options.handlers.add(
      "echo", [](const IncomingStream i_request) -> Task<void> {
        const std::shared_ptr<Stream> stream = i_request.accept();
        while (std::optional<Bytes> chunk = co_await stream->read()) {
          co_await stream->write(std::move(*chunk));
        }
      });
  const std::shared_ptr<Server> server = Server::create(options);
  const Dial dial = [&](const std::string) -> Task<std::shared_ptr<Transport>> {
    const TransportChecks::Pair pair = ThreadTransport::connect(loop);
    Async::spawn(loop, server->serve(pair.second));
    co_return pair.first;
  };
  const auto body = [&]() -> Task<void> {
    const std::shared_ptr<Client> client = co_await Client::connect(dial);
    const std::shared_ptr<Stream> stream = co_await client->openStream("echo");
    const Bytes sent(1'000'000U, 0xABU);
    const JoinHandle<void> writing = Async::spawn(loop, stream->write(sent));
    Bytes received;
    while (received.size() < sent.size()) {
      const std::optional<Bytes> chunk =
          co_await Async::timeout(stream->read(), 5'000U);
      received.insert(received.end(), chunk->begin(), chunk->end());
    }
    EXPECT_EQ(received, sent);
    co_await writing.join();
    co_await client->close();
    co_await server->close();
  };
  loop.runUntilComplete(body());
}

}  // namespace
}  // namespace packetmux::sdk
