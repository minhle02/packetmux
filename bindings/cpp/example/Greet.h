#pragma once

#include <string>

#include "packetmux/sdk/Params.h"

namespace packetmux::sdk {

struct Greet {
  std::string name;
  bool shout = false;
};

const StreamType<Greet> GREET = StreamType<Greet>("greet")
                                    .field("name", &Greet::name)
                                    .field("shout", &Greet::shout, false);

}  // namespace packetmux::sdk
