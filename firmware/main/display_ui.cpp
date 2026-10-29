#include "display_ui.h"
#include "wifi_manager.h"
#include "project_config.h"
#include "device_logs.h"
#include "gfx_canvas.h"
#include "app_helpers.h"
#include "rgb_light.h"
#include "driver/spi_master.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

// 各绘图区域和驱动的内部接口仅在本文件内使用。
namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kIndoorTempMin = -10.0f;
constexpr float kIndoorTempMax = 40.0f;
constexpr float kIndoorTempRange = kIndoorTempMax - kIndoorTempMin;
float indoorTempFraction(float temperature) {
  return (temperature - kIndoorTempMin) / kIndoorTempRange;
}
template <typename T, typename L, typename H>
T constrain(T value, L low, H high) { return clamp_value(value, low, high); }
using std::min;
using std::max;
namespace UiTheme {
constexpr uint16_t INK = 0x1124;
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
uint16_t themed(uint16_t color, uint8_t theme) {
  if (theme == 0) return color;
  const int r = ((color >> 11) & 0x1F) * 255 / 31;
  const int g = ((color >> 5) & 0x3F) * 255 / 63;
  const int b = (color & 0x1F) * 255 / 31;
  const int lightness = (77 * r + 150 * g + 29 * b) >> 8;
  if (theme == 1) {
    // 反转明暗而保留通道差，亮色主题仍可区分冷暖强调色。
    const int shift = 255 - 2 * lightness;
    return rgb(constrain(r + shift, 0, 255), constrain(g + shift, 0, 255),
               constrain(b + shift, 0, 255));
  }
  return rgb(constrain(16 + lightness, 0, 255),
             constrain(8 + lightness * 3 / 4, 0, 255), lightness / 6);
}
constexpr uint16_t STATUS_BG = rgb(7, 19, 28);
constexpr uint16_t WEATHER_BG = STATUS_BG;
constexpr uint16_t SCALE_BG = STATUS_BG;
constexpr uint16_t COLUMN_BG = STATUS_BG;
constexpr uint16_t MENU_BG = rgb(8, 22, 31);
}
// 通用绘图工具：只操作调用方传入的画布，没有全局画布。
namespace UiDrawing {
void pageHeader(GFXcanvas16 &canvas, const char *title);
void textAt(GFXcanvas16 &canvas, const char *text, int x, int y, uint8_t size, uint16_t color);
void radialLine(GFXcanvas16 &canvas, int cx, int cy, float degrees, int inner, int outer, uint16_t color);
void colorArc(GFXcanvas16 &canvas, int cx, int cy, int radius, int width, float start, float end, uint16_t color);
void needle(GFXcanvas16 &canvas, int cx, int cy, float angle, int length, int width);
}
namespace DisplayDriver {
bool begin();
bool ready();
void setAwake(bool awake);
bool setRotation(bool rotated180);
GFXcanvas16 &canvas();
void present(uint8_t theme);
void presentRows(uint16_t y, uint16_t height, uint8_t theme);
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
          bool reverseKnob, bool rotated180, uint8_t screenTimeout,
          bool lightEnabled, uint8_t lightColor, uint8_t lightBrightness,
          bool selecting, bool editing);
}
namespace ClockWidget {
void draw(GFXcanvas16 &canvas, const ClockReading &clock, const WifiStatus &wifi,
          uint16_t background, uint8_t page);
}
namespace ScreenController {
bool begin();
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

// ---------- TFT 驱动与整屏画布 ----------
namespace {
constexpr int kStripRows = 16;
GFXcanvas16 frame(AppSettings::DISPLAY_WIDTH, AppSettings::DISPLAY_HEIGHT);
esp_lcd_panel_handle_t panel = nullptr;
SemaphoreHandle_t transferDone = nullptr;
uint16_t *strip = nullptr;
bool initialized = false;
bool rotated = false;
bool rotationChanged = false;
bool IRAM_ATTR onColorDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t *, void *ctx) {
  BaseType_t wake = pdFALSE;
  xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(ctx), &wake);
  return wake == pdTRUE;
}
}

