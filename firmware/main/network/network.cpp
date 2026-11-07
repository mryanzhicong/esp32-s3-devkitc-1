#include "diagnostics/logging.h"
#include "network/network.h"
#include "network/clock.h"
#include "network/weather.h"
#include <atomic>
#include "network/wifi.h"
#include "core/config.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>
#include <string.h>

namespace {
esp_netif_t *stationNetif = nullptr;
std::atomic<bool> linkConnected{false};
bool initialized = false;
portMUX_TYPE dataLock = portMUX_INITIALIZER_UNLOCKED;
uint64_t trafficBytes = 0;
uint64_t previousTrafficBytes = 0;
uint32_t trafficBytesPerSecond = 0;
uint32_t lastTrafficAt = 0;
bool trafficReportingReady = false;
bool trafficBaseline = false;

void onTraffic(void *, esp_event_base_t, int32_t, void *data) {
  const auto *event = static_cast<const ip_event_tx_rx_t *>(data);
  if (!event || event->esp_netif != stationNetif) return;
  portENTER_CRITICAL(&dataLock);
  trafficBytes += event->len;
  portEXIT_CRITICAL(&dataLock);
}

void updateTraffic(uint32_t now) {
  if (!trafficReportingReady || !linkConnected) {
    trafficBytesPerSecond = 0;
    trafficBaseline = false;
    return;
  }
  const uint32_t elapsed = now - lastTrafficAt;
  if (trafficBaseline && elapsed < 1000) return;
  portENTER_CRITICAL(&dataLock);
  const uint64_t total = trafficBytes;
  portEXIT_CRITICAL(&dataLock);
  if (trafficBaseline) {
    const uint64_t rate = (total - previousTrafficBytes) * 1000 / elapsed;
    trafficBytesPerSecond = rate > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(rate);
  } else {
    trafficBytesPerSecond = 0;
    trafficBaseline = true;
  }
  previousTrafficBytes = total;
  lastTrafficAt = now;
}

void onWifi(void *, esp_event_base_t base, int32_t id, void *data) {
  WifiManager::onEvent(base, id, data);
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
    linkConnected = false;
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    linkConnected = false;
    const auto *event = static_cast<wifi_event_sta_disconnected_t *>(data);
    ESP_LOGW(LogTags::Wifi, "Disconnected, reason=%u", event ? event->reason : 0);
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    linkConnected = true;
    if (WifiConfig::USE_CUSTOM_DNS && stationNetif) {
      esp_netif_dns_info_t dns{};
      dns.ip.type = ESP_IPADDR_TYPE_V4;
      dns.ip.u_addr.ip4.addr = ESP_IP4TOADDR(
          WifiConfig::DNS_PRIMARY[0], WifiConfig::DNS_PRIMARY[1],
          WifiConfig::DNS_PRIMARY[2], WifiConfig::DNS_PRIMARY[3]);
      esp_netif_set_dns_info(stationNetif, ESP_NETIF_DNS_MAIN, &dns);
      dns.ip.u_addr.ip4.addr = ESP_IP4TOADDR(
          WifiConfig::DNS_SECONDARY[0], WifiConfig::DNS_SECONDARY[1],
          WifiConfig::DNS_SECONDARY[2], WifiConfig::DNS_SECONDARY[3]);
      esp_netif_set_dns_info(stationNetif, ESP_NETIF_DNS_BACKUP, &dns);
    }
    ESP_LOGI(LogTags::Wifi, "IP acquired");
  }
}

}

