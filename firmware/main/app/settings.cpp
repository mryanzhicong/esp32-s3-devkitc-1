#include "app/settings.h"
#include "core/settings_store.h"
#include "devices/rgb_light.h"

namespace {
using namespace Settings;
constexpr Descriptor entries[] = {
    {Key::Volume, "volume", "audio-vol", 100, &Values::volume, nullptr},
    {Key::ScreenTimeout, "backlight", "screen-off-v2", SCREEN_TIMEOUT_COUNT - 1, &Values::screenTimeout, nullptr},
    {Key::LightColor, "lightColor", "light-color", RgbLight::COLOR_COUNT - 1, &Values::lightColor, nullptr},
    {Key::LightBrightness, "lightBrightness", "light-bright", 100, &Values::lightBrightness, nullptr},
    {Key::SoundEnabled, "sound", "audio-on", 1, nullptr, &Values::soundEnabled},
    {Key::LightEnabled, "light", "light-on", 1, nullptr, &Values::lightEnabled},
    {Key::ScreenRotated, "rotate", "rotate-screen", 1, nullptr, &Values::screenRotated},
    {Key::VoiceEnabled, "voice", "voice-on", 1, nullptr, &Values::voiceEnabled},
    {Key::GatewayProtocol, "gatewayProtocol", "gateway-proto", 1, &Values::gatewayProtocol, nullptr},
    {Key::ScreenBrightness, "screenBrightness", "screen-bright", 100, &Values::screenBrightness, nullptr},
    {Key::WifiEnabled, "wifiEnabled", nullptr, 1, nullptr, &Values::wifiEnabled},
    {Key::LightFollowsVoice, "lightFollowsVoice", "light-follow", 1, nullptr, &Values::lightFollowsVoice},
    {Key::AutoUpdate, "autoUpdate", "ota-auto", 1, nullptr, &Values::autoUpdate},
    {Key::OtaCheckInterval, "otaCheckInterval", "ota-check-int", OTA_CHECK_INTERVAL_COUNT - 1,
     &Values::otaCheckInterval, nullptr},
    {Key::TftTheme, "tftTheme", "tft-light", 1, nullptr, &Values::tftLightTheme},
    {Key::WakeWord, "wakeWord", "wake-word", 1, nullptr, &Values::wakeWord},
    {Key::WakeSensitive, "wakeSensitive", "wake-sensitive", 1, nullptr, &Values::wakeSensitive},
};
static_assert(sizeof(entries) / sizeof(entries[0]) == KEY_COUNT);
static_assert([] {
  for (unsigned i = 0; i < KEY_COUNT; ++i)
    if (static_cast<unsigned>(entries[i].key) != i) return false;
  return true;
}());
}

const Settings::Descriptor (&Settings::descriptors())[KEY_COUNT] { return entries; }

Settings::Values Settings::load() {
  Values value;
  SettingsStore store;
  if (!store.begin("climate-ui", true)) return value;
  for (const auto &entry : entries) {
    if (!entry.storageKey) continue;
    auto fallback = entry.get(value);
    switch (entry.key) {
      case Key::SoundEnabled: fallback = store.getBool("chime-on", fallback); break;
      case Key::Volume: fallback = store.getUChar("chime-vol", fallback); break;
      case Key::ScreenTimeout: {
        constexpr uint8_t oldToNew[] = {0, 1, 2, 3, 4, 5, SCREEN_TIMEOUT_OFF};
        const auto old = store.getUChar("screen-off", 0xff);
        if (old < sizeof(oldToNew)) fallback = oldToNew[old];
        break;
      }
      default: break;
    }
    auto stored = entry.flag ? static_cast<uint8_t>(store.getBool(entry.storageKey, fallback))
                             : store.getUChar(entry.storageKey, fallback);
    if (stored > entry.maximum) {
      stored = entry.key == Key::Volume ? entry.maximum : entry.get(value);
    }
    entry.set(value, stored);
  }
  return value;
}

bool Settings::save(Key key, uint8_t value) {
  const auto index = static_cast<unsigned>(key);
  if (index >= sizeof(entries) / sizeof(entries[0]) || !entries[index].storageKey ||
      value > entries[index].maximum)
    return false;
  SettingsStore store;
  return store.begin("climate-ui", false) &&
         store.putUChar(entries[index].storageKey, value) == 1;
}
