#pragma once
#include <stddef.h>
#include <stdint.h>

struct MicrophoneStatus {
  bool ready = false;       // I2S 接收驱动已启动，不代表模块一定接好
  bool receiving = false;   // 最近收到非零采样
  uint8_t level = 0;       // 0-100 的实时电平
  uint8_t peak = 0;        // 0-100 的短时峰值
  uint8_t channel = 0;     // 0=无信号，1=左声道，2=右声道
  uint32_t framesRead = 0; // I2S 读取的立体声帧累计数
};

namespace Microphone {
// Called on the capture task with 16 kHz mono PCM16. The sink must copy or
// queue the frame without blocking; the buffer expires when the call returns.
using PcmSink = void (*)(const int16_t *samples, size_t frames, void *context);
bool begin();
MicrophoneStatus status();
void setPcmSink(PcmSink sink, void *context);
}
