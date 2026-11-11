#pragma once
#include <stdint.h>
#include "esp_event.h"
#include "esp_wifi.h"

namespace WifiManager {
constexpr uint8_t MAX_ROWS = 16;
struct Screen {
  char title[24] = "WI-FI";
  char message[64] = "";
  char rows[MAX_ROWS][48] = {};
  uint8_t count = 0, selected = 0;
};
// NetworkServices retains link status/DNS; this module owns connection policy.
bool begin();
bool isEnabled();
bool isLinked();
bool setEnabled(bool on);
void onEvent(esp_event_base_t base, int32_t id, void *data);
void update(uint32_t now);
void open();
void move(int32_t steps);
bool click();  // true: return to settings
bool back();  // true: return to settings
bool provisioning();
const Screen &screen();
}