bool DisplayDriver::begin() {
  if (!frame.allocate()) return false;
  transferDone = xSemaphoreCreateBinary();
  strip = static_cast<uint16_t *>(heap_caps_malloc(
      AppSettings::DISPLAY_WIDTH * kStripRows * sizeof(uint16_t),
      MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
  if (!transferDone || !strip) return false;
  spi_bus_config_t bus{};
  bus.mosi_io_num = BoardPins::TFT_DATA;
  bus.miso_io_num = -1;
  bus.sclk_io_num = BoardPins::TFT_CLOCK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = AppSettings::DISPLAY_WIDTH * kStripRows * sizeof(uint16_t) + 8;
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return false;
  esp_lcd_panel_io_handle_t io = nullptr;
  esp_lcd_panel_io_spi_config_t ioConfig{};
  ioConfig.cs_gpio_num = static_cast<gpio_num_t>(BoardPins::TFT_CS);
  ioConfig.dc_gpio_num = static_cast<gpio_num_t>(BoardPins::TFT_DC);
  ioConfig.spi_mode = 0;
  ioConfig.pclk_hz = AppSettings::DISPLAY_SPI_HZ;
  ioConfig.trans_queue_depth = 1;
  ioConfig.on_color_trans_done = onColorDone;
  ioConfig.user_ctx = transferDone;
  ioConfig.lcd_cmd_bits = 8;
  ioConfig.lcd_param_bits = 8;
  if (esp_lcd_new_panel_io_spi(SPI2_HOST, &ioConfig, &io) != ESP_OK) return false;
  esp_lcd_panel_dev_config_t dev{};
  dev.reset_gpio_num = static_cast<gpio_num_t>(BoardPins::TFT_RESET);
  dev.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  dev.data_endian = LCD_RGB_DATA_ENDIAN_LITTLE;
  dev.bits_per_pixel = 16;
  if (esp_lcd_new_panel_st7789(io, &dev, &panel) != ESP_OK) return false;
  if (esp_lcd_panel_reset(panel) != ESP_OK || esp_lcd_panel_init(panel) != ESP_OK) return false;
  // Match the previous physical panel orientation and inversion.
  esp_lcd_panel_mirror(panel, true, true);
  esp_lcd_panel_invert_color(panel, true);
  esp_lcd_panel_disp_on_off(panel, true);
  initialized = true;
  frame.fillScreen(0);
  present(0);
  frame.setTextWrap(false);
  printf("[Display] Canvas %u bytes; internal largest=%u\n",
         AppSettings::DISPLAY_WIDTH * AppSettings::DISPLAY_HEIGHT * 2,
         static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
  return true;
}

bool DisplayDriver::ready() { return initialized; }
void DisplayDriver::setAwake(bool awake) {
  if (initialized) esp_lcd_panel_disp_on_off(panel, awake);
}
bool DisplayDriver::setRotation(bool rotated180) {
  if (!initialized) return false;
  if (rotated == rotated180) return true;
  // Both axes are mirrored in the default upright orientation. Switching
  // both mirrors rotates the panel 180 degrees without changing canvas size.
  if (esp_lcd_panel_mirror(panel, !rotated180, !rotated180) != ESP_OK)
    return false;
  rotated = rotated180;
  rotationChanged = true;
  return true;
}
GFXcanvas16 &DisplayDriver::canvas() { return frame; }
void DisplayDriver::present(uint8_t theme) { presentRows(0, AppSettings::DISPLAY_HEIGHT, theme); }
void DisplayDriver::presentRows(uint16_t y, uint16_t height, uint8_t theme) {
  if (!initialized || y >= AppSettings::DISPLAY_HEIGHT) return;
  height = min<uint16_t>(height, AppSettings::DISPLAY_HEIGHT - y);
  for (uint16_t first = y; first < y + height; first += kStripRows) {
    const uint16_t rows = min<uint16_t>(kStripRows, y + height - first);
    const uint16_t *source = frame.getBuffer() + size_t(first) * AppSettings::DISPLAY_WIDTH;
    for (size_t i = 0; i < size_t(rows) * AppSettings::DISPLAY_WIDTH; ++i)
      strip[i] = theme ? UiTheme::themed(source[i], theme) : source[i];
    if (esp_lcd_panel_draw_bitmap(panel, 0, first, AppSettings::DISPLAY_WIDTH,
                                  first + rows, strip) != ESP_OK) return;
    xSemaphoreTake(transferDone, portMAX_DELAY);
  }
}

// ---------- 绘图辅助 ----------
namespace UiDrawing {
using namespace UiTheme;
void pageHeader(GFXcanvas16 &canvas, const char *title) {
  canvas.setTextSize(2);
  canvas.setTextColor(rgb(82, 211, 221));
  canvas.setCursor(12, 48);
  canvas.print(title);
  canvas.drawFastHLine(12, 77, 216, rgb(35, 79, 91));
}
void textAt(GFXcanvas16 &canvas, const char *text, int x, int y, uint8_t size, uint16_t color) {
  canvas.setTextSize(size);
  canvas.setTextColor(color);
  canvas.setCursor(x - int(strlen(text)) * 3 * size, y);
  canvas.print(text);
}

void radialLine(GFXcanvas16 &canvas, int cx, int cy, float degrees, int inner, int outer, uint16_t color) {
  const float a = degrees * kPi / 180.0f;
  canvas.drawLine(cx + lroundf(cosf(a) * inner), cy + lroundf(sinf(a) * inner),
                cx + lroundf(cosf(a) * outer), cy + lroundf(sinf(a) * outer), color);
}

void colorArc(GFXcanvas16 &canvas, int cx, int cy, int radius, int width, float start, float end, uint16_t color) {
  for (float a = start; a <= end; a += 0.7f) {
    radialLine(canvas, cx, cy, a, radius - width, radius, color);
  }
}

void needle(GFXcanvas16 &canvas, int cx, int cy, float angle, int length, int width) {
  const float a = angle * kPi / 180.0f;
  const float dx = cosf(a), dy = sinf(a);
  const int tipX = cx + lroundf(dx * length), tipY = cy + lroundf(dy * length);
  const int leftX = cx - lroundf(dy * width), leftY = cy + lroundf(dx * width);
  const int rightX = cx + lroundf(dy * width), rightY = cy - lroundf(dx * width);
  // 扁平指针，不绘制投影或金属反光。
  canvas.fillTriangle(tipX, tipY, leftX, leftY, rightX, rightY, INK);
  radialLine(canvas, cx, cy, angle + 180, 0, length / 5, INK);
  canvas.fillCircle(cx, cy, width + 2, INK);
  canvas.fillCircle(cx, cy, width - 1, rgb(225, 232, 228));
}


}

// ---------- HOME 时钟封面 ----------
namespace HomeScreen {
using namespace UiTheme;
void draw(GFXcanvas16 &canvas, const ClockReading &clock, uint32_t now) {
  const uint16_t accent = rgb(82, 211, 221);
  const uint16_t text = rgb(230, 244, 246);
  const uint16_t muted = rgb(143, 179, 187);
  const uint16_t rule = rgb(35, 79, 91);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  const auto centered = [&](const char *value, int y, uint8_t size,
                            uint16_t color) {
    canvas.setTextSize(size);
    canvas.setTextColor(color);
    canvas.setCursor((240 - static_cast<int>(strlen(value)) * 6 * size) / 2, y);
    canvas.print(value);
  };
  centered("HOME", 22, 2, muted);
  canvas.drawFastHLine(38, 58, 164, rule);

  char hoursMinutes[6] = {};
  memcpy(hoursMinutes, clock.time, 5);
  canvas.setTextSize(5);
  canvas.setTextColor(text);
  canvas.setCursor(20, 103);
  canvas.print(hoursMinutes);

  canvas.drawFastVLine(184, 103, 35, rgb(60, 120, 135));
  const char seconds[] = {clock.time[6], clock.time[7], '\0'};
  canvas.setTextSize(2);
  canvas.setTextColor(accent);
  canvas.setCursor(196, 124);
  canvas.print(seconds);

  // 每秒一滴滑到当前堆积区的左边缘，从右向左堆积。
  constexpr int dropX = 20;
  constexpr int dropY = 151;
  constexpr int innerWidth = 198;
  constexpr uint32_t fallMs = 700;
  static int animatedSecond = -1;
  static uint32_t dropStartedAt = 0;
  canvas.drawRoundRect(dropX, dropY, 200, 8, 4, rule);
  int second = 0;
  if (clock.valid) {
    second = min(59, (clock.time[6] - '0') * 10 + (clock.time[7] - '0'));
    if (second != animatedSecond) {
      animatedSecond = second;
      dropStartedAt = now;
    }
    const uint32_t elapsed = now - dropStartedAt;
    const int filled = innerWidth * (second + (elapsed >= fallMs ? 1 : 0)) / 60;
    if (filled)
      canvas.fillRect(dropX + 1 + innerWidth - filled, dropY + 1,
                      filled, 6, rgb(31, 118, 135));
    if (elapsed < fallMs) {
      const int nextFilled = innerWidth * (second + 1) / 60;
      const int landingX = dropX + 1 + innerWidth - nextFilled;
      const int fallX = dropX + 1 +
                        (landingX - dropX - 1) * static_cast<int>(elapsed) / fallMs;
      canvas.fillCircle(fallX, dropY + 4, 2, accent);
    }
  } else animatedSecond = -1;

  canvas.drawFastHLine(38, 205, 164, rule);
  static const char *const months[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                       "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
  const int month = (clock.date[5] - '0') * 10 + (clock.date[6] - '0');
  if (clock.valid && clock.date[4] == '-' && clock.date[7] == '-' &&
      month >= 1 && month <= 12) {
    char dateLine[13];
    snprintf(dateLine, sizeof(dateLine), "%s %c%c %c%c%c%c",
             months[month - 1], clock.date[8], clock.date[9],
             clock.date[0], clock.date[1], clock.date[2], clock.date[3]);
    centered(dateLine, 223, 2, text);
    char weekday[sizeof(clock.weekday)];
    snprintf(weekday, sizeof(weekday), "%s", clock.weekday);
    for (char &c : weekday) {
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    centered(weekday, 253, 2, accent);
  } else {
    centered("DATE NOT SET", 233, 2, muted);
  }
  centered("LOCAL TIME  /  UTC+8", 303, 1, muted);
}
}

// ---------- 按住说话的 AI 页面 ----------
namespace AiScreen {
using namespace UiTheme;
void drawRobot(GFXcanvas16 &canvas, int cx, int cy,
               uint16_t outline, uint16_t eyes) {
  canvas.drawFastVLine(cx, cy - 27, 6, outline);
  canvas.fillCircle(cx, cy - 28, 2, eyes);
  canvas.fillRoundRect(cx - 20, cy - 20, 40, 43, 5, rgb(27, 69, 82));
  canvas.drawRoundRect(cx - 20, cy - 20, 40, 43, 5, outline);
  canvas.fillRect(cx - 14, cy - 8, 7, 5, eyes);
  canvas.fillRect(cx + 7, cy - 8, 7, 5, eyes);
  canvas.fillRect(cx - 23, cy - 6, 3, 12, outline);
  canvas.fillRect(cx + 20, cy - 6, 3, 12, outline);
}

void drawAnimation(GFXcanvas16 &canvas, uint32_t now,
                   const VoiceStatus &voice, const MicrophoneStatus &microphone) {
  const int cx = 191, cy = 134;
  if (voice.stage == VoiceStage::Ready) {
    const uint16_t mutedMic = rgb(101, 158, 169);
    canvas.drawRoundRect(cx - 5, cy - 18, 10, 22, 5, mutedMic);
    canvas.drawLine(cx - 10, cy - 4, cx - 10, cy + 4, mutedMic);
    canvas.drawLine(cx + 10, cy - 4, cx + 10, cy + 4, mutedMic);
    canvas.drawLine(cx - 10, cy + 4, cx - 5, cy + 10, mutedMic);
    canvas.drawLine(cx + 10, cy + 4, cx + 5, cy + 10, mutedMic);
    canvas.drawFastVLine(cx, cy + 10, 7, mutedMic);
    canvas.drawFastHLine(cx - 7, cy + 17, 15, mutedMic);
  } else if (voice.stage == VoiceStage::Recording) {
    const uint16_t green = rgb(105, 230, 157);
    const int level = microphone.receiving ? microphone.level : 0;
    const int pulse = static_cast<int>(now / 140 % 4);
    canvas.fillRoundRect(cx - 5, cy - 18, 10, 22, 5, green);
    canvas.drawLine(cx - 10, cy - 4, cx - 10, cy + 4, green);
    canvas.drawLine(cx + 10, cy - 4, cx + 10, cy + 4, green);
    canvas.drawLine(cx - 10, cy + 4, cx - 5, cy + 10, green);
    canvas.drawLine(cx + 10, cy + 4, cx + 5, cy + 10, green);
    canvas.drawFastVLine(cx, cy + 10, 7, green);
    canvas.drawFastHLine(cx - 7, cy + 17, 15, green);
    for (int i = 0; i < 2; ++i) {
      const int height = 4 + min(16, level * (i + 2) / 13) +
                         ((pulse + i) % 2) * 2;
      const int x = i == 0 ? cx - 19 : cx + 18;
      canvas.drawFastVLine(x, cy - height / 2, height, green);
    }
  } else if (voice.stage == VoiceStage::Uploading) {
    const int phase = static_cast<int>(now / 125 % 8);
    const int radius = 9 + (phase < 4 ? phase : 7 - phase) * 2;
    const uint16_t star = rgb(120 + phase * 9, 215, 244);
    canvas.drawFastVLine(cx, cy - radius, radius * 2 + 1, star);
    canvas.drawFastHLine(cx - radius, cy, radius * 2 + 1, star);
    canvas.fillCircle(cx, cy, 3, rgb(226, 251, 255));
    const uint16_t spark = rgb(112, 176, 197);
    canvas.drawFastVLine(cx - 21, cy - 17, 7, spark);
    canvas.drawFastHLine(cx - 24, cy - 14, 7, spark);
    canvas.drawFastVLine(cx + 20, cy + 11, 7, spark);
    canvas.drawFastHLine(cx + 17, cy + 14, 7, spark);
  } else if (voice.stage == VoiceStage::Playing) {
    const uint16_t outline = rgb(98, 217, 226);
    const uint16_t eyes = rgb(170, 251, 233);
    drawRobot(canvas, cx, cy, outline, eyes);
    const int mouthHeight = 2 + static_cast<int>(voice.speakerLevel) * 11 / 100;
    canvas.fillRoundRect(cx - 11, cy + 8 - mouthHeight / 2,
                         22, mouthHeight, 2, eyes);
  } else if (voice.stage == VoiceStage::Done) {
    const uint16_t green = rgb(105, 230, 157);
    const uint32_t elapsed = now - voice.stageStartedMs;
    drawRobot(canvas, cx, cy, rgb(98, 217, 226), green);
    if (elapsed >= 180) {
      const int progress = elapsed >= 400 ? 100
                          : static_cast<int>((elapsed - 180) * 100 / 220);
      const int x = cx - 11 + progress * 7 / 100;
      const int y = cy + 9 + progress * 5 / 100;
      canvas.drawLine(cx - 11, cy + 9, x, y, green);
      canvas.drawLine(cx - 11, cy + 10, x, y + 1, green);
    }
    if (elapsed >= 400) {
      const int progress = elapsed >= 700 ? 100
                          : static_cast<int>((elapsed - 400) * 100 / 300);
      const int x = cx - 4 + progress * 15 / 100;
      const int y = cy + 14 - progress * 13 / 100;
      canvas.drawLine(cx - 4, cy + 14, x, y, green);
      canvas.drawLine(cx - 4, cy + 15, x, y + 1, green);
    }
    if (elapsed >= 700 && elapsed < 1000) {
      const uint16_t spark = rgb(179, 250, 213);
      canvas.drawFastHLine(cx - 25, cy - 12, 5, spark);
      canvas.drawFastVLine(cx + 23, cy + 9, 5, spark);
    }
  }
}

void draw(GFXcanvas16 &canvas, uint32_t now, const VoiceStatus &voice,
          const MicrophoneStatus &microphone) {
  const uint16_t accent = rgb(82, 211, 221);
  const uint16_t text = rgb(230, 244, 246);
  const uint16_t muted = rgb(143, 179, 187);
  const uint16_t rule = rgb(35, 79, 91);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  canvas.setTextColor(accent);
  canvas.setTextSize(2);
  canvas.setCursor(12, 48);
  canvas.print("VOICE AI");
  canvas.drawFastHLine(12, 77, 216, rule);

  canvas.fillRoundRect(12, 95, 216, 75, 7, rgb(15, 43, 57));
  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(25, 105);
  canvas.print("VOICE SESSION");
  canvas.setTextColor(voice.stage == VoiceStage::Error ? rgb(255, 166, 132)
                                                       : accent);
  canvas.setTextSize(2);
  canvas.setCursor(25, 128);
  canvas.print(voice.message);
  if (voice.httpStatus) {
    char code[12];
    snprintf(code, sizeof(code), "HTTP %u",
             static_cast<unsigned>(voice.httpStatus));
    canvas.setTextSize(1);
    canvas.setCursor(25, 151);
    canvas.print(code);
  }
  drawAnimation(canvas, now, voice, microphone);

  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(13, 187);
  canvas.print("RECORDING LIMIT  15 SEC");
  canvas.fillRoundRect(13, 202, 214, 7, 3, rule);
  if (voice.stage == VoiceStage::Recording) {
    const int width = min(214, static_cast<int>(voice.recordedMs) * 214 / 15000);
    if (width) canvas.fillRoundRect(13, 202, width, 7, 3, accent);
  }
  canvas.setCursor(13, 222);
  canvas.print("MIC INPUT");
  canvas.fillRoundRect(13, 237, 214, 7, 3, rule);
  if (voice.stage == VoiceStage::Recording && microphone.receiving) {
    const int width = static_cast<int>(microphone.level) * 214 / 100;
    if (width) canvas.fillRoundRect(13, 237, width, 7, 3, accent);
  }
  canvas.setCursor(13, 257);
  canvas.print("SPEAKER LEVEL");
  canvas.fillRoundRect(13, 272, 214, 7, 3, rule);
  if (voice.stage == VoiceStage::Playing) {
    const int width = static_cast<int>(voice.speakerLevel) * 214 / 100;
    if (width) canvas.fillRoundRect(13, 272, width, 7, 3, accent);
  }
  canvas.drawFastHLine(12, 290, 216, rule);
  canvas.setTextColor(text);
  canvas.setCursor(13, 301);
  canvas.print("HOLD: TALK  RELEASE: SEND");
}
}

// ---------- 机械温湿度仪表 ----------
namespace InstrumentDashboard {
using namespace UiDrawing;
using namespace UiTheme;
void draw(GFXcanvas16 &canvas, const IndoorReading &reading) {
  // 刻度数字与刻度线比原来的 INK 深约 20%，指针仍使用原色。
  const uint16_t scaleInk = rgb(13, 29, 26);
  const float temperature = reading.temperature;
  const float humidity = reading.humidity;
  const bool valid = reading.valid;
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  pageHeader(canvas, "INDOOR");

  const int cx = 120, cy = 181;
  canvas.fillCircle(cx, cy + 3, 87, rgb(1, 8, 12));
  // 恢复原来的金属同心边框，表盘内部保持均匀纯色。
  for (int r = 86; r >= 78; --r) {
    const int shade = r >= 84 ? 165 + (86 - r) * 20
                    : r >= 80 ? 222 - (84 - r) * 12 : 92;
    canvas.drawCircle(cx, cy, r, rgb(shade - 12, shade, shade + 4));
  }
  canvas.fillCircle(cx, cy, 77, rgb(40, 57, 62));
  canvas.drawCircle(cx, cy, 76, rgb(89, 114, 121));
  canvas.fillCircle(cx, cy, 74, rgb(225, 232, 228));

  // 大表盘：每 10°C 分成 5 格，即每小格 2°C。
  colorArc(canvas, cx, cy, 54, 5, 135, 300, rgb(13, 134, 196));
  colorArc(canvas, cx, cy, 54, 5, 300, 321, rgb(67, 159, 107));
  colorArc(canvas, cx, cy, 54, 5, 321, 405, rgb(216, 69, 43));
  for (int i = 0; i <= 25; ++i) {
    const float a = 135 + i * 270.0f / 25;
    radialLine(canvas, cx, cy, a, i % 5 == 0 ? 57 : 60, 65, scaleInk);
  }
  // 每个数值标记都与一条长刻度对齐。
  constexpr int markedTemps[] = {-10, 0, 10, 20, 30, 40};
  for (const int markedTemp : markedTemps) {
    const float a = 135 + indoorTempFraction(markedTemp) * 270.0f;
    const float radians = a * kPi / 180.0f;
    char label[8];
    snprintf(label, sizeof(label), "%d", markedTemp);
    textAt(canvas, label, cx + lroundf(cosf(radians) * 72),
           cy + lroundf(sinf(radians) * 72) - 3, 1, scaleInk);
  }
  textAt(canvas, "SHT41", cx, 151, 2, rgb(48, 87, 104));
  textAt(canvas, "THERMO / HYGRO", cx, 169, 1, rgb(77, 106, 115));
  textAt(canvas, "C", 72, 244, 1, scaleInk);
  canvas.drawCircle(66, 243, 1, scaleInk);
  if (valid) {
    needle(canvas, cx, cy,
           135 + constrain(indoorTempFraction(temperature), 0.0f, 1.0f) * 270.0f,
           51, 3);
  } else {
    canvas.fillCircle(cx, cy, 5, INK);
  }

  // 下方嵌入湿度小表盘：0～100%RH。
  const int hx = 120, hy = 229;
  canvas.fillCircle(hx + 1, hy + 2, 30, rgb(87, 106, 111));
  canvas.fillCircle(hx, hy, 30, rgb(125, 148, 154));
  canvas.drawCircle(hx, hy, 29, rgb(190, 204, 199));
  canvas.drawCircle(hx, hy, 28, rgb(225, 232, 228));
  canvas.drawCircle(hx, hy, 27, rgb(160, 182, 184));
  canvas.drawCircle(hx, hy, 26, rgb(113, 139, 147));
  canvas.fillCircle(hx, hy, 25, rgb(225, 232, 228));
  colorArc(canvas, hx, hy, 19, 2, 135, 216, rgb(216, 115, 57));
  colorArc(canvas, hx, hy, 19, 2, 216, 324, rgb(67, 159, 107));
  colorArc(canvas, hx, hy, 19, 2, 324, 405, rgb(13, 134, 196));
  for (int i = 0; i <= 20; ++i) {
    const float a = 135 + i * 13.5f;
    radialLine(canvas, hx, hy, a, i % 4 == 0 ? 21 : 23, 24, scaleInk);
  }
  textAt(canvas, "0", 99, 242, 1, scaleInk);
  textAt(canvas, "50", 120, 203, 1, scaleInk);
  textAt(canvas, "100", 141, 242, 1, scaleInk);
  textAt(canvas, "%RH", hx, 239, 1, rgb(50, 79, 88));
  if (valid) {
    needle(canvas, hx, hy, 135 + constrain(humidity, 0.0f, 100.0f) * 2.7f, 16, 2);
  } else {
    textAt(canvas, "--", hx, hy - 4, 1, INK);
  }

  // 表盘下方的数字窗口显示实际读数，不受指针量程限制。
  canvas.fillRoundRect(8, 277, 108, 36, 5, rgb(18, 39, 48));
  canvas.fillRoundRect(124, 277, 108, 36, 5, rgb(18, 39, 48));
  textAt(canvas, "TEMPERATURE", 62, 281, 1, rgb(136, 165, 177));
  textAt(canvas, "HUMIDITY", 178, 281, 1, rgb(136, 165, 177));
  char value[20];
  if (valid) snprintf(value, sizeof(value), "%.1f C", temperature);
  else snprintf(value, sizeof(value), "-- C");
  textAt(canvas, value, 62, 294, 2, rgb(255, 193, 112));
  if (valid) snprintf(value, sizeof(value), "%.1f%%", humidity);
  else snprintf(value, sizeof(value), "--%%");
  textAt(canvas, value, 178, 294, 2, rgb(97, 218, 230));

}

}

// ---------- 天气页面 ----------
namespace {
const char *weatherName(int code) {
  if (code == 0) return "CLEAR";
  if (code == 1) return "MOSTLY CLEAR";
  if (code == 2) return "PARTLY CLOUDY";
  if (code == 3) return "OVERCAST";
  if (code == 45 || code == 48) return "FOG";
  if (code >= 51 && code <= 57) return "DRIZZLE";
  if (code >= 61 && code <= 67) return "RAIN";
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "SNOW";
  if (code >= 80 && code <= 82) return "RAIN SHOWERS";
  if (code >= 95) return "THUNDERSTORM";
  return "WEATHER";
}
}
namespace WeatherScreen {
using namespace UiDrawing;
using namespace UiTheme;
void draw(GFXcanvas16 &canvas, const WeatherSnapshot &weather, const WifiStatus &wifi) {
  const uint16_t text = rgb(229, 247, 246);
  const uint16_t accent = rgb(170, 251, 233);
  const uint16_t muted = rgb(146, 184, 180);
  const uint16_t rule = rgb(40, 83, 79);
  canvas.fillScreen(WEATHER_BG);
  canvas.setTextWrap(false);
  pageHeader(canvas, "WEATHER");
  canvas.setTextColor(text);
  canvas.setTextSize(2);
  canvas.setCursor(12, 95);
  canvas.print(weather.location.valid ? weather.location.city : "LOCATION");
  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(12, 117);
  if (!weather.reading.valid) canvas.print("OUTDOOR WEATHER");
  else if (weather.reading.code == 0)
    canvas.print(weather.reading.day ? "CLEAR DAY" : "CLEAR NIGHT");
  else canvas.print(weatherName(weather.reading.code));
  if (weather.reading.valid) {
    // 天气图标放在城市右侧，不占用主要读数区。
    const int iconX = 205, iconY = 116;
    if (weather.reading.code <= 2) {
      if (weather.reading.day) {
        canvas.fillCircle(iconX, iconY, 13, rgb(255, 204, 104));
        for (int a = 0; a < 360; a += 45)
          radialLine(canvas, iconX, iconY, a, 17, 21, rgb(255, 204, 104));
      } else {
        canvas.fillCircle(iconX - 4, iconY + 4, 15, accent);
        canvas.fillCircle(iconX + 4, iconY - 3, 15, WEATHER_BG);
      }
    }
    if (weather.reading.code != 0) {
      const uint16_t cloud = rgb(176, 202, 214);
      canvas.fillCircle(iconX - 8, iconY + 7, 10, cloud);
      canvas.fillCircle(iconX + 6, iconY + 3, 12, cloud);
      canvas.fillRoundRect(iconX - 17, iconY + 7, 37, 10, 4, cloud);
      if (weather.reading.code >= 51) {
        canvas.drawLine(iconX - 7, iconY + 20, iconX - 11, iconY + 27,
                        rgb(75, 179, 239));
        canvas.drawLine(iconX + 8, iconY + 20, iconX + 4, iconY + 27,
                        rgb(75, 179, 239));
      }
    }
  }

  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(12, 136);
  canvas.print("OUTDOOR TEMPERATURE");
  if (!weather.reading.valid) {
    canvas.setTextColor(accent);
    canvas.setTextSize(4);
    canvas.setCursor(12, 157);
    canvas.print("--.- C");
    canvas.setTextColor(muted);
    canvas.setTextSize(1);
    canvas.setCursor(12, 206);
    canvas.print(weather.status);
  } else {
    char value[32];
    snprintf(value, sizeof(value), "%.1f", weather.reading.temperature);
    canvas.setTextColor(accent);
    canvas.setTextSize(5);
    canvas.setCursor(12, 157);
    canvas.print(value);
    const int unitX = canvas.getCursorX() + 5;
    canvas.drawCircle(unitX + 3, 164, 3, accent);
    canvas.setTextSize(2);
    canvas.setCursor(unitX + 12, 171);
    canvas.print('C');
    uint32_t ageMinutes = (uptime_ms() - weather.reading.updatedMillis) / 60000;
    const time_t nowUtc = time(nullptr);
    const bool timeKnown = weather.reading.updatedUtc > 0 &&
                           nowUtc >= static_cast<time_t>(weather.reading.updatedUtc);
    if (timeKnown)
      ageMinutes = static_cast<uint32_t>((nowUtc - weather.reading.updatedUtc) / 60);
    canvas.setTextColor(muted);
    canvas.setTextSize(1);
    canvas.setCursor(12, 206);
    if (!wifi.connected) canvas.print("OFFLINE / CACHED WEATHER");
    else if (weather.reading.restored && !timeKnown)
      canvas.print("CACHED / TIME UNKNOWN");
    else if (weather.reading.restored && ageMinutes >= 1440) {
      snprintf(value, sizeof(value), "CACHED / %lu DAYS AGO",
               (unsigned long)(ageMinutes / 1440));
      canvas.print(value);
    } else if (weather.reading.restored) {
      snprintf(value, sizeof(value), "CACHED / %lu MIN AGO",
               (unsigned long)ageMinutes);
      canvas.print(value);
    } else if (ageMinutes == 0) canvas.print("UPDATED JUST NOW");
    else {
      snprintf(value, sizeof(value), "%s %lu MIN AGO",
               ageMinutes >= 30 ? "STALE /" : "UPDATED",
               (unsigned long)ageMinutes);
      canvas.print(value);
    }
  }
  canvas.drawFastHLine(12, 228, 216, rule);
  canvas.drawFastVLine(120, 243, 55, rule);
  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(12, 248);
  canvas.print("HUMIDITY");
  canvas.setCursor(132, 248);
  canvas.print("WIND");
  canvas.setTextColor(text);
  canvas.setTextSize(3);
  canvas.setCursor(12, 269);
  if (weather.reading.valid) {
    char value[16];
    snprintf(value, sizeof(value), "%.0f%%", weather.reading.humidity);
    canvas.print(value);
    snprintf(value, sizeof(value), "%.1f", weather.reading.wind);
    canvas.setCursor(132, 269);
    canvas.print(value);
    canvas.setTextSize(1);
    canvas.print(" km/h");
  } else {
    canvas.print("--%");
    canvas.setCursor(132, 269);
    canvas.print("--");
  }
  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(9, 307);
  canvas.print("IP-API / ");
  canvas.print("OPEN-METEO");
}
}

// ---------- 设备信息页 ----------
namespace StatusScreen {
using namespace UiTheme;
constexpr int kResourceTop = 95;
constexpr int kResourceHeight = 212;
constexpr int kResourceFrameHeight = kResourceHeight - 3;
constexpr int kCardGap = 6;
constexpr int kStorageTop = kResourceTop + kResourceHeight + kCardGap;
constexpr int kDetailTop = 72;
constexpr int kDetailPitch = 19;
constexpr int kBottomPadding = 19;
constexpr int cardHeight(int rows) {
  return kDetailTop + (rows - 1) * kDetailPitch + 8 + kBottomPadding;
}
constexpr int kWifiHeight = cardHeight(3);
constexpr int kStorageHeight = 212;
constexpr int kStorageFrameHeight = kResourceFrameHeight;
constexpr int kWifiTop = kStorageTop + kStorageHeight + kCardGap;
constexpr int kClockHeight = cardHeight(2);
constexpr int kSensorHeight = cardHeight(3);
constexpr int kMicHeight = cardHeight(5);
constexpr int kClockTop = kWifiTop + kWifiHeight + kCardGap;
constexpr int kSensorTop = kClockTop + kClockHeight + kCardGap;
constexpr int kMicTop = kSensorTop + kSensorHeight + kCardGap;

void resourceText(GFXcanvas16 &canvas, const char *text, int x, int y,
                  uint16_t color) {
  canvas.setTextSize(1);
  canvas.setTextColor(color);
  canvas.setCursor(x, y);
  canvas.print(text);
}

void resourceRight(GFXcanvas16 &canvas, const char *text, int right, int y,
                   uint16_t color) {
  resourceText(canvas, text, right - static_cast<int>(strlen(text)) * 6, y, color);
}

void resourceMemoryRow(GFXcanvas16 &canvas, int top, const char *label,
                       uint32_t used, uint32_t total) {
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t accent = rgb(92, 217, 223);
  resourceText(canvas, label, 20, top, muted);
  char value[48];
  if (!total) {
    resourceRight(canvas, "NOT AVAILABLE / --%", 220, top, muted);
  } else {
    const uint8_t percent = static_cast<uint8_t>(
        min<uint64_t>(100, (static_cast<uint64_t>(used) * 100 + total / 2) / total));
    if (total >= 1024 * 1024) {
      const uint32_t usedTenths = (static_cast<uint64_t>(used) * 10 + 524288) / 1048576;
      const uint32_t totalTenths = (static_cast<uint64_t>(total) * 10 + 524288) / 1048576;
      snprintf(value, sizeof(value), "%lu.%lu/%lu.%lu MB / %2u%%",
               static_cast<unsigned long>(usedTenths / 10),
               static_cast<unsigned long>(usedTenths % 10),
               static_cast<unsigned long>(totalTenths / 10),
               static_cast<unsigned long>(totalTenths % 10),
               static_cast<unsigned>(percent));
    } else {
      snprintf(value, sizeof(value), "%lu/%lu KB / %2u%%",
               static_cast<unsigned long>(used / 1024),
               static_cast<unsigned long>(total / 1024),
               static_cast<unsigned>(percent));
    }
    resourceRight(canvas, value, 220, top, text);
  }
  canvas.fillRoundRect(20, top + 12, 200, 5, 2, rgb(32, 62, 72));
  const int filled = total ? min<uint64_t>(200, static_cast<uint64_t>(used) * 200 / total) : 0;
  if (filled > 0)
    canvas.fillRoundRect(20, top + 12, filled, 5, 2, accent);
}

void resourceTaskRow(GFXcanvas16 &canvas, const ResourceTaskUsage &task,
                     int y, bool memoryValid) {
  const uint16_t text = rgb(230, 246, 248);
  char value[32];
  resourceText(canvas, task.name, 20, y, text);
  if (task.cpuValid)
    snprintf(value, sizeof(value), "%u.%u",
             static_cast<unsigned>(task.cpuTenths / 10),
             static_cast<unsigned>(task.cpuTenths % 10));
  else snprintf(value, sizeof(value), "--");
  resourceRight(canvas, value, 145, y, text);
  if (memoryValid)
    snprintf(value, sizeof(value), "%lu.%lu",
             static_cast<unsigned long>(task.memoryBytes / 1024),
             static_cast<unsigned long>((task.memoryBytes % 1024) * 10 / 1024));
  else snprintf(value, sizeof(value), "--");
  resourceRight(canvas, value, 220, y, text);
}

void drawResources(GFXcanvas16 &canvas, const ResourceSnapshot &resources, int top) {
  if (top >= 307 || top + kResourceHeight <= 95) return;
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t border = rgb(44, 82, 94);
  const uint16_t accent = rgb(92, 217, 223);
  canvas.fillRoundRect(10, top, 220, kResourceFrameHeight, 6, rgb(15, 37, 48));
  canvas.drawRoundRect(10, top, 220, kResourceFrameHeight, 6, border);
  resourceText(canvas, "SYSTEM RESOURCES", 20, top + 14, muted);
  char value[32];
  for (uint8_t core = 0; core < 2; ++core) {
    const int x = 20 + core * 106;
    resourceText(canvas, core ? "CPU1" : "CPU0", x, top + 33, muted);
    if (resources.cpuValid[core])
      snprintf(value, sizeof(value), "%u%%",
               static_cast<unsigned>(resources.cpuPercent[core]));
    else snprintf(value, sizeof(value), "--%%");
    resourceRight(canvas, value, x + 94, top + 33, text);
    canvas.fillRoundRect(x, top + 45, 94, 5, 2, rgb(32, 62, 72));
    const int filled = resources.cpuValid[core]
        ? min(94, (static_cast<int>(resources.cpuPercent[core]) * 94 + 50) / 100) : 0;
    if (filled > 0)
      canvas.fillRoundRect(x, top + 45, filled, 5, 2, accent);
  }
  resourceMemoryRow(canvas, top + 55, "RAM", resources.ramUsed, resources.ramTotal);
  resourceMemoryRow(canvas, top + 77, "PSRAM", resources.psramUsed, resources.psramTotal);
  canvas.drawFastHLine(20, top + 104, 200, border);
  resourceText(canvas, "TASK", 20, top + 112, muted);
  resourceRight(canvas, "CPU%", 145, top + 112, muted);
  resourceRight(canvas, "MEM(KB)", 220, top + 112, muted);
  if (!resources.tasksValid) {
    resourceText(canvas, "TASK STATS UNAVAILABLE", 20, top + 126, muted);
  } else {
    for (uint8_t i = 0; i < resources.listedTasks; ++i) {
      const ResourceTaskUsage &task = resources.tasks[i];
      const int y = top + 126 + i * 14;
      resourceTaskRow(canvas, task, y, resources.taskMemoryValid);
    }
  }
  snprintf(value, sizeof(value), "TOP %u/%u TASKS",
           static_cast<unsigned>(resources.listedTasks),
           static_cast<unsigned>(resources.taskCount));
  resourceText(canvas, value, 20, top + 188, muted);
  snprintf(value, sizeof(value), "UP %lu:%02lu:%02lu",
           static_cast<unsigned long>(resources.uptimeSeconds / 3600),
           static_cast<unsigned long>(resources.uptimeSeconds / 60 % 60),
           static_cast<unsigned long>(resources.uptimeSeconds % 60));
  resourceRight(canvas, value, 220, top + 188, muted);
}

void cardHeading(GFXcanvas16 &canvas, int top, int height,
                 const char *title, const char *state, uint16_t stateColor,
                 bool selected, uint16_t card, uint16_t border,
                 uint16_t muted, uint16_t accent) {
  canvas.fillRoundRect(10, top, 220, height, 6, card);
  canvas.drawRoundRect(10, top, 220, height, 6, border);
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(20, top + 14);
  canvas.print(title);
  canvas.setTextSize(2);
  canvas.setTextColor(stateColor);
  canvas.setCursor(20, top + 33);
  canvas.print(state);
  canvas.drawFastHLine(20, top + 59, 200, border);
  if (selected) {
    canvas.drawRoundRect(10, top, 220, height, 6, accent);
    canvas.drawRoundRect(11, top + 1, 218, height - 2, 5, accent);
  }
}

void cardRow(GFXcanvas16 &canvas, int top, int row,
             const char *label, const char *value, uint16_t valueColor,
             uint16_t muted) {
  const int y = top + kDetailTop + row * kDetailPitch;
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(20, y);
  canvas.print(label);
  canvas.setTextColor(valueColor);
  canvas.setCursor(95, y);
  canvas.print(value);
}

void storageSize(char *value, size_t length, uint32_t bytes) {
  if (bytes >= 1048576) {
    const uint32_t hundredths = (bytes * 100ULL + 524288) / 1048576;
    snprintf(value, length, "%lu.%02luM", static_cast<unsigned long>(hundredths / 100),
             static_cast<unsigned long>(hundredths % 100));
  }
  else
    snprintf(value, length, "%luK", static_cast<unsigned long>((bytes + 1023ULL) / 1024));
}

void drawStorage(GFXcanvas16 &canvas, const StorageReading &storage, int top,
                 bool selecting = false, uint8_t selected = 0) {
  if (top >= 307 || top + kStorageHeight <= 95) return;
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t accent = rgb(92, 217, 223);
  // 8 字符分区名；容量列各留 5 字符，列间至少 8px。
  constexpr int sizeRight = 106, usedRight = 144, availRight = 182, percentRight = 220;
  char value[32];
  if (storage.flashValid)
    snprintf(value, sizeof(value), "FLASH %lu MB", static_cast<unsigned long>(storage.flashBytes / 1048576));
  else snprintf(value, sizeof(value), "FLASH --");
  cardHeading(canvas, top, kStorageFrameHeight, "STORAGE / PARTITIONS", value, accent, false,
              rgb(15, 37, 48), rgb(44, 82, 94), muted, accent);
  resourceText(canvas, "PART", 20, top + 72, muted);
  resourceRight(canvas, "SIZE", sizeRight, top + 72, muted);
  resourceRight(canvas, "USED", usedRight, top + 72, muted);
  resourceRight(canvas, "AVAIL", availRight, top + 72, muted);
  resourceRight(canvas, "USE%", percentRight, top + 72, muted);
  canvas.drawFastHLine(20, top + 83, 200, rgb(44, 82, 94));
  const uint8_t first = selecting && selected >= 3 ? selected - 2 : 0;
  const uint8_t rows = min<uint8_t>(3, storage.partitionCount > first ? storage.partitionCount - first : 0);
  for (uint8_t row = 0; row < rows; ++row) {
    const uint8_t index = first + row;
    const StoragePartition &part = storage.partitions[index];
    const int y = top + 94 + row * 24;
    if (selecting && index == selected) canvas.fillRect(16, y - 4, 210, 17, rgb(32, 62, 72));
    snprintf(value, sizeof(value), "%.8s", part.name);
    resourceText(canvas, value, 20, y, text);
    storageSize(value, sizeof(value), part.size);
    resourceRight(canvas, value, sizeRight, y, text);
    const bool known = part.running && storage.firmwareValid;
    if (known) storageSize(value, sizeof(value), storage.firmwareBytes);
    else snprintf(value, sizeof(value), "--");
    resourceRight(canvas, value, usedRight, y, text);
    if (known) storageSize(value, sizeof(value), part.size - storage.firmwareBytes);
    else snprintf(value, sizeof(value), "--");
    resourceRight(canvas, value, availRight, y, text);
    if (known && part.size) snprintf(value, sizeof(value), "%u%%",
        static_cast<unsigned>(storage.firmwareBytes * 100ULL / part.size));
    else snprintf(value, sizeof(value), "--");
    resourceRight(canvas, value, percentRight, y, text);
  }
  if (!storage.partitionCount) resourceText(canvas, "NO PARTITION DATA", 20, top + 94, muted);
  canvas.drawFastHLine(20, top + 160, 200, rgb(44, 82, 94));
  resourceText(canvas, storage.partitionsTruncated ? "PARTITION LIST TRUNCATED" : "FAT: UNMOUNTED", 20, top + 188, muted);
}

void drawStorageDetail(GFXcanvas16 &canvas, const StorageReading &storage, uint8_t index) {
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  UiDrawing::pageHeader(canvas, "STORAGE DETAIL");
  if (index >= storage.partitionCount) return;
  const StoragePartition &part = storage.partitions[index];
  const bool nvs = part.type == 1 && part.subtype == 2;
  const bool knownNvs = nvs && strcmp(part.name, "nvs") == 0 && storage.nvsValid;
  const bool image = part.running && storage.firmwareValid;
  const bool fat = part.type == 1 && part.subtype == 0x81;
  const uint16_t text = rgb(230, 246, 248), muted = rgb(146, 180, 190), accent = rgb(92, 217, 223);
  char value[40];
  snprintf(value, sizeof(value), "PARTITION / %s", part.name);
  cardHeading(canvas, 95, 212, value, part.running ? "RUNNING APP" : nvs ? "KEY-VALUE" : fat ? "NOT MOUNTED" : "PARTITION",
              accent, false, rgb(15, 37, 48), rgb(44, 82, 94), muted, accent);
  auto row = [&](uint8_t i, const char *label, const char *content) {
    resourceText(canvas, label, 20, 168 + i * 18, muted);
    resourceRight(canvas, content, 220, 168 + i * 18, text);
  };
  if (part.type == 0 && part.subtype == 0) snprintf(value, sizeof(value), "app/factory");
  else if (nvs) snprintf(value, sizeof(value), "data/nvs");
  else if (fat) snprintf(value, sizeof(value), "data/fat");
  else snprintf(value, sizeof(value), "%02X/%02X", part.type, part.subtype);
  row(0, "TYPE", value);
  storageSize(value, sizeof(value), part.size); row(1, "CAPACITY", value);
  if (knownNvs) snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(storage.nvsUsedEntries));
  else if (image) storageSize(value, sizeof(value), storage.firmwareBytes);
  else snprintf(value, sizeof(value), "--");
  row(2, nvs ? "USED ENTRY" : "USED", value);
  if (knownNvs) snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(storage.nvsFreeEntries));
  else if (image) storageSize(value, sizeof(value), part.size - storage.firmwareBytes);
  else snprintf(value, sizeof(value), "--");
  row(3, nvs ? "FREE ENTRY" : "AVAIL", value);
  if (knownNvs && storage.nvsTotalEntries) snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(storage.nvsUsedEntries * 100ULL / storage.nvsTotalEntries));
  else if (image && part.size) snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(storage.firmwareBytes * 100ULL / part.size));
  else snprintf(value, sizeof(value), "--");
  row(4, nvs ? "ENTRY USE" : "USE", value);
  row(5, "MOUNT", fat ? "UNMOUNTED" : "N/A");
  snprintf(value, sizeof(value), "0x%lX", static_cast<unsigned long>(part.address)); row(6, "OFFSET", value);
  resourceText(canvas, "CLICK: BACK", 14, 311, muted);
}

void draw(GFXcanvas16 &canvas, const IndoorReading &indoor,
          const WifiStatus &wifi, const ClockReading &clock,
          const MicrophoneStatus &microphone, const ResourceSnapshot &resources,
          uint16_t scrollOffset,
          bool scrolling, bool microphonePage, bool selecting,
          uint8_t selection) {
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t accent = rgb(92, 217, 223);
  const uint16_t good = rgb(116, 219, 164);
  const uint16_t warning = rgb(255, 187, 104);
  const uint16_t card = rgb(15, 37, 48);
  const uint16_t border = rgb(44, 82, 94);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  UiDrawing::pageHeader(canvas, selecting ? "SELECT DEVICE" : "DEVICE STATUS");

  if (selecting && selection == static_cast<uint8_t>(DisplayUI::DeviceCard::Resources)) {
    drawResources(canvas, resources, kResourceTop);
    canvas.drawRoundRect(10, kResourceTop, 220, kResourceFrameHeight, 6, accent);
    canvas.drawRoundRect(11, kResourceTop + 1, 218, kResourceFrameHeight - 2, 5, accent);
    resourceText(canvas, "TURN: DEVICE  CLICK: OPEN", 14, 311, muted);
    return;
  }

  if (selecting && selection == static_cast<uint8_t>(DisplayUI::DeviceCard::Storage)) {
    drawStorage(canvas, resources.storage, 95);
    canvas.drawRoundRect(10, 95, 220, kStorageFrameHeight, 6, accent);
    canvas.drawRoundRect(11, 96, 218, kStorageFrameHeight - 2, 5, accent);
    resourceText(canvas, "TURN: DEVICE  CLICK: OPEN", 14, 311, muted);
    return;
  }

  if (microphonePage) {
    constexpr int micTop = 95;
    cardHeading(canvas, micTop, kMicHeight, "INMP441 MICROPHONE",
                microphone.ready ? "I2S READY" : "I2S ERROR",
                microphone.ready ? good : warning,
                selecting && selection == static_cast<uint8_t>(DisplayUI::DeviceCard::Microphone),
                card, border, muted, accent);
    cardRow(canvas, micTop, 0, "SAMPLES",
            microphone.receiving ? "ACTIVE" : "NONE", text, muted);
    cardRow(canvas, micTop, 1, "CHANNEL",
            microphone.channel == 1 ? "LEFT" : microphone.channel == 2
                ? "RIGHT" : "--", text, muted);
    char value[24];
    snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(microphone.level));
    cardRow(canvas, micTop, 2, "LEVEL", value, text, muted);
    snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(microphone.peak));
    cardRow(canvas, micTop, 3, "PEAK", value, text, muted);
    snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(microphone.framesRead));
    cardRow(canvas, micTop, 4, "FRAMES", value, text, muted);
    resourceText(canvas, selecting ? "TURN: DEVICE  CLICK: OPEN"
                                   : "CLICK: PREV  HOLD: SELECT", 14, 311, muted);
    return;
  }

  // Every device uses the microphone card's title, state, divider and row grid.
  // In selection mode, keep the highlighted card fully inside the viewport.
  const int shift = selecting
      ? selection == 4 ? kSensorTop + kSensorHeight - 307
        : selection == 3 ? kClockTop + kClockHeight - 307
        : kWifiTop - 95
      : static_cast<int>(scrollOffset);
  if (!selecting) {
    drawResources(canvas, resources, kResourceTop - shift);
    drawStorage(canvas, resources.storage, kStorageTop - shift);
  }
  const int wifiTop = kWifiTop - shift;
  cardHeading(canvas, wifiTop, kWifiHeight, "WI-FI",
              wifi.connected ? "CONNECTED" : "OFFLINE",
              wifi.connected ? good : warning,
              selecting && selection == 2, card, border, muted, accent);
  char wifiValue[32];
  snprintf(wifiValue, sizeof(wifiValue), "%.22s", wifi.ssid);
  cardRow(canvas, wifiTop, 0, "SSID", wifiValue, text, muted);
  cardRow(canvas, wifiTop, 1, "IP", wifi.connected ? wifi.ip : "--", text, muted);
  if (wifi.connected)
    snprintf(wifiValue, sizeof(wifiValue), "%d dBm / %u OF 4",
             wifi.rssi, static_cast<unsigned>(wifi.signalBars));
  else
    snprintf(wifiValue, sizeof(wifiValue), "%.22s", wifi.message);
  cardRow(canvas, wifiTop, 2, wifi.connected ? "SIGNAL" : "DETAIL",
          wifiValue, text, muted);

  const int clockTop = kClockTop - shift;
  cardHeading(canvas, clockTop, kClockHeight, "CLOCK / UTC+8",
              clock.valid ? "RUNNING" : "NOT SET",
              clock.valid ? good : warning,
              selecting && selection == 3, card, border, muted, accent);
  cardRow(canvas, clockTop, 0, "LAST NTP",
          clock.ntpSynced ? clock.lastNtp : wifi.connected ? "WAITING" : "OFFLINE",
          clock.ntpSynced ? text : warning, muted);
  cardRow(canvas, clockTop, 1, "NTP SOURCE", AppSettings::NTP_SERVER, text, muted);

  const int sensorTop = kSensorTop - shift;
  cardHeading(canvas, sensorTop, kSensorHeight, "SHT41 SENSOR",
              indoor.connected ? "CONNECTED" : "OFFLINE",
              indoor.connected ? good : warning,
              selecting && selection == 4, card, border, muted, accent);
  cardRow(canvas, sensorTop, 0, "I2C ADDR", "0x44", text, muted);
  char value[24];
  if (indoor.valid) snprintf(value, sizeof(value), "%.1f C", indoor.temperature);
  else snprintf(value, sizeof(value), "--");
  cardRow(canvas, sensorTop, 1, "TEMP", value,
          indoor.valid ? text : warning, muted);
  if (indoor.valid) snprintf(value, sizeof(value), "%.1f%%", indoor.humidity);
  else snprintf(value, sizeof(value), "--");
  cardRow(canvas, sensorTop, 2, "HUMIDITY", value,
          indoor.valid ? text : warning, muted);

  if (!selecting) {
    const int micTop = kMicTop - shift;
    cardHeading(canvas, micTop, kMicHeight, "INMP441 MICROPHONE",
                microphone.ready ? "I2S READY" : "I2S ERROR",
                microphone.ready ? good : warning,
                false, card, border, muted, accent);
    cardRow(canvas, micTop, 0, "SAMPLES",
            microphone.receiving ? "ACTIVE" : "NONE", text, muted);
    cardRow(canvas, micTop, 1, "CHANNEL",
            microphone.channel == 1 ? "LEFT" : microphone.channel == 2
                ? "RIGHT" : "--", text, muted);
    snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(microphone.level));
    cardRow(canvas, micTop, 2, "LEVEL", value, text, muted);
    snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(microphone.peak));
    cardRow(canvas, micTop, 3, "PEAK", value, text, muted);
    snprintf(value, sizeof(value), "%lu",
             static_cast<unsigned long>(microphone.framesRead));
    cardRow(canvas, micTop, 4, "FRAMES", value, text, muted);
  }
  // Keep the fixed title and footer above the scrolling content.
  canvas.fillRect(0, 0, AppSettings::DISPLAY_WIDTH, 95, STATUS_BG);
  UiDrawing::pageHeader(canvas, selecting ? "SELECT DEVICE" : "DEVICE STATUS");
  canvas.fillRect(0, 307, AppSettings::DISPLAY_WIDTH, 13, STATUS_BG);
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(14, 311);
  canvas.print(selecting ? "TURN: DEVICE  CLICK: OPEN"
                         : scrolling ? "TURN: SCROLL  CLICK: DONE"
                                     : "CLICK: SCROLL  HOLD: SELECT");
}
}

