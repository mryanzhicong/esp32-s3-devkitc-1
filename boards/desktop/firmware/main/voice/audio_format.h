#pragma once
#include <stddef.h>
#include <stdint.h>

namespace VoiceFormat {
constexpr uint32_t INPUT_RATE = 16000;
constexpr size_t MAX_RECORD_FRAMES = INPUT_RATE * 15;
constexpr size_t MIN_RECORD_FRAMES = INPUT_RATE / 3;
constexpr uint32_t MAX_RECORD_MS = 15000;
constexpr uint32_t DONE_HOLD_MS = 10000;
constexpr uint32_t TURN_TIMEOUT_MS = 210000;
constexpr uint32_t MAX_REPLY_SECONDS = 120;
constexpr size_t UPLOAD_BLOCK_BYTES = 3200;
constexpr size_t RECEIVE_BYTES = 128 * 1024;
constexpr size_t CONTROL_BYTES = 16 * 1024;
}
