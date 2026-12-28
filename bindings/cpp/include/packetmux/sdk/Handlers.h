#pragma once

#include <functional>
#include <map>
#include <span>
#include <string>
#include <utility>

#include "packetmux/sdk/Params.h"
#include "packetmux/sdk/Stream.h"
#include "packetmux/sdk/Task.h"

namespace packetmux::sdk {

using Handler = std::function<Task<void>(IncomingStream)>;

/**
 * Handlers for the streams a peer opens, by kind or by stream type.
 *
 * What happens when a handler ends:
 *  - It throws Reject: the stream is rejected, or reset if already accepted.
 *  - It throws anything else: CONNECT_FAILED, or KILLED if already accepted.
 *  - It returns without accepting: POLICY_DENIED.
 *  - It returns after accepting: EOF is sent, if the handler did not.
 */
class Handlers {
 public:
  // Checks the params, and returns the handler to run. Throws InvalidParams.
  using Factory = std::function<Handler(std::span<const uint8_t>)>;

  Handlers& add(const std::string& i_kind, const Handler& i_handler) {
    m_factories[i_kind] = [i_handler](std::span<const uint8_t>) {
      return i_handler;
    };
    return *this;
  }

  // The handler is called as handler(IncomingStream, T). Params that do not
  // match reject the stream before it runs.
  template <typename T, typename H>
  Handlers& add(const StreamType<T>& i_type, const H i_handler) {
    m_factories[i_type.kind()] =
        [i_type, i_handler](const std::span<const uint8_t> i_params) {
          return Handler([i_handler, params = i_type.decode(i_params)](
                             const IncomingStream i_request) -> Task<void> {
            return i_handler(i_request, params);
          });
        };
    return *this;
  }

  const Factory* find(const std::string& i_kind) const {
    const auto found = m_factories.find(i_kind);
    return found == m_factories.end() ? nullptr : &found->second;
  }

 private:
  std::map<std::string, Factory> m_factories;
};

}  // namespace packetmux::sdk
