#include "app_helpers.h"
#include "settings_store.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "project_config.h"
#include "sensors.h"
#include "network_services.h"
#include "wifi_manager.h"
#include "display_ui.h"
#include "audio_output.h"
#include "device_logs.h"
#include "microphone.h"
#include "rgb_light.h"
#include "voice_assistant.h"
#include "resource_monitor.h"

#include <string.h>

namespace {
template <typename T, typename L, typename H>
T constrain(T value, L low, H high) { return clamp_value(value, low, high); }
constexpr int LOW = 0;
constexpr int HIGH = 1;
constexpr int ENCODER_EDGES_PER_STEP = 4;
constexpr int PAGE_COUNT = 6;
constexpr uint8_t HOME_PAGE = 0;
constexpr uint8_t AI_PAGE = 1;
constexpr uint8_t INDOOR_PAGE = 2;
constexpr uint8_t WEATHER_PAGE = 3;
constexpr uint8_t DEVICE_PAGE = 4;
constexpr uint8_t SETTINGS_PAGE = 5;
constexpr uint8_t STYLE_COUNT = 3;
constexpr uint8_t THEME_COUNT = 3;
constexpr uint8_t MENU_COUNT = 12;
constexpr uint16_t MENU_SCROLL_MAX = 293;
constexpr uint8_t MENU_SCROLL_STEP = 12;
constexpr uint8_t SCREEN_TIMEOUT_COUNT = 7;
constexpr uint8_t SCREEN_TIMEOUT_OFF = 6;
constexpr uint32_t SCREEN_TIMEOUT_MS[SCREEN_TIMEOUT_COUNT] = {
    10000, 30000, 1UL * 60 * 1000, 3UL * 60 * 1000,
    5UL * 60 * 1000, 10UL * 60 * 1000, 0};
const char *const SCREEN_TIMEOUT_NAMES[SCREEN_TIMEOUT_COUNT] = {
    "10s", "30s", "1min", "3min", "5min", "10min", "OFF"};
constexpr uint32_t BUTTON_DEBOUNCE_MS = 25;
constexpr uint32_t DOUBLE_CLICK_MS = 280;
constexpr uint32_t LONG_PRESS_MS = 700;
const char *const PAGE_NAMES[PAGE_COUNT] = {
    "home", "ai", "indoor", "weather", "status", "settings"};
const char *const STYLE_NAMES[STYLE_COUNT] = {
    "classic dial", "horizontal scales", "dual meters"};
const char *const THEME_NAMES[THEME_COUNT] = {"dark", "light", "amber"};
enum InputType : uint8_t { TURN, SHORT_CLICK, DOUBLE_CLICK, LONG_PRESS, LONG_RELEASE };
struct InputEvent { InputType type; int32_t steps; };
enum View : uint8_t {
  PAGES, DEVICE_SCROLL, DEVICE_SELECT, DEVICE_LOG, RESOURCE_TASKS, STORAGE_LIST, STORAGE_DETAIL, WIFI_MENU, MENU,
  EDIT_STYLE, EDIT_THEME, EDIT_VOLUME, EDIT_SCREEN_TIMEOUT,
  EDIT_LIGHT_COLOR, EDIT_LIGHT_BRIGHTNESS
};
static const int8_t DRAM_ATTR encoderTransitions[16] = {
    0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
portMUX_TYPE encoderLock = portMUX_INITIALIZER_UNLOCKED;
volatile int32_t pendingEncoderEdges = 0;
volatile uint8_t previousEncoderAB = 0;
QueueHandle_t inputQueue = nullptr;
View view = PAGES;
uint8_t currentPage = 0;
uint8_t indoorStyle = 1;
uint8_t pendingStyle = 1;
uint8_t theme = 0;
uint8_t pendingTheme = 0;
uint8_t pendingVolume = 12;
uint8_t savedVolume = 12;
bool soundEnabled = true;
uint8_t screenTimeout = SCREEN_TIMEOUT_OFF;
uint8_t pendingScreenTimeout = SCREEN_TIMEOUT_OFF;
bool lightEnabled = false;
uint8_t lightColor = 4;
uint8_t pendingLightColor = 4;
uint8_t lightBrightness = 13;
uint8_t pendingLightBrightness = 13;
bool flashlightEnabled = false;
bool reverseKnob = false;
bool screenRotated = false;
uint8_t menuSelection = 0;
uint16_t menuScrollOffset = 0;
uint8_t deviceSelection = 0;
uint16_t deviceScrollOffset = 0;
uint8_t logOffset = 0;
uint32_t lastDrawAt = 0;
bool redraw = true;
bool screenSleeping = false;
uint32_t lastUserInputAt = 0;

uint8_t displayPageForNavigation(uint8_t page) {
  if (page == HOME_PAGE) return 14;
  if (page == INDOOR_PAGE) return 0;
  if (page == WEATHER_PAGE) return 1;
  if (page == AI_PAGE) return 3;
  if (page == DEVICE_PAGE) return 2;
  return 4;
}

void applyLight(bool enabled, uint8_t color, uint8_t brightness) {
  if (flashlightEnabled) RgbLight::set(true, RgbLight::COLOR_COUNT - 1, 100);
  else RgbLight::set(enabled, color, brightness);
}

void IRAM_ATTR onEncoderChange(void *) {
  portENTER_CRITICAL_ISR(&encoderLock);
  const uint8_t next = (gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_A)) << 1) |
                       gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_B));
  pendingEncoderEdges += encoderTransitions[(previousEncoderAB << 2) | next];
  previousEncoderAB = next;
  portEXIT_CRITICAL_ISR(&encoderLock);
}