// ---------- 全部任务的资源占用 ----------
namespace ResourceTaskScreen {
using namespace UiTheme;
using StatusScreen::resourceText;
using StatusScreen::resourceRight;

void draw(GFXcanvas16 &canvas, const ResourceSnapshot &resources, uint8_t offset) {
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t border = rgb(44, 82, 94);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  UiDrawing::pageHeader(canvas, "RESOURCE TASKS");

  const uint8_t count = resources.allTaskCount;
  const uint8_t maximum = count > DisplayUI::RESOURCE_TASK_PAGE_ROWS
                              ? count - DisplayUI::RESOURCE_TASK_PAGE_ROWS : 0;
  const uint8_t first = min(offset, maximum);
  char counter[12];
  if (resources.tasksValid && count)
    snprintf(counter, sizeof(counter), "%02u/%02u",
             static_cast<unsigned>(first + 1), static_cast<unsigned>(count));
  else snprintf(counter, sizeof(counter), "--/--");
  resourceRight(canvas, counter, 228, 55, muted);
  resourceText(canvas, "TASK", 20, 95, muted);
  resourceRight(canvas, "CPU%", 145, 95, muted);
  resourceRight(canvas, "MEM(KB)", 220, 95, muted);
  canvas.drawFastHLine(20, 108, 200, border);
  if (!resources.tasksValid || !resources.allTasks) {
    resourceText(canvas, "TASK STATS UNAVAILABLE", 20, 125, text);
  } else if (!count) {
    resourceText(canvas, "NO TASKS", 20, 125, muted);
  } else {
    const uint8_t visible = min<uint8_t>(DisplayUI::RESOURCE_TASK_PAGE_ROWS, count - first);
    for (uint8_t row = 0; row < visible; ++row) {
      StatusScreen::resourceTaskRow(canvas, resources.allTasks[first + row],
                                   117 + row * 14, resources.taskMemoryValid);
    }
  }
  canvas.drawFastHLine(14, 307, 212, border);
  resourceText(canvas, "TURN: SCROLL  CLICK: BACK", 14, 311, muted);
}
}

