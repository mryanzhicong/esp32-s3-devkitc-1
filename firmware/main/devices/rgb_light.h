#pragma once
#include <stdint.h>

namespace RgbLight {
constexpr uint8_t COLOR_COUNT = 9;
bool begin();
void invalidateOutputCache();
bool set(bool enabled, uint8_t color, uint8_t brightnessPercent);
bool setRgb(bool enabled, uint32_t color, uint8_t brightnessPercent);
}
