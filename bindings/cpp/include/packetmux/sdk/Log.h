#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace packetmux::sdk {

/**
 * Where the SDK reports errors that nobody else can see, such as a handler that
 * threw. It writes to stderr unless a sink is set.
 */
class Log {
 public:
  using Sink = std::function<void(std::string_view)>;

  static Log& instance();

  // Set it before starting a loop. An empty sink restores stderr.
  void setSink(Sink i_sink) { m_sink = std::move(i_sink); }
  void error(const std::string& i_message) const;

 private:
  Log() = default;

  Sink m_sink;
};

}  // namespace packetmux::sdk
