#pragma once
#include <stdint.h>

// ESP-IDF task stack sizes are bytes. Preserve the existing priorities
// until on-device runtime and stack-watermark measurements justify changes.
namespace TaskConfig {
constexpr uint32_t INPUT_STACK = 4096;
constexpr unsigned INPUT_PRIORITY = 2;
constexpr uint32_t MICROPHONE_STACK = 4096;
constexpr unsigned MICROPHONE_PRIORITY = 1;
constexpr uint32_t WEATHER_STACK = 8192;
constexpr unsigned WEATHER_PRIORITY = 1;
constexpr uint32_t HTTP_STACK = 8192;
constexpr uint32_t WS_STACK = 12288;
constexpr uint32_t ACK_STACK = 6144;
constexpr unsigned VOICE_PRIORITY = 3;
constexpr uint32_t WS_CLIENT_STACK = 6144;
constexpr unsigned WS_CLIENT_PRIORITY = 4;
}
