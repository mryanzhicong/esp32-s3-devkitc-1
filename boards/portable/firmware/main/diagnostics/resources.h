#pragma once
#include <stdint.h>

struct ResourceSnapshot {
  bool cpuValid = false;
  uint8_t cpuPercent[2] = {};
  uint32_t ramTotal = 0;
  uint32_t psramTotal = 0;
  uint32_t ramFree = 0;
  uint32_t psramFree = 0;
  uint32_t flashBytes = 0;
  uint32_t uptimeSeconds = 0;
};

namespace ResourceMonitor {
ResourceSnapshot snapshot();
}
