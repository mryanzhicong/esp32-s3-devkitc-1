#include "diagnostics/logging.h"
#include "app/console_config.h"
#include "app/controller.h"
#include "core/helpers.h"
#include "network/clock.h"
#include "devices/sht41.h"
#include "display/screen.h"
#include "network/network.h"
#include "network/dns_config.h"
#include "network/ota.h"
#include "devices/sensor_calibration.h"
#include "audio/speaker.h"
#include "audio/microphone.h"
#include "voice/assistant.h"
#include "voice/gateway_config.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

extern "C" void app_main() {
  Logging::begin();
  Logging::StartupStatus startup;
  setenv("TZ", "CST-8", 1);
  tzset();
  esp_err_t error = nvs_flash_init();
  if (error == ESP_ERR_NVS_NO_FREE_PAGES || error == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    // Keep the existing recovery policy for incompatible/full NVS pages.
    ESP_LOGW(LogTags::Boot, "NVS recovery: %s; erasing saved settings and networks", esp_err_to_name(error));
    error = nvs_flash_erase();
    if (error == ESP_OK) error = nvs_flash_init();
  }
  startup.nvs = error == ESP_OK;
  if (!startup.nvs) ESP_LOGE(LogTags::Boot, "NVS initialization failed: %s", esp_err_to_name(error));
  DnsConfig::load();
  SensorCalibration::load();
  // Seed the system clock before the first UI frame; NTP remains authoritative
  // once the network is up.
  startup.rtc = ClockService::restoreFromRtc();
  const auto ui = AppController::begin();
  startup.display = ui.display;
  startup.input = ui.input;
  startup.light = ui.light;
  Sensors::begin();
  startup.network = NetworkServices::begin();
  startup.speaker = AudioOutput::begin();
  startup.microphone = Microphone::begin();
  if (!startup.network) ESP_LOGE(LogTags::Boot, "Network initialization failed");
  if (!startup.speaker) ESP_LOGE(LogTags::Speaker, "Initialization failed");
  if (!startup.microphone) ESP_LOGE(LogTags::Microphone, "Initialization failed");
  if (!OtaUpdater::begin()) ESP_LOGE(LogTags::Boot, "Firmware update initialization failed");
  GatewayConfig::load();
  startup.voice = VoiceAssistant::begin(AppController::voiceEnabled(), AppController::gatewayProtocol());
  Logging::startupSummary(startup);
  if (!ConsoleConfig::begin()) ESP_LOGW(LogTags::Boot, "USB configuration console unavailable");
  AppController::finishBoot(Sensors::reading().connected, startup.network);
  uint32_t lastStackSample = uptime_ms() - 50000;
  for (;;) {
    const uint32_t now = uptime_ms();
    // Service cadence is independent of drawing, page visibility and sleep.
    Sensors::update(now);
    NetworkServices::update(now);
    VoiceAssistant::setNetworkConnected(NetworkServices::connected());
    VoiceAssistant::update(now);
    AppController::update();
    OtaUpdater::update(now);
    if (now - lastStackSample >= 60000) {
      lastStackSample = now;
      DisplayDriver::logStackWatermarks();
    }
    vTaskDelay(1);
  }
}