void sendInput(InputType type, int32_t steps = 0) {
  if (!inputQueue) return;
  const InputEvent event{type, steps};
  if (xQueueSend(inputQueue, &event, 0) != pdTRUE) {
    puts("[UI] Input queue overflow");
  }
}

// 与 ui_control_test 一致：独立任务持续采样，整屏 SPI 绘图时也能识别按键。
void inputTask(void *) {
  // A 5 ms delay rounds to zero ticks with the project's 100 Hz FreeRTOS clock.
  // Always block for at least one tick so IDLE0 can run and feed the watchdog.
  const TickType_t pollTicks = pdMS_TO_TICKS(5) > 0 ? pdMS_TO_TICKS(5) : 1;
  bool raw = gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_SWITCH));
  bool stable = raw;
  bool longSent = false;
  bool waitingClick = false;
  uint32_t changedAt = uptime_ms(), pressedAt = uptime_ms(), releasedAt = 0;
  int32_t remainder = 0;
  for (;;) {
    const uint32_t now = uptime_ms();
    portENTER_CRITICAL(&encoderLock);
    const int32_t edges = pendingEncoderEdges;
    pendingEncoderEdges = 0;
    portEXIT_CRITICAL(&encoderLock);
    remainder += edges;
    const int32_t steps = remainder / ENCODER_EDGES_PER_STEP;
    remainder %= ENCODER_EDGES_PER_STEP;
    if (steps) sendInput(TURN, steps);

    const bool next = gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_SWITCH));
    if (next != raw) { raw = next; changedAt = now; }
    if (raw != stable && now - changedAt >= BUTTON_DEBOUNCE_MS) {
      stable = raw;
      if (stable == LOW) {
        pressedAt = now;
        longSent = false;
      } else if (longSent) {
        sendInput(LONG_RELEASE);
      } else {
        if (waitingClick && now - releasedAt <= DOUBLE_CLICK_MS) {
          waitingClick = false;
          sendInput(DOUBLE_CLICK);
        } else {
          waitingClick = true;
          releasedAt = now;
        }
      }
    }
    if (stable == LOW && !longSent && now - pressedAt >= LONG_PRESS_MS) {
      longSent = true;
      waitingClick = false;
      sendInput(LONG_PRESS);
    }
    if (stable == HIGH && waitingClick && now - releasedAt > DOUBLE_CLICK_MS) {
      waitingClick = false;
      sendInput(SHORT_CLICK);
    }
    vTaskDelay(pollTicks);
  }
}

void saveIndoorStyle(uint8_t style) {
  if (style >= STYLE_COUNT || style == indoorStyle) return;
  SettingsStore settings;
  if (!settings.begin("climate-ui", false)) {
    puts("[UI] Could not open saved settings");
    return;
  }
  const bool saved = settings.putUChar("indoor-style", style) == 1;
  settings.end();
  if (!saved) {
    puts("[UI] Indoor style save failed");
    return;
  }
  indoorStyle = style;
  printf("[UI] Indoor style: %s\n", STYLE_NAMES[indoorStyle]);
}

