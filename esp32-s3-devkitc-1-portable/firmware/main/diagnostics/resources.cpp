#include "diagnostics/resources.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include <algorithm>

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
  return result;
}
