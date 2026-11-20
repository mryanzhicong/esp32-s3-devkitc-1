#include "diagnostics/logging.h"
#include "app/controller.h"
#include "app/button.h"
#include "app/power.h"
#include "audio/microphone.h"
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
#include "voice/audio_format.h"
#include "voice/captions.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "qrcode.h"
#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace {
constexpr auto screenPin = static_cast<gpio_num_t>(BoardPins::SCREEN_BUTTON);
constexpr auto aiPin = static_cast<gpio_num_t>(BoardPins::AI_BUTTON);
constexpr uint32_t RetainMs = 6500;
constexpr uint32_t DimMs = 5000;
enum class Page { Clock, Environment, Connection };
Settings::Values settings;
ScreenPower power;
Button screenButton, aiButton;
Page page = Page::Clock;
bool inputReady = false;
bool redraw = true;
bool aiPage = false;
bool startedRecording = false;
bool screenWakePress = false, aiWakePress = false;
bool dimmed = false;
bool reviewing = false, advanceReply = false;
bool showingError = false;
uint32_t holdStarted = 0;
uint32_t bootStarted = 0;
bool refreshBootLight = false;
bool bootPage = false;
bool sensorBootReady = false, networkBootReady = false;
char *caption = nullptr;
char *lastReply = nullptr;
char notice[48] = {};
uint32_t noticeAt = 0;
unsigned replyProgress = 0;
bool transcriptShown = false;

void setDimmed(bool dim) {
  dimmed = dim;
  DisplayDriver::setDimmed(dim);
}

void setScreenAwake(bool awake, uint32_t now) {
  power.sleeping = !awake;
  setDimmed(false);
  DisplayDriver::setAwake(awake);
  if (awake) {
    power.touch(now);
    redraw = true;
  }
}

void reviewReply(uint32_t now, bool refresh) {
  if (refresh && lastReply) {
    using VoiceCaptions::Field;
    if (caption && VoiceCaptions::copy(Field::Reply, caption, VoiceCaptions::Capacity))
      memcpy(lastReply, caption, strlen(caption) + 1);
    else
      lastReply[0] = 0;
  }
  reviewing = true;
  aiPage = true;
  showingError = false;
  holdStarted = now;
}

bool consumeWake(Button::Event event, bool &wakePress, uint32_t now) {
  if (event == Button::Event::None) return true;
  power.touch(now);
  if (event == Button::Event::Pressed) {
    wakePress = power.sleeping || dimmed;
    if (wakePress) setScreenAwake(true, now);
    return true;
  }
  return wakePress || power.sleeping;
}

