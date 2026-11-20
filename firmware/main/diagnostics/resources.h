#pragma once
#include <stdint.h>

struct PartitionUsage {
  char label[17] = {};
  char type[16] = {};
  uint32_t offset = 0;
  uint32_t used = 0;
  bool usageKnown = false;
  uint32_t total = 0;
};

struct ResourceSnapshot {
  bool cpuValid = false;
  uint8_t cpuPercent[2] = {};
  uint32_t ramTotal = 0;
  uint32_t psramTotal = 0;
  uint32_t ramFree = 0;
  uint32_t psramFree = 0;
  uint32_t flashBytes = 0;
  uint32_t uptimeSeconds = 0;
  uint8_t partitionCount = 0;
  static constexpr uint8_t PartitionCapacity = 8;
  PartitionUsage partitions[PartitionCapacity] = {};
};

namespace ResourceMonitor {
ResourceSnapshot snapshot();
}
