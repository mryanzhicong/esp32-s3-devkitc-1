#include "diagnostics/logging.h"
#include "network/clock.h"
#include "core/config.h"
#include "core/time_limits.h"
#include "devices/ds3231.h"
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
bool ntpValidated = false;
bool rtcWritePending = false;
time_t rtcWriteTime = 0;
char lastRtc[9] = "--:--:--";
bool rtcWriteFailed = false;
constexpr uint32_t kNtpStaleMs = 30UL * 60 * 1000;
constexpr uint32_t kRtcCheckMs = 5UL * 60 * 1000;
uint32_t lastNtpAt = 0;
uint32_t lastRtcCheck = 0;
uint32_t seenSyncs = 0;

void recordNtpSync(time_t received) {
  const time_t now = time(nullptr);
  struct tm local{};
  if (!localtime_r(&now, &local)) return;
  char syncedAt[sizeof lastSync];
  if (!strftime(syncedAt, sizeof syncedAt, "%H:%M:%S", &local)) return;
  portENTER_CRITICAL(&dataLock);
  memcpy(lastSync, syncedAt, sizeof lastSync);
  syncCount += 1;
  rtcWriteTime = received;
  rtcWritePending = true;
  portEXIT_CRITICAL(&dataLock);
  ESP_LOGI(LogTags::Clock, "UTC+8 sync %s", syncedAt);
}

}

// ESP-IDF's weak default applies the time before notifying the application.
// Override the update hook so invalid timestamps never reach the system clock.
extern "C" void sntp_sync_time(struct timeval *received) {
  if (!received || received->tv_sec <= kEarliestValidTime ||
      received->tv_usec < 0 || received->tv_usec >= 1000000) {
    ESP_LOGW(LogTags::Clock, "Ignoring invalid NTP timestamp: %lld",
             received ? static_cast<long long>(received->tv_sec) : -1LL);
    return;
  }

  if (ntpValidated) {
    timeval current{};
    if (gettimeofday(&current, nullptr) == 0) {
      constexpr int64_t microsPerSecond = 1000000;
      const int64_t offset =
          (static_cast<int64_t>(received->tv_sec) - current.tv_sec) * microsPerSecond +
          received->tv_usec - current.tv_usec;
      timeval adjustment{};
      adjustment.tv_sec = offset / microsPerSecond;
      adjustment.tv_usec = offset % microsPerSecond;
      if (adjtime(&adjustment, nullptr) == 0) {
        sntp_set_sync_status(SNTP_SYNC_STATUS_IN_PROGRESS);
        recordNtpSync(received->tv_sec);
        return;
      }
    }
  }

  // Step the first valid sync and offsets that are too large to slew.
  if (settimeofday(received, nullptr) != 0) {
    ESP_LOGE(LogTags::Clock, "Could not apply NTP time");
    return;
  }
  ntpValidated = true;
  sntp_set_sync_status(SNTP_SYNC_STATUS_COMPLETED);
  recordNtpSync(received->tv_sec);
}

bool ClockService::begin() {
  esp_sntp_config_t ntp=ESP_NETIF_SNTP_DEFAULT_CONFIG(AppSettings::NTP_SERVER);
  ntp.wait_for_sync = false;
  return esp_netif_sntp_init(&ntp) == ESP_OK;
}
void ClockService::update(uint32_t now) {
  time_t value = 0;
  uint32_t syncs = 0;
  portENTER_CRITICAL(&dataLock);
  const bool pending = rtcWritePending;
  value = rtcWriteTime;
  rtcWritePending = false;
  syncs = syncCount;
  portEXIT_CRITICAL(&dataLock);

  if (syncs != seenSyncs) {
    seenSyncs = syncs;
    lastNtpAt = now;
  }

  if (pending) {
    if (!Ds3231::write(value)) {
      portENTER_CRITICAL(&dataLock);
      rtcWriteFailed = true;
      portEXIT_CRITICAL(&dataLock);
      ESP_LOGW(LogTags::Clock, "DS3231 write-back failed");
    } else {
      struct tm local{};
      char text[sizeof lastRtc] = "--:--:--";
      if (localtime_r(&value, &local))
        strftime(text, sizeof text, "%H:%M:%S", &local);
      portENTER_CRITICAL(&dataLock);
      memcpy(lastRtc, text, sizeof lastRtc);
      rtcWriteFailed = false;
      portEXIT_CRITICAL(&dataLock);
    }
  }

  // Without a recent NTP sync, follow the more accurate RTC. Only step when
  // the integer-second difference is clear; otherwise the 1 s register
  // resolution would cause repeated one-second jumps.
  if (now - lastNtpAt < kNtpStaleMs) return;
  bool rtcStale = false;
  portENTER_CRITICAL(&dataLock);
  rtcStale = syncCount != 0 && rtcWriteFailed;
  portEXIT_CRITICAL(&dataLock);
  if (rtcStale) return;
  if (now - lastRtcCheck < kRtcCheckMs) return;
  lastRtcCheck = now;

  time_t rtc = 0;
  if (!Ds3231::read(rtc)) return;
  if (rtc <= kEarliestValidTime) return;
  uint32_t latest = 0;
  portENTER_CRITICAL(&dataLock);
  latest = syncCount;
  portEXIT_CRITICAL(&dataLock);
  if (latest != syncs) return;
  const time_t sys = time(nullptr);
  const long long diff = static_cast<long long>(rtc) - static_cast<long long>(sys);
  if (diff == 0) return;
  timeval tv{};
  tv.tv_sec = rtc;
  tv.tv_usec = 0;
  if (settimeofday(&tv, nullptr) == 0)
    ESP_LOGI(LogTags::Clock, "RTC holdover: corrected %+lld s", diff);
  else
    ESP_LOGW(LogTags::Clock, "RTC holdover correction failed");
}
ClockReading ClockService::reading() {
  ClockReading result;
  const time_t now=time(nullptr);
  result.valid=now>kEarliestValidTime;
  result.rtcReady = Ds3231::present() && Ds3231::timeValid() && !Ds3231::stopped();
  portENTER_CRITICAL(&dataLock);
  result.ntpSynced=syncCount!=0;
  result.ntpSyncCount=syncCount;
  memcpy(result.lastNtp,lastSync,sizeof result.lastNtp);
  result.rtcWriteFailed = rtcWriteFailed;
  memcpy(result.lastRtc,lastRtc,sizeof result.lastRtc);
  portEXIT_CRITICAL(&dataLock);
  if(result.valid){
    struct tm local{};localtime_r(&now,&local);
    snprintf(result.time,sizeof result.time,"%02d:%02d:%02d",local.tm_hour,local.tm_min,local.tm_sec);
    strftime(result.date,sizeof result.date,"%Y-%m-%d",&local);
    strftime(result.weekday,sizeof result.weekday,"%A",&local);
  }
  return result;
}
