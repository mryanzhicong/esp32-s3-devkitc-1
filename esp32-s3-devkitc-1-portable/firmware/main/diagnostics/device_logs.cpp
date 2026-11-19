#include "diagnostics/device_logs.h"

#include <stdio.h>
#include <string.h>

namespace {
DeviceLogEntry latest[static_cast<uint8_t>(DeviceKind::COUNT)];
bool initialized = false;
bool lastWifiConnected = false;
uint8_t lastSignalBars = 0;
char lastWifiMessage[sizeof(WifiStatus::message)] = {};
char lastIp[sizeof(WifiStatus::ip)] = {};
bool lastClockValid = false;
uint32_t lastNtpSyncCount = 0;
bool lastSensorConnected = false;
bool lastMicrophoneReady = false;
bool lastMicrophoneReceiving = false;

void append(DeviceKind device, const char *message) {
  auto &entry = latest[static_cast<uint8_t>(device)];
  snprintf(entry.message, sizeof(entry.message), "%s", message);
}
}

void DeviceLogs::update(const IndoorReading &indoor,
                        const WifiStatus &wifi, const ClockReading &clock,
                        const MicrophoneStatus &microphone) {
  char message[32];
  if (!initialized || wifi.connected != lastWifiConnected ||
      strcmp(wifi.message, lastWifiMessage) != 0 ||
      (wifi.connected && strcmp(wifi.ip, lastIp) != 0)) {
    if (wifi.connected) snprintf(message, sizeof(message), "Connected %s", wifi.ip);
    else snprintf(message, sizeof(message), "%s", wifi.message);
    append(DeviceKind::WIFI, message);
  } else if (wifi.connected && wifi.signalBars != lastSignalBars) {
    snprintf(message, sizeof(message), "Signal %u/4 (%d dBm)",
             wifi.signalBars, wifi.rssi);
    append(DeviceKind::WIFI, message);
  }
  if (!initialized || clock.valid != lastClockValid)
    append(DeviceKind::CLOCK,
           clock.valid ? "Clock running UTC+8" : "Clock not set");
  if (clock.ntpSynced && clock.ntpSyncCount != lastNtpSyncCount) {
    snprintf(message, sizeof(message), "NTP reply at %s", clock.lastNtp + 11);
    append(DeviceKind::CLOCK, message);
  }
  if (!initialized || indoor.connected != lastSensorConnected)
    append(DeviceKind::SHT41,
           indoor.connected ? "I2C 0x44 connected" : "I2C 0x44 offline");
  if (!initialized || microphone.ready != lastMicrophoneReady)
    append(DeviceKind::MICROPHONE,
           microphone.ready ? "I2S receiver ready" : "I2S receiver failed");
  if (microphone.ready && microphone.receiving != lastMicrophoneReceiving)
    append(DeviceKind::MICROPHONE,
           microphone.receiving ? "Samples received" : "No samples received");
  lastWifiConnected = wifi.connected;
  lastSignalBars = wifi.signalBars;
  snprintf(lastWifiMessage, sizeof(lastWifiMessage), "%s", wifi.message);
  snprintf(lastIp, sizeof(lastIp), "%s", wifi.ip);
  lastClockValid = clock.valid;
  lastNtpSyncCount = clock.ntpSyncCount;
  lastSensorConnected = indoor.connected;
  lastMicrophoneReady = microphone.ready;
  lastMicrophoneReceiving = microphone.receiving;
  initialized = true;
}

bool DeviceLogs::newest(DeviceKind device, DeviceLogEntry &entry) {
  const auto index = static_cast<uint8_t>(device);
  if (index >= static_cast<uint8_t>(DeviceKind::COUNT) || !latest[index].message[0]) return false;
  entry = latest[index];
  return true;
}