// ---------- 单个设备的最近事件 ----------
namespace DeviceLogScreen {
using namespace UiTheme;
void draw(GFXcanvas16 &canvas, DeviceKind device, uint8_t offset) {
  const char *const names[] = {"WI-FI", "CLOCK / NTP", "SHT41", "MICROPHONE"};
  const uint8_t index = static_cast<uint8_t>(device);
  if (index >= static_cast<uint8_t>(DeviceKind::COUNT)) return;
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t accent = rgb(92, 217, 223);
  const uint16_t card = rgb(15, 37, 48);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  canvas.setTextSize(2);
  canvas.setTextColor(text);
  canvas.setCursor(12, 35);
  canvas.print(names[index]);
  canvas.drawFastHLine(12, 60, 216, accent);
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(14, 68);
  canvas.print("RECENT EVENTS  ");
  canvas.print(DeviceLogs::count(device));
  const uint8_t count = DeviceLogs::count(device);
  for (uint8_t row = 0; row < 7 && offset + row < count; ++row) {
    DeviceLogEntry entry;
    if (!DeviceLogs::newest(device, offset + row, entry)) break;
    const int top = 84 + row * 30;
    canvas.fillRoundRect(10, top, 220, 27, 3, card);
    canvas.setTextColor(accent);
    canvas.setCursor(16, top + 2);
    canvas.print(entry.time);
    canvas.setTextColor(text);
    canvas.setCursor(16, top + 14);
    canvas.print(entry.message);
  }
  canvas.setTextColor(muted);
  canvas.setCursor(14, 302);
  canvas.print("TURN: HISTORY  CLICK: BACK");
}
}

