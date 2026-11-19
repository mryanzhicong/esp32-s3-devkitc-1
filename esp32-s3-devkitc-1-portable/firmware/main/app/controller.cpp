#include "diagnostics/logging.h"
#include "app/controller.h"
#include "app/button.h"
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
constexpr auto screenPin = static_cast<gpio_num_t>(BoardPins::SCREEN_BUTTON);
constexpr auto aiPin = static_cast<gpio_num_t>(BoardPins::AI_BUTTON);
Settings::Values settings;
ScreenPower power;
Button screenButton, aiButton;
bool inputReady = false;
bool redraw = true;
bool aiPage = false;
uint32_t idleAt = 0;
bool idle = false;
bool startedRecording = false;

void setScreenAwake(bool awake, uint32_t now) {
  power.sleeping = !awake;
  DisplayDriver::setAwake(awake);
  if (awake) {
    power.touch(now);
    redraw = true;
  }
}

void input(uint32_t now) {
  if (!inputReady) return;
  if (screenButton.update(gpio_get_level(screenPin) == 0, now) == Button::Event::Pressed)
    setScreenAwake(power.sleeping, now);

  switch (aiButton.update(gpio_get_level(aiPin) == 0, now)) {
    case Button::Event::Pressed:
      startedRecording = false;
      break;
    case Button::Event::Held:
      aiPage = true;
      idle = false;
      setScreenAwake(true, now);
      if (!VoiceAssistant::busy()) {
        VoiceAssistant::start(NetworkServices::connected());
        startedRecording = VoiceAssistant::status().stage == VoiceStage::Recording;
      }
      break;
    case Button::Event::ClickReleased:
      if (VoiceAssistant::status().stage == VoiceStage::Playing)
        VoiceAssistant::cancel();
      break;
    case Button::Event::HoldReleased:
      if (startedRecording) VoiceAssistant::finish();
      break;
    case Button::Event::None:
      break;
  }
}

constexpr int qrArea = 120;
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
  const int left = (AppSettings::DISPLAY_WIDTH - size) / 2;
  const int top = 114 + (qrArea - size) / 2;
  canvas.fillRect(left, top, size, size, 0xffff);
  for (int y = 0; y < qrSize; ++y)
    for (int x = 0; x < qrSize; ++x)
      if (qrModules[y][x])
        canvas.fillRect(left + (x + 4) * scale, top + (y + 4) * scale, scale, scale, 0);
}

void drawWifiStatus(GFXcanvas16 &canvas) {
  const auto wifi = NetworkServices::wifi();
  constexpr int speedCenterX = AppSettings::DISPLAY_WIDTH - 51;
  constexpr int iconX = AppSettings::DISPLAY_WIDTH - 18, iconY = 13;
  constexpr uint16_t active = UiTheme::rgb(223, 239, 241);
  constexpr uint16_t inactive = UiTheme::rgb(76, 101, 108);
  char speed[16] = "--";
  const bool megabytes = wifi.bytesPerSecond >= 1024UL * 1024;
  if (wifi.speedAvailable) {
    const unsigned divisor = megabytes ? 1024UL * 1024 : 1024;
    const unsigned tenths = static_cast<uint64_t>(wifi.bytesPerSecond) * 10 / divisor;
    snprintf(speed, sizeof(speed), "%u.%u", tenths / 10, tenths % 10);
  }
  canvas.setTextSize(1);
  canvas.setTextColor(active);
  canvas.setCursor(speedCenterX - static_cast<int>(strlen(speed)) * 3, 2);
  canvas.print(speed);
  canvas.setCursor(speedCenterX - 9, 10);
  canvas.print(megabytes ? "M/s" : "K/s");

  canvas.drawPixel(iconX, iconY, wifi.signalBars >= 1 ? active : inactive);
  constexpr int radii[]{3, 6, 9};
  for (int i = 0; i < 3; ++i) {
    const uint16_t color = wifi.signalBars >= i + 2 ? active : inactive;
    for (float angle = 210.0f; angle <= 330.0f; angle += 0.7f) {
      const float radians = angle * (3.14159265f / 180.0f);
      canvas.drawPixel(iconX + lroundf(cosf(radians) * radii[i]),
                       iconY + lroundf(sinf(radians) * radii[i]), color);
    }
  }
  if (!wifi.connected) canvas.drawLine(iconX - 8, iconY - 9, iconX + 8, iconY + 1, active);
}

