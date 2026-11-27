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
#include "network/control.h"
#include "network/network.h"
#include "network/ota.h"
#include "network/wifi.h"
#include "voice/assistant.h"
#include "voice/wake.h"
#include "voice/audio_format.h"
#include "voice/captions.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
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
enum class Page { Clock, Environment, Connection, Device };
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
uint32_t lastInputMs = 0;
bool refreshBootLight = false;
bool bootPage = false;
bool sensorBootReady = false, networkBootReady = false;
char *caption = nullptr;
char *lastReply = nullptr;
char notice[48] = {};
uint32_t noticeAt = 0;
unsigned replyProgress = 0;
bool transcriptShown = false;
constexpr unsigned PageCount = 4;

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

void startVoice(uint32_t now, VoiceAssistant::Trigger trigger) {
  VoiceWake::pause();
  bootPage = false;
  aiPage = true;
  reviewing = showingError = advanceReply = false;
  replyProgress = 0;
  transcriptShown = false;
  VoiceAssistant::start(NetworkServices::connected(), trigger);
  setScreenAwake(true, now);
  startedRecording = trigger == VoiceAssistant::Trigger::Hold &&
                     VoiceAssistant::status().stage == VoiceStage::Recording;
  redraw = true;
}

void input(uint32_t now, const VoiceStatus &voice) {
  if (!inputReady) return;
  using Event = Button::Event;
  const auto screenEvent = screenButton.update(gpio_get_level(screenPin) == 0, now);
  if (screenEvent != Event::None) lastInputMs = now;
  if (!consumeWake(screenEvent, screenWakePress, now)) {
    if (screenEvent == Event::Held) setScreenAwake(false, now);
    if (screenEvent == Event::ClickReleased && !aiPage) {
      page = static_cast<Page>((static_cast<unsigned>(page) + 1) % PageCount);
      bootPage = false;
      redraw = true;
    }
  }

  const auto event = aiButton.update(gpio_get_level(aiPin) == 0, now);
  if (event != Event::None) lastInputMs = now;
  if (event == Event::Pressed) startedRecording = false;
  if (consumeWake(event, aiWakePress, now)) return;
  if (event == Event::Held && !VoiceAssistant::busy() && !OtaUpdater::busy()) {
    startVoice(now, VoiceAssistant::Trigger::Hold);
  } else if (event == Event::HoldReleased && startedRecording) {
    VoiceAssistant::finish();
  } else if (event == Event::ClickReleased) {
    if (!aiPage && page == Page::Device && !OtaUpdater::busy()) {
      const auto ota = OtaUpdater::status();
      const bool install = ota.candidate[0] != 0;
      if ((install ? OtaUpdater::installNow() : OtaUpdater::checkNow())) {
        snprintf(notice, sizeof(notice), "%s", install ? "正在安装新版本" : "正在检查更新");
        noticeAt = now;
        redraw = true;
      }
    } else if (reviewing) {
      advanceReply = DisplayDriver::hasTftUi();
    } else if (voice.stage == VoiceStage::Recording) {
      VoiceAssistant::finish();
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

const char *voiceError(const VoiceStatus &voice) {
  if (voice.stage == VoiceStage::Disabled) return "语音助手已关闭";
  if (voice.stage == VoiceStage::Unconfigured) return "请先配置语音网关";
  if (!NetworkServices::connected()) return "Wi-Fi 未连接";
  if (!settings.soundEnabled) return "扬声器已静音";
  if (!strcmp(voice.message, "NO_SPEECH")) return "没有听到说话";
  if (!strcmp(voice.message, "TOO SHORT")) return "录音时间太短";
  if (!strcmp(voice.message, "PLAYBACK FAILED")) return "语音播放失败";
  return "语音网关暂不可用";
}

void drawTft(TftUi::View &view, const VoiceStatus &voice, uint32_t now) {
  view.setLightTheme(settings.tftLightTheme);
  using TftUi::Stage;
  using VoiceCaptions::Field;
  const auto wifi = NetworkServices::wifi();
  const bool aiReady = wifi.connected && voice.stage == VoiceStage::Ready;
  const TftUi::Status status{aiReady, !settings.soundEnabled, wifi.connected ? wifi.signalBars : 0, VoiceWake::listening()};
  const auto ota = OtaUpdater::status();
  if (ota.busy || page == Page::Device) {
    char stageText[40] = {};
    if (!strcmp(ota.stage, "downloading"))
      snprintf(stageText, sizeof(stageText), "正在下载固件 %u%%", static_cast<unsigned>(ota.progress));
    else if (!strcmp(ota.stage, "waiting"))
      snprintf(stageText, sizeof(stageText), "等待语音结束");
    else if (!strcmp(ota.stage, "writing"))
      snprintf(stageText, sizeof(stageText), "正在写入固件 %u%%", static_cast<unsigned>(ota.progress));
    else if (!strcmp(ota.stage, "checking"))
      snprintf(stageText, sizeof(stageText), "正在检查更新");
    else if (!strcmp(ota.stage, "verifying"))
      snprintf(stageText, sizeof(stageText), "正在校验固件");
    else if (!strcmp(ota.stage, "reboot"))
      snprintf(stageText, sizeof(stageText), "即将重启");
    else if (!strcmp(ota.stage, "failed"))
      snprintf(stageText, sizeof(stageText), "更新失败");
    TftUi::Firmware firmware{};
    firmware.version = ota.version;
    firmware.partition = ota.partition;
    firmware.check = ota.lastCheck;
    firmware.result = ota.result;
    firmware.candidate = ota.candidate;
    firmware.skipVersion = ota.badVersion;
    firmware.stage = stageText;
    firmware.pendingVerify = ota.pendingVerify;
    firmware.busy = ota.busy;
    firmware.progress = ota.progress;
    firmware.hint = ota.candidate[0] ? "短按 AI 键安装新版本" : "短按 AI 键检查更新";
    view.device(firmware, status);
  } else if (bootPage) {
    view.boot(sensorBootReady ? "传感器已就绪" : "传感器初始化失败",
              networkBootReady ? "网络已就绪" : "网络初始化失败");
  } else if (reviewing) {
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
      char date[48] = {};
      if (clock.valid) {
        static const char *const Days[] = {"日", "一", "二", "三", "四", "五", "六"};
        const time_t current = ::time(nullptr);
        struct tm local{};
        if (localtime_r(&current, &local))
          snprintf(date, sizeof(date), "%d月%d日 周%s", local.tm_mon + 1, local.tm_mday,
                   Days[local.tm_wday]);
      }
      view.clock(clock.time, date, reading, status);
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
    const auto &palette = UiTheme::forLightMode(settings.tftLightTheme);
    RgbLight::setRgb(settings.lightEnabled, showingError ? palette.warning : palette.accent,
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
  lastInputMs = uptime_ms();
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
  if (previous.tftLightTheme != settings.tftLightTheme) redraw = true;
  if (previous.screenTimeout != settings.screenTimeout) {
    power.touch(now);
    if (power.sleeping) setScreenAwake(true, now);
  }
  captureNotice(previous, now);
  const bool wakeEnabled = settings.wakeWord && settings.voiceEnabled && settings.gatewayProtocol == 1;
  const bool wakeAllowed = wakeEnabled && settings.soundEnabled && NetworkServices::connected() &&
                           VoiceAssistant::autoEndReady() && !VoiceAssistant::busy() && !OtaUpdater::busy();
  if (VoiceWake::update(wakeEnabled, wakeAllowed, settings.wakeSensitive))
    startVoice(now, VoiceAssistant::Trigger::Wake);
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
  // Reapply the current output once after startup.
  const bool refresh = refreshBootLight && now - bootStarted >= 1800;
  if (refresh) refreshBootLight = false;
  followVoiceLight(refresh);

  // Automatic installation requires idle time: no conversation, no
  // button input for two minutes, and no notice on the screen.
  const auto ota = OtaUpdater::status();
  const bool otaBusy = ota.busy;
  OtaUpdater::setSchedule(settings.autoUpdate, Settings::OTA_CHECK_INTERVAL_MS[settings.otaCheckInterval]);
  const bool idle = !talking && !otaBusy && !aiPage && !bootPage && !reviewing && !showingError &&
                    now - lastInputMs >= 120000;
  OtaUpdater::setActivity(idle, talking);
  static OtaStatus lastOta;
  if (ota.busy != lastOta.busy || ota.progress != lastOta.progress ||
      strcmp(ota.stage, lastOta.stage) || strcmp(ota.result, lastOta.result) ||
      strcmp(ota.candidate, lastOta.candidate) || strcmp(ota.lastCheck, lastOta.lastCheck))
    redraw = true;
  lastOta = ota;

  if (talking || otaBusy) power.touch(now);
  const bool normalDisplay = DisplayDriver::hasTftUi();
  if (normalDisplay && !power.sleeping && !talking && !otaBusy && !aiPage && !bootPage &&
      !screenButton.active() && !aiButton.active()) {
    if (power.shouldSleep(now, settings.screenTimeout)) setScreenAwake(false, now);
    else setDimmed(power.shouldSleep(now + DimMs, settings.screenTimeout));
  }

  if (!normalDisplay || power.sleeping) return;
  static uint32_t lastDraw = 0;
  static bool wasAi = false;
  const uint32_t drawInterval = (aiPage || otaBusy) ? 40 : 500;
  if (!redraw && wasAi == aiPage &&
      (bootPage || now - lastDraw < drawInterval)) return;
  auto *view = DisplayDriver::lockTftUi();
  if (!view) return;
  drawTft(*view, voice, now);
  DisplayDriver::unlockTftUi();
  redraw = false;
  lastDraw = now;
  wasAi = aiPage;
}
