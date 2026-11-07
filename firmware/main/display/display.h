#pragma once
#include <stdint.h>
#include "devices/sht41.h"
#include "network/network.h"
#include "audio/microphone.h"
#include "voice/assistant.h"
#include "diagnostics/resources.h"

// 显示模块只接收数据，负责驱动屏幕、绘制界面及切换页面。
namespace DisplayUI {
enum class Page : uint8_t {
  Home, Ai, Indoor, Weather, Device, Settings,
  DeviceSelect, DeviceLog, ResourceTasks, StorageList, StorageDetail, Wifi,
  Menu, EditStyle, EditTheme, EditVolume, EditTimeout, EditLightColor, EditLightBrightness
};
enum class DeviceCard : uint8_t { Resources, Storage, Wifi, Clock, Sensor, Microphone, Count };
constexpr uint8_t RESOURCE_TASK_PAGE_ROWS = 13;
bool begin();
void setAwake(bool awake);
bool setRotation(bool rotated180);
int menuRowTop(uint8_t index);
uint16_t deviceScrollLimit();
uint8_t deviceAtScroll(uint16_t offset);
struct View {
  Page page = Page::Home;
  uint8_t indoorStyle = 1, theme = 0;
  uint16_t deviceScrollOffset = 0;
  bool deviceScrolling = false;
  uint8_t menuSelection = 0;
  uint16_t menuScrollOffset = 0;
  uint8_t deviceSelection = 0, logOffset = 0;
  bool soundEnabled = true;
  uint8_t soundVolume = 12;
  bool voiceEnabled = true, voiceStopping = false;
  bool reverseKnob = false, rotated180 = false;
  uint8_t screenTimeout = 6;
  bool lightEnabled = false;
  uint8_t lightColor = 4, lightBrightness = 13;
};
struct Frame {
  uint32_t now;
  const IndoorReading &indoor;
  const WifiStatus &wifi;
  const ClockReading &clock;
  const WeatherSnapshot &weather;
  const MicrophoneStatus &microphone;
  const VoiceStatus &voice;
  const ResourceSnapshot &resources;
};
void draw(const Frame &frame, const View &view);
}
