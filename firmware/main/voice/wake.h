#pragma once

#include <stddef.h>
#include <stdint.h>

namespace VoiceWake {
bool update(bool enabled, bool allowed, bool sensitive);
void pause();
void setMaintenancePause(bool paused);
bool listening();
// Valid after pause() and until the listener is rearmed.
const int16_t *leadAudio(size_t &frames);
}
