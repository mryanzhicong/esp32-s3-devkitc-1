#pragma once
#include <stdint.h>

// 联网状态、时间和天气统一通过值快照传给界面，不暴露网络对象。
struct WifiStatus {
  bool connected = false;
  bool enabled = true;
  uint8_t signalBars = 0;
  int16_t rssi = 0;
  bool speedAvailable = false;
  uint32_t bytesPerSecond = 0;  // Wi-Fi 接口收发流量合计，字节/秒。
  char ssid[28] = "";
  char ip[16] = "";
  char message[32] = "WIFI / CONNECTING...";
};
struct ClockReading {
  bool valid = false;
  char time[9] = "--:--:--";
  char date[11] = "";
  char weekday[10] = "";
  bool ntpSynced = false;
  uint32_t ntpSyncCount = 0;
  char lastNtp[9] = "--:--:--";
  bool rtcReady = false;
  bool rtcWriteFailed = false;
  char lastRtc[9] = "--:--:--";
};
// 跨模块只传递数据，不包含网络连接、显示对象或任务句柄。
struct IpLocation {
  bool valid = false;
  double latitude = 0, longitude = 0;
  char city[28] = "IP LOCATION";
};

struct WeatherReading {
  bool valid = false;
  bool day = true;
  float temperature = 0, humidity = 0, wind = 0;
  int code = 0;
  uint32_t updatedMillis = 0;
  uint32_t updatedUtc = 0;
  bool restored = false;
};

struct WeatherSnapshot {
  IpLocation location;
  WeatherReading reading;
  char status[32] = "WAIT WIFI";
};

namespace NetworkServices {
bool begin();
bool available();
bool connected();
void update(uint32_t now);
WifiStatus wifi();
ClockReading clock();
WeatherSnapshot weather();
}
