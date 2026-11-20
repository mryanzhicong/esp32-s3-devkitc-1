#include "diagnostics/logging.h"
#include "core/config.h"
#include "voice/assistant.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_system.h"

#ifndef APP_LOG_LEVEL
#define APP_LOG_LEVEL CONFIG_LOG_DEFAULT_LEVEL
#endif
static_assert(APP_LOG_LEVEL >= ESP_LOG_NONE && APP_LOG_LEVEL <= ESP_LOG_DEBUG,
              "APP_LOG_LEVEL must be 0 (off) through 4 (debug)");

namespace {
const char *resetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_UNKNOWN: return "UNKNOWN";
    case ESP_RST_POWERON: return "POWERON";
    case ESP_RST_EXT: return "EXT";
    case ESP_RST_SW: return "SW";
    case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT: return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_SDIO: return "SDIO";
    case ESP_RST_USB: return "USB";
    case ESP_RST_JTAG: return "JTAG";
    case ESP_RST_EFUSE: return "EFUSE";
    case ESP_RST_PWR_GLITCH: return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP: return "CPU_LOCKUP";
    default: return "UNRECOGNIZED";
  }
}
}

void Logging::begin() {
  constexpr const char *tags[] = {
      LogTags::Boot, LogTags::Wifi,
      LogTags::Clock, LogTags::Sensor, LogTags::Display,
      LogTags::Light, LogTags::Microphone, LogTags::Speaker,
      LogTags::Voice, LogTags::Http, LogTags::Ws, LogTags::Ota};
  for (const char *tag : tags)
    esp_log_level_set(tag, static_cast<esp_log_level_t>(APP_LOG_LEVEL));

  // IDF's transport_ws logs the complete upgrade request (including the
  // device-token header) on a write failure, even at ERROR. Use voice.ws's
  // bounded diagnostics instead of that component's payload dumps.
  esp_log_level_set("transport_ws", ESP_LOG_NONE);
  // The QR encoder logs the full Wi-Fi payload, including the hotspot password.
  esp_log_level_set("QRCODE", ESP_LOG_NONE);
  // Keep raw HTTP headers disabled even if the SDK default is changed to DEBUG.
  if (esp_log_level_get("HTTP_CLIENT") > ESP_LOG_INFO)
    esp_log_level_set("HTTP_CLIENT", ESP_LOG_INFO);

  // Emit before NVS/peripheral/network initialization. Keep this single boot
  // record even when business logging or optional diagnostics are disabled.
  const auto reason = esp_reset_reason();
  esp_log_level_set(LogTags::Boot, ESP_LOG_INFO);
  ESP_LOGI(LogTags::Boot, "Reset reason: %s (%d); raw_cpu0=0x%x raw_cpu1=0x%x",
           resetReasonName(reason), static_cast<int>(reason),
           static_cast<unsigned>(esp_rom_get_reset_reason(0)),
           static_cast<unsigned>(esp_rom_get_reset_reason(1)));
  esp_log_level_set(LogTags::Boot, static_cast<esp_log_level_t>(APP_LOG_LEVEL));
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
  ESP_LOGI(LogTags::Boot, "Services: NVS=%s, rtc=%s, network=%s, sensor=awaiting-first-sample",
           ready(status.nvs), ready(status.rtc), ready(status.network));
#if APP_DIAGNOSTICS_ENABLED
  ESP_LOGI(LogTags::Boot, "Heap: internal_free=%u, internal_largest=%u, PSRAM_free=%u bytes",
           static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
           static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
           static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
#endif
  ESP_LOGI(LogTags::Boot, "Extra diagnostics: %s", APP_DIAGNOSTICS_ENABLED ? "enabled" : "disabled");
}
