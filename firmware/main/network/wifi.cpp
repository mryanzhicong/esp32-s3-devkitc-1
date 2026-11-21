#include "diagnostics/logging.h"
#include "network/wifi.h"
#include "network/network.h"
#include "network/provisioning.h"
#include "board/board_config.h"
#include "core/config.h"
#include "core/helpers.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "nvs.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr uint8_t kSavedLimit = 6;
constexpr bool setupPasswordValid() {
  const size_t length = sizeof(WifiConfig::SETUP_AP_PASSWORD) - 1;
  if (!length) return true;
  if (length < 8 || length > 63) return false;
  for (size_t i = 0; i < length; ++i)
    if (WifiConfig::SETUP_AP_PASSWORD[i] < 32 || WifiConfig::SETUP_AP_PASSWORD[i] > 126) return false;
  return true;
}
static_assert(setupPasswordValid(), "SETUP_AP_PASSWORD must be empty or 8-63 printable ASCII characters");
using Provisioning::Credential;
struct Database { uint32_t version; uint8_t count; Credential items[kSavedLimit]; };
using Provisioning::AccessPoint;
Database database{}, staged{};
AccessPoint networks[16]{};
uint8_t networkCount = 0, automaticIndex = 0, automaticAttempts = 0;
constexpr char defaultApAddress[] = "10.10.10.10";
char apAddress[sizeof("255.255.255.255")] = {};
char apPassword[64] = {};
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
bool startedEvent = false, ipEvent = false, disconnectEvent = false, scanEvent = false;
uint8_t disconnectReason = 0;
bool scanning = false;
bool stationEnabled = true;
bool automaticConnectPending = false, automaticConnecting = false;
// Updated by the main loop after consuming Wi-Fi events and during network switches.
bool linked = false;
Credential attempt{};
bool attempting = false, switching = false;
uint32_t attemptAt = 0, switchAt = 0, lastAutomaticAt = 0, setupAt = 0;
wifi_config_t previousConfig{};
esp_netif_t *apInterface = nullptr;