// ---------- 室内样式：横向刻度 ----------
namespace HorizontalScales {
using namespace UiTheme;
using namespace UiDrawing;

void drawScale(GFXcanvas16 &canvas, int top, const char *title,
               const char *value, float fraction, uint16_t accent,
               bool temperatureScale) {
  const uint16_t text = rgb(231, 246, 248);
  const uint16_t muted = rgb(157, 188, 197);
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(12, top + 12);
  canvas.print(title);
  textAt(canvas, value, 178, top + 4, 3, text);

  const int left = 12, width = 216, trackY = top + 54;
  canvas.fillRoundRect(left, trackY, width, 8, 2, rgb(27, 55, 72));
  if (fraction >= 0.0f) {
    const int filled = lroundf(constrain(fraction, 0.0f, 1.0f) * width);
    if (filled > 0) canvas.fillRoundRect(left, trackY, filled, 8, 2, accent);
    const int markerX = left + constrain(filled, 1, width - 2);
    canvas.drawFastVLine(markerX, trackY - 7, 22, text);
  }
  for (int i = 0; i <= 25; ++i) {
    const int x = left + lroundf(i * width / 25.0f);
    canvas.drawFastVLine(x, trackY + 13, i % 5 == 0 ? 8 : 4, muted);
  }
  for (int i = 0; i <= 5; ++i) {
    char label[8];
    snprintf(label, sizeof(label), "%d",
             temperatureScale ? -10 + i * 10 : i * 20);
    const int x = left + lroundf(i * width / 5.0f);
    textAt(canvas, label, x, trackY + 28, 1, muted);
  }
}

void draw(GFXcanvas16 &canvas, const IndoorReading &reading) {
  canvas.fillScreen(SCALE_BG);
  canvas.setTextWrap(false);
  pageHeader(canvas, "INDOOR");

  char temperature[16], humidity[16];
  if (reading.valid) {
    snprintf(temperature, sizeof(temperature), "%.1f C", reading.temperature);
    snprintf(humidity, sizeof(humidity), "%.1f%%", reading.humidity);
  } else {
    snprintf(temperature, sizeof(temperature), "--.- C");
    snprintf(humidity, sizeof(humidity), "--.-%%");
  }
  drawScale(canvas, 91, "TEMPERATURE", temperature,
            reading.valid ? indoorTempFraction(reading.temperature) : -1.0f,
            rgb(240, 165, 104), true);
  canvas.drawFastHLine(12, 189, 216, rgb(43, 76, 92));
  drawScale(canvas, 206, "HUMIDITY", humidity,
            reading.valid ? reading.humidity / 100.0f : -1.0f,
            rgb(99, 212, 220), false);
  canvas.setTextColor(rgb(114, 151, 164));
  canvas.setTextSize(1);
  canvas.setCursor(12, 303);
  canvas.print("INDOOR / SHT41");
}
}

