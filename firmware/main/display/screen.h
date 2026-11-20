#pragma once
#include "display/tft_ui.h"
namespace DisplayDriver {
bool begin();
bool ready();
void setAwake(bool awake);
bool setBrightness(uint8_t percent);
void setDimmed(bool dimmed);
bool setRotation(bool rotated180);
bool hasTftUi();
void logStackWatermarks();  // Called from the main task.
TftUi::View *lockTftUi();
void unlockTftUi();
}
