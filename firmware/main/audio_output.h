#pragma once

#include <stddef.h>
#include <stdint.h>

// MAX98357A 音频输出与 AI 播放电平。
namespace AudioOutput {
bool begin();
void setEnabled(bool enabled);
void setVolume(uint8_t percent);

bool beginAi();
bool writeAiPcm(const int16_t *mono, size_t frames, uint32_t sampleRate);
void endAi();
uint8_t aiLevel();  // 0-100，当前实际送往扬声器的 AI 音频电平
}
