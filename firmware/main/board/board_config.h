#pragma once
#include <stdint.h>

// 板型标识，用于 OTA 清单的 board 校验；须与 tools/make_manifest.py 的 --board 一致。
// 这是硬件属性，不通过网页修改。
namespace BoardInfo {
constexpr char ID[] = "portable";
}

// ==================== 硬件接线 ====================
// 所有编号均为 GPIO 编号。屏幕 SDA/SCL 是 SPI，传感器 SDA/SCL 是 I2C。
namespace BoardPins {
// TFT 屏幕
constexpr int8_t TFT_CLOCK = 14;
constexpr int8_t TFT_DATA = 13;
constexpr int8_t TFT_RESET = 12;
constexpr int8_t TFT_DC = 11;
constexpr int8_t TFT_CS = 10;
constexpr int8_t TFT_BACKLIGHT = 9;
// SHT41 I²C 总线
constexpr int8_t I2C_DATA = 6;
constexpr int8_t I2C_CLOCK = 7;
// INMP441 I2S 麦克风，固定左声道
constexpr int8_t MIC_BCLK = 16;
constexpr int8_t MIC_WS = 17;
constexpr int8_t MIC_SD = 15;
// 两个常开按键与独立 RTC 总线
constexpr int8_t SCREEN_BUTTON = 4;  // SW1
constexpr int8_t AI_BUTTON = 5;      // SW2
constexpr int8_t RTC_CLOCK = 8;
constexpr int8_t RTC_DATA = 18;
// MAX98357A I2S 功放
constexpr int8_t AMP_BCLK = 47;
constexpr int8_t AMP_LRC = 21;
constexpr int8_t AMP_DIN = 48;
constexpr int8_t AMP_SD = 39;
}


namespace AppSettings {
// ==================== 屏幕与界面 ====================
constexpr uint16_t DISPLAY_WIDTH = 240;
constexpr uint16_t DISPLAY_HEIGHT = 240;
// 240 行可视区域位于 ST7789 的 320 行显存一端。
constexpr int DISPLAY_MIRRORED_Y_GAP = 80;
// 40 MHz is the first bring-up setting. Select 13333333 if the panel shows corruption.
constexpr uint32_t DISPLAY_SPI_HZ = 40000000;
constexpr float COMFORT_TEMP_MIN_C = 18.0f;
constexpr float COMFORT_TEMP_MAX_C = 28.0f;
constexpr float COMFORT_HUMIDITY_MIN = 35.0f;
constexpr float COMFORT_HUMIDITY_MAX = 65.0f;
}
