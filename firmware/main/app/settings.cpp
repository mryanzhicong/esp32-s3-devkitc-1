#include "app/settings.h"
#include "core/settings_store.h"
#include "devices/rgb_light.h"

namespace {
struct Entry { const char *name; uint8_t maximum; };
constexpr Entry entries[] = {
    {"indoor-style", Settings::STYLE_COUNT - 1},
    {"theme", Settings::THEME_COUNT - 1}, {"audio-vol", 100},
    {"screen-off-v2", Settings::SCREEN_TIMEOUT_COUNT - 1},
    {"light-color", RgbLight::COLOR_COUNT - 1}, {"light-bright", 100},
    {"audio-on", 1}, {"reverse-knob", 1}, {"light-on", 1},
    {"rotate-screen", 1}, {"voice-on", 1}};
}

Settings::Values Settings::load() {
  Values value;
  SettingsStore store;
  if (!store.begin("climate-ui", true)) return value;
  value.indoorStyle = store.getUChar("indoor-style", value.indoorStyle);
  value.theme = store.getUChar("theme", value.theme);
  value.soundEnabled = store.getBool("audio-on", store.getBool("chime-on", true));
  value.volume = store.getUChar("audio-vol", store.getUChar("chime-vol", value.volume));
  value.reverseKnob = store.getBool("reverse-knob", value.reverseKnob);
  value.lightEnabled = store.getBool("light-on", value.lightEnabled);
  value.lightColor = store.getUChar("light-color", value.lightColor);
  value.lightBrightness = store.getUChar("light-bright", value.lightBrightness);
  value.screenRotated = store.getBool("rotate-screen", value.screenRotated);
  value.voiceEnabled = store.getBool("voice-on", value.voiceEnabled);
  value.screenTimeout = store.getUChar("screen-off-v2", 0xff);
  if (value.screenTimeout == 0xff) {
    // Isolate old stored values here; application code only sees current values.
    constexpr uint8_t oldToNew[] = {0, 0, 1, 4, 5, SCREEN_TIMEOUT_OFF};
    const uint8_t old = store.getUChar("screen-off", 5);
    value.screenTimeout = old < sizeof(oldToNew) ? oldToNew[old] : SCREEN_TIMEOUT_OFF;
  }
  if (value.indoorStyle >= STYLE_COUNT) value.indoorStyle = 1;
  if (value.theme >= THEME_COUNT) value.theme = 0;
  if (value.volume > 100) value.volume = 100;
  if (value.screenTimeout >= SCREEN_TIMEOUT_COUNT) value.screenTimeout = SCREEN_TIMEOUT_OFF;
  if (value.lightColor >= RgbLight::COLOR_COUNT) value.lightColor = 4;
  if (value.lightBrightness > 100) value.lightBrightness = 13;
  return value;
}

bool Settings::save(Key key, uint8_t value) {
  const auto index = static_cast<unsigned>(key);
  if (index >= sizeof(entries) / sizeof(entries[0]) || value > entries[index].maximum)
    return false;
  SettingsStore store;
  return store.begin("climate-ui", false) &&
         store.putUChar(entries[index].name, value) == 1;
}