void drawIndoorScale(GFXcanvas16 &canvas, int top, const char *title, const char *value,
                     bool valid, float fraction, uint16_t accent, int minimum, int majorStep) {
  constexpr int left = 14, width = AppSettings::DISPLAY_WIDTH - 2 * left;
  constexpr uint16_t text = UiTheme::rgb(231, 246, 248);
  constexpr uint16_t muted = UiTheme::rgb(157, 188, 197);
  const int track = top + 18;
  canvas.setTextSize(2);
  canvas.setTextColor(muted);
  canvas.setCursor(left, top);
  canvas.print(title);
  canvas.setTextColor(text);
  canvas.setCursor(left + width - static_cast<int>(strlen(value)) * 12, top);
  canvas.print(value);
  canvas.fillRoundRect(left, track, width, 5, 1, UiTheme::rgb(27, 55, 72));
  if (valid) {
    const int filled = lroundf(clamp_value(fraction, 0.0f, 1.0f) * width);
    if (filled) canvas.fillRoundRect(left, track, filled, 5, 1, accent);
    canvas.drawFastVLine(left + clamp_value(filled, 1, width - 2), track - 1, 7, text);
  }
  for (int tick = 0; tick <= 25; ++tick)
    canvas.drawFastVLine(left + lroundf(tick * width / 25.0f), track + 6,
                         tick % 5 == 0 ? 3 : 1, muted);
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  for (int tick = 0; tick <= 5; ++tick) {
    char label[8];
    snprintf(label, sizeof(label), "%d", minimum + tick * majorStep);
    const int x = left + lroundf(tick * width / 5.0f);
    canvas.setCursor(x - static_cast<int>(strlen(label)) * 3, track + 11);
    canvas.print(label);
  }
}

void draw(const VoiceStatus &voice) {
  auto &canvas = DisplayDriver::canvas();
  canvas.fillScreen(aiPage ? 0 : UiTheme::rgb(7, 19, 28));
  canvas.setTextColor(0xffff);
  char line[28];
  if (aiPage) {
    VoicePage::draw(canvas, uptime_ms(), voice);
  } else {
    const auto clock = NetworkServices::clock();
    const auto indoor = Sensors::reading();
    canvas.setTextSize(1);
    canvas.setTextColor(UiTheme::rgb(223, 239, 241));
    canvas.setCursor(14, 6);
    canvas.print(clock.valid ? clock.time : "--:--:--");
    if (indoor.valid) snprintf(line, sizeof(line), "%.1f C", indoor.temperature);
    else snprintf(line, sizeof(line), "--.- C");
    drawIndoorScale(canvas, 26, "TEMP", line, indoor.valid, (indoor.temperature + 10.0f) / 50.0f,
                    UiTheme::rgb(240, 165, 104), -10, 10);
    if (indoor.valid) snprintf(line, sizeof(line), "%.1f%%", indoor.humidity);
    else snprintf(line, sizeof(line), "--.-%%");
    drawIndoorScale(canvas, 70, "RH", line, indoor.valid, indoor.humidity / 100.0f,
                    UiTheme::rgb(99, 212, 220), 0, 20);
    drawWifiStatus(canvas);
    drawHotspotQr(canvas);
  }
  DisplayDriver::present();
}
}

AppController::InitializationStatus AppController::begin() {
  settings = Settings::load();
  gpio_config_t config{};
  config.pin_bit_mask = (1ULL << screenPin) | (1ULL << aiPin);
  config.mode = GPIO_MODE_INPUT;
  config.pull_up_en = GPIO_PULLUP_ENABLE;
  inputReady = gpio_config(&config) == ESP_OK;
  const bool display = DisplayDriver::begin();
  if (display) {
    DisplayDriver::setRotation(settings.screenRotated);
    DisplayDriver::setBrightness(settings.screenBrightness);
  }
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
    if (power.sleeping) setScreenAwake(true, now);
  }
  const auto voice = VoiceAssistant::status();
  if (aiPage) {
    if (aiButton.active() || VoiceAssistant::busy()) idle = false;
    else if (!idle) { idle = true; idleAt = now; }
    else if (now - idleAt >= 5000) {
      aiPage = false;
      power.touch(now);
    }
  }
  if (!aiPage && !screenButton.active() && !aiButton.active() &&
      power.shouldSleep(now, settings.screenTimeout))
    setScreenAwake(false, now);

  if (!DisplayDriver::ready() || power.sleeping) return;
  static uint32_t lastDraw = 0;
  static bool wasAi = false;
  if (!redraw && wasAi == aiPage && now - lastDraw < (aiPage ? 100 : 500)) return;
  draw(voice);
  redraw = false;
  lastDraw = now;
  wasAi = aiPage;
}
