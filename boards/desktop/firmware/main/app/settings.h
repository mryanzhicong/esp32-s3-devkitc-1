#pragma once
#include <stdint.h>

namespace Settings {
constexpr uint8_t STYLE_COUNT = 3;
constexpr uint8_t THEME_COUNT = 3;
constexpr uint8_t SCREEN_TIMEOUT_COUNT = 7;
constexpr uint8_t SCREEN_TIMEOUT_OFF = 6;
inline constexpr uint32_t SCREEN_TIMEOUT_MS[] = {
    10000, 30000, 60000, 180000, 300000, 600000, 0};
inline constexpr const char *SCREEN_TIMEOUT_NAMES[] = {
    "10s", "30s", "1min", "3min", "5min", "10min", "OFF"};

struct Values {
  uint8_t indoorStyle = 1;
  uint8_t theme = 0;
  uint8_t volume = 12;
  uint8_t screenTimeout = SCREEN_TIMEOUT_OFF;
  uint8_t lightColor = 4;
  uint8_t lightBrightness = 13;
  bool soundEnabled = true;
  bool reverseKnob = false;
  bool lightEnabled = false;
  bool screenRotated = false;
  bool voiceEnabled = true;
};

enum class Key : uint8_t {
  Style, Theme, Volume, ScreenTimeout, LightColor, LightBrightness,
  SoundEnabled, ReverseKnob, LightEnabled, ScreenRotated, VoiceEnabled
};

Values load();
// Persist before publishing the new value to the application.
bool save(Key key, uint8_t value);
}