void saveTheme(uint8_t choice) {
  if (choice >= THEME_COUNT || choice == theme) return;
  SettingsStore settings;
  if (!settings.begin("climate-ui", false)) {
    puts("[UI] Could not open saved settings");
    return;
  }
  const bool saved = settings.putUChar("theme", choice) == 1;
  settings.end();
  if (!saved) {
    puts("[UI] Theme save failed");
    return;
  }
  theme = choice;
  printf("[UI] Theme: %s\n", THEME_NAMES[theme]);
}

void saveSoundEnabled(bool enabled) {
  SettingsStore settings;
  if (!settings.begin("climate-ui", false) ||
      settings.putBool("audio-on", enabled) != 1) {
    settings.end();
    puts("[Audio] Mute setting save failed");
    return;
  }
  settings.end();
  soundEnabled = enabled;
  AudioOutput::setEnabled(enabled);
}

void saveReverseKnob(bool reversed) {
  const bool previous = reverseKnob;
  reverseKnob = reversed;
  SettingsStore settings;
  if (!settings.begin("climate-ui", false)) {
    reverseKnob = previous;
    puts("[UI] Knob direction save failed");
    return;
  }
  if (settings.putBool("reverse-knob", reversed) != 1) {
    reverseKnob = previous;
    puts("[UI] Knob direction save failed");
  } else {
    printf("[UI] Reverse knob: %s\n", reversed ? "ON" : "OFF");
  }
  settings.end();
}

void saveScreenRotation(bool rotated180) {
  if (rotated180 == screenRotated) return;
  if (!DisplayUI::setRotation(rotated180)) {
    puts("[Display] Rotation change failed");
    return;
  }
  SettingsStore settings;
  if (!settings.begin("climate-ui", false) ||
      settings.putBool("rotate-screen", rotated180) != 1) {
    settings.end();
    DisplayUI::setRotation(screenRotated);
    puts("[Display] Rotation save failed");
    return;
  }
  settings.end();
  screenRotated = rotated180;
  printf("[Display] Rotation: %u degrees\n", rotated180 ? 180 : 0);
}

void saveVolume(uint8_t percent) {
  SettingsStore settings;
  if (!settings.begin("climate-ui", false)) {
    puts("[Audio] Could not open saved settings");
    AudioOutput::setVolume(savedVolume);
    return;
  }
  if (settings.putUChar("audio-vol", percent) != 1) {
    puts("[Audio] Volume save failed");
  } else {
    savedVolume = percent;
    AudioOutput::setVolume(percent);
    printf("[Audio] Volume: %u%%\n", percent);
  }
  settings.end();
}

void saveScreenTimeout(uint8_t choice) {
  if (choice >= SCREEN_TIMEOUT_COUNT || choice == screenTimeout) return;
  SettingsStore settings;
  if (!settings.begin("climate-ui", false)) {
    puts("[UI] Screen timeout save failed");
    return;
  }
  const bool saved = settings.putUChar("screen-off-v2", choice) == 1;
  settings.end();
  if (!saved) {
    puts("[UI] Screen timeout save failed");
    return;
  }
  screenTimeout = choice;
  printf("[UI] Screen timeout: %s\n", SCREEN_TIMEOUT_NAMES[choice]);
}

void saveLightEnabled(bool enabled) {
  SettingsStore settings;
  if (!settings.begin("climate-ui", false)) {
    puts("[Light] Setting save failed");
    return;
  }
  const bool saved = settings.putBool("light-on", enabled) == 1;
  settings.end();
  if (!saved) {
    puts("[Light] Setting save failed");
    return;
  }
  lightEnabled = enabled;
  applyLight(lightEnabled, lightColor, lightBrightness);
}

void saveLightColor(uint8_t color) {
  if (color >= RgbLight::COLOR_COUNT) return;
  SettingsStore settings;
  if (!settings.begin("climate-ui", false)) {
    puts("[Light] Color save failed");
    applyLight(lightEnabled, lightColor, lightBrightness);
    return;
  }
  const bool saved = settings.putUChar("light-color", color) == 1;
  settings.end();
  if (!saved) {
    puts("[Light] Color save failed");
    applyLight(lightEnabled, lightColor, lightBrightness);
    return;
  }
  lightColor = color;
  applyLight(lightEnabled, lightColor, lightBrightness);
}