void input(uint32_t now, const VoiceStatus &voice) {
  if (!inputReady) return;
  using Event = Button::Event;
  const auto screenEvent = screenButton.update(gpio_get_level(screenPin) == 0, now);
  if (!consumeWake(screenEvent, screenWakePress, now)) {
    if (screenEvent == Event::Held) setScreenAwake(false, now);
    if (screenEvent == Event::ClickReleased && !aiPage) {
      page = static_cast<Page>((static_cast<unsigned>(page) + 1) % 3);
      bootPage = false;
      redraw = true;
    }
  }

  const auto event = aiButton.update(gpio_get_level(aiPin) == 0, now);
  if (event == Event::Pressed) startedRecording = false;
  if (consumeWake(event, aiWakePress, now)) return;
  if (event == Event::Held && !VoiceAssistant::busy()) {
    bootPage = false;
    aiPage = true;
    reviewing = showingError = advanceReply = false;
    replyProgress = 0;
    transcriptShown = false;
    VoiceAssistant::start(NetworkServices::connected());
    startedRecording = VoiceAssistant::status().stage == VoiceStage::Recording;
    redraw = true;
  } else if (event == Event::HoldReleased && startedRecording) {
    VoiceAssistant::finish();
  } else if (event == Event::ClickReleased) {
    if (reviewing) {
      advanceReply = true;
    } else if (voice.stage != VoiceStage::Cancelling && VoiceAssistant::cancel()) {
      if (voice.stage == VoiceStage::Playing) {
        reviewReply(now, true);
      } else {
        aiPage = showingError = false;
      }
    } else if (!aiPage && !VoiceAssistant::busy() && lastReply && *lastReply) {
      reviewReply(now, false);
    }
    redraw = true;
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

void hotspotPayload(char *payload, size_t size) {
  const char *password = WifiManager::hotspotPassword();
  *payload = 0;
  if (!password || !*password) return;
  const int prefixLength = snprintf(payload, size, "WIFI:T:WPA;S:%s;P:", WifiManager::HOTSPOT_NAME);
  char *out = payload + prefixLength;
  for (const char *c = password; *c; ++c) {
    if (strchr("\\;,:\"", *c)) *out++ = '\\';
    *out++ = *c;
  }
  strcpy(out, ";;");
}

constexpr size_t QrPayloadSize = sizeof("WIFI:T:WPA;S:;P:;;") +
                                 sizeof(WifiManager::HOTSPOT_NAME) - 1 + 2 * 63;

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
    char payload[QrPayloadSize];
    hotspotPayload(payload, sizeof payload);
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

const char *voiceError(const VoiceStatus &voice) {
  if (voice.stage == VoiceStage::Disabled) return "语音助手已关闭";
  if (voice.stage == VoiceStage::Unconfigured) return "请先配置语音网关";
  if (!NetworkServices::connected()) return "Wi-Fi 未连接";
  if (!settings.soundEnabled) return "扬声器已静音";
  if (!strcmp(voice.message, "TOO SHORT")) return "录音时间太短";
  if (!strcmp(voice.message, "PLAYBACK FAILED")) return "语音播放失败";
  return "语音网关暂不可用";
}

void drawTft(TftUi::View &view, const VoiceStatus &voice, uint32_t now) {
  using TftUi::Stage;
  using VoiceCaptions::Field;
  if (bootPage) {
    view.boot(sensorBootReady ? "传感器已就绪" : "传感器初始化失败",
              networkBootReady ? "网络已就绪" : "网络初始化失败");
    return;
  }
  if (reviewing) {
    view.conversation({Stage::Done, 0, 0, 100, now - holdStarted, lastReply ? lastReply : ""});
    if (advanceReply && view.nextReplyPage()) holdStarted = now;
    advanceReply = false;
  } else if (showingError) {
    view.conversation({Stage::Error, 0, 0, 0, now - holdStarted, voiceError(voice)});
  } else if (aiPage) {
    const auto elapsed = now - voice.stageStartedMs;
    if (voice.stage == VoiceStage::Recording) {
      const auto level = Microphone::status().level;
      const unsigned remaining = 100 - std::min<unsigned>(elapsed, VoiceFormat::MAX_RECORD_MS) *
                                         100 / VoiceFormat::MAX_RECORD_MS;
      view.conversation({Stage::Listening, level, remaining, 0, elapsed, ""});
    } else if (voice.stage == VoiceStage::Playing) {
      // HTTP may deliver the transcript and the WAV together.
      if (!transcriptShown && elapsed < 700 &&
          VoiceCaptions::copy(Field::Transcript, caption, VoiceCaptions::Capacity)) {
        view.conversation({Stage::Thinking, 0, 0, 0, elapsed, caption});
      } else {
        const unsigned characters = VoiceCaptions::copy(Field::Reply, caption, VoiceCaptions::Capacity);
        // Streaming WS has a definitive duration only after audio_end.
        const unsigned timed = voice.playbackDurationKnown ? voice.playbackPercent :
            characters ? std::min(100ULL, voice.playedMs * 45ULL / (100ULL * characters)) : 0;
        replyProgress = std::max(replyProgress, timed);
        view.conversation({Stage::Replying, voice.speakerLevel, 0, replyProgress, elapsed,
                           caption ? caption : ""});
      }
    } else {
      transcriptShown |= VoiceCaptions::copy(Field::Transcript, caption, VoiceCaptions::Capacity) != 0;
      view.conversation({Stage::Thinking, 0, 0, 0, elapsed, caption ? caption : ""});
    }
  } else {
    const auto wifi = NetworkServices::wifi();
    const bool aiReady = wifi.connected && voice.stage == VoiceStage::Ready;
    const TftUi::Status status{aiReady, !settings.soundEnabled, wifi.connected ? wifi.signalBars : 0};
    const auto indoor = Sensors::reading();
    const float temp = indoor.valid ? indoor.temperature : NAN;
    const float humidity = indoor.valid ? indoor.humidity : NAN;
    const TftUi::Reading reading{
        temp, humidity,
        temp < AppSettings::COMFORT_TEMP_MIN_C ? "偏冷" :
            temp > AppSettings::COMFORT_TEMP_MAX_C ? "偏热" : "舒适",
        humidity < AppSettings::COMFORT_HUMIDITY_MIN ? "偏干" :
            humidity > AppSettings::COMFORT_HUMIDITY_MAX ? "偏湿" : "舒适"};
    if (page == Page::Clock) {
      const auto clock = NetworkServices::clock();
      char time[6], date[48] = {};
      snprintf(time, sizeof(time), "%.5s", clock.time);
      if (clock.valid) {
        static const char *const Days[] = {"日", "一", "二", "三", "四", "五", "六"};
        const time_t current = ::time(nullptr);
        struct tm local{};
        if (localtime_r(&current, &local))
          snprintf(date, sizeof(date), "%d月%d日 周%s", local.tm_mon + 1, local.tm_mday,
                   Days[local.tm_wday]);
      }
      view.clock(time, date, reading, status);
    } else if (page == Page::Environment) {
      view.environment(reading, status);
    } else {
      char payload[QrPayloadSize], address[32];
      hotspotPayload(payload, sizeof(payload));
      snprintf(address, sizeof(address), "http://%s", WifiManager::hotspotAddress());
      view.connection(WifiManager::HOTSPOT_NAME, address, payload,
                      wifi.connected ? "路由器 Wi-Fi 已连接" : "路由器 Wi-Fi 未连接", status);
    }
  }
  if (*notice) {
    if (now - noticeAt < 1500) view.toast(notice);
    *notice = 0;
  }
}

void captureNotice(const Settings::Values &previous, uint32_t now) {
  if (previous.volume != settings.volume)
    snprintf(notice, sizeof(notice), "音量 %u%%", static_cast<unsigned>(settings.volume));
  else if (previous.screenBrightness != settings.screenBrightness)
    snprintf(notice, sizeof(notice), "亮度 %u%%", static_cast<unsigned>(settings.screenBrightness));
  else if (previous.soundEnabled != settings.soundEnabled)
    snprintf(notice, sizeof(notice), "%s", settings.soundEnabled ? "静音已关闭" : "静音已开启");
  else if (previous.voiceEnabled != settings.voiceEnabled)
    snprintf(notice, sizeof(notice), "%s", settings.voiceEnabled ? "语音助手已开启" : "语音助手已关闭");
  else return;
  noticeAt = now;
  redraw = true;
}

void followVoiceLight(bool refresh) {
  static bool following = false;
  const bool follow = settings.lightFollowsVoice && aiPage;
  if (refresh) RgbLight::invalidateOutputCache();
  if (follow) {
    RgbLight::setRgb(settings.lightEnabled, showingError ? UiTheme::Warning : UiTheme::Accent,
                    settings.lightBrightness);
  } else if (following || refresh) {
    RgbLight::set(settings.lightEnabled, settings.lightColor, settings.lightBrightness);
  }
  following = follow;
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
  if (DisplayDriver::hasTftUi()) {
    caption = static_cast<char *>(heap_caps_calloc(2, VoiceCaptions::Capacity,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (caption) lastReply = caption + VoiceCaptions::Capacity;
  }
  const bool rgbReady = RgbLight::begin();
  refreshBootLight = rgbReady;
  const bool light = rgbReady &&
      RgbLight::set(settings.lightEnabled, settings.lightColor, settings.lightBrightness);
  AudioOutput::setEnabled(settings.soundEnabled);
  AudioOutput::setVolume(settings.volume);
  power.touch(uptime_ms());
  return {display, inputReady, light};
}
void AppController::finishBoot(bool sensorReady, bool networkReady) {
  char first[1][33]{};
  if (!WifiManager::savedNetworks(first, 1)) page = Page::Connection;
  sensorBootReady = sensorReady;
  networkBootReady = networkReady;
  bootPage = DisplayDriver::hasTftUi();
  bootStarted = uptime_ms();
  redraw = true;
}
bool AppController::voiceEnabled() { return settings.voiceEnabled; }
uint8_t AppController::gatewayProtocol() { return settings.gatewayProtocol; }

void AppController::update() {
  const auto now = uptime_ms();
  input(now, VoiceAssistant::status());
  const auto previous = settings;
  Control::update(settings);
  if (previous.screenTimeout != settings.screenTimeout) {
    power.touch(now);
    if (power.sleeping) setScreenAwake(true, now);
  }
  captureNotice(previous, now);
  const auto voice = VoiceAssistant::status();
  const bool talking = VoiceAssistant::busy();
  if (bootPage && now - bootStarted >= 1800) {
    bootPage = false;
    redraw = true;
  }
  if (aiPage && !reviewing && !showingError) {
    if (voice.stage == VoiceStage::Done) {
      reviewReply(now, true);
      redraw = true;
    } else if (voice.stage == VoiceStage::Error || voice.stage == VoiceStage::Disabled ||
               voice.stage == VoiceStage::Unconfigured || (!talking && voice.stage == VoiceStage::Ready)) {
      showingError = true;
      holdStarted = now;
      redraw = true;
    }
  }
  if ((reviewing || showingError) && !advanceReply && now - holdStarted >= RetainMs) {
    aiPage = reviewing = showingError = false;
    page = Page::Clock;
    redraw = true;
  }
  // Reapply the current output once after startup, including on the ASCII UI.
  const bool refresh = refreshBootLight && now - bootStarted >= 1800;
  if (refresh) refreshBootLight = false;
  followVoiceLight(refresh);
  if (talking) power.touch(now);
  if (!power.sleeping && !talking && !aiPage && !bootPage &&
      !screenButton.active() && !aiButton.active()) {
    if (power.shouldSleep(now, settings.screenTimeout)) setScreenAwake(false, now);
    else setDimmed(power.shouldSleep(now + DimMs, settings.screenTimeout));
  }

  if (!DisplayDriver::ready() || power.sleeping) return;
  static uint32_t lastDraw = 0;
  static bool wasAi = false;
  const uint32_t drawInterval = !aiPage ? 500 : DisplayDriver::hasTftUi() ? 40 : 100;
  if (!redraw && wasAi == aiPage &&
      (bootPage || now - lastDraw < drawInterval)) return;
  if (DisplayDriver::hasTftUi()) {
    auto *view = DisplayDriver::lockTftUi();
    if (!view) return;
    drawTft(*view, voice, now);
    DisplayDriver::unlockTftUi();
  } else {
    draw(voice);
    if (advanceReply) advanceReply = false;
  }
  redraw = false;
  lastDraw = now;
  wasAi = aiPage;
}
