#include "TcpTransport.h"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#define NOMINMAX  // or windows.h breaks std::min
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace packetmux::sdk {
namespace {

constexpr size_t PREFIX_SIZE = 4U;
constexpr size_t MAX_CALL_SIZE = 1U << 20U;
constexpr int32_t STOP_CHECK_MS = 20;

#ifdef _WIN32

constexpr int32_t SHUTDOWN_BOTH = SD_BOTH;
constexpr int32_t SEND_FLAGS = 0;
constexpr TcpTransport::Socket NO_SOCKET = INVALID_SOCKET;

/**
 * Winsock has to be started once, before any other call.
 */
class Winsock {
 public:
  Winsock() {
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
  }
  ~Winsock() { WSACleanup(); }
};

void startSockets() { static const Winsock WINSOCK; }
void closeSocket(const TcpTransport::Socket i_socket) { closesocket(i_socket); }

void setNonBlocking(const TcpTransport::Socket i_socket) {
  u_long nonBlocking = 1U;
  ioctlsocket(i_socket, FIONBIO, &nonBlocking);
}
bool mustWait() { return WSAGetLastError() == WSAEWOULDBLOCK; }
int32_t waitForSocket(pollfd* const o_entry) {
  return WSAPoll(o_entry, 1U, STOP_CHECK_MS);
}

#else

constexpr int32_t SHUTDOWN_BOTH = SHUT_RDWR;
#ifdef MSG_NOSIGNAL
constexpr int32_t SEND_FLAGS = MSG_NOSIGNAL;  // no SIGPIPE after a close
#else
constexpr int32_t SEND_FLAGS = 0;  // macOS: see SO_NOSIGPIPE below
#endif
constexpr TcpTransport::Socket NO_SOCKET = -1;

void startSockets() {}
void closeSocket(const TcpTransport::Socket i_socket) { ::close(i_socket); }

void setNonBlocking(const TcpTransport::Socket i_socket) {
  int32_t nonBlocking = 1;
  ioctl(i_socket, FIONBIO, &nonBlocking);
}
bool mustWait() {
  return errno == EINPROGRESS || errno == EAGAIN || errno == EWOULDBLOCK ||
         errno == EINTR;
}
int32_t waitForSocket(pollfd* const o_entry) {
  return ::poll(o_entry, 1U, STOP_CHECK_MS);
}

#endif

void setOption(const TcpTransport::Socket i_socket, const int32_t i_level,
               const int32_t i_option) {
  const int32_t on = 1;
  setsockopt(i_socket, i_level, i_option, reinterpret_cast<const char*>(&on),
             sizeof(on));
}

TcpTransport::Socket openSocket() {
  startSockets();
  const TcpTransport::Socket opened = ::socket(AF_INET, SOCK_STREAM, 0);
  if (opened == NO_SOCKET) {
    throw std::runtime_error("cannot open a socket");
  }
  return opened;
}

sockaddr_in addressOf(const std::string& i_address, const uint16_t i_port) {
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(i_port);
  if (inet_pton(AF_INET, i_address.c_str(), &address.sin_addr) != 1) {
    throw GiveUp("not an IPv4 address: " + i_address);
  }
  return address;
}

}  // namespace

std::shared_ptr<TcpTransport> TcpTransport::connect(
    EventLoop& i_loop, const std::string& i_address, const uint16_t i_port) {
  const sockaddr_in address = addressOf(i_address, i_port);
  const std::shared_ptr<TcpTransport> transport(
      new TcpTransport(i_loop, openSocket()));
  transport->start([address](const Socket i_socket) {
    return ::connect(i_socket, reinterpret_cast<const sockaddr*>(&address),
                     sizeof(address)) == 0 ||
           mustWait();
  });
  return transport;
}

std::shared_ptr<TcpTransport> TcpTransport::adopt(EventLoop& i_loop,
                                                  const Socket i_socket) {
  const std::shared_ptr<TcpTransport> transport(
      new TcpTransport(i_loop, i_socket));
  transport->start([](const Socket) { return true; });
  return transport;
}

TcpTransport::TcpTransport(EventLoop& i_loop, const Socket i_socket)
    : PushTransport(i_loop), m_socket(i_socket) {
  setNonBlocking(m_socket);
  setOption(m_socket, IPPROTO_TCP, TCP_NODELAY);
#ifdef SO_NOSIGPIPE
  setOption(m_socket, SOL_SOCKET, SO_NOSIGPIPE);
#endif
}

TcpTransport::~TcpTransport() {
  stop();
  closeSocket(m_socket);
}

void TcpTransport::start(const Connector& i_connector) {
  m_receiver = std::thread([this, i_connector] { receiveAll(i_connector); });
  m_sender = std::thread([this] { sendAll(); });
}

void TcpTransport::closeSource() { stop(); }

void TcpTransport::stop() {
  {
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_stopping = true;
  }
  m_wake.notify_all();
  if (m_receiver.joinable()) {
    m_receiver.join();
    m_sender.join();
    ::shutdown(m_socket, SHUTDOWN_BOTH);  // tells the peer
  }
}

void TcpTransport::sendMessage(Bytes i_message) {
  m_buffered += i_message.size();
  {
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_queue.push_back(std::move(i_message));
  }
  m_wake.notify_all();
}

void TcpTransport::receiveAll(const Connector& i_connector) {
  if (!i_connector(m_socket) || !finishConnecting()) {
    handleClose("cannot connect");
    return;
  }
  {
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_connected = true;
  }
  m_wake.notify_all();

  while (true) {
    std::array<uint8_t, PREFIX_SIZE> prefix{};
    if (!receiveExactly(prefix.data(), prefix.size())) {
      break;
    }
    size_t size = 0U;
    for (const uint8_t byte : prefix) {
      size = (size << 8U) | byte;
    }
    if (size > maxMessageSize()) {
      break;
    }
    Bytes message(size);
    if (!receiveExactly(message.data(), message.size())) {
      break;
    }
    handleMessage(std::move(message));
  }
  handleClose();
}

void TcpTransport::sendAll() {
  while (true) {
    Bytes message;
    {
      std::unique_lock<std::mutex> lock(m_mutex);
      m_wake.wait(lock, [this] {
        return m_stopping || (m_connected && !m_queue.empty());
      });
      if (m_stopping) {
        return;
      }
      message = std::move(m_queue.front());
      m_queue.pop_front();
    }
    const size_t size = message.size();
    Bytes framed;
    framed.reserve(PREFIX_SIZE + size);
    for (size_t index = PREFIX_SIZE; index > 0U; --index) {
      framed.push_back(static_cast<uint8_t>(size >> (8U * (index - 1U))));
    }
    framed.insert(framed.end(), message.begin(), message.end());
    if (!sendExactly(framed)) {
      handleClose();
      return;
    }
    m_buffered -= size;
    handleBufferLow();
  }
}

// No call on the socket blocks. A thread cannot reliably interrupt a blocking
// call in another one: on Windows, shutdown() leaves recv() waiting for
// minutes.
bool TcpTransport::waitUntilReady(const int16_t i_events) const {
  while (!m_stopping) {
    pollfd entry{};
    entry.fd = m_socket;
    entry.events = i_events;
    if (waitForSocket(&entry) > 0) {
      return true;
    }
  }
  return false;
}

bool TcpTransport::finishConnecting() const {
  if (!waitUntilReady(POLLOUT)) {
    return false;
  }
  int32_t error = 0;
  socklen_t size = sizeof(error);
  return getsockopt(m_socket, SOL_SOCKET, SO_ERROR,
                    reinterpret_cast<char*>(&error), &size) == 0 &&
         error == 0;
}

bool TcpTransport::receiveExactly(uint8_t* const o_data,
                                  const size_t i_size) const {
  size_t received = 0U;
  while (received < i_size) {
    if (!waitUntilReady(POLLIN)) {
      return false;
    }
    const size_t piece = std::min(i_size - received, MAX_CALL_SIZE);
#ifdef _WIN32
    const auto count =
        ::recv(m_socket, reinterpret_cast<char*>(o_data + received),
               static_cast<int32_t>(piece), 0);
#else
    const auto count = ::recv(m_socket, o_data + received, piece, 0);
#endif
    if (count < 0 && mustWait()) {
      continue;
    }
    if (count <= 0) {
      return false;
    }
    received += static_cast<size_t>(count);
  }
  return true;
}

bool TcpTransport::sendExactly(const Bytes& i_data) const {
  size_t sent = 0U;
  while (sent < i_data.size()) {
    if (!waitUntilReady(POLLOUT)) {
      return false;
    }
    const size_t piece = std::min(i_data.size() - sent, MAX_CALL_SIZE);
#ifdef _WIN32
    const auto count =
        ::send(m_socket, reinterpret_cast<const char*>(i_data.data() + sent),
               static_cast<int32_t>(piece), SEND_FLAGS);
#else
    const auto count =
        ::send(m_socket, i_data.data() + sent, piece, SEND_FLAGS);
#endif
    if (count < 0 && mustWait()) {
      continue;
    }
    if (count <= 0) {
      return false;
    }
    sent += static_cast<size_t>(count);
  }
  return true;
}

TcpListener::TcpListener(EventLoop& i_loop, const uint16_t i_port,
                         const Callback& i_onConnection)
    : m_loop(i_loop), m_socket(openSocket()) {
#ifndef _WIN32
  setOption(m_socket, SOL_SOCKET, SO_REUSEADDR);
#endif
  sockaddr_in address = addressOf("127.0.0.1", i_port);
  socklen_t size = sizeof(address);
  sockaddr* const raw = reinterpret_cast<sockaddr*>(&address);
  if (::bind(m_socket, raw, size) != 0 || ::listen(m_socket, SOMAXCONN) != 0 ||
      ::getsockname(m_socket, raw, &size) != 0) {
    closeSocket(m_socket);
    throw std::runtime_error("cannot listen on port " + std::to_string(i_port));
  }
  m_port = ntohs(address.sin_port);
  m_thread = std::thread([this, i_onConnection] { acceptAll(i_onConnection); });
}

TcpListener::~TcpListener() {
  m_stopping = true;
  // Closing a socket does not wake accept() everywhere. A connection does.
  const TcpTransport::Socket waker = openSocket();
  const sockaddr_in address = addressOf("127.0.0.1", m_port);
  ::connect(waker, reinterpret_cast<const sockaddr*>(&address),
            sizeof(address));
  m_thread.join();
  closeSocket(waker);
  closeSocket(m_socket);
}

void TcpListener::acceptAll(const Callback i_onConnection) {
  while (true) {
    const TcpTransport::Socket accepted = ::accept(m_socket, nullptr, nullptr);
    if (m_stopping || accepted == NO_SOCKET) {
      if (accepted != NO_SOCKET) {
        closeSocket(accepted);
      }
      return;
    }
    m_loop.post([&loop = m_loop, accepted, i_onConnection] {
      i_onConnection(TcpTransport::adopt(loop, accepted));
    });
  }
}

}  // namespace packetmux::sdk
