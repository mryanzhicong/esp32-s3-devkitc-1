#pragma once
#include "display/canvas.h"
namespace DisplayDriver {
bool begin();
bool ready();
void setAwake(bool awake);
bool setRotation(bool rotated180);
GFXcanvas16 &canvas();
void present();
}