void saveLightBrightness(uint8_t percent) {
  if (percent > 100) return;
  SettingsStore settings;
  if (!settings.begin("climate-ui", false)) {
    puts("[Light] Brightness save failed");
    applyLight(lightEnabled, lightColor, lightBrightness);
    return;
  }
  const bool saved = settings.putUChar("light-bright", percent) == 1;
  settings.end();
  if (!saved) {
    puts("[Light] Brightness save failed");
    applyLight(lightEnabled, lightColor, lightBrightness);
    return;
  }
  lightBrightness = percent;
  applyLight(lightEnabled, lightColor, lightBrightness);
}

uint8_t deviceAtScroll(uint16_t offset) {
  return DisplayUI::deviceAtScroll(offset);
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

void handleInput(const InputEvent &event) {
  lastUserInputAt = uptime_ms();
  if (event.type == LONG_RELEASE) {
    VoiceAssistant::finish();
    redraw = true;
    return;
  }
  if (event.type == TURN) {
    if (view == PAGES && VoiceAssistant::busy()) return;
    const int32_t steps = reverseKnob ? -event.steps : event.steps;
    if (view == PAGES) {
      const int32_t nextPage = constrain(static_cast<int32_t>(currentPage) + steps,
                                         0, PAGE_COUNT - 1);
      if (nextPage == currentPage) return;
      // 离开或重新进入设备页时，从未滚动的第一页内容开始。
      if (currentPage == DEVICE_PAGE || nextPage == DEVICE_PAGE)
        deviceScrollOffset = 0;
      currentPage = nextPage;
      if (currentPage == HOME_PAGE || currentPage == SETTINGS_PAGE)
        printf("[UI] Page: %s\n", PAGE_NAMES[currentPage]);
      else
        printf("[UI] Page %02u/04: %s\n", currentPage,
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
      applyLight(lightEnabled, pendingLightColor, lightBrightness);
    } else if (view == EDIT_LIGHT_BRIGHTNESS) {
      pendingLightBrightness = constrain(
          static_cast<int32_t>(pendingLightBrightness) + steps, 0, 100);
      applyLight(lightEnabled, lightColor, pendingLightBrightness);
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
        applyLight(lightEnabled, lightColor, lightBrightness);
        printf("[Light] Flashlight %s\n", flashlightEnabled ? "ON" : "OFF");
      } else if (currentPage == DEVICE_PAGE) {
        view = DEVICE_SCROLL;
      } else if (currentPage == SETTINGS_PAGE) {
        view = MENU;
        menuSelection = 0;
        menuScrollOffset = 0;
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
        pendingStyle = indoorStyle;
        view = EDIT_STYLE;
      } else if (menuSelection == 2) {
        pendingTheme = theme;
        view = EDIT_THEME;
      } else if (menuSelection == 3) {
        pendingScreenTimeout = screenTimeout;
        view = EDIT_SCREEN_TIMEOUT;
      } else if (menuSelection == 4) {
        saveScreenRotation(!screenRotated);
      } else if (menuSelection == 5) {
        pendingVolume = savedVolume;
        view = EDIT_VOLUME;
      } else if (menuSelection == 6) {
        saveSoundEnabled(!soundEnabled);
      } else if (menuSelection == 7) {
        saveLightEnabled(!lightEnabled);
      } else if (menuSelection == 8) {
        pendingLightColor = lightColor;
        view = EDIT_LIGHT_COLOR;
      } else if (menuSelection == 9) {
        pendingLightBrightness = lightBrightness;
        view = EDIT_LIGHT_BRIGHTNESS;
      } else if (menuSelection == 10) {
        saveReverseKnob(!reverseKnob);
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
      VoiceAssistant::start(NetworkServices::wifi().connected);
    } else if (view == STORAGE_DETAIL) {
      view = STORAGE_LIST;
    } else if (view == DEVICE_LOG || view == RESOURCE_TASKS || view == STORAGE_LIST) {
      view = DEVICE_SELECT;
    } else if (view == DEVICE_SELECT) {
      view = PAGES;
    } else if (view == DEVICE_SCROLL) {
      view = DEVICE_SELECT;
      deviceSelection = deviceAtScroll(deviceScrollOffset);
    } else if (view == PAGES && currentPage == DEVICE_PAGE) {
      view = DEVICE_SELECT;
      deviceSelection = deviceAtScroll(deviceScrollOffset);
    } else if (view == EDIT_STYLE) {
      pendingStyle = indoorStyle;
      view = MENU;
    } else if (view == EDIT_THEME) {
      pendingTheme = theme;
      view = MENU;
    } else if (view == EDIT_VOLUME) {
      pendingVolume = savedVolume;
      view = MENU;
    } else if (view == EDIT_SCREEN_TIMEOUT) {
      pendingScreenTimeout = screenTimeout;
      view = MENU;
    } else if (view == EDIT_LIGHT_COLOR) {
      pendingLightColor = lightColor;
      applyLight(lightEnabled, lightColor, lightBrightness);
      view = MENU;
    } else if (view == EDIT_LIGHT_BRIGHTNESS) {
      pendingLightBrightness = lightBrightness;
      applyLight(lightEnabled, lightColor, lightBrightness);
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
bool previousSensorValid = false;
char previousWifiMessage[sizeof(WifiStatus::message)] = {};

void logStatus(const IndoorReading &indoor, const WifiStatus &wifi,
               const ClockReading &clock) {
  if (firstStatus || strcmp(previousWifiMessage, wifi.message) != 0) {
    printf("[WiFi] %s\n", wifi.message);
    snprintf(previousWifiMessage, sizeof(previousWifiMessage), "%s", wifi.message);
  }
  if (firstStatus || clock.valid != previousClockValid) {
    if (clock.valid) printf("[Time] UTC+8: %s %s\n", clock.date, clock.time);
    else puts("[Time] Clock unset; waiting for first time sync");
    previousClockValid = clock.valid;
  }
  if (firstStatus || indoor.valid != previousSensorValid) {
    if (indoor.valid) {
      printf("[SHT41] %.1f C, %.1f %%RH\n", indoor.temperature, indoor.humidity);
    } else {
      puts("[SHT41] No valid reading; check J6/J7 3V3/GND/SCL/SDA");
    }
    previousSensorValid = indoor.valid;
  }
  firstStatus = false;
}
}

// 主程序调度传感器、联网校时、页面与编码器设置菜单。
void app_setup() {
  // Apply UTC+8 before the very first screen draw, even while Wi-Fi is down.
  setenv("TZ", "CST-8", 1);
  tzset();
  esp_err_t nvsError = nvs_flash_init();
  if (nvsError == ESP_ERR_NVS_NO_FREE_PAGES || nvsError == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    nvsError = nvs_flash_init();
  }
  if (nvsError != ESP_OK) puts("[NVS] initialization failed");
  gpio_config_t encoder{};
  encoder.pin_bit_mask = (1ULL << BoardPins::ENCODER_A) |
                         (1ULL << BoardPins::ENCODER_B) |
                         (1ULL << BoardPins::ENCODER_SWITCH);
  encoder.mode = GPIO_MODE_INPUT;
  encoder.pull_up_en = GPIO_PULLUP_ENABLE;
  encoder.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&encoder);
  previousEncoderAB = (gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_A)) << 1) |
                      gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_B));
  SettingsStore settings;
  if (settings.begin("climate-ui", true)) {
    indoorStyle = settings.getUChar("indoor-style", 1);
    theme = settings.getUChar("theme", 0);
    // 兼容旧固件保存的音量与静音设置，新设置使用独立音频键。
    soundEnabled = settings.getBool("audio-on", settings.getBool("chime-on", true));
    savedVolume = settings.getUChar("audio-vol", settings.getUChar("chime-vol", 12));
    reverseKnob = settings.getBool("reverse-knob", false);
    lightEnabled = settings.getBool("light-on", false);
    lightColor = settings.getUChar("light-color", 4);
    lightBrightness = settings.getUChar("light-bright", 13);
    screenRotated = settings.getBool("rotate-screen", false);
    const uint8_t storedTimeout = settings.getUChar("screen-off-v2", 0xff);
    if (storedTimeout == 0xff) {
      // 旧版本用不同的序号；尤其不能把旧 OFF(5) 读成新 10min(5)。
      constexpr uint8_t oldToNew[] = {0, 0, 1, 4, 5, SCREEN_TIMEOUT_OFF};
      const uint8_t oldChoice = settings.getUChar("screen-off", 5);
      screenTimeout = oldChoice < sizeof(oldToNew) ? oldToNew[oldChoice]
                                                    : SCREEN_TIMEOUT_OFF;
    } else {
      screenTimeout = storedTimeout;
    }
    settings.end();
  }
  if (indoorStyle >= STYLE_COUNT) indoorStyle = 1;
  if (theme >= THEME_COUNT) theme = 0;
  if (screenTimeout >= SCREEN_TIMEOUT_COUNT) screenTimeout = SCREEN_TIMEOUT_OFF;
  if (lightColor >= RgbLight::COLOR_COUNT) lightColor = 4;
  if (lightBrightness > 100) lightBrightness = 13;
  pendingLightColor = lightColor;
  pendingLightBrightness = lightBrightness;
  RgbLight::begin();
  applyLight(lightEnabled, lightColor, lightBrightness);
  pendingStyle = indoorStyle;
  pendingTheme = theme;
  if (savedVolume > 100) savedVolume = 100;
  pendingVolume = savedVolume;
  pendingScreenTimeout = screenTimeout;
  DisplayUI::begin();
  if (!DisplayUI::setRotation(screenRotated))
    puts("[Display] Could not apply saved rotation");
  // 先显示芯片当前时钟，不等待 Wi-Fi、传感器或天气服务初始化。
  DisplayUI::draw(uptime_ms(), IndoorReading{}, WifiStatus{}, NetworkServices::clock(),
                  WeatherSnapshot{}, MicrophoneStatus{}, VoiceAssistant::status(),
                  ResourceMonitor::snapshot(),
                  displayPageForNavigation(currentPage),
                  indoorStyle, theme, deviceScrollOffset, false, menuSelection,
                  menuScrollOffset,
                  deviceSelection, logOffset,
                  soundEnabled, savedVolume, reverseKnob, screenRotated,
                  screenTimeout, theme, lightEnabled, lightColor,
                  lightBrightness);
  Sensors::begin();
  NetworkServices::begin();
  AudioOutput::setEnabled(soundEnabled);
  AudioOutput::setVolume(savedVolume);
  if (!AudioOutput::begin()) puts("[Audio] Speaker initialization failed");
  Microphone::begin();
  VoiceAssistant::begin();
  inputQueue = xQueueCreate(32, sizeof(InputEvent));
  gpio_install_isr_service(0);
  gpio_set_intr_type(static_cast<gpio_num_t>(BoardPins::ENCODER_A), GPIO_INTR_ANYEDGE);
  gpio_set_intr_type(static_cast<gpio_num_t>(BoardPins::ENCODER_B), GPIO_INTR_ANYEDGE);
  gpio_isr_handler_add(static_cast<gpio_num_t>(BoardPins::ENCODER_A), onEncoderChange, nullptr);
  gpio_isr_handler_add(static_cast<gpio_num_t>(BoardPins::ENCODER_B), onEncoderChange, nullptr);
  if (inputQueue) {
    if (xTaskCreate(inputTask, "ui-input", 4096, nullptr, 2, nullptr) != pdPASS) {
      puts("[UI] Input task creation failed");
    }
  } else {
    puts("[UI] Input queue allocation failed");
  }
  lastUserInputAt = uptime_ms();
}

