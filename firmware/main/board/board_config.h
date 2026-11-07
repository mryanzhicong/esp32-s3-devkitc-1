#pragma once
#include <stdint.h>

// ==================== 硬件接线 ====================
// 所有编号均为 GPIO 编号。屏幕 SDA/SCL 是 SPI，传感器 SDA/SCL 是 I2C。
namespace BoardPins {
// TFT 屏幕
constexpr int8_t TFT_CLOCK = 1;
constexpr int8_t TFT_DATA = 2;
constexpr int8_t TFT_RESET = 38;
constexpr int8_t TFT_DC = 47;
constexpr int8_t TFT_CS = 21;
// J6/J7 I²C 总线（SHT41 温湿度 0x44、DS3231 RTC 0x68）
constexpr int8_t I2C_DATA = 17;
constexpr int8_t I2C_CLOCK = 18;
// INMP441 I2S 麦克风（JP3 默认选左声道）
constexpr int8_t MIC_BCLK = 5;
constexpr int8_t MIC_WS = 6;
constexpr int8_t MIC_SD = 4;
// 外挂旋转编码器
constexpr int8_t ENCODER_A = 7;
constexpr int8_t ENCODER_B = 15;
constexpr int8_t ENCODER_SWITCH = 16;
// MAX98357A I2S 功放
constexpr int8_t AMP_BCLK = 11;
constexpr int8_t AMP_LRC = 12;
constexpr int8_t AMP_DIN = 10;
constexpr int8_t AMP_SD = 9;
}


namespace AppSettings {
// ==================== 屏幕与界面 ====================
constexpr uint16_t DISPLAY_WIDTH = 240;
constexpr uint16_t DISPLAY_HEIGHT = 320;
// 屏幕 SPI 时钟，单位 Hz；80 MHz 的显示稳定性需上板验证。
constexpr uint32_t DISPLAY_SPI_HZ = 80000000;
}
