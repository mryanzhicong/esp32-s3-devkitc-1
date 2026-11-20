#pragma once
#include "esp_log.h"

namespace LogTags {
inline constexpr char Boot[] = "boot";
inline constexpr char Wifi[] = "wifi.app";
inline constexpr char Clock[] = "clock";
inline constexpr char Sensor[] = "sensor";
inline constexpr char Display[] = "display";
inline constexpr char Light[] = "light";
inline constexpr char Microphone[] = "microphone";
inline constexpr char Speaker[] = "speaker";
inline constexpr char Voice[] = "voice";
inline constexpr char Http[] = "voice.http";
inline constexpr char Ws[] = "voice.ws";
inline constexpr char Ota[] = "ota";
}

namespace Logging {
struct StartupStatus {
  bool nvs = false;
  bool rtc = false;
  bool display = false;
  bool input = false;
  bool light = false;
  bool network = false;
  bool speaker = false;
  bool microphone = false;
  bool voice = false;
};
// Configure tags, suppress credential dumps, and print the reset cause once.
void begin();
void startupSummary(const StartupStatus &status);
}