bool NetworkServices::begin() {
  if (initialized) return true;
  if (esp_netif_init() != ESP_OK) return false;
  const esp_err_t loop = esp_event_loop_create_default();
  if (loop != ESP_OK && loop != ESP_ERR_INVALID_STATE) return false;
  bool wifiInitialized = false, wifiHandler = false, ipHandler = false;
  stationNetif = esp_netif_create_default_wifi_sta();
  if (!stationNetif) {
    if (loop == ESP_OK) esp_event_loop_delete_default();
    return false;
  }
  wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
  if (esp_wifi_init(&config) != ESP_OK) goto failed;
  wifiInitialized = true;
  if (esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, onWifi, nullptr) != ESP_OK) goto failed;
  wifiHandler = true;
  if (esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, onWifi, nullptr) != ESP_OK) goto failed;
  ipHandler = true;
  if (esp_event_handler_register(IP_EVENT, IP_EVENT_TX_RX, onTraffic, nullptr) == ESP_OK) {
    trafficReportingReady = esp_netif_tx_rx_event_enable(stationNetif) == ESP_OK;
    if (!trafficReportingReady) esp_event_handler_unregister(IP_EVENT, IP_EVENT_TX_RX, onTraffic);
  }
  if (!trafficReportingReady) ESP_LOGW(LogTags::Wifi, "Traffic statistics unavailable");
  if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || !WifiManager::begin()) goto failed;
  if (WifiManager::isEnabled() && esp_wifi_start() != ESP_OK) goto failed;
  initialized = true;
  if (!ClockService::begin()) ESP_LOGE(LogTags::Clock, "NTP initialization failed");
  if (!WeatherService::begin()) ESP_LOGE(LogTags::Weather, "Initialization failed");
  return true;
failed:
  if (wifiInitialized) esp_wifi_stop();
  if (wifiHandler) esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, onWifi);
  if (ipHandler) esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, onWifi);
  if (trafficReportingReady) {
    esp_netif_tx_rx_event_disable(stationNetif);
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_TX_RX, onTraffic);
    trafficReportingReady = false;
  }
  if (wifiInitialized) esp_wifi_deinit();
  esp_netif_destroy_default_wifi(stationNetif); stationNetif = nullptr;
  if (loop == ESP_OK) esp_event_loop_delete_default();
  linkConnected = false;
  return false;
}
void NetworkServices::update(uint32_t now) {
  ClockService::update(now);
  if (!initialized) return;
  updateTraffic(now);
  WifiManager::update(now);
}
WifiStatus NetworkServices::wifi() {
  WifiStatus result;
  result.enabled = WifiManager::isEnabled();
  result.connected = connected();
  result.speedAvailable = trafficReportingReady && result.enabled;
  result.bytesPerSecond = result.connected ? trafficBytesPerSecond : 0;
  if (!result.enabled) {
    snprintf(result.message, sizeof result.message, "WI-FI OFF");
    return result;
  }
  if (result.connected) {
    wifi_ap_record_t ap{};
    if(esp_wifi_sta_get_ap_info(&ap)==ESP_OK){
      result.rssi=ap.rssi;
      result.signalBars=ap.rssi>=-55?4:ap.rssi>=-67?3:ap.rssi>=-78?2:1;
      const size_t ssidLength = strnlen(reinterpret_cast<const char *>(ap.ssid), sizeof ap.ssid);
      const size_t copyLength = ssidLength < sizeof result.ssid - 1 ? ssidLength : sizeof result.ssid - 1;
      memcpy(result.ssid, ap.ssid, copyLength);
      result.ssid[copyLength] = '\0';
    }
    esp_netif_ip_info_t ip{};
    if(esp_netif_get_ip_info(stationNetif,&ip)==ESP_OK)
      snprintf(result.ip,sizeof result.ip,IPSTR,IP2STR(&ip.ip));
    snprintf(result.message,sizeof result.message,"WIFI  %s",result.ip);
  }else snprintf(result.message,sizeof result.message,"WIFI / CONNECTING...");
  return result;
}
bool NetworkServices::connected() {
  return WifiManager::isLinked() && linkConnected.load();
}
bool NetworkServices::available() { return initialized; }
ClockReading NetworkServices::clock() { return ClockService::reading(); }
WeatherSnapshot NetworkServices::weather() { return WeatherService::snapshot(); }
