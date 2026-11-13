#pragma once
#include <stdint.h>

// ==================== 硬件接线 ====================
// 所有编号均为 GPIO 编号。屏幕 SDA/SCL 是 SPI，传感器 SDA/SCL 是 I2C。
namespace BoardPins {
// TFT 屏幕
constexpr int8_t TFT_CLOCK = 16;
constexpr int8_t TFT_DATA = 15;
constexpr int8_t TFT_RESET = 7;
constexpr int8_t TFT_DC = 6;
constexpr int8_t TFT_CS = 5;
// SHT41 I²C 总线
constexpr int8_t I2C_DATA = 18;
constexpr int8_t I2C_CLOCK = 17;
// INMP441 I2S 麦克风，固定左声道
constexpr int8_t MIC_BCLK = 39;
constexpr int8_t MIC_WS = 40;
constexpr int8_t MIC_SD = 41;
// BOOT 按键、背光和 RTC 总线
constexpr int8_t BOOT_BUTTON = 0;
constexpr int8_t TFT_BACKLIGHT = 4;
constexpr int8_t RTC_CLOCK = 9;
constexpr int8_t RTC_DATA = 10;
// MAX98357A I2S 功放
constexpr int8_t AMP_BCLK = 12;
constexpr int8_t AMP_LRC = 11;
constexpr int8_t AMP_DIN = 13;
constexpr int8_t AMP_SD = 14;
}


namespace AppSettings {
// ==================== 屏幕与界面 ====================
constexpr uint16_t DISPLAY_WIDTH = 160;
constexpr uint16_t DISPLAY_HEIGHT = 80;
constexpr int DISPLAY_X_GAP = 40;
constexpr int DISPLAY_Y_GAP = 53;
// 屏幕 SPI 时钟，单位 Hz；80 MHz 的显示稳定性需上板验证。
constexpr uint32_t DISPLAY_SPI_HZ = 80000000;
}
