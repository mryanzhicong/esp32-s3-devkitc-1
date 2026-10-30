#pragma once
#include "core/helpers.h"
#include <stdint.h>
namespace UiTheme {
constexpr uint16_t INK = 0x1124;
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
inline uint16_t themed(uint16_t color, uint8_t theme) {
  if (theme == 0) return color;
  const int r = ((color >> 11) & 0x1F) * 255 / 31;
  const int g = ((color >> 5) & 0x3F) * 255 / 63;
  const int b = (color & 0x1F) * 255 / 31;
  const int lightness = (77 * r + 150 * g + 29 * b) >> 8;
  if (theme == 1) {
    // 反转明暗而保留通道差，亮色主题仍可区分冷暖强调色。
    const int shift = 255 - 2 * lightness;
    return rgb(clamp_value(r + shift, 0, 255), clamp_value(g + shift, 0, 255),
               clamp_value(b + shift, 0, 255));
  }
  return rgb(clamp_value(16 + lightness, 0, 255),
             clamp_value(8 + lightness * 3 / 4, 0, 255), lightness / 6);
}
constexpr uint16_t STATUS_BG = rgb(7, 19, 28);
constexpr uint16_t WEATHER_BG = STATUS_BG;
constexpr uint16_t SCALE_BG = STATUS_BG;
constexpr uint16_t COLUMN_BG = STATUS_BG;
constexpr uint16_t MENU_BG = rgb(8, 22, 31);
}