int savedIndex(const char *ssid) {
  for (uint8_t i = 0; i < database.count; ++i)
    if (!strcmp(database.items[i].ssid, ssid)) return i;
  return -1;
}
bool persist(const Database &value) {
  nvs_handle_t handle;
  if (nvs_open("wifi-manager", NVS_READWRITE, &handle) != ESP_OK) return false;
  esp_err_t err = nvs_set_blob(handle, "networks", &value, sizeof(value));
  if (err == ESP_OK) err = nvs_commit(handle);
  nvs_close(handle);
  return err == ESP_OK;
}
void say(const char *message) { Provisioning::setMessage(message); }
void scan() {
  if (!stationEnabled) { say("WI-FI OFF"); return; }
  if (!NetworkServices::available()) { say("WI-FI UNAVAILABLE - RESTART"); return; }
  if (attempting || scanning) { say("BUSY - PLEASE WAIT"); return; }
  wifi_scan_config_t config{};
  config.show_hidden = false;
  const esp_err_t err = esp_wifi_scan_start(&config, false);
  scanning = err == ESP_OK;
  say(scanning ? "SCANNING..." : "SCAN FAILED - TRY AGAIN");
}
bool configure(const Credential &credential) {
  if (!NetworkServices::available()) return false;
  wifi_config_t config{};
  memcpy(config.sta.ssid, credential.ssid, strnlen(credential.ssid, 32));
  memcpy(config.sta.password, credential.password, strnlen(credential.password, 64));
  config.sta.threshold.authmode = WIFI_AUTH_OPEN;
  return esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK;
}
void tryNetwork(const Credential &credential) {
  if (!stationEnabled) { say("WI-FI OFF"); return; }
  if (!NetworkServices::available()) { say("WI-FI UNAVAILABLE - RESTART"); return; }
  if (attempting) { say("CONNECTING - PLEASE WAIT"); return; }
  if (scanning) { esp_wifi_scan_stop(); scanning = false; }
  esp_wifi_get_config(WIFI_IF_STA, &previousConfig);
  attempt = credential;
  attempting = switching = true;
  automaticConnectPending = automaticConnecting = false;
  automaticAttempts = 0;
  linked = false;
  switchAt = uptime_ms();
  esp_wifi_disconnect();
  say("CONNECTING...");
}
void stopSetup() {
  Provisioning::stop();
  if (apInterface) esp_wifi_set_mode(WIFI_MODE_STA);
  memset(apPassword, 0, sizeof(apPassword));
}
void startSetup() {
  if (!NetworkServices::available()) { say("WI-FI UNAVAILABLE - RESTART"); return; }
  if (Provisioning::active()) return;
  if (!apInterface) apInterface = esp_netif_create_default_wifi_ap();
  if (!apInterface) { say("HOTSPOT INIT FAILED"); return; }
  snprintf(apAddress, sizeof(apAddress), "%s", defaultApAddress);
  char savedPassword[64] = {};
  snprintf(savedPassword, sizeof(savedPassword), "%s", WifiConfig::SETUP_AP_PASSWORD);
  nvs_handle_t settings;
  if (nvs_open("portable-ap", NVS_READONLY, &settings) == ESP_OK) {
    char saved[80] = {};
    size_t size = sizeof(saved);
    if (nvs_get_str(settings, "config", saved, &size) == ESP_OK) {
      char *separator = strchr(saved, '\n');
      if (separator) {
        *separator++ = 0;
        if (WifiManager::validHotspotAddress(saved))
          snprintf(apAddress, sizeof(apAddress), "%.15s", saved);
        else
          ESP_LOGW(LogTags::Wifi, "Invalid saved hotspot address; using default");
        snprintf(savedPassword, sizeof(savedPassword), "%.63s", separator);
      }
    }
    nvs_close(settings);
  }
  if (savedPassword[0])
    snprintf(apPassword, sizeof(apPassword), "%s", savedPassword);
  else
    snprintf(apPassword, sizeof(apPassword), "%08lx%04lx", static_cast<unsigned long>(esp_random()), static_cast<unsigned long>(esp_random() & 0xffff));
  char csrf[25];
  snprintf(csrf, sizeof(csrf), "%08lx%08lx%08lx", static_cast<unsigned long>(esp_random()), static_cast<unsigned long>(esp_random()), static_cast<unsigned long>(esp_random()));
  wifi_config_t config{}; memcpy(config.ap.ssid, WifiManager::HOTSPOT_NAME, strlen(WifiManager::HOTSPOT_NAME));
  config.ap.ssid_len = strlen(WifiManager::HOTSPOT_NAME); memcpy(config.ap.password, apPassword, strlen(apPassword));
  config.ap.authmode = WIFI_AUTH_WPA2_PSK; config.ap.max_connection = 2; config.ap.channel = 1;
  esp_netif_ip_info_t ip{};
  ip.ip.addr = ip.gw.addr = inet_addr(apAddress);
  ip.netmask.addr = inet_addr("255.255.255.0");
  const auto stopped = esp_netif_dhcps_stop(apInterface);
  if ((stopped != ESP_OK && stopped != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) ||
      esp_netif_set_ip_info(apInterface, &ip) != ESP_OK ||
      esp_netif_dhcps_start(apInterface) != ESP_OK) {
    stopSetup(); say("HOTSPOT ADDRESS FAILED"); return;
  }
  if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK || esp_wifi_set_config(WIFI_IF_AP, &config) != ESP_OK) {
    stopSetup(); say("HOTSPOT START FAILED"); return;
  }
  if (!Provisioning::begin(apInterface, csrf)) {
    stopSetup(); say("SETUP SERVER FAILED"); return;
  }
  // A saved network can connect as soon as the station starts. Scan for setup only on an unconfigured device.
  if (!database.count) scan();
  ESP_LOGI(LogTags::Wifi, "Control hotspot: %s", WifiManager::HOTSPOT_NAME);
}
void failAttempt(const char *text) {
  attempting = switching = false;
  linked = false;
  memset(&attempt, 0, sizeof(attempt));
  esp_wifi_disconnect(); esp_wifi_set_config(WIFI_IF_STA, &previousConfig);
  if (previousConfig.sta.ssid[0]) esp_wifi_connect();
  lastAutomaticAt = uptime_ms(); say(text);
}
}

bool WifiManager::begin() {
  nvs_handle_t handle; size_t size = sizeof(database); bool valid = false;
  if (nvs_open("wifi-manager", NVS_READONLY, &handle) == ESP_OK) {
    valid = nvs_get_blob(handle, "networks", &database, &size) == ESP_OK && size == sizeof(database) && database.version == 1 && database.count <= kSavedLimit;
    nvs_close(handle);
  }
  if (valid) for (uint8_t i = 0; i < database.count; ++i)
    if (!memchr(database.items[i].ssid, 0, 33) || !database.items[i].ssid[0] || !memchr(database.items[i].password, 0, 65)) valid = false;
  if (!valid) {
    database = {}; database.version = 1;
    persist(database);
  }
  // The driver must not persist a candidate password before GOT_IP confirms it.
  if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK) {
    say("WI-FI RAM CONFIG FAILED"); return false;
  }
  wifi_config_t empty{};
  if (esp_wifi_set_config(WIFI_IF_STA, &empty) != ESP_OK) return false;
  say(database.count ? "WAITING FOR WI-FI" : "NO SAVED NETWORK - PHONE SETUP");
  return true;
}
void WifiManager::onEvent(esp_event_base_t base, int32_t id, void *data) {
  portENTER_CRITICAL(&lock);
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) startedEvent = true;
  if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) scanEvent = true;
  if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_STOP)) {
    ipEvent = false;
    disconnectEvent = true;
    disconnectReason = data ? static_cast<wifi_event_sta_disconnected_t *>(data)->reason : 0;
  }
  if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) ipEvent = true;
  portEXIT_CRITICAL(&lock);
}
uint8_t WifiManager::savedNetworks(char (*out)[33], uint8_t capacity) {
  const uint8_t count = database.count < capacity ? database.count : capacity;
  for (uint8_t i = 0; i < count; ++i) {
    memset(out[i], 0, 33);
    strncpy(out[i], database.items[i].ssid, 32);
  }
  return count;
}

