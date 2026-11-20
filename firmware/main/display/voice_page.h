#pragma once
#include "display/canvas.h"
#include "voice/assistant.h"

namespace VoicePage {
void draw(GFXcanvas16 &canvas, uint32_t now, const VoiceStatus &voice);
}
