#pragma once
#include <stdint.h>
#include "sensors.h"
#include "network_services.h"
#include "microphone.h"
#include "voice_assistant.h"
#include "resource_monitor.h"

// 显示模块只接收数据，负责驱动屏幕、绘制界面及切换页面。
namespace DisplayUI {
enum class DeviceCard : uint8_t { Resources, Storage, Wifi, Clock, Sensor, Microphone, Count };
constexpr uint8_t RESOURCE_TASK_PAGE_ROWS = 13;
bool begin();
void setAwake(bool awake);
bool setRotation(bool rotated180);
int menuRowTop(uint8_t index);
uint16_t deviceScrollLimit();
uint8_t deviceAtScroll(uint16_t offset);
void draw(uint32_t now, const IndoorReading &indoor, const WifiStatus &wifi,
          const ClockReading &clock, const WeatherSnapshot &weather,
          const MicrophoneStatus &microphone, const VoiceStatus &voice,
          const ResourceSnapshot &resources,
          uint8_t page, uint8_t indoorStyle, uint8_t theme,
          uint16_t deviceScrollOffset, bool deviceScrolling,
          uint8_t menuSelection, uint16_t menuScrollOffset,
          uint8_t deviceSelection, uint8_t logOffset,
          bool soundEnabled,
          uint8_t soundVolume, bool reverseKnob, bool rotated180,
          uint8_t screenTimeout, uint8_t menuTheme,
          bool lightEnabled, uint8_t lightColor, uint8_t lightBrightness);
}
