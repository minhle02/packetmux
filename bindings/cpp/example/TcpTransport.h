#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "packetmux/sdk/Transport.h"

namespace packetmux::sdk {

/**
 * Whole messages over a TCP connection: each one goes after its size, as 4
 * bytes, big-endian. Two threads of its own wait on the socket, and
 * PushTransport brings what they receive to the loop.
 *
 * It is an example. It has no TLS, so do not use it across a network as it is.
 */
class TcpTransport final : public PushTransport {
 public:
#ifdef _WIN32
  using Socket = uintptr_t;
#else
  using Socket = int32_t;
#endif

  // Connects on its own thread, so the loop never blocks. If that fails, the
  // Transport closes, and the client dials again.
  static std::shared_ptr<TcpTransport> connect(EventLoop& i_loop,
                                               const std::string& i_address,
                                               const uint16_t i_port);
  // Takes over a socket that is already connected.
  static std::shared_ptr<TcpTransport> adopt(EventLoop& i_loop,
                                             const Socket i_socket);
  ~TcpTransport() override;

  size_t bufferedAmount() const override { return m_buffered; }

 protected:
  void sendMessage(Bytes i_message) override;
  void closeSource() override;

 private:
  // Starts connecting. Returns false if that fails at once.
  using Connector = std::function<bool(Socket)>;

  TcpTransport(EventLoop& i_loop, const Socket i_socket);
  void start(const Connector& i_connector);
  void receiveAll(const Connector& i_connector);
  void sendAll();
  // Waits until the socket is ready, or has failed. Returns false once stop()
  // has been called.
  bool waitUntilReady(const int16_t i_events) const;
  bool finishConnecting() const;
  bool receiveExactly(uint8_t* const o_data, const size_t i_size) const;
  bool sendExactly(const Bytes& i_data) const;
  void stop();

  const Socket m_socket;
  std::atomic<size_t> m_buffered = 0U;
  std::mutex m_mutex;  // guards changes to the four below
  std::condition_variable m_wake;
  std::deque<Bytes> m_queue;
  bool m_connected = false;
  std::atomic<bool> m_stopping = false;  // also read while waiting
  std::thread m_receiver;
  std::thread m_sender;
};

/**
 * Accepts TCP connections on 127.0.0.1, on a thread of its own.
 */
class TcpListener {
 public:
  // Runs on the loop's thread, for each connection.
  using Callback = std::function<void(std::shared_ptr<TcpTransport>)>;

  // Port 0 picks a free one. Throws std::runtime_error if it cannot listen.
  TcpListener(EventLoop& i_loop, const uint16_t i_port,
              const Callback& i_onConnection);
  ~TcpListener();
  TcpListener(const TcpListener&) = delete;
  TcpListener& operator=(const TcpListener&) = delete;

  uint16_t port() const { return m_port; }

 private:
  void acceptAll(const Callback i_onConnection);

  EventLoop& m_loop;
  const TcpTransport::Socket m_socket;
  uint16_t m_port = 0U;
  std::atomic<bool> m_stopping = false;
  std::thread m_thread;
};

}  // namespace packetmux::sdk
