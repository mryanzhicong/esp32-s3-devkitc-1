#pragma once
#include <stdint.h>
#include "esp_event.h"
#include "esp_wifi.h"

namespace WifiManager {
inline constexpr char HOTSPOT_NAME[] = "ESP32-Portable";
// NetworkServices retains link status/DNS; this module owns connection policy.
bool begin();
bool isLinked();
bool setEnabled(bool enabled);
uint8_t savedNetworks(char (*out)[33], uint8_t capacity);
bool currentSsid(char *out, size_t size);
bool forgetSaved(const char *ssid);
void onEvent(esp_event_base_t base, int32_t id, void *data);
void update(uint32_t now);
const char *hotspotPassword();
const char *hotspotAddress();
bool validHotspotAddress(const char *address);
}
