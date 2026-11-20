#pragma once
#include <stdint.h>
namespace UiTheme {
constexpr uint32_t Background = 0x07131C;
constexpr uint32_t Track = 0x1B4552;
constexpr uint32_t Accent = 0x52D3DD;
constexpr uint32_t Normal = 0x69E69D;
constexpr uint32_t Warning = 0xFFA684;
constexpr uint32_t Text = 0xE6F4F6;
constexpr uint32_t Secondary = 0x8FB3BB;

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
}
