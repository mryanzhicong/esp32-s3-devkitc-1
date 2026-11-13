#include "diagnostics/logging.h"
#include "app/controller.h"
#include "app/power.h"
#include "audio/speaker.h"
#include "board/board_config.h"
#include "core/helpers.h"
#include "devices/rgb_light.h"
#include "devices/sht41.h"
#include "display/screen.h"
#include "display/theme.h"
#include "display/voice_page.h"
#include "network/control.h"
#include "network/network.h"
#include "network/wifi.h"
#include "voice/assistant.h"
#include "driver/gpio.h"
#include "qrcode.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {
constexpr auto button = static_cast<gpio_num_t>(BoardPins::BOOT_BUTTON);
Settings::Values settings;
ScreenPower power;
bool inputReady = false;
bool raw = false, held = false, longPress = false, aiPage = false;
uint32_t changedAt = 0, pressedAt = 0, idleAt = 0;
bool idle = false;
bool startedRecording = false;

void input(uint32_t now) {
  if (!inputReady) return;
  const bool down = gpio_get_level(button) == 0;
  if (down != raw) {
    raw = down;
    changedAt = now;
  }
  if (raw != held && now - changedAt >= 25) {
    held = raw;
    if (held) {
      pressedAt = now;
      longPress = false;
      startedRecording = false;
      aiPage = true;
      idle = false;
      power.touch(now);
    } else if (longPress) {
      if (startedRecording) VoiceAssistant::finish();
    } else if (VoiceAssistant::status().stage == VoiceStage::Playing) {
      VoiceAssistant::cancel();
    }
  }
  if (held && !longPress && now - pressedAt >= 450) {
    longPress = true;
    if (!VoiceAssistant::busy()) {
      VoiceAssistant::start(NetworkServices::connected());
      startedRecording = VoiceAssistant::status().stage == VoiceStage::Recording;
    }
  }
}

constexpr int qrArea = 64;
constexpr int maxQrSize = 49;
uint8_t qrModules[maxQrSize][maxQrSize];
int qrSize = 0;

void cacheQr(esp_qrcode_handle_t code) {
  const int size = esp_qrcode_get_size(code);
  if (size <= 0 || size > maxQrSize) return;
  qrSize = size;
  for (int y = 0; y < qrSize; ++y)
    for (int x = 0; x < qrSize; ++x)
      qrModules[y][x] = esp_qrcode_get_module(code, x, y);
}

void drawHotspotQr(GFXcanvas16 &canvas) {
  static char previous[64] = {};
  static uint32_t lastAttempt = 0;
  const char *password = WifiManager::hotspotPassword();
  if (strcmp(password, previous)) {
    qrSize = 0;
    snprintf(previous, sizeof(previous), "%s", password);
    lastAttempt = uptime_ms() - 5000;
  }
  if (*password && !qrSize && uptime_ms() - lastAttempt >= 5000) {
    lastAttempt = uptime_ms();
    char payload[sizeof("WIFI:T:WPA;S:;P:;;") + sizeof(WifiManager::HOTSPOT_NAME) - 1 + 2 * 63];
    const int prefixLength = snprintf(payload, sizeof(payload), "WIFI:T:WPA;S:%s;P:",
                                      WifiManager::HOTSPOT_NAME);
    char *out = payload + prefixLength;
    for (const char *c = password; *c; ++c) {
      if (strchr("\\;,:\"", *c)) *out++ = '\\';
      *out++ = *c;
    }
    strcpy(out, ";;");
    esp_qrcode_config_t config{cacheQr, 8, ESP_QRCODE_ECC_LOW};
    if (esp_qrcode_generate(&config, payload) != ESP_OK || !qrSize)
      ESP_LOGW(LogTags::Display, "Hotspot QR generation failed");
  }
  if (!qrSize) return;
  const int scale = qrArea / (qrSize + 8);
  const int size = (qrSize + 8) * scale;
  const int left = 160 - size;
  const int top = 16 + (qrArea - size) / 2;
  canvas.fillRect(left, top, size, size, 0xffff);
  for (int y = 0; y < qrSize; ++y)
    for (int x = 0; x < qrSize; ++x)
      if (qrModules[y][x])
        canvas.fillRect(left + (x + 4) * scale, top + (y + 4) * scale, scale, scale, 0);
}

void drawWifiStatus(GFXcanvas16 &canvas) {
  const auto wifi = NetworkServices::wifi();
  char speed[12] = "--";
  if (wifi.connected && wifi.speedAvailable) {
    const bool megabytes = wifi.bytesPerSecond >= 1024UL * 1024;
    const unsigned divisor = megabytes ? 1024UL * 1024 : 1024;
    const unsigned tenths = static_cast<uint64_t>(wifi.bytesPerSecond) * 10 / divisor;
    snprintf(speed, sizeof(speed), "%u.%u%s", tenths / 10, tenths % 10,
             megabytes ? "M/s" : "K/s");
  }
  canvas.setTextColor(0xffff);
  canvas.setCursor(143 - static_cast<int>(strlen(speed)) * 6, 4);
  canvas.print(speed);
  for (int i = 0; i < 4; ++i) {
    const int height = 2 + i * 2;
    canvas.fillRect(145 + i * 4, 12 - height, 2, height,
                    wifi.connected && wifi.signalBars > i ? 0xffff : UiTheme::rgb(76, 101, 108));
  }
  if (!wifi.connected) canvas.drawLine(145, 4, 159, 12, 0xffff);
}

