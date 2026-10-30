#pragma once
#include "app/settings.h"

class ScreenPower {
 public:
  constexpr void touch(uint32_t now) { lastInputAt_ = now; }
  constexpr bool shouldSleep(uint32_t now, uint8_t timeoutChoice, bool blocked) const {
    if (sleeping || blocked || timeoutChoice >= Settings::SCREEN_TIMEOUT_COUNT)
      return false;
    const uint32_t timeout = Settings::SCREEN_TIMEOUT_MS[timeoutChoice];
    return timeout && now - lastInputAt_ >= timeout;
  }
  bool sleeping = false;
 private:
  uint32_t lastInputAt_ = 0;
};