// ---------- 第四页：双柱仪表 ----------
namespace VerticalMeters {
using namespace UiTheme;
using namespace UiDrawing;

void drawMeter(GFXcanvas16 &canvas, int left, const char *title,
               const char *value, const char *unit, float fraction,
               uint16_t accent, bool temperatureScale = false) {
  const int top = 95, width = 106, height = 207;
  const uint16_t muted = rgb(167, 196, 200);
  canvas.fillRoundRect(left, top, width, height, 6, rgb(14, 38, 48));
  canvas.drawRoundRect(left, top, width, height, 6, rgb(54, 84, 93));
  textAt(canvas, title, left + width / 2, top + 14, 1, muted);

  // 竖条、刻度线和数字作为一组居中。
  const int trackX = left + 24, trackY = top + 39;
  const int trackH = 132;
  canvas.fillRoundRect(trackX, trackY, 18, trackH, 8, rgb(32, 62, 72));
  const int fillHeight = lroundf(constrain(fraction, 0.0f, 1.0f) * (trackH - 6));
  if (fillHeight > 0) {
    canvas.fillRoundRect(trackX + 3, trackY + trackH - 3 - fillHeight,
                         12, fillHeight, 5, accent);
  }
  const int divisions = temperatureScale ? 25 : 10;
  for (int i = 0; i <= divisions; ++i) {
    const int y = trackY + trackH - 1 -
                  lroundf(i * (trackH - 2) / static_cast<float>(divisions));
    const bool labeled = temperatureScale ? i % 5 == 0 : i % 2 == 0;
    canvas.drawFastHLine(trackX + 25, y, labeled ? 12 : 6, muted);
    if (labeled) {
      char label[8];
      snprintf(label, sizeof(label), "%d",
               temperatureScale ? -10 + i * 2 : i * 10);
      textAt(canvas, label, trackX + 49, y - 3, 1, muted);
    }
  }
  const int valueWidth = static_cast<int>(strlen(value)) * 12;
  const int unitWidth = static_cast<int>(strlen(unit)) * 6;
  const int valueX = left + (width - valueWidth - 4 - unitWidth) / 2;
  canvas.setTextSize(2);
  canvas.setTextColor(rgb(242, 252, 251));
  canvas.setCursor(valueX, top + 183);
  canvas.print(value);
  canvas.setTextSize(1);
  canvas.setTextColor(accent);
  canvas.setCursor(valueX + valueWidth + 4, top + 189);
  canvas.print(unit);
}

void draw(GFXcanvas16 &canvas, const IndoorReading &reading) {
  canvas.fillScreen(COLUMN_BG);
  canvas.setTextWrap(false);
  pageHeader(canvas, "INDOOR");
  char temperature[16], humidity[16];
  if (reading.valid) {
    snprintf(temperature, sizeof(temperature), "%.1f", reading.temperature);
    snprintf(humidity, sizeof(humidity), "%.1f", reading.humidity);
  } else {
    snprintf(temperature, sizeof(temperature), "--.-");
    snprintf(humidity, sizeof(humidity), "--.-");
  }
  drawMeter(canvas, 10, "TEMP", temperature, "C",
            reading.valid ? indoorTempFraction(reading.temperature) : 0.0f,
            rgb(255, 177, 123), true);
  drawMeter(canvas, 124, "HUMIDITY", humidity, "% RH",
            reading.valid ? reading.humidity / 100.0f : 0.0f,
            rgb(99, 216, 227));
}
}

