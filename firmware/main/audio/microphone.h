#pragma once
#include <stddef.h>
#include <stdint.h>

struct MicrophoneStatus {
  bool ready = false;       // I2S 接收驱动已启动，不代表模块一定接好
  bool receiving = false;   // 最近收到非零采样
  uint8_t level = 0;       // 0-100 的实时电平
};

namespace Microphone {
// Called on the capture task with 16 kHz mono PCM16. The sink must copy or
// queue the frame without blocking; the buffer expires when the call returns.
using PcmSink = void (*)(const int16_t *samples, size_t frames, void *context);
bool begin();
bool startCapture();
void stopCapture();
// The independent local listener receives the physical left channel.
bool setMonitor(PcmSink sink);
MicrophoneStatus status();
void setPcmSink(PcmSink sink, void *context);
}
