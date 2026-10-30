#pragma once
#include <stdint.h>
#include "devices/sht41.h"
#include "network/network.h"
#include "audio/microphone.h"

enum class DeviceKind : uint8_t { WIFI, CLOCK, SHT41, MICROPHONE, COUNT };

struct DeviceLogEntry {
  char time[9] = "";
  char message[32] = "";
};

namespace DeviceLogs {
void update(uint32_t now, const IndoorReading &indoor,
            const WifiStatus &wifi, const ClockReading &clock,
            const MicrophoneStatus &microphone);
uint8_t count(DeviceKind device);
bool newest(DeviceKind device, uint8_t offset, DeviceLogEntry &entry);
}
