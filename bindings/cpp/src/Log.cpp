#include "packetmux/sdk/Log.h"

#include <iostream>

namespace packetmux::sdk {

Log& Log::instance() {
  static Log log;
  return log;
}

void Log::error(const std::string& i_message) const {
  if (m_sink) {
    m_sink(i_message);
  } else {
    std::cerr << "packetmux: " << i_message << '\n';
  }
}

}  // namespace packetmux::sdk
