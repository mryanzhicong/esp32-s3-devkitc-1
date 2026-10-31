#include "diagnostics/resources.h"
#include "input/encoder.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_flash.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include <algorithm>
#include <stdio.h>
#include <string.h>

#if CONFIG_HEAP_TASK_TRACKING
#include "esp_heap_task_info.h"
#endif

#if !CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
#error "Resource monitor requires FreeRTOS runtime statistics"
#endif

namespace {
constexpr UBaseType_t kTaskLimit = RESOURCE_TASK_LIMIT;
#if CONFIG_HEAP_TASK_TRACKING
constexpr size_t kHeapTaskLimit = kTaskLimit + 8;
#endif
constexpr uint32_t kSampleMs = 1000;

struct PreviousTask {
  TaskHandle_t handle = nullptr;
  UBaseType_t number = 0;
  configRUN_TIME_COUNTER_TYPE runtime = 0;
};

struct SampleBuffers {
  TaskStatus_t tasks[kTaskLimit];
  PreviousTask previous[kTaskLimit];
#if CONFIG_HEAP_TASK_TRACKING
  task_stat_t heapTasks[kHeapTaskLimit];
#endif
  ResourceTaskUsage allTasks[kTaskLimit];
};

SampleBuffers *buffers = nullptr;
ResourceSnapshot latest;
UBaseType_t previousCount = 0;
configRUN_TIME_COUNTER_TYPE previousTime = 0;
uint32_t lastSampleAt = 0;
bool sampling = false;
bool baseline = false;
StorageReading storage;
bool storageInitialized = false;
bool nvsSampled = false;
uint32_t lastNvsSampleAt = 0;

void updateStorage(uint32_t now) {
  if (!storageInitialized) {
    storageInitialized = true;
    storage.flashValid = esp_flash_get_physical_size(nullptr, &storage.flashBytes) == ESP_OK;
    const esp_partition_t *partition = esp_ota_get_running_partition();
    esp_partition_iterator_t it = esp_partition_find(
        ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
    while (it) {
      const esp_partition_t *entry = esp_partition_get(it);
      if (storage.partitionCount == STORAGE_PARTITION_LIMIT) {
        storage.partitionsTruncated = true;
        esp_partition_iterator_release(it);
        break;
      }
      StoragePartition &item = storage.partitions[storage.partitionCount++];
      snprintf(item.name, sizeof(item.name), "%s", entry->label);
      item.address = entry->address;
      item.size = entry->size;
      item.type = entry->type;
      item.subtype = entry->subtype;
      item.running = partition && partition->address == entry->address;
      it = esp_partition_next(it);
    }
    if (partition) {
      const esp_partition_pos_t position{partition->address, partition->size};
      esp_image_metadata_t image{};
      // 只解析当前运行映像的元数据，不逐秒扫描或校验整个固件。
      storage.firmwareValid = esp_image_get_metadata(&position, &image) == ESP_OK &&
                              image.image_len <= partition->size;
      if (storage.firmwareValid) storage.firmwareBytes = image.image_len;
    }
  }
  if (!nvsSampled || now - lastNvsSampleAt >= 5000) {
    nvsSampled = true;
    lastNvsSampleAt = now;
    nvs_stats_t stats{};
    storage.nvsValid = nvs_get_stats("nvs", &stats) == ESP_OK;
    if (storage.nvsValid) {
      storage.nvsUsedEntries = stats.used_entries;
      storage.nvsTotalEntries = stats.total_entries;
      storage.nvsFreeEntries = stats.free_entries;
    }
  }
}

const PreviousTask *findPrevious(const TaskStatus_t &task) {
  for (UBaseType_t i = 0; i < previousCount; ++i) {
    const PreviousTask &previous = buffers->previous[i];
    if (previous.handle == task.xHandle && previous.number == task.xTaskNumber)
      return &previous;
  }
  return nullptr;
}

uint16_t cpuTenths(configRUN_TIME_COUNTER_TYPE runtime,
                   configRUN_TIME_COUNTER_TYPE elapsed) {
  if (!elapsed) return 0;
  if (runtime >= elapsed) return 1000;
  return static_cast<uint16_t>((runtime * 1000 + elapsed / 2) / elapsed);
}

bool ranksBefore(const ResourceTaskUsage &a, const ResourceTaskUsage &b) {
  if (a.cpuTenths != b.cpuTenths) return a.cpuTenths > b.cpuTenths;
  if (a.memoryBytes != b.memoryBytes) return a.memoryBytes > b.memoryBytes;
  return strcmp(a.name, b.name) < 0;
}

void addTopTask(ResourceSnapshot &result, const ResourceTaskUsage &task) {
  uint8_t position = 0;
  while (position < result.listedTasks &&
         !ranksBefore(task, result.tasks[position])) ++position;
  if (position >= RESOURCE_TOP_TASKS) return;
  if (result.listedTasks < RESOURCE_TOP_TASKS) ++result.listedTasks;
  for (uint8_t i = result.listedTasks - 1; i > position; --i)
    result.tasks[i] = result.tasks[i - 1];
  result.tasks[position] = task;
}

void memoryUsage(uint32_t caps, uint32_t &used, uint32_t &total) {
  total = heap_caps_get_total_size(caps);
  const size_t free = heap_caps_get_free_size(caps);
  used = free < total ? total - free : 0;
}

void sample(uint32_t now) {
  ResourceSnapshot result;
  updateStorage(now);
  result.storage = storage;
  result.uptimeSeconds = static_cast<uint32_t>(esp_timer_get_time() / 1000000);
  if (!buffers) {
    buffers = static_cast<SampleBuffers *>(heap_caps_calloc(
        1, sizeof(SampleBuffers), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buffers) {
      buffers = static_cast<SampleBuffers *>(heap_caps_calloc(
          1, sizeof(SampleBuffers), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
  }
  // 首次分配的监控缓冲区也计入占用；内部堆与 PSRAM 分开统计。
  memoryUsage(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, result.ramUsed, result.ramTotal);
  memoryUsage(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, result.psramUsed, result.psramTotal);
#if APP_DIAGNOSTICS_ENABLED
  constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  constexpr uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  result.ramFreeMinimum = heap_caps_get_minimum_free_size(internal);
  result.ramLargestFreeBlock = heap_caps_get_largest_free_block(internal);
  result.psramFreeMinimum = heap_caps_get_minimum_free_size(external);
  result.psramLargestFreeBlock = heap_caps_get_largest_free_block(external);
  const auto input = Encoder::statistics();
  result.inputEventsDropped = input.dropped;
  result.inputQueueHighWater = input.queueHighWater;
  result.mainLoop = Performance::snapshot(Performance::Work::MainLoop);
  result.draw = Performance::snapshot(Performance::Work::Draw);
  result.transfer = Performance::snapshot(Performance::Work::Transfer);
#endif
  result.taskCount = uxTaskGetNumberOfTasks();
  if (!buffers) {
    baseline = false;
    latest = result;
    return;
  }

  configRUN_TIME_COUNTER_TYPE sampledAt = 0;
  const UBaseType_t count = uxTaskGetSystemState(buffers->tasks, kTaskLimit, &sampledAt);
  if (!count) {
    baseline = false;
    latest = result;
    return;
  }
  result.tasksValid = true;
  result.taskCount = 0;
  const configRUN_TIME_COUNTER_TYPE elapsed = sampledAt - previousTime;
  const bool cpuReady = baseline && elapsed != 0;

  // 只取每个任务的汇总值，不获取逐块分配明细，也不逐秒申请统计数组。
  // 必须在 uxTaskGetSystemState 恢复调度器后调用堆跟踪接口。
#if CONFIG_HEAP_TASK_TRACKING
  heap_all_tasks_stat_t heapStats{};
  heapStats.task_count = kHeapTaskLimit;
  heapStats.stat_arr = buffers->heapTasks;
  result.taskMemoryValid = heap_caps_get_all_task_stat(&heapStats) == ESP_OK &&
                           heapStats.task_count < kHeapTaskLimit;
#endif
  TaskHandle_t idle[2] = {xTaskGetIdleTaskHandleForCore(0),
                         xTaskGetIdleTaskHandleForCore(1)};
  for (UBaseType_t i = 0; i < count; ++i) {
    const TaskStatus_t &task = buffers->tasks[i];
    if (task.eCurrentState == eDeleted) continue;
    ++result.taskCount;
    const PreviousTask *previous = cpuReady ? findPrevious(task) : nullptr;
    const uint16_t usage = previous
        ? cpuTenths(task.ulRunTimeCounter - previous->runtime, elapsed) : 0;
    bool isIdle = false;
    for (uint8_t core = 0; core < 2; ++core) {
      if (task.xHandle != idle[core]) continue;
      isIdle = true;
      if (previous) {
        result.cpuValid[core] = true;
        result.cpuPercent[core] = static_cast<uint8_t>((1000 - usage + 5) / 10);
      }
    }
    ResourceTaskUsage entry;
    snprintf(entry.name, sizeof(entry.name), "%.15s", task.pcTaskName);
    entry.cpuTenths = usage;
#if APP_DIAGNOSTICS_ENABLED
    entry.stackFreeMinimumBytes = task.usStackHighWaterMark;
#endif
    entry.cpuValid = previous != nullptr;
#if CONFIG_HEAP_TASK_TRACKING
    if (result.taskMemoryValid) {
      for (size_t j = 0; j < heapStats.task_count; ++j) {
        const task_stat_t &stat = buffers->heapTasks[j];
        if (stat.handle != task.xHandle || !stat.is_alive) continue;
        entry.memoryBytes = stat.overall_current_usage;
        // 堆统计已复制名称，可避免稍后再持有任务内部名称指针。
        snprintf(entry.name, sizeof(entry.name), "%.15s", stat.name);
        break;
      }
    }
#endif
    buffers->allTasks[result.allTaskCount++] = entry;
    if (!isIdle) addTopTask(result, entry);
  }
  std::sort(buffers->allTasks, buffers->allTasks + result.allTaskCount, ranksBefore);
  result.allTasks = buffers->allTasks;
  previousCount = 0;
  for (UBaseType_t i = 0; i < count; ++i) {
    const TaskStatus_t &task = buffers->tasks[i];
    if (task.eCurrentState == eDeleted) continue;
    buffers->previous[previousCount++] =
        {task.xHandle, task.xTaskNumber, task.ulRunTimeCounter};
  }
  previousTime = sampledAt;
  baseline = true;
  latest = result;
}
}

bool ResourceMonitor::update(uint32_t now, bool visible) {
  if (!visible) {
    sampling = baseline = false;
    // 下次进入设备页时立即读取 NVS，不沿用离开前的刷新间隔。
    nvsSampled = false;
    return false;
  }
  if (sampling && now - lastSampleAt < kSampleMs) return false;
  sampling = true;
  lastSampleAt = now;
  sample(now);
  return true;
}

const ResourceSnapshot &ResourceMonitor::snapshot() { return latest; }
