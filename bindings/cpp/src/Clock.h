#pragma once

#include <chrono>
#include <cstdint>

namespace packetmux::sdk {

class Clock {
 public:
  Clock() = delete;

  // Whole milliseconds, rounded down, from a clock that never goes back.
  static uint64_t nowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
  }
};

}  // namespace packetmux::sdk