void app_loop() {
  InputEvent event;
  bool wokeThisCycle = false;
  while (inputQueue && xQueueReceive(inputQueue, &event, 0) == pdTRUE) {
    if (screenSleeping) {
      screenSleeping = false;
      wokeThisCycle = true;
      lastUserInputAt = uptime_ms();
      redraw = true;
      puts("[UI] Screen wake");
      if (event.type == DOUBLE_CLICK && view == PAGES &&
          currentPage == HOME_PAGE) handleInput(event);
    } else if (!wokeThisCycle) {
      handleInput(event);
    }
  }
  const uint32_t now = uptime_ms();
  VoiceAssistant::update(now);
  static VoiceStage previousVoiceStage = VoiceStage::Unconfigured;
  const VoiceStatus voice = VoiceAssistant::status();
  if (voice.stage != previousVoiceStage) {
    previousVoiceStage = voice.stage;
    if (voice.stage == VoiceStage::Done || voice.stage == VoiceStage::Error)
      lastUserInputAt = now;
    redraw = true;
  }
  static bool setupWasActive = false;
  const bool setupActive = WifiManager::provisioning();
  if (setupWasActive && !setupActive) {
    lastUserInputAt = now;
    redraw = true;
  }
  setupWasActive = setupActive;
  const uint32_t timeout = SCREEN_TIMEOUT_MS[screenTimeout];
  if (!screenSleeping && !wokeThisCycle && !VoiceAssistant::busy() && !setupActive && timeout != 0 &&
      now - lastUserInputAt >= timeout) {
    if (view == EDIT_LIGHT_COLOR || view == EDIT_LIGHT_BRIGHTNESS)
      applyLight(lightEnabled, lightColor, lightBrightness);
    view = PAGES;
    currentPage = HOME_PAGE;
    menuSelection = 0;
    menuScrollOffset = 0;
    deviceSelection = 0;
    deviceScrollOffset = 0;
    logOffset = 0;
    screenSleeping = true;
    DisplayUI::setAwake(false);
    puts("[UI] Screen off after inactivity; return to HOME");
  }
  const bool devicePageVisible = !screenSleeping && currentPage == DEVICE_PAGE &&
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
    Sensors::update(now);
    NetworkServices::update(now);
    const IndoorReading indoor = Sensors::reading();
    const WifiStatus wifi = NetworkServices::wifi();
    const ClockReading clock = NetworkServices::clock();
    const MicrophoneStatus microphone = Microphone::status();
    logStatus(indoor, wifi, clock);
    if (devicePageVisible) DeviceLogs::update(now, indoor, wifi, clock, microphone);
    // 设置页没有时钟，静止时只更新后台服务，不重复传整屏画面。
    if (!screenSleeping && (redraw || view == WIFI_MENU || view == DEVICE_LOG ||
                            view == DEVICE_SCROLL ||
                            (view == PAGES && currentPage < SETTINGS_PAGE))) {
      // 维持已有功能页的绘图编号；HOME 在导航中排第一。
      const uint8_t displayPage = displayPageForNavigation(currentPage);
      DisplayUI::draw(now, indoor, wifi, clock, NetworkServices::weather(),
                      microphone, voice, ResourceMonitor::snapshot(),
                      view == PAGES || view == DEVICE_SCROLL ? displayPage
                                    : view == DEVICE_SELECT ? 5
                                    : view == DEVICE_LOG ? 6 : view == RESOURCE_TASKS ? 15
                                    : view == STORAGE_LIST ? 16 : view == STORAGE_DETAIL ? 17
                                    : view == WIFI_MENU ? 18
                                    : view == MENU ? 7
                                    : view == EDIT_STYLE ? 8
                                    : view == EDIT_THEME ? 9
                                    : view == EDIT_VOLUME ? 10
                                    : view == EDIT_SCREEN_TIMEOUT ? 11
                                    : view == EDIT_LIGHT_COLOR ? 12 : 13,
                      view == EDIT_STYLE ? pendingStyle : indoorStyle,
                      view == EDIT_THEME ? pendingTheme : theme,
                      deviceScrollOffset, view == DEVICE_SCROLL,
                      menuSelection, menuScrollOffset, deviceSelection, logOffset,
                      soundEnabled,
                      view == EDIT_VOLUME ? pendingVolume : savedVolume,
                      reverseKnob, screenRotated,
                      view == EDIT_SCREEN_TIMEOUT ? pendingScreenTimeout
                                                  : screenTimeout,
                      view == EDIT_THEME ? pendingTheme : theme,
                      lightEnabled,
                      view == EDIT_LIGHT_COLOR ? pendingLightColor : lightColor,
                      view == EDIT_LIGHT_BRIGHTNESS ? pendingLightBrightness
                                                    : lightBrightness);
      if (wokeThisCycle) DisplayUI::setAwake(true);
    }
    lastDrawAt = now;
    redraw = false;
  }
  vTaskDelay(pdMS_TO_TICKS(10));
}

extern "C" void app_main() {
  app_setup();
  for (;;) app_loop();
}
