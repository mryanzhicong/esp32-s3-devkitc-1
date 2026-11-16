#include "diagnostics/logging.h"
#include "app/controller.h"
#include "app/power.h"
#include "app/settings.h"
#include "input/encoder.h"
#include "core/helpers.h"
#include "board/board_config.h"
#include "core/config.h"
#include "devices/sht41.h"
#include "network/network.h"
#include "network/wifi.h"
#include "display/display.h"
#include "audio/speaker.h"
#include "diagnostics/device_logs.h"
#include "audio/microphone.h"
#include "devices/rgb_light.h"
#include "voice/assistant.h"
#include "diagnostics/resources.h"
#include <stdio.h>
#include <string.h>

namespace {
using namespace Encoder;
using namespace Settings;
using DisplayUI::Page;
template <typename T, typename L, typename H>
T constrain(T value, L low, H high) { return clamp_value(value, low, high); }
constexpr int PAGE_COUNT = 6;
constexpr uint8_t HOME_PAGE = 0;
constexpr uint8_t AI_PAGE = 1;
constexpr uint8_t DEVICE_PAGE = 4;
constexpr uint8_t SETTINGS_PAGE = 5;
constexpr uint8_t MENU_COUNT = 13;
constexpr uint16_t MENU_SCROLL_MAX = 328;
constexpr uint8_t MENU_SCROLL_STEP = 12;
const char *const PAGE_NAMES[PAGE_COUNT] = {
    "home", "ai", "indoor", "weather", "status", "settings"};
enum View : uint8_t {
  PAGES, DEVICE_SCROLL, DEVICE_SELECT, DEVICE_LOG, RESOURCE_TASKS, STORAGE_LIST, STORAGE_DETAIL, WIFI_MENU, MENU,
  EDIT_STYLE, EDIT_THEME, EDIT_VOLUME, EDIT_SCREEN_TIMEOUT,
  EDIT_LIGHT_COLOR, EDIT_LIGHT_BRIGHTNESS
};
Settings::Values preferences;
View view = PAGES;
uint8_t currentPage = 0;
uint8_t pendingStyle = 1;
uint8_t pendingTheme = 0;
uint8_t pendingVolume = 12;
uint8_t pendingScreenTimeout = SCREEN_TIMEOUT_OFF;
uint8_t pendingLightColor = 4;
uint8_t pendingLightBrightness = 13;
bool flashlightEnabled = false;
uint8_t menuSelection = 0;
uint16_t menuScrollOffset = 0;
bool pendingVoiceOff = false;
uint8_t deviceSelection = 0;
uint16_t deviceScrollOffset = 0;
uint8_t logOffset = 0;
uint32_t lastDrawAt = 0;
bool redraw = true;
ScreenPower power;


void applyLight(bool enabled, uint8_t color, uint8_t brightness) {
  if (flashlightEnabled) RgbLight::set(true, RgbLight::COLOR_COUNT - 1, 100);
  else RgbLight::set(enabled, color, brightness);
}

bool persist(Settings::Key key, uint8_t value) {
  if (Settings::save(key, value)) return true;
  ESP_LOGE(LogTags::Settings, "Save failed; previous setting retained");
  return false;
}
void saveIndoorStyle(uint8_t value) {
  if (value != preferences.indoorStyle && persist(Settings::Key::Style, value)) preferences.indoorStyle = value;
}
void saveTheme(uint8_t value) {
  if (value != preferences.theme && persist(Settings::Key::Theme, value)) preferences.theme = value;
}
void saveSoundEnabled(bool value) {
  if (persist(Settings::Key::SoundEnabled, value)) {
    preferences.soundEnabled = value; AudioOutput::setEnabled(value);
  }
}
void saveReverseKnob(bool value) {
  if (persist(Settings::Key::ReverseKnob, value)) preferences.reverseKnob = value;
}
void saveScreenRotation(bool value) {
  if (value == preferences.screenRotated || !DisplayUI::setRotation(value)) return;
  if (persist(Settings::Key::ScreenRotated, value)) preferences.screenRotated = value;
  else DisplayUI::setRotation(preferences.screenRotated);
}
void saveVolume(uint8_t value) {
  if (persist(Settings::Key::Volume, value)) preferences.volume = value;
  AudioOutput::setVolume(preferences.volume);
}
void saveScreenTimeout(uint8_t value) {
  if (value != preferences.screenTimeout && persist(Settings::Key::ScreenTimeout, value)) preferences.screenTimeout = value;
}
void saveLightEnabled(bool value) {
  if (persist(Settings::Key::LightEnabled, value)) preferences.lightEnabled = value;
  applyLight(preferences.lightEnabled, preferences.lightColor, preferences.lightBrightness);
}
void saveLightColor(uint8_t value) {
  if (persist(Settings::Key::LightColor, value)) preferences.lightColor = value;
  applyLight(preferences.lightEnabled, preferences.lightColor, preferences.lightBrightness);
}
void saveLightBrightness(uint8_t value) {
  if (persist(Settings::Key::LightBrightness, value)) preferences.lightBrightness = value;
  applyLight(preferences.lightEnabled, preferences.lightColor, preferences.lightBrightness);
}
void saveVoicePreference(bool value) {
  if (value && !WifiManager::isEnabled()) return;
  if (!persist(Settings::Key::VoiceEnabled, value ? 1 : 0)) return;
  preferences.voiceEnabled = value;
  redraw = true;
  if (value) {
    pendingVoiceOff = false;
    if (!VoiceAssistant::setEnabled(true)) {
      persist(Settings::Key::VoiceEnabled, 0);
      preferences.voiceEnabled = false;
    }
  } else {
    pendingVoiceOff = !VoiceAssistant::setEnabled(false);
  }
}

void moveMenu(int32_t steps) {
  constexpr int contentTop = 49;
  constexpr int contentBottom = 297;
  constexpr int rowHeight = 30;
  while (steps > 0) {
    if (menuSelection + 1 >= MENU_COUNT) break;
    const int nextBottom = DisplayUI::menuRowTop(menuSelection + 1) + rowHeight;
    if (nextBottom > contentBottom + menuScrollOffset)
      menuScrollOffset = constrain(static_cast<int32_t>(menuScrollOffset) +
                                   MENU_SCROLL_STEP, 0,
                                   static_cast<int32_t>(MENU_SCROLL_MAX));
    if (nextBottom <= contentBottom + menuScrollOffset) ++menuSelection;
    --steps;
  }
  while (steps < 0) {
    if (menuSelection == 0) break;
    const int previousTop = DisplayUI::menuRowTop(menuSelection - 1);
    if (previousTop < contentTop + menuScrollOffset)
      menuScrollOffset = constrain(static_cast<int32_t>(menuScrollOffset) -
                                   MENU_SCROLL_STEP, 0,
                                   static_cast<int32_t>(MENU_SCROLL_MAX));
    if (previousTop >= contentTop + menuScrollOffset) --menuSelection;
    ++steps;
  }
}

void handleInput(const Encoder::Event &event) {
  power.touch(uptime_ms());
  if (event.type == LONG_RELEASE) {
    VoiceAssistant::finish();
    redraw = true;
    return;
  }
  if (event.type == TURN) {
    if (view == PAGES && VoiceAssistant::busy()) return;
    const int32_t steps = preferences.reverseKnob ? -event.steps : event.steps;
    if (view == PAGES) {
      const int32_t nextPage = constrain(static_cast<int32_t>(currentPage) + steps,
                                         0, PAGE_COUNT - 1);
      if (nextPage == currentPage) return;
      // 离开或重新进入设备页时，从未滚动的第一页内容开始。
      if (currentPage == DEVICE_PAGE || nextPage == DEVICE_PAGE)
        deviceScrollOffset = 0;
      currentPage = nextPage;
      if (currentPage == HOME_PAGE || currentPage == SETTINGS_PAGE)
        ESP_LOGD(LogTags::Ui, "Page: %s", PAGE_NAMES[currentPage]);
      else
        ESP_LOGD(LogTags::Ui, "Page %02u/04: %s", currentPage,
               PAGE_NAMES[currentPage]);
    } else if (view == DEVICE_SCROLL) {
      deviceScrollOffset = constrain(static_cast<int32_t>(deviceScrollOffset) +
                                     steps * 12, 0, DisplayUI::deviceScrollLimit());
    } else if (view == DEVICE_SELECT) {
      constexpr int32_t count = static_cast<int32_t>(DisplayUI::DeviceCard::Count);
      deviceSelection = constrain(static_cast<int32_t>(deviceSelection) + steps,
                                  0, count - 1);
    } else if (view == DEVICE_LOG) {
      const uint8_t count = DeviceLogs::count(static_cast<DeviceKind>(deviceSelection - 2));
      logOffset = count ? constrain(static_cast<int32_t>(logOffset) + steps,
                                     0, static_cast<int32_t>(count - 1)) : 0;
    } else if (view == STORAGE_LIST) {
      const uint8_t count = ResourceMonitor::snapshot().storage.partitionCount;
      logOffset = count ? constrain(static_cast<int32_t>(logOffset) + steps, 0, count - 1) : 0;
    } else if (view == RESOURCE_TASKS) {
      const uint8_t count = ResourceMonitor::snapshot().allTaskCount;
      const int maximum = count > DisplayUI::RESOURCE_TASK_PAGE_ROWS
                              ? count - DisplayUI::RESOURCE_TASK_PAGE_ROWS : 0;
      logOffset = constrain(static_cast<int32_t>(logOffset) + steps, 0, maximum);
    } else if (view == WIFI_MENU) {
      WifiManager::move(steps);
    } else if (view == MENU) {
      moveMenu(steps);
    } else if (view == EDIT_LIGHT_COLOR) {
      pendingLightColor = (pendingLightColor +
          (steps % RgbLight::COLOR_COUNT) + RgbLight::COLOR_COUNT) %
          RgbLight::COLOR_COUNT;
      applyLight(preferences.lightEnabled, pendingLightColor, preferences.lightBrightness);
    } else if (view == EDIT_LIGHT_BRIGHTNESS) {
      pendingLightBrightness = constrain(
          static_cast<int32_t>(pendingLightBrightness) + steps, 0, 100);
      applyLight(preferences.lightEnabled, preferences.lightColor, pendingLightBrightness);
    } else if (view == EDIT_STYLE) {
      pendingStyle = (pendingStyle + (steps % STYLE_COUNT) + STYLE_COUNT)
                     % STYLE_COUNT;
    } else if (view == EDIT_THEME) {
      pendingTheme = (pendingTheme + (steps % THEME_COUNT) + THEME_COUNT)
                     % THEME_COUNT;
    } else if (view == EDIT_VOLUME) {
      pendingVolume = constrain(static_cast<int32_t>(pendingVolume) + steps * 2,
                                0, 100);
    } else if (view == EDIT_SCREEN_TIMEOUT) {
      pendingScreenTimeout =
          (pendingScreenTimeout + (steps % SCREEN_TIMEOUT_COUNT) +
           SCREEN_TIMEOUT_COUNT) % SCREEN_TIMEOUT_COUNT;
    }
  } else if (event.type == SHORT_CLICK || event.type == DOUBLE_CLICK) {
    if (view == PAGES) {
      if (currentPage == HOME_PAGE && event.type == DOUBLE_CLICK) {
        flashlightEnabled = !flashlightEnabled;
        applyLight(preferences.lightEnabled, preferences.lightColor, preferences.lightBrightness);
        ESP_LOGD(LogTags::Light, "Flashlight %s", flashlightEnabled ? "ON" : "OFF");
      } else if (currentPage == DEVICE_PAGE) {
        view = DEVICE_SCROLL;
      } else if (currentPage == SETTINGS_PAGE) {
        view = MENU;
        menuSelection = 0;
        menuScrollOffset = 0;
      } else if (currentPage == AI_PAGE) {
        if (VoiceAssistant::status().stage == VoiceStage::Playing)
          VoiceAssistant::cancel();
      } else return;
    } else if (view == DEVICE_SCROLL) {
      view = PAGES;
    } else if (view == DEVICE_SELECT) {
      view = deviceSelection == static_cast<uint8_t>(DisplayUI::DeviceCard::Resources)
                 ? RESOURCE_TASKS
                 : deviceSelection == static_cast<uint8_t>(DisplayUI::DeviceCard::Storage)
                     ? STORAGE_LIST : DEVICE_LOG;
      logOffset = 0;
    } else if (view == STORAGE_LIST) {
      if (ResourceMonitor::snapshot().storage.partitionCount) view = STORAGE_DETAIL;
    } else if (view == STORAGE_DETAIL) {
      view = STORAGE_LIST;
    } else if (view == DEVICE_LOG || view == RESOURCE_TASKS) {
      view = DEVICE_SELECT;
    } else if (view == WIFI_MENU) {
      if (WifiManager::click()) view = MENU;
    } else if (view == MENU) {
      if (menuSelection == 0) {
        WifiManager::open(); view = WIFI_MENU;
      } else if (menuSelection == 1) {
        saveVoicePreference(!preferences.voiceEnabled);
      } else if (menuSelection == 2) {
        pendingStyle = preferences.indoorStyle;
        view = EDIT_STYLE;
      } else if (menuSelection == 3) {
        pendingTheme = preferences.theme;
        view = EDIT_THEME;
      } else if (menuSelection == 4) {
        pendingScreenTimeout = preferences.screenTimeout;
        view = EDIT_SCREEN_TIMEOUT;
      } else if (menuSelection == 5) {
        saveScreenRotation(!preferences.screenRotated);
      } else if (menuSelection == 6) {
        pendingVolume = preferences.volume;
        view = EDIT_VOLUME;
      } else if (menuSelection == 7) {
        saveSoundEnabled(!preferences.soundEnabled);
      } else if (menuSelection == 8) {
        saveLightEnabled(!preferences.lightEnabled);
      } else if (menuSelection == 9) {
        pendingLightColor = preferences.lightColor;
        view = EDIT_LIGHT_COLOR;
      } else if (menuSelection == 10) {
        pendingLightBrightness = preferences.lightBrightness;
        view = EDIT_LIGHT_BRIGHTNESS;
      } else if (menuSelection == 11) {
        saveReverseKnob(!preferences.reverseKnob);
      } else {
        view = PAGES;
        menuSelection = 0;
        menuScrollOffset = 0;
      }
    } else if (view == EDIT_STYLE) {
      saveIndoorStyle(pendingStyle);
      view = MENU;
    } else if (view == EDIT_THEME) {
      saveTheme(pendingTheme);
      view = MENU;
    } else if (view == EDIT_VOLUME) {
      saveVolume(pendingVolume);
      view = MENU;
    } else if (view == EDIT_SCREEN_TIMEOUT) {
      saveScreenTimeout(pendingScreenTimeout);
      view = MENU;
    } else if (view == EDIT_LIGHT_COLOR) {
      saveLightColor(pendingLightColor);
      view = MENU;
    } else if (view == EDIT_LIGHT_BRIGHTNESS) {
      saveLightBrightness(pendingLightBrightness);
      view = MENU;
    }
  } else if (event.type == LONG_PRESS) {
    if (view == WIFI_MENU) {
      if (WifiManager::back()) view = MENU;
    } else if (view == PAGES && currentPage == AI_PAGE) {
      VoiceAssistant::start(NetworkServices::connected());
    } else if (view == STORAGE_DETAIL) {
      view = STORAGE_LIST;
    } else if (view == DEVICE_LOG || view == RESOURCE_TASKS || view == STORAGE_LIST) {
      view = DEVICE_SELECT;
    } else if (view == DEVICE_SELECT) {
      view = PAGES;
    } else if (view == DEVICE_SCROLL) {
      view = DEVICE_SELECT;
      deviceSelection = DisplayUI::deviceAtScroll(deviceScrollOffset);
    } else if (view == PAGES && currentPage == DEVICE_PAGE) {
      view = DEVICE_SELECT;
      deviceSelection = DisplayUI::deviceAtScroll(deviceScrollOffset);
    } else if (view == EDIT_STYLE) {
      pendingStyle = preferences.indoorStyle;
      view = MENU;
    } else if (view == EDIT_THEME) {
      pendingTheme = preferences.theme;
      view = MENU;
    } else if (view == EDIT_VOLUME) {
      pendingVolume = preferences.volume;
      view = MENU;
    } else if (view == EDIT_SCREEN_TIMEOUT) {
      pendingScreenTimeout = preferences.screenTimeout;
      view = MENU;
    } else if (view == EDIT_LIGHT_COLOR) {
      pendingLightColor = preferences.lightColor;
      applyLight(preferences.lightEnabled, preferences.lightColor, preferences.lightBrightness);
      view = MENU;
    } else if (view == EDIT_LIGHT_BRIGHTNESS) {
      pendingLightBrightness = preferences.lightBrightness;
      applyLight(preferences.lightEnabled, preferences.lightColor, preferences.lightBrightness);
      view = MENU;
    } else if (view == MENU) {
      view = PAGES;
      menuSelection = 0;
      menuScrollOffset = 0;
    } else return;
  }
  redraw = true;
}

bool firstStatus = true;
bool previousClockValid = false;
char previousWifiMessage[sizeof(WifiStatus::message)] = {};

void logStatus(const WifiStatus &wifi, const ClockReading &clock) {
  if (firstStatus || strcmp(previousWifiMessage, wifi.message) != 0) {
    ESP_LOGI(LogTags::Wifi, "%s", wifi.message);
    snprintf(previousWifiMessage, sizeof(previousWifiMessage), "%s", wifi.message);
  }
  if (firstStatus || clock.valid != previousClockValid) {
    if (clock.valid) ESP_LOGI(LogTags::Clock, "UTC+8: %s %s", clock.date, clock.time);
    else ESP_LOGI(LogTags::Clock, "Clock unset; waiting for first time sync");
    previousClockValid = clock.valid;
  }
  firstStatus = false;
}
DisplayUI::View renderView() {
  DisplayUI::View result;
  result.page = view == PAGES || view == DEVICE_SCROLL ? static_cast<Page>(currentPage)
              : view == DEVICE_SELECT ? Page::DeviceSelect
              : view == DEVICE_LOG ? Page::DeviceLog
              : view == RESOURCE_TASKS ? Page::ResourceTasks
              : view == STORAGE_LIST ? Page::StorageList
              : view == STORAGE_DETAIL ? Page::StorageDetail
              : view == WIFI_MENU ? Page::Wifi
              : view == MENU ? Page::Menu
              : view == EDIT_STYLE ? Page::EditStyle
              : view == EDIT_THEME ? Page::EditTheme
              : view == EDIT_VOLUME ? Page::EditVolume
              : view == EDIT_SCREEN_TIMEOUT ? Page::EditTimeout
              : view == EDIT_LIGHT_COLOR ? Page::EditLightColor : Page::EditLightBrightness;
  result.indoorStyle = view == EDIT_STYLE ? pendingStyle : preferences.indoorStyle;
  result.theme = view == EDIT_THEME ? pendingTheme : preferences.theme;
  result.deviceScrollOffset = deviceScrollOffset;
  result.deviceScrolling = view == DEVICE_SCROLL;
  result.menuSelection = menuSelection;
  result.menuScrollOffset = menuScrollOffset;
  result.deviceSelection = deviceSelection;
  result.logOffset = logOffset;
  result.soundEnabled = preferences.soundEnabled;
  result.soundVolume = view == EDIT_VOLUME ? pendingVolume : preferences.volume;
  result.voiceEnabled = preferences.voiceEnabled;
  result.voiceStopping = pendingVoiceOff;
  result.reverseKnob = preferences.reverseKnob;
  result.rotated180 = preferences.screenRotated;
  result.screenTimeout = view == EDIT_SCREEN_TIMEOUT ? pendingScreenTimeout : preferences.screenTimeout;
  result.lightEnabled = preferences.lightEnabled;
  result.lightColor = view == EDIT_LIGHT_COLOR ? pendingLightColor : preferences.lightColor;
  result.lightBrightness = view == EDIT_LIGHT_BRIGHTNESS ? pendingLightBrightness : preferences.lightBrightness;
  return result;
}
}