void drawIndoorScale(GFXcanvas16 &canvas, int top, const char *value,
                     bool valid, float fraction, uint16_t accent) {
  constexpr int left = 4, width = 68;
  const int track = top + 8;
  canvas.setTextColor(accent);
  canvas.setCursor(left, top);
  canvas.print(value);
  canvas.fillRoundRect(left, track, width, 4, 1, UiTheme::rgb(27, 55, 72));
  if (valid) {
    const int filled = lroundf(clamp_value(fraction, 0.0f, 1.0f) * width);
    if (filled) canvas.fillRoundRect(left, track, filled, 4, 1, accent);
    canvas.drawFastVLine(left + clamp_value(filled, 0, width - 1), track - 1, 6, 0xffff);
  }
  for (int tick = 0; tick <= 5; ++tick)
    canvas.drawFastVLine(left + tick * (width - 1) / 5, track + 5, 2, UiTheme::rgb(157, 188, 197));
}

void draw(const VoiceStatus &voice) {
  auto &canvas = DisplayDriver::canvas();
  canvas.fillScreen(0);
  canvas.setTextColor(0xffff);
  char line[28];
  if (aiPage) {
    VoicePage::draw(canvas, uptime_ms(), voice);
  } else {
    const auto clock = NetworkServices::clock();
    const auto indoor = Sensors::reading();
    canvas.setTextSize(2);
    canvas.setCursor(4, 2);
    canvas.print(clock.valid ? clock.time : "--:--:--");
    canvas.setTextSize(1);
    canvas.setCursor(4, 20);
    if (clock.valid) canvas.print(clock.date);
    if (indoor.valid) snprintf(line, sizeof(line), "T %.1f C", indoor.temperature);
    else snprintf(line, sizeof(line), "T --.- C");
    drawIndoorScale(canvas, 30, line, indoor.valid, (indoor.temperature + 10.0f) / 50.0f,
                    UiTheme::rgb(240, 165, 104));
    if (indoor.valid) snprintf(line, sizeof(line), "RH %.1f%%", indoor.humidity);
    else snprintf(line, sizeof(line), "RH --.-%%");
    drawIndoorScale(canvas, 48, line, indoor.valid, indoor.humidity / 100.0f,
                    UiTheme::rgb(99, 212, 220));
    canvas.setTextColor(0xffff);
    canvas.setCursor(0, 70);
    canvas.print(WifiManager::hotspotAddress());
    drawWifiStatus(canvas);
    drawHotspotQr(canvas);
  }
  DisplayDriver::present();
}
}

AppController::InitializationStatus AppController::begin() {
  settings = Settings::load();
  gpio_config_t config{};
  config.pin_bit_mask = 1ULL << BoardPins::BOOT_BUTTON;
  config.mode = GPIO_MODE_INPUT;
  config.pull_up_en = GPIO_PULLUP_ENABLE;
  inputReady = gpio_config(&config) == ESP_OK;
  const bool display = DisplayDriver::begin();
  if (display) DisplayDriver::setRotation(settings.screenRotated);
  const bool light = RgbLight::begin();
  RgbLight::set(settings.lightEnabled, settings.lightColor, settings.lightBrightness);
  AudioOutput::setEnabled(settings.soundEnabled);
  AudioOutput::setVolume(settings.volume);
  power.touch(uptime_ms());
  return {display, inputReady, light};
}
bool AppController::voiceEnabled() { return settings.voiceEnabled; }
uint8_t AppController::gatewayProtocol() { return settings.gatewayProtocol; }

void AppController::update() {
  const auto now = uptime_ms();
  input(now);
  const auto previousTimeout = settings.screenTimeout;
  Control::update(settings);
  if (previousTimeout != settings.screenTimeout) {
    power.touch(now);
    if (power.sleeping) {
      DisplayDriver::setAwake(true);
      power.sleeping = false;
    }
  }
  const auto voice = VoiceAssistant::status();
  if (aiPage) {
    if (held || VoiceAssistant::busy()) idle = false;
    else if (!idle) { idle = true; idleAt = now; }
    else if (now - idleAt >= 5000) {
      aiPage = false;
      power.touch(now);
    }
  }
  const bool sleep = !aiPage && power.shouldSleep(now, settings.screenTimeout);
  if (sleep) {
    power.sleeping = true;
    DisplayDriver::setAwake(false);
  }
  if (!DisplayDriver::ready() || (power.sleeping && !aiPage)) return;
  static uint32_t lastDraw = 0;
  static bool wasAi = false;
  if (!power.sleeping && wasAi == aiPage && now - lastDraw < (aiPage ? 100 : 500)) return;
  draw(voice);
  if (power.sleeping) {
    power.sleeping = false;
    DisplayDriver::setAwake(true);
  }
  lastDraw = now;
  wasAi = aiPage;
}
