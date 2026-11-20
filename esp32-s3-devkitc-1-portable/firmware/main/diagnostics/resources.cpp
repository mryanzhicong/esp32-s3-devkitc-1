#include "diagnostics/resources.h"
#include "display/tft_fonts.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_image_format.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "nvs.h"
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include <algorithm>
#include <iterator>

namespace {
const char *partitionTypeName(esp_partition_type_t type) {
  switch (type) {
    case ESP_PARTITION_TYPE_APP: return "app";
    case ESP_PARTITION_TYPE_DATA: return "data";
    default: return "other";
  }
}
const char *partitionSubtypeName(esp_partition_subtype_t subtype) {
  if (subtype == TftFonts::PartitionSubtype) return "font";
  switch (subtype) {
    case ESP_PARTITION_SUBTYPE_APP_FACTORY: return "factory";
    case ESP_PARTITION_SUBTYPE_DATA_NVS: return "nvs";
    case ESP_PARTITION_SUBTYPE_DATA_FAT: return "fat";
    default: return "other";
  }
}
}

ResourceSnapshot ResourceMonitor::snapshot() {
  static uint32_t flashBytes = 0;
  static int64_t previousTime = 0;
  static configRUN_TIME_COUNTER_TYPE previousIdle[2] = {};
  if (!flashBytes) esp_flash_get_physical_size(nullptr, &flashBytes);

  ResourceSnapshot result;
  const int64_t now = esp_timer_get_time();
  const uint64_t elapsed = now - previousTime;
  result.cpuValid = previousTime && elapsed;
  for (int core = 0; core < 2; ++core) {
    const auto idle = ulTaskGetIdleRunTimeCounterForCore(core);
    if (result.cpuValid) {
      const auto idleDelta = std::min<uint64_t>(idle - previousIdle[core], elapsed);
      result.cpuPercent[core] = ((elapsed - idleDelta) * 100 + elapsed / 2) / elapsed;
    }
    previousIdle[core] = idle;
  }
  previousTime = now;

  constexpr auto ram = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  constexpr auto psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  result.ramTotal = heap_caps_get_total_size(ram);
  result.psramTotal = heap_caps_get_total_size(psram);
  result.ramFree = heap_caps_get_free_size(ram);
  result.psramFree = heap_caps_get_free_size(psram);
  result.flashBytes = flashBytes;
  result.uptimeSeconds = now / 1000000;

  // Cache the initial partition sample and include it in every snapshot.
  static bool partitionsReady = false;
  static uint8_t partitionCount = 0;
  static PartitionUsage partitions[4] = {};
  if (!partitionsReady) {
    partitionsReady = true;
    const auto add = [](const char *label, uint32_t used, const esp_partition_t *partition) {
      if (!partition || partitionCount >= std::size(partitions)) return;
      auto &entry = partitions[partitionCount++];
      snprintf(entry.label, sizeof(entry.label), "%s", label);
      snprintf(entry.type, sizeof(entry.type), "%s/%s",
               partitionTypeName(partition->type), partitionSubtypeName(partition->subtype));
      entry.offset = partition->address;
      entry.used = used;
      entry.total = partition->size;
    };
    const auto *nvsPartition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    nvs_stats_t nvsStats{};
    if (nvsPartition && nvs_get_stats("nvs", &nvsStats) == ESP_OK)
      add("nvs", nvsStats.used_entries * 32, nvsPartition);
    const auto *appPartition = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
    if (appPartition) {
      esp_partition_pos_t position{};
      position.offset = appPartition->address;
      position.size = appPartition->size;
      esp_image_metadata_t metadata{};
      const bool valid = esp_image_verify(ESP_IMAGE_VERIFY, &position, &metadata) == ESP_OK;
      add("factory", valid ? metadata.image_len : 0, appPartition);
    }
    const auto *fontPartition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, TftFonts::PartitionSubtype, "font");
    if (fontPartition) add("font", TftFonts::imageBytes(fontPartition), fontPartition);
    const auto *storagePartition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "storage");
    if (storagePartition) add("storage", 0, storagePartition);
  }
  result.partitionCount = partitionCount;
  std::copy_n(partitions, partitionCount, result.partitions);
  return result;
}
