#include "diagnostics/logging.h"
#include "network/clock.h"
#include "core/config.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
namespace {
portMUX_TYPE dataLock = portMUX_INITIALIZER_UNLOCKED;
uint32_t syncCount = 0;
char lastSync[9] = "--:--:--";
constexpr time_t kEarliestValidTime = 1735689600;

void timeSynced(struct timeval *received) {
  if (!received || received->tv_sec <= kEarliestValidTime) {
    ESP_LOGW(LogTags::Clock, "Ignoring invalid NTP timestamp: %lld",
           received ? static_cast<long long>(received->tv_sec) : -1LL);
    return;
  }
  // The first sync must establish a valid system clock. Later SNTP updates
  // remain in smooth mode, so small corrections do not jump the display.
  if (time(nullptr) <= kEarliestValidTime && settimeofday(received, nullptr) != 0) {
    ESP_LOGE(LogTags::Clock, "Could not initialize system clock from NTP");
    return;
  }
  // After the initial step, adjust subsequent hourly corrections smoothly.
  esp_sntp_set_sync_mode(SNTP_SYNC_MODE_SMOOTH);
  const time_t now = time(nullptr);
  struct tm local{};
  if (!localtime_r(&now, &local)) return;
  char syncedAt[sizeof lastSync];
  if (!strftime(syncedAt, sizeof syncedAt, "%H:%M:%S", &local)) return;
  portENTER_CRITICAL(&dataLock);
  memcpy(lastSync, syncedAt, sizeof lastSync);
  syncCount += 1;
  portEXIT_CRITICAL(&dataLock);
  ESP_LOGI(LogTags::Clock, "UTC+8 sync %s", syncedAt);
}

}
bool ClockService::begin() {
  esp_sntp_config_t ntp=ESP_NETIF_SNTP_DEFAULT_CONFIG(AppSettings::NTP_SERVER);
  ntp.smooth_sync=time(nullptr)>kEarliestValidTime;
  ntp.sync_cb=timeSynced;
  return esp_netif_sntp_init(&ntp) == ESP_OK;
}
ClockReading ClockService::reading() {
  ClockReading result;
  const time_t now=time(nullptr);
  result.valid=now>kEarliestValidTime;
  portENTER_CRITICAL(&dataLock);
  result.ntpSynced=syncCount!=0;
  result.ntpSyncCount=syncCount;
  memcpy(result.lastNtp,lastSync,sizeof result.lastNtp);
  portEXIT_CRITICAL(&dataLock);
  if(result.valid){
    struct tm local{};localtime_r(&now,&local);
    snprintf(result.time,sizeof result.time,"%02d:%02d:%02d",local.tm_hour,local.tm_min,local.tm_sec);
    strftime(result.date,sizeof result.date,"%Y-%m-%d",&local);
    strftime(result.weekday,sizeof result.weekday,"%A",&local);
  }
  return result;
}