// ---------- 设置菜单 ----------
namespace SettingsMenu {
using namespace UiTheme;

int rowTop(uint8_t index) {
  constexpr int tops[] = {70, 128, 163, 198, 233, 291, 326,
                          384, 419, 454, 512, 547};
  return index < 12 ? tops[index] : tops[0];
}

void draw(GFXcanvas16 &canvas, uint8_t indoorStyle, uint8_t theme,
          const WifiStatus &wifi, uint8_t selection, uint16_t scrollOffset,
          bool soundEnabled,
          uint8_t soundVolume,
          bool reverseKnob, bool rotated180, uint8_t screenTimeout,
          bool lightEnabled, uint8_t lightColor, uint8_t lightBrightness,
          bool selecting, bool editing) {
  const uint16_t background = rgb(10, 27, 35);
  const uint16_t card = rgb(16, 43, 54);
  const uint16_t text = rgb(234, 247, 247);
  const uint16_t muted = rgb(156, 193, 197);
  const uint16_t accent = rgb(77, 211, 212);
  const uint16_t editAccent = rgb(155, 247, 231);
  const uint16_t darkInk = rgb(9, 37, 45);
  const char *const themes[] = {"DARK", "LIGHT", "AMBER"};
  const char *const labels[] = {"Wi-Fi", "Layout", "Theme", "Screen off", "Rotation",
                                "Volume", "Mute",
                                "Light", "Color", "Brightness",
                                "Knob dir", "Back"};
  const char *const timeoutLabels[] = {
      "10s", "30s", "1min", "3min", "5min", "10min", "OFF"};
  canvas.fillScreen(background);
  canvas.setTextWrap(false);
  const char *const groups[] = {"01  NETWORK", "02  DISPLAY", "03  SOUND",
                                "04  LIGHTS", "05  CONTROL"};
  const int groupY[] = {57, 115, 278, 371, 499};
  canvas.setTextSize(1);
  canvas.setTextColor(rgb(85, 173, 186));
  for (int i = 0; i < 5; ++i) {
    const int y = groupY[i] - scrollOffset;
    if (y < 50 || y >= 289) continue;
    canvas.setCursor(11, y);
    canvas.print(groups[i]);
  }
  for (uint8_t i = 0; i < 12; ++i) {
    const int top = rowTop(i) - scrollOffset;
    if (top >= 297 || top + 30 <= 49) continue;
    const bool selected = selecting && i == selection;
    canvas.fillRoundRect(8, top, 224, 30, 4,
                         selected ? (editing ? editAccent : accent) : card);
    if (selected) canvas.fillRect(8, top + 5, 4, 20, rgb(188, 255, 244));
    canvas.setTextSize(2);
    canvas.setTextColor(selected ? darkInk : text);
    canvas.setCursor(18, top + 7);
    canvas.print(labels[i]);
    char value[16] = {};
    if (i == 0) {
      if (!wifi.connected) snprintf(value, sizeof(value), "OFFLINE");
      else if (!wifi.ssid[0]) snprintf(value, sizeof(value), "--");
      else {
        const auto *name = reinterpret_cast<const unsigned char *>(wifi.ssid);
        uint8_t length = 0;
        while (*name && length < 8) {
          // Native font is ASCII; count a UTF-8 character as one placeholder.
          value[length++] = *name >= 32 && *name < 127 ? *name : '?';
          ++name;
          while ((*name & 0xc0) == 0x80) ++name;
        }
        if (*name) memcpy(value + length, "...", 4);
        else value[length] = 0;
      }
    }
    else if (i == 1) snprintf(value, sizeof(value), "%02u",
                         static_cast<unsigned>(indoorStyle + 1));
    else if (i == 2) snprintf(value, sizeof(value), "%s", themes[theme]);
    else if (i == 3) snprintf(value, sizeof(value), "%s", timeoutLabels[screenTimeout]);
    else if (i == 4) snprintf(value, sizeof(value), "%s", rotated180 ? "180" : "0");
    else if (i == 5) snprintf(value, sizeof(value), "%u%%",
                              static_cast<unsigned>(soundVolume));
    else if (i == 6) snprintf(value, sizeof(value), "%s", soundEnabled ? "OFF" : "ON");
    else if (i == 7) snprintf(value, sizeof(value), "%s", lightEnabled ? "ON" : "OFF");
    else if (i == 8) snprintf(value, sizeof(value), "%s", RgbLight::colorName(lightColor));
    else if (i == 9) snprintf(value, sizeof(value), "%u%%",
                              static_cast<unsigned>(lightBrightness));
    else if (i == 10) snprintf(value, sizeof(value), "%s", reverseKnob ? "REV" : "NORM");
    else snprintf(value, sizeof(value), ">");
    if (value[0]) {
      canvas.setTextColor(selected ? darkInk : rgb(176, 243, 235));
      canvas.setCursor(222 - 12 * static_cast<int>(strlen(value)), top + 7);
      canvas.print(value);
    }
  }
  // 内容可连续滚动；固定的标题与操作栏覆盖滚出可视区的卡片。
  canvas.fillRect(0, 0, 240, 49, background);
  canvas.setTextColor(accent);
  canvas.setTextSize(2);
  canvas.setCursor(11, 9);
  canvas.print("SETTINGS");
  canvas.setTextSize(1);
  canvas.setTextColor(rgb(138, 175, 183));
  canvas.setCursor(11, 31);
  canvas.print(editing ? "EDIT SELECTED VALUE" : "DEVICE PREFERENCES");
  canvas.drawRect(181, 9, 49, 20, rgb(70, 157, 170));
  canvas.setTextColor(rgb(163, 233, 230));
  canvas.setCursor(185, 15);
  char counter[9];
  if (selecting)
    snprintf(counter, sizeof(counter), "%02u / 12",
             static_cast<unsigned>(selection + 1));
  else
    snprintf(counter, sizeof(counter), "-- / 12");
  canvas.print(counter);
  canvas.drawFastHLine(9, 48, 222, rgb(40, 81, 91));
  canvas.fillRect(0, 297, 240, 23, background);
  canvas.drawFastHLine(9, 297, 222, rgb(40, 81, 91));
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(11, 304);
  canvas.print(editing ? "TURN: CHANGE" : selecting ? "TURN: MOVE" : "TURN: PAGE");
  canvas.setCursor(138, 304);
  canvas.print(editing ? "CLICK: SAVE" : selecting ? "CLICK: EDIT" : "CLICK: SELECT");
}

}

namespace WifiScreen {
void draw(GFXcanvas16 &canvas) {
  using namespace UiTheme;
  const auto &screen = WifiManager::screen();
  canvas.fillScreen(STATUS_BG); canvas.setTextWrap(false);
  UiDrawing::pageHeader(canvas, screen.title);
  auto ascii = [](char *out, size_t size, const char *in) {
    size_t i = 0; for (; i + 1 < size && in[i]; ++i) {
      const unsigned char ch = in[i]; out[i] = ch >= 32 && ch < 127 ? ch : '?';
    }
    out[i] = 0;
  };
  char value[48];
  ascii(value, 36, screen.message);
  StatusScreen::resourceText(canvas, value, 12, 88, rgb(146, 180, 190));
  if (!screen.count) StatusScreen::resourceText(canvas, "NO NETWORKS / HOLD: BACK", 12, 122, rgb(146, 180, 190));
  const uint8_t first = screen.selected >= 7 ? screen.selected - 6 : 0;
  for (uint8_t row = 0; row < 7 && first + row < screen.count; ++row) {
    const uint8_t index = first + row;
    const int y = 111 + row * 25;
    const bool selected = index == screen.selected;
    canvas.fillRoundRect(10, y, 220, 22, 4, selected ? rgb(77, 211, 212) : rgb(15, 37, 48));
    ascii(value, 35, screen.rows[index]);
    StatusScreen::resourceText(canvas, value, 16, y + 7, selected ? rgb(9, 37, 45) : rgb(230, 246, 248));
  }
  canvas.drawFastHLine(11, 297, 218, rgb(44, 82, 94));
  StatusScreen::resourceText(canvas, "TURN:SELECT CLICK:OPEN HOLD:BACK", 11, 309, rgb(146, 180, 190));
}
}

