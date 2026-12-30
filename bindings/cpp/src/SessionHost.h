#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Connection.h"
#include "packetmux/Session.h"
#include "packetmux/sdk/Async.h"
#include "packetmux/sdk/Handlers.h"
#include "packetmux/sdk/PeerSession.h"
#include "packetmux/sdk/Signal.h"
#include "packetmux/sdk/Stream.h"

namespace packetmux::sdk {

/**
 * Owns one core session, and keeps every host rule of docs/spec/BINDING.md.
 * After each core call, drain() takes the events, sets the timer and wakes the
 * sender.
 */
class SessionHost : public std::enable_shared_from_this<SessionHost> {
 public:
  // i_config is complete, with the role and session ID.
  SessionHost(EventLoop& i_loop, const std::weak_ptr<PeerSession>& i_owner,
              const SessionConfig& i_config, const Handlers& i_handlers,
              const size_t i_inflightLimit);
  ~SessionHost();
  SessionHost(const SessionHost&) = delete;
  SessionHost& operator=(const SessionHost&) = delete;

  EventLoop& loop() const { return m_loop; }
  std::shared_ptr<PeerSession> owner() const { return m_owner.lock(); }
  size_t inflightLimit() const { return m_inflightLimit; }
  uint64_t drainTimeoutMs() const { return m_drainTimeoutMs; }
  size_t maxWriteCall() const { return m_maxWriteCall; }
  bool connected() const { return m_connected; }
  const Signal& closed() const { return m_closed; }
  std::optional<uint64_t> rttMs() const;
  std::shared_ptr<Transport> activeTransport() const;

  // Throws GiveUp if the Transport cannot carry the largest frame.
  static void checkMessageSize(const Transport& i_transport,
                               const FrameLimits& i_limits);

  // Replaces a live connection. i_firstMessage is a HELLO the server has read.
  // Throws SessionClosed if the session has ended, and GiveUp if its settings
  // are not valid.
  std::shared_ptr<Connection> attach(
      const std::shared_ptr<Transport>& i_transport,
      const Bytes* const i_firstMessage = nullptr);
  void close(const ReasonCode i_code);

  // From a Connection. One that has been replaced is ignored.
  void feed(const Connection& i_connection, const Bytes& i_message);
  void onTransportLost(const Connection& i_connection);
  std::optional<Bytes> pollTransmit();

  std::shared_ptr<Stream> open(const std::string& i_kind,
                               const Bytes& i_params);
  void accept(Stream* const o_stream);
  void reject(const Stream& i_stream, const ReasonCode i_code,
              const Bytes& i_message);
  size_t write(const uint32_t i_streamId,
               const std::span<const uint8_t> i_data);
  void sendEof(const uint32_t i_streamId);
  void reset(const uint32_t i_streamId, const ReasonCode i_code);
  void consume(const uint32_t i_streamId, const size_t i_size);
  std::vector<StreamInfo> listStreams() const;

 private:
  // Throws if the call was refused. That is a bug, or a code that may not be
  // sent.
  static void check(const SessionStatus i_status);

  void drain();
  void armTimer();
  void cancelTimer();
  void onTimer();

  void onEvent(const Event& i_event);
  void onStreamEvent(const Event& i_event);
  void onStreamOpened(const Event& i_event);
  void onDisconnected();
  void onSessionClosed(const ReasonCode i_code);
  std::shared_ptr<Connection> detachConnection();

  static Task<void> runHandler(const std::shared_ptr<SessionHost> i_self,
                               const Handler i_handler,
                               const IncomingStream i_request,
                               const uint64_t i_taskId);

  EventLoop& m_loop;
  const std::weak_ptr<PeerSession> m_owner;
  const Handlers m_handlers;
  const size_t m_inflightLimit;
  const size_t m_maxWriteCall;
  const uint64_t m_drainTimeoutMs;

  std::unique_ptr<Session> m_core;  // null once the session has ended
  bool m_coreEnded = false;
  std::shared_ptr<Connection> m_connection;
  bool m_connected = false;
  bool m_replacing = false;
  Signal m_closed;

  std::map<uint32_t, std::shared_ptr<Stream>> m_streams;
  std::map<uint64_t, JoinHandle<void>> m_handlerTasks;
  uint64_t m_nextTaskId = 0U;

  std::optional<uint64_t> m_timerId;
  uint64_t m_timerDeadlineMs = 0U;
};

}  // namespace packetmux::sdk
