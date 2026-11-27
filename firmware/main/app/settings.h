#pragma once
#include <stdint.h>

namespace Settings {
constexpr uint8_t SCREEN_TIMEOUT_COUNT = 8;
constexpr uint8_t SCREEN_TIMEOUT_OFF = 7;
constexpr uint8_t SCREEN_TIMEOUT_DEFAULT = 2;
inline constexpr uint32_t SCREEN_TIMEOUT_MS[] = {
    15000, 30000, 60000, 120000, 300000, 600000, 1800000, 0};

inline constexpr uint32_t OTA_CHECK_INTERVAL_MS[] = {
    1u * 3600000, 6u * 3600000, 12u * 3600000, 24u * 3600000};
constexpr uint8_t OTA_CHECK_INTERVAL_COUNT =
    sizeof(OTA_CHECK_INTERVAL_MS) / sizeof(OTA_CHECK_INTERVAL_MS[0]);
constexpr uint8_t OTA_CHECK_INTERVAL_DEFAULT = 1;

struct Values {
  uint8_t volume = 12;
  uint8_t screenTimeout = SCREEN_TIMEOUT_DEFAULT;
  uint8_t lightColor = 4;
  uint8_t lightBrightness = 13;
  bool soundEnabled = true;
  bool lightEnabled = false;
  bool screenRotated = false;
  bool voiceEnabled = true;
  uint8_t gatewayProtocol = 1;  // 0: HTTPS, 1: WSS
  uint8_t screenBrightness = 100;
  bool wifiEnabled = true;
  bool lightFollowsVoice = false;
  bool autoUpdate = true;
  uint8_t otaCheckInterval = OTA_CHECK_INTERVAL_DEFAULT;
  bool tftLightTheme = false;
  bool wakeWord = false;
  bool wakeSensitive = false;
};

enum class Key : uint8_t {
  Volume, ScreenTimeout, LightColor, LightBrightness,
  SoundEnabled, LightEnabled, ScreenRotated, VoiceEnabled, GatewayProtocol,
  ScreenBrightness, WifiEnabled, LightFollowsVoice, AutoUpdate, OtaCheckInterval, TftTheme, WakeWord, WakeSensitive, Count
};

struct Descriptor {
  Key key;
  const char *name;
  const char *storageKey;
  uint8_t maximum;
  uint8_t Values::*number;
  bool Values::*flag;

  uint8_t get(const Values &values) const { return number ? values.*number : values.*flag; }
  void set(Values &values, uint8_t value) const {
    if (number) values.*number = value;
    else values.*flag = value != 0;
  }
};

constexpr auto KEY_COUNT = static_cast<unsigned>(Key::Count);
const Descriptor (&descriptors())[KEY_COUNT];
Values load();
// Persist before publishing the new value to the application.
bool save(Key key, uint8_t value);
}
