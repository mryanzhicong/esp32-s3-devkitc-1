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
#include <cstring>
#include <iterator>

namespace {
const char *partitionTypeName(esp_partition_type_t type) {
  switch (type) {
    case ESP_PARTITION_TYPE_APP: return "app";
    case ESP_PARTITION_TYPE_DATA: return "data";
    default: return "other";
  }
}
const char *partitionSubtypeName(const esp_partition_t &partition) {
  if (partition.type == ESP_PARTITION_TYPE_APP)
    return partition.subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY ? "factory" : "other";
  if (partition.type != ESP_PARTITION_TYPE_DATA) return "other";
  if (partition.subtype == TftFonts::PartitionSubtype) return "font";
  switch (partition.subtype) {
    case ESP_PARTITION_SUBTYPE_DATA_OTA: return "ota";
    case ESP_PARTITION_SUBTYPE_DATA_NVS: return "nvs";
    case ESP_PARTITION_SUBTYPE_DATA_FAT: return "fat";
    case ESP_PARTITION_SUBTYPE_DATA_SPIFFS: return "spiffs";
    default: return "other";
  }
}

bool measureModelPack(const esp_partition_t &partition, uint32_t &used) {
  // ESP-SR's srmodels.bin has a model count, then a directory of named
  // models and files. Each file entry contains its absolute offset and size.
  constexpr uint32_t nameBytes = 32;
  constexpr uint32_t modelEntryBytes = nameBytes + sizeof(uint32_t);
  constexpr uint32_t fileEntryBytes = nameBytes + 2 * sizeof(uint32_t);
  uint32_t modelCount = 0;
  if (esp_partition_read(&partition, 0, &modelCount, sizeof modelCount) != ESP_OK) return false;
  if (modelCount == UINT32_MAX) {
    used = 0;
    return true;
  }
  if (!modelCount || modelCount > 64) return false;

  uint32_t cursor = sizeof modelCount;
  uint32_t directoryLimit = partition.size;
  uint32_t dataEnd = 0;
  for (uint32_t model = 0; model < modelCount; ++model) {
    if (directoryLimit - cursor < modelEntryBytes) return false;
    uint32_t fileCount = 0;
    if (esp_partition_read(&partition, cursor + nameBytes, &fileCount, sizeof fileCount) != ESP_OK)
      return false;
    cursor += modelEntryBytes;
    if (fileCount > (directoryLimit - cursor) / fileEntryBytes) return false;
    for (uint32_t file = 0; file < fileCount; ++file) {
      if (directoryLimit - cursor < fileEntryBytes) return false;
      uint32_t location[2]{};
      if (esp_partition_read(&partition, cursor + nameBytes, location, sizeof location) != ESP_OK)
        return false;
      cursor += fileEntryBytes;
      const auto [offset, length] = location;
      if (offset < cursor || offset > partition.size || length > partition.size - offset)
        return false;
      if (directoryLimit == partition.size && !dataEnd) {
        directoryLimit = offset;
      } else if (offset != dataEnd) {
        return false;
      }
      dataEnd = offset + length;
    }
  }
  if (!dataEnd || cursor != directoryLimit) return false;
  used = dataEnd;
  return true;
}

bool measurePartitionUsage(const esp_partition_t &partition, uint32_t &used) {
  if (partition.type == ESP_PARTITION_TYPE_APP) {
    uint8_t magic = 0;
    if (esp_partition_read(&partition, 0, &magic, sizeof magic) != ESP_OK) return false;
    if (magic == 0xff) {
      used = 0;
      return true;
    }
    esp_partition_pos_t position{};
    position.offset = partition.address;
    position.size = partition.size;
    esp_image_metadata_t metadata{};
    if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, &metadata) != ESP_OK) return false;
    used = metadata.image_len;
    return true;
  }
  if (partition.type != ESP_PARTITION_TYPE_DATA) return false;
  if (!strcmp(partition.label, "model")) return measureModelPack(partition, used);
  if (partition.subtype == ESP_PARTITION_SUBTYPE_DATA_NVS) {
    nvs_stats_t stats{};
    if (nvs_get_stats(partition.label, &stats) != ESP_OK) return false;
    used = stats.used_entries * 32;
    return true;
  }
  if (partition.subtype == TftFonts::PartitionSubtype) {
    used = TftFonts::imageBytes(&partition);
    return true;
  }
  return false;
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
  static PartitionUsage partitions[ResourceSnapshot::PartitionCapacity] = {};
  if (!partitionsReady) {
    auto iterator = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
    while (iterator && partitionCount < std::size(partitions)) {
      const auto &partition = *esp_partition_get(iterator);
      auto &entry = partitions[partitionCount++];
      snprintf(entry.label, sizeof entry.label, "%.16s", partition.label);
      if (partition.type == ESP_PARTITION_TYPE_APP &&
          partition.subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_MIN &&
          partition.subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MAX) {
        snprintf(entry.type, sizeof entry.type, "app/ota_%u",
                 static_cast<unsigned>(partition.subtype - ESP_PARTITION_SUBTYPE_APP_OTA_MIN));
      } else {
        snprintf(entry.type, sizeof entry.type, "%s/%s",
                 partitionTypeName(partition.type), partitionSubtypeName(partition));
      }
      entry.offset = partition.address;
      entry.total = partition.size;
      entry.usageKnown = measurePartitionUsage(partition, entry.used);
      iterator = esp_partition_next(iterator);
    }
    esp_partition_iterator_release(iterator);
    partitionsReady = partitionCount > 0;
  }
  result.partitionCount = partitionCount;
  std::copy_n(partitions, partitionCount, result.partitions);
  return result;
}
