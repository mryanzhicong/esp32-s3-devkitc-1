#include "diagnostics/logging.h"
#include "network/network.h"
#include "network/clock.h"
#include "network/dns_config.h"
#include "network/wifi.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include <atomic>
#include <stdio.h>
#include <string.h>

namespace {
esp_netif_t *stationNetif = nullptr;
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
  if (!trafficReportingReady || !NetworkServices::connected()) {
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

esp_netif_dns_info_t cachedDnsMain{}, cachedDnsBackup{};
bool cachedDnsMainValid = false, cachedDnsBackupValid = false;
bool customDnsApplied = false;
// Set by the event task, consumed by the main task after WifiManager has
// processed the same event and published the new link state.
std::atomic<bool> dnsIpEvent{false};
std::atomic<bool> dnsDisconnected{false};

void clearDhcpDnsCache() {
  cachedDnsMainValid = false;
  cachedDnsBackupValid = false;
  customDnsApplied = false;
}

bool usableDns(const esp_netif_dns_info_t &info) {
  return info.ip.type == ESP_IPADDR_TYPE_V4 && info.ip.u_addr.ip4.addr != 0;
}

void cacheDhcpDns() {
  if (!stationNetif) return;
  // Keep one DHCP sample per connection. The cache is cleared on disconnect so
  // a new router's servers replace the previous router's, and customDnsApplied
  // prevents sampling our own servers after they have been installed.
  if (cachedDnsMainValid || cachedDnsBackupValid || customDnsApplied) return;
  esp_netif_dns_info_t info{};
  if (esp_netif_get_dns_info(stationNetif, ESP_NETIF_DNS_MAIN, &info) == ESP_OK &&
      usableDns(info)) {
    cachedDnsMain = info;
    cachedDnsMainValid = true;
  }
  info = {};
  if (esp_netif_get_dns_info(stationNetif, ESP_NETIF_DNS_BACKUP, &info) == ESP_OK &&
      usableDns(info)) {
    cachedDnsBackup = info;
    cachedDnsBackupValid = true;
  }
}

bool setDnsServer(esp_netif_dns_type_t type, const char *address) {
  if (!stationNetif || !address || !address[0]) return false;
  in_addr parsed{};
  if (inet_pton(AF_INET, address, &parsed) != 1 || parsed.s_addr == 0) return false;
  esp_netif_dns_info_t dns{};
  dns.ip.type = ESP_IPADDR_TYPE_V4;
  dns.ip.u_addr.ip4.addr = parsed.s_addr;
  return esp_netif_set_dns_info(stationNetif, type, &dns) == ESP_OK;
}

void onWifi(void *, esp_event_base_t base, int32_t id, void *data) {
  WifiManager::onEvent(base, id, data);
  if (base == WIFI_EVENT &&
      (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_STOP)) {
    dnsDisconnected.store(true);
  }
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    const auto *event = static_cast<wifi_event_sta_disconnected_t *>(data);
    ESP_LOGW(LogTags::Wifi, "Disconnected, reason=%u", event ? event->reason : 0);
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    dnsIpEvent.store(true);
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
  if (esp_wifi_start() != ESP_OK) goto failed;
  esp_wifi_set_ps(WIFI_PS_NONE);
  initialized = true;
  if (!ClockService::begin()) ESP_LOGE(LogTags::Clock, "NTP initialization failed");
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
  return false;
}
void NetworkServices::update(uint32_t now) {
  ClockService::update(now);
  if (!initialized) return;
  updateTraffic(now);
  WifiManager::update(now);
  // Process DNS after WifiManager has published the new link state, so the
  // first GOT_IP is never dropped as "offline". The cache is still read before
  // custom servers are applied.
  if (dnsDisconnected.exchange(false)) clearDhcpDnsCache();
  if (dnsIpEvent.load() && WifiManager::isLinked()) {
    dnsIpEvent.store(false);
    cacheDhcpDns();
    if (applyDnsSettings() == DnsApplyResult::Failed)
      ESP_LOGW(LogTags::Wifi, "DNS apply failed");
  }
}
WifiStatus NetworkServices::wifi() {
  WifiStatus result;
  result.connected = connected();
  result.speedAvailable = trafficReportingReady;
  result.bytesPerSecond = result.connected ? trafficBytesPerSecond : 0;
  if (!initialized) {
    snprintf(result.message, sizeof result.message, "WI-FI UNAVAILABLE");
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
  return WifiManager::isLinked();
}
bool NetworkServices::available() { return initialized; }
ClockReading NetworkServices::clock() { return ClockService::reading(); }
NetworkServices::DnsApplyResult NetworkServices::applyDnsSettings() {
  if (!stationNetif) return DnsApplyResult::Failed;
  if (!WifiManager::isLinked()) return DnsApplyResult::Pending;
  if (DnsConfig::enabled()) {
    if (!setDnsServer(ESP_NETIF_DNS_MAIN, DnsConfig::primary())) {
      ESP_LOGW(LogTags::Wifi, "Custom primary DNS rejected");
      return DnsApplyResult::Failed;
    }
    const char *secondary = DnsConfig::secondary();
    if (!setDnsServer(ESP_NETIF_DNS_BACKUP, secondary[0] ? secondary : DnsConfig::primary())) {
      ESP_LOGW(LogTags::Wifi, "Custom backup DNS rejected");
      return DnsApplyResult::Failed;
    }
    customDnsApplied = true;
    return DnsApplyResult::Applied;
  }
  // Restore the servers the DHCP client provided before custom DNS was applied.
  if (!cachedDnsMainValid && !cachedDnsBackupValid) return DnsApplyResult::Pending;
  if (cachedDnsMainValid &&
      esp_netif_set_dns_info(stationNetif, ESP_NETIF_DNS_MAIN, &cachedDnsMain) != ESP_OK)
    return DnsApplyResult::Failed;
  esp_netif_dns_info_t backup = cachedDnsBackupValid ? cachedDnsBackup : cachedDnsMain;
  if (esp_netif_set_dns_info(stationNetif, ESP_NETIF_DNS_BACKUP, &backup) != ESP_OK)
    return DnsApplyResult::Failed;
  customDnsApplied = false;
  return DnsApplyResult::Applied;
}
