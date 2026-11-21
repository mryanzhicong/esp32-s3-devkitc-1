#include "voice/device_context.h"
#include "app/settings.h"
#include "devices/sht41.h"
#include "network/network.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace {
constexpr char Timezone[] = "Asia/Shanghai";

const char *timeSource(const ClockReading &clock) {
  if (clock.ntpSynced) return "ntp";
  if (clock.rtcReady) return "rtc";
  return "none";
}
}  // namespace

bool DeviceContext::build(char *out, size_t size) {
  if (!out || !size) return false;
  cJSON *root = cJSON_CreateObject();
  if (!root) return false;

  const auto clock = NetworkServices::clock();
  const time_t now = ::time(nullptr);
  struct tm local{};
  if (clock.valid && localtime_r(&now, &local)) {
    char iso[40] = {};
    if (strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%S+08:00", &local) > 0) {
      cJSON_AddStringToObject(root, "time", iso);
      cJSON_AddStringToObject(root, "timezone", Timezone);
      cJSON_AddStringToObject(root, "time_source", timeSource(clock));
    }
  }

  const auto indoor = Sensors::reading();
  if (indoor.valid) {
    if (cJSON *item = cJSON_AddObjectToObject(root, "indoor")) {
      cJSON_AddNumberToObject(item, "temperature_c", indoor.temperature);
      cJSON_AddNumberToObject(item, "humidity_pct", indoor.humidity);
    }
  }

  const auto settings = Settings::load();
  cJSON_AddNumberToObject(root, "volume", settings.volume);
  if (cJSON *light = cJSON_AddObjectToObject(root, "light"))
    cJSON_AddBoolToObject(light, "on", settings.lightEnabled);

  char *json = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!json) return false;
  const size_t length = strlen(json);
  const bool fits = length + 1 <= size;
  if (fits) memcpy(out, json, length + 1);
  cJSON_free(json);
  return fits;
}
