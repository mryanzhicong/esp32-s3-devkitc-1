#pragma once
#include <stdint.h>

namespace RgbLight {
constexpr uint8_t COLOR_COUNT = 9;
const char *colorName(uint8_t color);
bool begin();
void set(bool enabled, uint8_t color, uint8_t brightnessPercent);
}
