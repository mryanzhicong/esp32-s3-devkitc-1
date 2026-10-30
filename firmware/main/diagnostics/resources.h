#pragma once

#include <stdint.h>
#include "diagnostics/performance.h"

constexpr uint8_t RESOURCE_TOP_TASKS = 4;
constexpr uint8_t RESOURCE_TASK_LIMIT = 64;

struct ResourceTaskUsage {
  char name[16] = {};
  uint16_t cpuTenths = 0;  // 单个核心满载为 1000，即 100.0%。
  uint32_t memoryBytes = 0;
  uint32_t stackFreeMinimumBytes = 0;
  bool cpuValid = false;
};

constexpr uint8_t STORAGE_PARTITION_LIMIT = 16;
struct StoragePartition {
  char name[17] = {};
  uint32_t address = 0;
  uint32_t size = 0;
  uint8_t type = 0;
  uint8_t subtype = 0;
  bool running = false;
};

struct StorageReading {
  uint32_t firmwareBytes = 0;
  uint32_t flashBytes = 0;
  uint32_t nvsUsedEntries = 0;
  uint32_t nvsTotalEntries = 0;
  uint32_t nvsFreeEntries = 0;
  uint8_t partitionCount = 0;
  bool partitionsTruncated = false;
  StoragePartition partitions[STORAGE_PARTITION_LIMIT];
  bool firmwareValid = false;
  bool flashValid = false;
  bool nvsValid = false;
};

struct ResourceSnapshot {
  uint8_t cpuPercent[2] = {};
  bool cpuValid[2] = {};
  uint32_t ramUsed = 0;
  uint32_t ramTotal = 0;
  uint32_t psramUsed = 0;
  uint32_t psramTotal = 0;
  uint32_t ramFreeMinimum = 0;
  uint32_t ramLargestFreeBlock = 0;
  uint32_t psramFreeMinimum = 0;
  uint32_t psramLargestFreeBlock = 0;
  uint32_t inputEventsDropped = 0;
  uint8_t inputQueueHighWater = 0;
  Performance::Measurement mainLoop;
  Performance::Measurement draw;
  Performance::Measurement transfer;
  uint32_t uptimeSeconds = 0;
  uint16_t taskCount = 0;
  uint8_t listedTasks = 0;
  uint8_t allTaskCount = 0;
  bool tasksValid = false;
  bool taskMemoryValid = false;
  ResourceTaskUsage tasks[RESOURCE_TOP_TASKS];
  // 缓冲区由监控模块持有；采样和界面绘制均由同一任务顺序执行。
  const ResourceTaskUsage *allTasks = nullptr;
  StorageReading storage;
};

namespace ResourceMonitor {
// 由界面任务调用；无采样需求时暂停，重新启用后建立 CPU 差值基线。
bool update(uint32_t now, bool visible);
const ResourceSnapshot &snapshot();
}
