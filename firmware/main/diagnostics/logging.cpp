#include "diagnostics/logging.h"
#include "core/config.h"
#include "voice/assistant.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"

#ifndef APP_LOG_LEVEL
#define APP_LOG_LEVEL CONFIG_LOG_DEFAULT_LEVEL
#endif
static_assert(APP_LOG_LEVEL >= ESP_LOG_NONE && APP_LOG_LEVEL <= ESP_LOG_DEBUG,
              "APP_LOG_LEVEL must be 0 (off) through 4 (debug)");

void Logging::begin() {
  constexpr const char *tags[] = {
      LogTags::Boot, LogTags::Ui, LogTags::Settings, LogTags::Wifi,
      LogTags::Clock, LogTags::Weather, LogTags::Sensor, LogTags::Display,
      LogTags::Input, LogTags::Light, LogTags::Microphone, LogTags::Speaker,
      LogTags::Voice, LogTags::Http, LogTags::Ws};
  for (const char *tag : tags)
    esp_log_level_set(tag, static_cast<esp_log_level_t>(APP_LOG_LEVEL));

  // IDF's transport_ws logs the complete upgrade request (including the
  // device-token header) on a write failure, even at ERROR. Use voice.ws's
  // bounded diagnostics instead of that component's payload dumps.
  esp_log_level_set("transport_ws", ESP_LOG_NONE);
  // Keep raw HTTP headers disabled even if the SDK default is changed to DEBUG.
  if (esp_log_level_get("HTTP_CLIENT") > ESP_LOG_INFO)
    esp_log_level_set("HTTP_CLIENT", ESP_LOG_INFO);
}

void Logging::startupSummary(const StartupStatus &status) {
  const auto *app = esp_app_get_description();
  const auto config = VoiceAssistant::configuration();
  const auto ready = [](bool value) { return value ? "ready" : "unavailable"; };
  ESP_LOGI(LogTags::Boot, "Firmware: %s, version=%s, IDF=%s",
           app->project_name, app->version, app->idf_ver);
  ESP_LOGI(LogTags::Boot, "Gateway: mode=%s, config=%s, transport=%s",
           config.mode, config.state, ready(status.voice));
  ESP_LOGI(LogTags::Boot, "Peripherals: display=%s, input=%s, light=%s, microphone=%s, speaker=%s",
           ready(status.display), ready(status.input), ready(status.light),
           ready(status.microphone), ready(status.speaker));
  ESP_LOGI(LogTags::Boot, "Services: NVS=%s, network=%s, sensor=awaiting-first-sample",
           ready(status.nvs), ready(status.network));
#if APP_DIAGNOSTICS_ENABLED
  ESP_LOGI(LogTags::Boot, "Heap: internal_free=%u, internal_largest=%u, PSRAM_free=%u bytes",
           static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
           static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
           static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
#endif
  ESP_LOGI(LogTags::Boot, "Extra diagnostics: %s", APP_DIAGNOSTICS_ENABLED ? "enabled" : "disabled");
}
