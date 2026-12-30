#pragma once

#include <memory>
#include <string>

#include "packetmux/sdk/Async.h"
#include "packetmux/sdk/Client.h"

namespace packetmux::sdk {

/**
 * One class per client state. A handler returns the next state, or null to
 * stay, and only Client::enter applies it.
 */
class ClientStateBase {
 public:
  explicit ClientStateBase(Client* const i_client) : m_client(*i_client) {}
  virtual ~ClientStateBase() = default;
  ClientStateBase(const ClientStateBase&) = delete;
  ClientStateBase& operator=(const ClientStateBase&) = delete;

  virtual ClientState id() const = 0;
  virtual void onEnter() {}
  virtual void onExit() {}
  virtual std::unique_ptr<ClientStateBase> onConnected() { return nullptr; }
  virtual std::unique_ptr<ClientStateBase> onLost() { return nullptr; }
  // Null means there is no connection yet, so the caller has to wait.
  virtual std::shared_ptr<Stream> openStream(const std::string&, const Bytes&) {
    return nullptr;
  }

 protected:
  Client& m_client;
};

/**
 * Base of the two states that dial until a connection is up.
 */
class DialingClientState : public ClientStateBase {
 public:
  using ClientStateBase::ClientStateBase;

  void onEnter() override;
  void onExit() override { m_dialing.cancel(); }
  std::unique_ptr<ClientStateBase> onConnected() override;

 private:
  JoinHandle<void> m_dialing;
};

class ConnectingClientState final : public DialingClientState {
 public:
  using DialingClientState::DialingClientState;
  ClientState id() const override { return CLIENT_STATE_CONNECTING; }
};

class ReconnectingClientState final : public DialingClientState {
 public:
  using DialingClientState::DialingClientState;
  ClientState id() const override { return CLIENT_STATE_RECONNECTING; }
};

class ConnectedClientState final : public ClientStateBase {
 public:
  using ClientStateBase::ClientStateBase;

  ClientState id() const override { return CLIENT_STATE_CONNECTED; }
  void onEnter() override;
  void onExit() override;
  std::unique_ptr<ClientStateBase> onLost() override;
  std::shared_ptr<Stream> openStream(const std::string& i_kind,
                                     const Bytes& i_params) override;
};

class ClosedClientState final : public ClientStateBase {
 public:
  using ClientStateBase::ClientStateBase;

  ClientState id() const override { return CLIENT_STATE_CLOSED; }
  void onEnter() override;
  std::shared_ptr<Stream> openStream(const std::string& i_kind,
                                     const Bytes& i_params) override;
};

}  // namespace packetmux::sdk