bool WifiManager::currentSsid(char *out, size_t size) {
  if (!out || size < 2) return false;
  wifi_config_t config{};
  if (esp_wifi_get_config(WIFI_IF_STA, &config) != ESP_OK) return false;
  const char *ssid = reinterpret_cast<const char *>(config.sta.ssid);
  if (!ssid[0] || strlen(ssid) >= size) return false;
  strncpy(out, ssid, size - 1);
  out[size - 1] = 0;
  return true;
}

bool WifiManager::forgetSaved(const char *ssid) {
  if (!ssid || !ssid[0]) { say("NO SAVED NETWORK"); return false; }
  const int index = savedIndex(ssid);
  if (index < 0) { say("NO SAVED NETWORK"); return false; }
  Database next = database;
  for (uint8_t i = index; i + 1 < next.count; ++i) next.items[i] = next.items[i + 1];
  memset(&next.items[next.count - 1], 0, sizeof(next.items[0]));
  --next.count;
  if (!persist(next)) { say("SAVE FAILED - TRY AGAIN"); return false; }
  database = next;
  automaticAttempts = 0;
  wifi_config_t config{};
  const bool current = esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK &&
      !strcmp(reinterpret_cast<const char *>(config.sta.ssid), ssid);
  if (current) {
    linked = false;
    attempting = switching = false;
    automaticConnectPending = automaticConnecting = false;
    memset(&attempt, 0, sizeof(attempt));
    esp_wifi_disconnect();
    wifi_config_t empty{};
    esp_wifi_set_config(WIFI_IF_STA, &empty);
    lastAutomaticAt = uptime_ms();
  }
  say("SAVED NETWORK FORGOTTEN");
  return true;
}

