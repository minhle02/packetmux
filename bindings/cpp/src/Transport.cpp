#include "packetmux/sdk/Transport.h"

#include <utility>

#include "packetmux/sdk/Async.h"

namespace packetmux::sdk {
namespace {

constexpr uint64_t BUFFER_POLL_MS = 2U;

}  // namespace

Task<void> Transport::waitBufferBelow(const size_t i_limit) {
  while (bufferedAmount() >= i_limit) {
    co_await Async::sleep(BUFFER_POLL_MS);
  }
}

PushTransport::PushTransport(EventLoop& i_loop)
    : m_loop(i_loop), m_state(std::make_shared<State>()) {}

Task<void> PushTransport::send(Bytes i_message) {
  throwIfClosed();
  if (i_message.size() > maxMessageSize()) {
    throw std::length_error("the message is over maxMessageSize");
  }
  sendMessage(std::move(i_message));
  co_return;
}

Task<Bytes> PushTransport::recv() {
  while (m_state->inbox.empty()) {
    throwIfClosed();
    m_state->received.clear();
    co_await m_state->received.wait();
  }
  Bytes message = std::move(m_state->inbox.front());
  m_state->inbox.pop_front();
  co_return message;
}

Task<void> PushTransport::waitBufferBelow(const size_t i_limit) {
  throwIfClosed();
  while (bufferedAmount() >= i_limit) {
    m_state->drained.clear();
    co_await m_state->drained.waitFor(BUFFER_POLL_MS);
    throwIfClosed();
  }
}

Task<void> PushTransport::close() {
  m_state->inbox.clear();
  shut(m_state.get(), "transport closed");
  if (!m_state->sourceClosed) {
    m_state->sourceClosed = true;
    closeSource();
  }
  co_return;
}

void PushTransport::handleMessage(Bytes i_message) const {
  m_loop.post([state = m_state, message = std::move(i_message)]() mutable {
    if (!state->closed) {
      state->inbox.push_back(std::move(message));
      state->received.set();
    }
  });
}

void PushTransport::handleClose(const std::string& i_reason) const {
  m_loop.post([state = m_state, i_reason] { shut(state.get(), i_reason); });
}

void PushTransport::handleBufferLow() const {
  m_loop.post([state = m_state] { state->drained.set(); });
}

void PushTransport::shut(State* const o_state, const std::string& i_reason) {
  if (!o_state->closed) {
    o_state->closed = true;
    o_state->closeReason = i_reason;
    o_state->received.set();
    o_state->drained.set();
  }
}

void PushTransport::throwIfClosed() const {
  if (m_state->closed) {
    throw TransportClosed(m_state->closeReason);
  }
}

}  // namespace packetmux::sdk
