#pragma once
#include "display/display.h"
#include "display/canvas.h"
#include "display/theme.h"
#include "diagnostics/device_logs.h"
#include "network/wifi.h"
#include "devices/rgb_light.h"
#include "app/settings.h"
#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
constexpr float kPi = 3.14159265358979323846f;
constexpr float kIndoorTempMin = -10.0f;
constexpr float kIndoorTempMax = 40.0f;
constexpr float kIndoorTempRange = kIndoorTempMax - kIndoorTempMin;
inline float indoorTempFraction(float temperature) {
  return (temperature - kIndoorTempMin) / kIndoorTempRange;
}
template <typename T, typename L, typename H>
T constrain(T value, L low, H high) { return clamp_value(value, low, high); }
using std::min;
using std::max;
namespace UiDrawing {
void pageHeader(GFXcanvas16 &canvas, const char *title);
void textAt(GFXcanvas16 &canvas, const char *text, int x, int y, uint8_t size, uint16_t color);
void radialLine(GFXcanvas16 &canvas, int cx, int cy, float degrees, int inner, int outer, uint16_t color);
void colorArc(GFXcanvas16 &canvas, int cx, int cy, int radius, int width, float start, float end, uint16_t color);
void needle(GFXcanvas16 &canvas, int cx, int cy, float angle, int length, int width);
}
namespace InstrumentDashboard {
void draw(GFXcanvas16 &canvas, const IndoorReading &reading);
}
namespace HomeScreen {
void draw(GFXcanvas16 &canvas, const ClockReading &clock, uint32_t now);
}
namespace AiScreen {
void draw(GFXcanvas16 &canvas, uint32_t now, const VoiceStatus &voice,
          const MicrophoneStatus &microphone);
}
namespace WeatherScreen {
void draw(GFXcanvas16 &canvas, const WeatherSnapshot &weather, const WifiStatus &wifi);
}
namespace StatusScreen {
void draw(GFXcanvas16 &canvas, const IndoorReading &indoor,
          const WifiStatus &wifi, const ClockReading &clock,
          const MicrophoneStatus &microphone, const ResourceSnapshot &resources,
          uint16_t scrollOffset,
          bool scrolling, bool microphonePage,
          bool selecting, uint8_t selection);
}
namespace DeviceLogScreen {
void draw(GFXcanvas16 &canvas, DeviceKind device, uint8_t offset);
}
namespace ResourceTaskScreen {
void draw(GFXcanvas16 &canvas, const ResourceSnapshot &resources, uint8_t offset);
}
namespace HorizontalScales {
void draw(GFXcanvas16 &canvas, const IndoorReading &reading);
}
namespace VerticalMeters {
void draw(GFXcanvas16 &canvas, const IndoorReading &reading);
}
namespace SettingsMenu {
int rowTop(uint8_t index);
void draw(GFXcanvas16 &canvas, uint8_t indoorStyle, uint8_t theme,
          const WifiStatus &wifi, uint8_t selection, uint16_t scrollOffset,
          bool soundEnabled,
          uint8_t soundVolume,
          bool voiceEnabled, bool voiceStopping,
          bool reverseKnob, bool rotated180, uint8_t screenTimeout,
          bool lightEnabled, uint8_t lightColor, uint8_t lightBrightness,
          bool selecting, bool editing);
}
namespace ClockWidget {
void draw(GFXcanvas16 &canvas, const ClockReading &clock, const WifiStatus &wifi,
          uint16_t background, DisplayUI::Page page);
}
namespace WifiScreen { void draw(GFXcanvas16 &canvas); }
namespace StatusScreen {
uint16_t scrollLimit();
uint8_t cardAtScroll(uint16_t offset);
void resourceText(GFXcanvas16 &canvas, const char *text, int x, int y, uint16_t color);
void resourceRight(GFXcanvas16 &canvas, const char *text, int right, int y, uint16_t color);
void resourceTaskRow(GFXcanvas16 &canvas, const ResourceTaskUsage &task,
                     int y);
void drawStorage(GFXcanvas16 &canvas, const StorageReading &storage, int top,
                 bool selecting, uint8_t selection);
void drawStorageDetail(GFXcanvas16 &canvas, const StorageReading &storage, uint8_t selection);
}