void WifiManager::update(uint32_t now) {
  bool start, gotIp, disconnected, scanned, connectRequest, scanRequest; uint8_t reason;
  Credential request{};
  portENTER_CRITICAL(&lock);
  start = startedEvent; gotIp = ipEvent; disconnected = disconnectEvent; scanned = scanEvent; reason = disconnectReason;
  startedEvent = ipEvent = disconnectEvent = scanEvent = false;
  portEXIT_CRITICAL(&lock);
  if (!Provisioning::active() && (start || now - setupAt >= 10000)) {
    setupAt = now;
    startSetup();
  }
  Provisioning::takeRequests(request, connectRequest, scanRequest);
  if (!stationEnabled) {
    if (scanned) esp_wifi_clear_ap_list();
    return;
  }
  if (start && database.count) {
    automaticAttempts = 0;
    automaticConnectPending = true;
  }
  if (disconnected) {
    linked = false;
    if (automaticConnecting && reason == WIFI_REASON_NO_AP_FOUND) {
      // Try each saved network once before waiting for the next round.
      automaticConnectPending = automaticAttempts < database.count;
      lastAutomaticAt = uptime_ms();
    }
    automaticConnecting = false;
    if (!attempting) say("DISCONNECTED - CHECK PASSWORD");
  }
  if (connectRequest) tryNetwork(request);
  memset(&request, 0, sizeof(request));
  if (scanRequest) scan();
  if (scanned) {
    scanning = false;
    static wifi_ap_record_t records[16];
    uint16_t count = 16;
    networkCount = 0;
    if (esp_wifi_scan_get_ap_records(&count, records) == ESP_OK) {
      for (uint16_t i = 0; i < count; ++i) {
        if (!records[i].ssid[0]) continue;
        bool duplicate = false;
        for (uint8_t j = 0; j < networkCount; ++j)
          if (!strncmp(networks[j].ssid, reinterpret_cast<char *>(records[i].ssid), 32)) duplicate = true;
        if (duplicate) continue;
        auto &item = networks[networkCount++]; item = {};
        memcpy(item.ssid, records[i].ssid, strnlen(reinterpret_cast<char *>(records[i].ssid), 32));
        item.rssi = records[i].rssi;
      }
    } else esp_wifi_clear_ap_list();
    Provisioning::setNetworks(networks, networkCount);
    if (!attempting) say(networkCount ? "SELECT NETWORK" : "NO NETWORKS - SCAN AGAIN");
  }
  if (switching && (disconnected || now - switchAt >= 1000)) {
    switching = false; attemptAt = now;
    if (!configure(attempt) || esp_wifi_connect() != ESP_OK) failAttempt("CONNECT START FAILED");
    gotIp = disconnected = false;  // Discard old connection events during switching.
  }
  if (gotIp && !switching) {
    wifi_ap_record_t ap{};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
      linked = true;
      automaticConnectPending = automaticConnecting = false;
      automaticAttempts = 0;
      if (attempting && !strncmp(reinterpret_cast<char *>(ap.ssid), attempt.ssid, 32)) {
        staged = database;
        const int existing = savedIndex(attempt.ssid);
        if (existing < 0 && staged.count < kSavedLimit) ++staged.count;
        // Keep the most recently confirmed networks and replace the oldest when full.
        const uint8_t position = existing >= 0 ? existing : staged.count - 1;
        for (uint8_t i = position; i > 0; --i) staged.items[i] = staged.items[i - 1];
        staged.items[0] = attempt;
        const bool saved = persist(staged);
        if (saved) {
          database = staged;
          automaticIndex = 0;
        }
        attempting = false;
        memset(&attempt, 0, sizeof(attempt));
        say(saved ? "CONNECTED / PASSWORD SAVED" : "已连接，密码未保存");
      } else {
        char value[64]; snprintf(value, sizeof(value), "CONNECTED: %.32s", ap.ssid); say(value);
      }
    }
  }
  if (attempting && !switching && (disconnected || now - attemptAt >= 30000)) {
    char value[64]; snprintf(value, sizeof(value), "FAILED (%u) - CHECK PASSWORD", reason); failAttempt(value);
  }
  const uint32_t automaticNow = uptime_ms();
  const bool retryDue = automaticNow - lastAutomaticAt >= AppSettings::WIFI_RETRY_MS;
  if (!attempting && !linked && database.count && !scanning && (automaticConnectPending || retryDue)) {
    if (!automaticConnectPending) automaticAttempts = 0;
    automaticConnectPending = false;
    automaticConnecting = false;
    ++automaticAttempts;
    const uint8_t index = automaticIndex % database.count;
    automaticIndex = (index + 1) % database.count;
    lastAutomaticAt = automaticNow;
    ESP_LOGI(LogTags::Wifi, "Connecting to saved Wi-Fi (%u/%u)",
             static_cast<unsigned>(index + 1), static_cast<unsigned>(database.count));
    if (configure(database.items[index])) {
      const esp_err_t result = esp_wifi_connect();
      automaticConnecting = result == ESP_OK;
      if (!automaticConnecting) ESP_LOGW(LogTags::Wifi, "Could not start connection: %s", esp_err_to_name(result));
    }
  }
}
bool WifiManager::isLinked() { return linked; }
bool WifiManager::setEnabled(bool enabled) {
  if (stationEnabled == enabled) return true;
  if (!NetworkServices::available()) return false;
  if (!enabled) {
    const auto error = esp_wifi_disconnect();
    if (error != ESP_OK && error != ESP_ERR_WIFI_NOT_CONNECT) return false;
    if (scanning) esp_wifi_scan_stop();
    scanning = linked = attempting = switching = false;
    automaticConnectPending = automaticConnecting = false;
    automaticAttempts = 0;
    attempt = {};
    previousConfig = {};
    Provisioning::setNetworks(networks, 0);
  } else {
    automaticIndex = 0;
    automaticConnectPending = true;
  }
  stationEnabled = enabled;
  say(!enabled ? "WI-FI OFF" : database.count ? "WAITING FOR WI-FI" : "NO SAVED NETWORK - PHONE SETUP");
  return true;
}
const char *WifiManager::hotspotPassword() {
  return Provisioning::active() ? apPassword : "";
}
const char *WifiManager::hotspotAddress() { return apAddress[0] ? apAddress : defaultApAddress; }
bool WifiManager::validHotspotAddress(const char *address) {
  in_addr parsed{};
  char canonical[16];
  if (inet_pton(AF_INET, address, &parsed) != 1 ||
      !inet_ntop(AF_INET, &parsed, canonical, sizeof(canonical)) ||
      strcmp(canonical, address) != 0) return false;
  const uint32_t host = ntohl(parsed.s_addr);
  const bool privateIp = (host >> 24) == 10 || (host >> 16) == 0xc0a8 ||
                         (host >> 20) == 0xac1;
  const uint32_t lastOctet = host & 255;
  return privateIp && lastOctet != 0 && lastOctet != 255;
}
