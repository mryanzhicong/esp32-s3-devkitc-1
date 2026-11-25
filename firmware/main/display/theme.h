#pragma once
#include <stdint.h>
namespace UiTheme {
struct Palette {
  uint32_t background, track, accent, normal, warning, text, secondary;
};

inline constexpr Palette Dark{0x181818, 0x453B34, 0xFF803E, 0x9AC798, 0xFF887A, 0xFFF5EA, 0xC3B8AB};
inline constexpr Palette Light{0xF5F1E7, 0xD4DBCE, 0x386047, 0x386047, 0x9D472C, 0x20241F, 0x565F56};

constexpr const Palette &forLightMode(bool light) { return light ? Light : Dark; }
}
