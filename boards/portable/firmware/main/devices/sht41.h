#pragma once
#include <stdint.h>

struct IndoorReading {
  bool connected = false;
  bool valid = false;
  float temperature = 0;
  float humidity = 0;
};

// 只负责 I2C 与温湿度采样，不处理屏幕或联网。
namespace Sensors {
void begin();
void update(uint32_t now);
IndoorReading reading();
}
