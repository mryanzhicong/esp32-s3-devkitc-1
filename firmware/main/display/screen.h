#pragma once
#include "display/canvas.h"
namespace DisplayDriver {
bool begin();
bool ready();
void setAwake(bool awake);
bool setRotation(bool rotated180);
bool takeRotationChanged();
GFXcanvas16 &canvas();
void present(uint8_t theme);
void presentRows(uint16_t y, uint16_t height, uint8_t theme);
}
