#pragma once
#include <stdint.h>
#include "devices/sht41.h"
#include "network/network.h"
#include "audio/microphone.h"

enum class DeviceKind : uint8_t { WIFI, CLOCK, SHT41, MICROPHONE, COUNT };

struct DeviceLogEntry {
  char message[32] = "";
};

namespace DeviceLogs {
void update(const IndoorReading &indoor,
            const WifiStatus &wifi, const ClockReading &clock,
            const MicrophoneStatus &microphone);
bool newest(DeviceKind device, DeviceLogEntry &entry);
}