// The controller owns UI state, previews and confirmed user settings.
bool AppController::voiceEnabled() { return preferences.voiceEnabled; }

AppController::InitializationStatus AppController::begin() {
  InitializationStatus initialized;
  preferences = Settings::load();
  pendingLightColor = preferences.lightColor;
  pendingLightBrightness = preferences.lightBrightness;
  initialized.light = RgbLight::begin();
  applyLight(preferences.lightEnabled, preferences.lightColor, preferences.lightBrightness);
  pendingStyle = preferences.indoorStyle;
  pendingTheme = preferences.theme;
  pendingVolume = preferences.volume;
  pendingScreenTimeout = preferences.screenTimeout;
  initialized.display = DisplayUI::begin();
  if (!initialized.display) ESP_LOGE(LogTags::Display, "Initialization failed");
  if (!DisplayUI::setRotation(preferences.screenRotated))
    ESP_LOGW(LogTags::Display, "Could not apply saved rotation");
  // 先显示芯片当前时钟，不等待 Wi-Fi、传感器或天气服务初始化。
  DisplayUI::draw({uptime_ms(), IndoorReading{}, WifiStatus{}, NetworkServices::clock(),
                   WeatherSnapshot{}, MicrophoneStatus{}, VoiceAssistant::status(),
                   ResourceMonitor::snapshot()}, renderView());
  AudioOutput::setEnabled(preferences.soundEnabled);
  AudioOutput::setVolume(preferences.volume);
  initialized.input = Encoder::begin();
  if (!initialized.input) ESP_LOGE(LogTags::Input, "Initialization failed");
  power.touch(uptime_ms());
  return initialized;
}