// ---------- 顶部时钟与页面切换 ----------
void ClockWidget::draw(GFXcanvas16 &canvas, const ClockReading &clock,
                       const WifiStatus &wifi, uint16_t background,
                       uint8_t page) {
  using namespace UiTheme;
  canvas.fillRect(0, 0, 240, 24, background);
  const uint16_t headerText = rgb(223, 239, 241);
  canvas.setTextSize(2);
  canvas.setTextColor(headerText);
  canvas.setCursor(8, 4);
  canvas.print(clock.time);
  if (page <= 3) {
    char counter[6];
    snprintf(counter, sizeof(counter), "%02u/04",
             static_cast<unsigned>(page == 3 ? 1 : page == 0 ? 2 :
                                   page == 1 ? 3 : 4));
    canvas.setTextSize(1);
    canvas.setTextColor(rgb(146, 184, 180));
    // 小号页码与 2 倍字体的页面标题底边对齐。
    canvas.setCursor(198, 55);
    canvas.print(counter);
  }
  // 数字和单位分为两行，共用中心，位数变化时仍上下居中。
  constexpr int speedCenterX = 191;
  char speed[16];
  const bool megabytes = wifi.bytesPerSecond >= 1024UL * 1024;
  const uint32_t divisor = megabytes ? 1024UL * 1024 : 1024;
  if (wifi.speedAvailable) {
    const uint32_t tenths = static_cast<uint64_t>(wifi.bytesPerSecond) * 10 / divisor;
    snprintf(speed, sizeof(speed), "%lu.%lu",
             static_cast<unsigned long>(tenths / 10),
             static_cast<unsigned long>(tenths % 10));
  } else snprintf(speed, sizeof(speed), "--");
  canvas.setTextSize(1);
  canvas.setTextColor(headerText);
  canvas.setCursor(speedCenterX - static_cast<int>(strlen(speed)) * 3, 3);
  canvas.print(speed);
  canvas.setCursor(speedCenterX - 9, 12);
  canvas.print(megabytes ? "M/s" : "K/s");
  const uint16_t active = headerText;
  const uint16_t inactive = rgb(76, 101, 108);
  // 图标约 16px 高，与 2 倍字体的时间等高；弧线为单像素。
  canvas.fillCircle(220, 18, 1, wifi.signalBars >= 1 ? active : inactive);
  UiDrawing::colorArc(canvas, 220, 18, 5, 0, 210, 330,
                      wifi.signalBars >= 2 ? active : inactive);
  UiDrawing::colorArc(canvas, 220, 18, 9, 0, 210, 330,
                      wifi.signalBars >= 3 ? active : inactive);
  UiDrawing::colorArc(canvas, 220, 18, 14, 0, 210, 330,
                      wifi.signalBars >= 4 ? active : inactive);
  if (!wifi.connected) canvas.drawLine(208, 4, 232, 20, headerText);
}
bool ScreenController::begin() {
  return DisplayDriver::begin();
}

void ScreenController::draw(uint32_t now, const IndoorReading &indoor,
                            const WifiStatus &wifi, const ClockReading &clock,
                            const WeatherSnapshot &weather,
                            const MicrophoneStatus &microphone,
                            const VoiceStatus &voice,
                            const ResourceSnapshot &resources, uint8_t page,
                            uint8_t indoorStyle, uint8_t theme,
                            uint16_t deviceScrollOffset, bool deviceScrolling,
                            uint8_t menuSelection, uint16_t menuScrollOffset,
                            uint8_t deviceSelection, uint8_t logOffset,
                            bool soundEnabled,
                            uint8_t soundVolume,
                            bool reverseKnob, bool rotated180, uint8_t screenTimeout,
                            uint8_t menuTheme, bool lightEnabled,
                            uint8_t lightColor, uint8_t lightBrightness) {
  if (!DisplayDriver::ready()) return;
  GFXcanvas16 &canvas = DisplayDriver::canvas();
  static uint8_t previousPage = 0;
  static uint8_t previousStyle = 2;
  static uint8_t previousTheme = 0;
  static VoiceStage previousVoiceStage = VoiceStage::Unconfigured;
  static uint32_t previousClockSecond = 0;
  static char previousHomeDate[sizeof(clock.date)] = {};
  static uint8_t previousMenuSelection = 0;
  static uint16_t previousMenuScrollOffset = 0;
  const bool microphonePage = page == 5 &&
      deviceSelection == static_cast<uint8_t>(DisplayUI::DeviceCard::Microphone);
  const uint16_t background = page == 1 ? UiTheme::WEATHER_BG
                              : page == 2 || page == 3 || page == 5 || page == 6 || page == 15 || page == 16 || page == 17 || page == 18
                                  ? UiTheme::STATUS_BG
                              : page >= 4 ? UiTheme::MENU_BG
                              : indoorStyle == 0 ? UiTheme::STATUS_BG
                              : indoorStyle == 1 ? UiTheme::SCALE_BG
                                                 : UiTheme::COLUMN_BG;
  const bool fullRefresh = rotationChanged || page != previousPage || theme != previousTheme ||
                           (page == 3 && voice.stage != previousVoiceStage) ||
                           (page == 14 && strcmp(clock.date, previousHomeDate) != 0) ||
                           (page == 0 && indoorStyle != previousStyle);
  if (page == 14) HomeScreen::draw(canvas, clock, now);
  else if (page == 1) WeatherScreen::draw(canvas, weather, wifi);
  else if (page == 3) AiScreen::draw(canvas, now, voice, microphone);
  else if (page == 15) ResourceTaskScreen::draw(canvas, resources, logOffset);
  else if (page == 16) {
    canvas.fillScreen(UiTheme::STATUS_BG);
    canvas.setTextWrap(false);
    UiDrawing::pageHeader(canvas, "STORAGE");
    StatusScreen::drawStorage(canvas, resources.storage, 95, true, logOffset);
    StatusScreen::resourceText(canvas, "TURN:SEL CLICK:OPEN HOLD:BACK", 14, 311, UiTheme::rgb(146, 180, 190));
  }
  else if (page == 17) StatusScreen::drawStorageDetail(canvas, resources.storage, logOffset);
  else if (page == 18) WifiScreen::draw(canvas);
  else if (page == 2 || page == 5)
    StatusScreen::draw(canvas, indoor, wifi, clock, microphone, resources,
                       deviceScrollOffset, deviceScrolling,
                       microphonePage, page == 5, deviceSelection);
  else if (page == 6)
    DeviceLogScreen::draw(canvas, static_cast<DeviceKind>(deviceSelection - 2), logOffset);
  else if (page == 4 || page >= 7)
    SettingsMenu::draw(canvas, indoorStyle, menuTheme, wifi, menuSelection,
                       menuScrollOffset,
                       soundEnabled,
                       soundVolume, reverseKnob, rotated180, screenTimeout,
                       lightEnabled, lightColor, lightBrightness,
                       page >= 7, page >= 8);
  else if (indoorStyle == 0) InstrumentDashboard::draw(canvas, indoor);
  else if (indoorStyle == 1) HorizontalScales::draw(canvas, indoor);
  else VerticalMeters::draw(canvas, indoor);
  if (page < 4 || page == 5 || page == 6 || page == 15 || page == 16 || page == 17 || page == 18)
    ClockWidget::draw(canvas, clock, wifi, background, page);
  if (page == 14 && !fullRefresh) {
    DisplayDriver::presentRows(100, 65, theme);
  } else if (page == 3 && (voice.stage == VoiceStage::Recording ||
                           voice.stage == VoiceStage::Uploading ||
                           voice.stage == VoiceStage::Playing ||
                           (voice.stage == VoiceStage::Done &&
                            now - voice.stageStartedMs < 1000)) && !fullRefresh) {
    if (now / 1000 != previousClockSecond)
      DisplayDriver::presentRows(0, 49, theme);
    DisplayDriver::presentRows(95, 75, theme);
    if (voice.stage == VoiceStage::Recording || voice.stage == VoiceStage::Playing)
      DisplayDriver::presentRows(200, 82, theme);
  } else if (page >= 7 && page <= 13 && !fullRefresh) {
    // 滚动时只传内容区；编辑值时只传当前行，标题和底栏保持固定。
    DisplayDriver::presentRows(0, 49, theme);
    if (menuScrollOffset != previousMenuScrollOffset) {
      DisplayDriver::presentRows(49, 248, theme);
    } else {
      if (menuSelection != previousMenuSelection) {
        const int oldTop = SettingsMenu::rowTop(previousMenuSelection) - menuScrollOffset;
        const int oldStart = max(49, oldTop);
        const int oldEnd = min(297, oldTop + 30);
        if (oldEnd > oldStart)
          DisplayDriver::presentRows(oldStart, oldEnd - oldStart, theme);
      }
      const int top = SettingsMenu::rowTop(menuSelection) - menuScrollOffset;
      const int start = max(49, top);
      const int end = min(297, top + 30);
      if (end > start) DisplayDriver::presentRows(start, end - start, theme);
    }
  } else {
    DisplayDriver::present(theme);
  }
  previousPage = page;
  previousStyle = indoorStyle;
  previousTheme = theme;
  previousVoiceStage = voice.stage;
  previousClockSecond = now / 1000;
  snprintf(previousHomeDate, sizeof(previousHomeDate), "%s", clock.date);
  previousMenuSelection = menuSelection;
  previousMenuScrollOffset = menuScrollOffset;
  rotationChanged = false;
}
}

bool DisplayUI::begin() { return ScreenController::begin(); }
void DisplayUI::setAwake(bool awake) { DisplayDriver::setAwake(awake); }
bool DisplayUI::setRotation(bool rotated180) {
  return DisplayDriver::setRotation(rotated180);
}
int DisplayUI::menuRowTop(uint8_t index) {
  return SettingsMenu::rowTop(index);
}
uint16_t DisplayUI::deviceScrollLimit() {
  return StatusScreen::kMicTop + StatusScreen::kMicHeight - 307;
}
uint8_t DisplayUI::deviceAtScroll(uint16_t offset) {
  const int contentCenter = 201 + offset;
  if (contentCenter >= StatusScreen::kMicTop) return 5;
  if (contentCenter >= StatusScreen::kSensorTop) return 4;
  if (contentCenter >= StatusScreen::kClockTop) return 3;
  if (contentCenter >= StatusScreen::kWifiTop) return 2;
  if (contentCenter >= StatusScreen::kStorageTop) return 1;
  return 0;
}
void DisplayUI::draw(uint32_t now, const IndoorReading &indoor, const WifiStatus &wifi,
                     const ClockReading &clock, const WeatherSnapshot &weather,
                     const MicrophoneStatus &microphone, const VoiceStatus &voice,
                     const ResourceSnapshot &resources,
                     uint8_t page, uint8_t indoorStyle, uint8_t theme,
                     uint16_t deviceScrollOffset, bool deviceScrolling,
                     uint8_t menuSelection, uint16_t menuScrollOffset,
                     uint8_t deviceSelection,
                     uint8_t logOffset, bool soundEnabled,
                     uint8_t soundVolume, bool reverseKnob, bool rotated180,
                     uint8_t screenTimeout, uint8_t menuTheme,
                     bool lightEnabled, uint8_t lightColor,
                     uint8_t lightBrightness) {
  ScreenController::draw(now, indoor, wifi, clock, weather, microphone, voice,
                         resources, page,
                         indoorStyle, theme, deviceScrollOffset,
                         deviceScrolling, menuSelection, menuScrollOffset,
                         deviceSelection, logOffset, soundEnabled,
                         soundVolume, reverseKnob, rotated180, screenTimeout,
                         menuTheme, lightEnabled, lightColor, lightBrightness);
}
