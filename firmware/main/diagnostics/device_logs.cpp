#include "diagnostics/device_logs.h"

#include <stdio.h>
#include <string.h>

namespace {
constexpr uint8_t LOG_CAPACITY = 16;
struct LogBuffer {
  DeviceLogEntry entries[LOG_CAPACITY];
  uint8_t next = 0;
  uint8_t used = 0;
};
LogBuffer buffers[static_cast<uint8_t>(DeviceKind::COUNT)];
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

void append(DeviceKind device, uint32_t now, const ClockReading &clock,
            const char *message) {
  LogBuffer &buffer = buffers[static_cast<uint8_t>(device)];
  DeviceLogEntry &entry = buffer.entries[buffer.next];
  if (clock.valid) snprintf(entry.time, sizeof(entry.time), "%s", clock.time);
  else snprintf(entry.time, sizeof(entry.time), "+%lum",
                static_cast<unsigned long>(now / 60000));
  snprintf(entry.message, sizeof(entry.message), "%s", message);
  buffer.next = (buffer.next + 1) % LOG_CAPACITY;
  if (buffer.used < LOG_CAPACITY) ++buffer.used;
}
}

void DeviceLogs::update(uint32_t now, const IndoorReading &indoor,
                        const WifiStatus &wifi, const ClockReading &clock,
                        const MicrophoneStatus &microphone) {
  char message[32];
  if (!initialized || wifi.connected != lastWifiConnected ||
      strcmp(wifi.message, lastWifiMessage) != 0 ||
      (wifi.connected && strcmp(wifi.ip, lastIp) != 0)) {
    if (wifi.connected) snprintf(message, sizeof(message), "Connected %s", wifi.ip);
    else snprintf(message, sizeof(message), "%s", wifi.message);
    append(DeviceKind::WIFI, now, clock, message);
  } else if (wifi.connected && wifi.signalBars != lastSignalBars) {
    snprintf(message, sizeof(message), "Signal %u/4 (%d dBm)",
             wifi.signalBars, wifi.rssi);
    append(DeviceKind::WIFI, now, clock, message);
  }
  if (!initialized || clock.valid != lastClockValid)
    append(DeviceKind::CLOCK, now, clock,
           clock.valid ? "Clock running UTC+8" : "Clock not set");
  if (clock.ntpSynced && clock.ntpSyncCount != lastNtpSyncCount) {
    snprintf(message, sizeof(message), "NTP reply at %s", clock.lastNtp);
    append(DeviceKind::CLOCK, now, clock, message);
  }
  if (!initialized || indoor.connected != lastSensorConnected)
    append(DeviceKind::SHT41, now, clock,
           indoor.connected ? "I2C 0x44 connected" : "I2C 0x44 offline");
  if (!initialized || microphone.ready != lastMicrophoneReady)
    append(DeviceKind::MICROPHONE, now, clock,
           microphone.ready ? "I2S receiver ready" : "I2S receiver failed");
  if (microphone.ready && microphone.receiving != lastMicrophoneReceiving)
    append(DeviceKind::MICROPHONE, now, clock,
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

uint8_t DeviceLogs::count(DeviceKind device) {
  const uint8_t index = static_cast<uint8_t>(device);
  return index < static_cast<uint8_t>(DeviceKind::COUNT) ? buffers[index].used : 0;
}

bool DeviceLogs::newest(DeviceKind device, uint8_t offset, DeviceLogEntry &entry) {
  const uint8_t index = static_cast<uint8_t>(device);
  if (index >= static_cast<uint8_t>(DeviceKind::COUNT)) return false;
  const LogBuffer &buffer = buffers[index];
  if (offset >= buffer.used) return false;
  entry = buffer.entries[(buffer.next + LOG_CAPACITY - 1 - offset) % LOG_CAPACITY];
  return true;
}
