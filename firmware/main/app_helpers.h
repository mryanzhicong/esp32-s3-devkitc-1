#pragma once
#include <stdint.h>
#include "esp_timer.h"
inline uint32_t uptime_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
template <typename T, typename L, typename H>
constexpr T clamp_value(T value, L lower, H upper) {
  return value < static_cast<T>(lower) ? static_cast<T>(lower)
       : value > static_cast<T>(upper) ? static_cast<T>(upper) : value;
}
