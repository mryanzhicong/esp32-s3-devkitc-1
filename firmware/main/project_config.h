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
// SHT41 温湿度传感器
constexpr int8_t SHT41_DATA = 17;
constexpr int8_t SHT41_CLOCK = 18;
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

// ==================== 配网热点与 DNS ====================
// 路由器的名称和密码通过手机配网保存到 NVS，不在源码中预设。

namespace WifiConfig {
// 手机配网热点密码：填写 8～63 个可打印 ASCII 字符；留空则每次随机生成。
constexpr char SETUP_AP_PASSWORD[] = "";
// true：使用下方指定的 DNS；false：使用路由器通过 DHCP 分配的默认 DNS。
constexpr bool USE_CUSTOM_DNS = true;
// IP 地址通过 DHCP 自动获取；每次获得地址后重新应用以下 DNS。
constexpr uint8_t DNS_PRIMARY[] = {114, 114, 114, 114};
constexpr uint8_t DNS_SECONDARY[] = {8, 8, 8, 8};
}

namespace AppSettings {
// ==================== 屏幕与界面 ====================
constexpr uint16_t DISPLAY_WIDTH = 240;
constexpr uint16_t DISPLAY_HEIGHT = 320;
constexpr uint32_t DISPLAY_SPI_HZ = 10000000;
constexpr uint32_t DISPLAY_REFRESH_MS = 1000;

// ==================== 传感器采样 ====================
constexpr uint32_t SENSOR_READ_MS = 5000;

// ==================== Wi-Fi 重连 ====================
constexpr uint32_t WIFI_RETRY_MS = 30000;

// ==================== 时间与时区 ====================
// 时区在 app_main.cpp 的 app_setup() 中设置；校时周期由
// sdkconfig 的 CONFIG_LWIP_SNTP_UPDATE_DELAY 控制，单位为毫秒。
constexpr char NTP_SERVER[] = "ntp.aliyun.com";

// ==================== IP 定位 ====================
constexpr char IP_LOCATION_URL[] = "http://ip-api.com/json/?fields=status,message,city,lat,lon";
constexpr uint32_t LOCATION_UPDATE_MS = 6UL * 60 * 60 * 1000;

// ==================== 天气服务 ====================
constexpr uint32_t WEATHER_UPDATE_MS = 15UL * 60 * 1000;
constexpr char WEATHER_URL_FORMAT[] =
    "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
    "&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m,is_day"
    "&temperature_unit=celsius&wind_speed_unit=kmh&timeformat=unixtime";
}