void AppController::update() {
  Encoder::Event event;
  bool wokeThisCycle = false;
  while (Encoder::receive(event)) {
    if (power.sleeping) {
      power.sleeping = false;
      wokeThisCycle = true;
      power.touch(uptime_ms());
      redraw = true;
      ESP_LOGI(LogTags::Ui, "Screen wake");
      if (event.type == DOUBLE_CLICK && view == PAGES &&
          currentPage == HOME_PAGE) handleInput(event);
    } else if (!wokeThisCycle) {
      handleInput(event);
    }
  }
  const uint32_t now = uptime_ms();
  VoiceAssistant::setNetworkConnected(NetworkServices::connected());
  if (!WifiManager::isEnabled() && preferences.voiceEnabled) saveVoicePreference(false);
  if (pendingVoiceOff && !VoiceAssistant::busy() && VoiceAssistant::setEnabled(false)) {
    pendingVoiceOff = false;
    redraw = true;
  }
  static VoiceStage previousVoiceStage = VoiceStage::Unconfigured;
  const VoiceStatus voice = VoiceAssistant::status();
  if (voice.stage != previousVoiceStage) {
    previousVoiceStage = voice.stage;
    if (voice.stage == VoiceStage::Done || voice.stage == VoiceStage::Error)
      power.touch(now);
    redraw = true;
  }
  static bool setupWasActive = false;
  const bool setupActive = WifiManager::provisioning();
  if (setupWasActive && !setupActive) {
    power.touch(now);
    redraw = true;
  }
  setupWasActive = setupActive;
  if (power.shouldSleep(now, preferences.screenTimeout,
                        wokeThisCycle || VoiceAssistant::busy() || setupActive)) {
    if (view == EDIT_LIGHT_COLOR || view == EDIT_LIGHT_BRIGHTNESS)
      applyLight(preferences.lightEnabled, preferences.lightColor, preferences.lightBrightness);
    view = PAGES;
    currentPage = HOME_PAGE;
    menuSelection = 0;
    menuScrollOffset = 0;
    deviceSelection = 0;
    deviceScrollOffset = 0;
    logOffset = 0;
    power.sleeping = true;
    DisplayUI::setAwake(false);
    ESP_LOGI(LogTags::Ui, "Screen off after inactivity; return to HOME");
  }
  const bool devicePageVisible = !power.sleeping && currentPage == DEVICE_PAGE &&
      (view == PAGES || view == DEVICE_SCROLL || view == DEVICE_SELECT || view == DEVICE_LOG || view == RESOURCE_TASKS ||
       view == STORAGE_LIST || view == STORAGE_DETAIL);
  if (ResourceMonitor::update(now, devicePageVisible)) {
    if (view == RESOURCE_TASKS) {
      const uint8_t count = ResourceMonitor::snapshot().allTaskCount;
      const int maximum = count > DisplayUI::RESOURCE_TASK_PAGE_ROWS
                              ? count - DisplayUI::RESOURCE_TASK_PAGE_ROWS : 0;
      logOffset = constrain(static_cast<int32_t>(logOffset), 0, maximum);
    }
    redraw = true;
  }
  const uint32_t refreshMs = view == PAGES &&
                                     (currentPage == HOME_PAGE ||
                                      (currentPage == AI_PAGE &&
                                       (voice.stage == VoiceStage::Recording ||
                                        voice.stage == VoiceStage::Uploading ||
                                        voice.stage == VoiceStage::Playing ||
                                        (voice.stage == VoiceStage::Done &&
                                         now - voice.stageStartedMs < 1000))))
                                 ? 100
                                 : AppSettings::DISPLAY_REFRESH_MS;
  if (redraw || now - lastDrawAt >= refreshMs) {
    const IndoorReading indoor = Sensors::reading();
    const WifiStatus wifi = NetworkServices::wifi();
    const ClockReading clock = NetworkServices::clock();
    const MicrophoneStatus microphone = Microphone::status();
    logStatus(wifi, clock);
    if (devicePageVisible) DeviceLogs::update(now, indoor, wifi, clock, microphone);
    // 设置页没有时钟，静止时只更新后台服务，不重复传整屏画面。
    if (!power.sleeping && (redraw || view == WIFI_MENU || view == DEVICE_LOG ||
                            view == DEVICE_SCROLL ||
                            (view == PAGES && currentPage < SETTINGS_PAGE))) {
      DisplayUI::draw({now, indoor, wifi, clock, NetworkServices::weather(),
                       microphone, voice, ResourceMonitor::snapshot()}, renderView());
      if (wokeThisCycle) DisplayUI::setAwake(true);
    }
    lastDrawAt = now;
    redraw = false;
  }
}
