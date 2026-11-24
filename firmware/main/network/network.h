#pragma once
#include <stdint.h>

// 联网状态和时间统一通过值快照传给界面，不暴露网络对象。
struct WifiStatus {
  bool connected = false;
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
  bool ntpSynced = false;
  uint32_t ntpSyncCount = 0;
  char lastNtp[20] = "";
  bool rtcReady = false;
  char lastRtc[20] = "";
};
namespace NetworkServices {
enum class DnsApplyResult : uint8_t {
  Applied,   // the new servers are active now
  Pending,   // saved; applied on the next Wi-Fi connection
  Failed,    // the interface rejected the servers
};
bool begin();
bool available();
bool connected();
void update(uint32_t now);
WifiStatus wifi();
ClockReading clock();
// Re-applies the saved custom-DNS settings (or restores the DHCP servers).
DnsApplyResult applyDnsSettings();
}
