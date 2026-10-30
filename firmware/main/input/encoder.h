#pragma once
#include <stdint.h>

namespace Encoder {
enum Type : uint8_t { TURN, SHORT_CLICK, DOUBLE_CLICK, LONG_PRESS, LONG_RELEASE };
struct Event { Type type; int32_t steps; };
struct Statistics {
  uint32_t dropped = 0;
  uint8_t queueHighWater = 0;
};
bool begin();
bool receive(Event &event);
Statistics statistics();
}
