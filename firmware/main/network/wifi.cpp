#include "network/wifi.h"
#include "network/network.h"
#include "network/provisioning.h"
#include "board/board_config.h"
#include "core/config.h"
#include "core/helpers.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "nvs.h"
#include <algorithm>
#include <atomic>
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
uint8_t networkCount = 0, automaticIndex = 0;
WifiManager::Screen ui;
bool screenDirty = true;
enum class Page { Home, Scan, Saved, Actions, Setup };
Page page = Page::Home;
char target[33] = {}, message[64] = "", apName[33] = {}, apPassword[64] = {}, csrf[25] = {};
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
bool startedEvent = false, ipEvent = false, disconnectEvent = false, scanEvent = false;
uint8_t disconnectReason = 0;
bool scanning = false, radioEnabled = true;
// The weather task reads this flag. A stopped radio always leaves it false.
std::atomic<bool> linked{false};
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
void say(const char *text) {
  screenDirty = true;
  snprintf(message, sizeof(message), "%s", text);
  Provisioning::setMessage(message);
}
bool persist(const Database &value) {
  nvs_handle_t handle;
  if (nvs_open("wifi-manager", NVS_READWRITE, &handle) != ESP_OK) return false;
  esp_err_t err = nvs_set_blob(handle, "networks", &value, sizeof(value));
  if (err == ESP_OK) err = nvs_commit(handle);
  nvs_close(handle);
  return err == ESP_OK;
}
bool persistEnabled(bool value) {
  nvs_handle_t handle;
  if (nvs_open("wifi-manager", NVS_READWRITE, &handle) != ESP_OK) return false;
  esp_err_t err = nvs_set_u8(handle, "enabled", value ? 1 : 0);
  if (err == ESP_OK) err = nvs_commit(handle);
  nvs_close(handle);
  return err == ESP_OK;
}
void rebuild() {
  if (!screenDirty) return;
  screenDirty = false;
  auto row = [](const char *value) {
    if (ui.count < WifiManager::MAX_ROWS)
      snprintf(ui.rows[ui.count++], sizeof(ui.rows[0]), "%s", value);
  };
  const uint8_t selection = ui.selected;
  ui.count = 0;
  snprintf(ui.message, sizeof(ui.message), "%s", message);
  snprintf(ui.title, sizeof(ui.title), "%s", page == Page::Home ? "WI-FI" : page == Page::Scan ? "NEARBY NETWORKS" : page == Page::Saved ? "SAVED NETWORKS" : page == Page::Actions ? "NETWORK ACTIONS" : "PHONE SETUP");
  if (page == Page::Home) {
    char value[48];
    snprintf(value, sizeof(value), "Wi-Fi  %s", radioEnabled ? "ON" : "OFF");
    row(value);
    row("Scan networks"); row("Saved networks"); row("Phone setup"); row("Back");
  } else if (page == Page::Scan) {
    for (uint8_t i = 0; i < networkCount; ++i) {
      char value[48];
      snprintf(value, sizeof(value), "%.19s %ddB %s%s", networks[i].ssid, networks[i].rssi,
               networks[i].locked ? "*" : "", savedIndex(networks[i].ssid) >= 0 ? " SAV" : "");
      row(value);
    }
  } else if (page == Page::Saved) {
    for (uint8_t i = 0; i < database.count; ++i) row(database.items[i].ssid);
  } else if (page == Page::Actions) {
    row("Connect"); row("Change password"); row("Forget network"); row("Back");
  } else {
    char value[48];
    snprintf(value, sizeof(value), "AP: %s", apName); row(value);
    if (strlen(apPassword) <= 28) snprintf(value, sizeof(value), "PASS: %.28s", apPassword);
    else snprintf(value, sizeof(value), "PASS: configured (%u chars)", static_cast<unsigned>(strlen(apPassword)));
    row(value);
    row("URL: http://192.168.4.1"); row("Connect phone to AP above");
    row("Stop setup / Back");
  }
  ui.selected = ui.count ? std::min<uint8_t>(selection, ui.count - 1) : 0;
}
void go(Page next) { screenDirty = true; page = next; ui.selected = next == Page::Setup ? 4 : 0; rebuild(); }
void scan() {
  if (!radioEnabled) { say("WI-FI OFF - TURN ON FIRST"); return; }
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
  if (!radioEnabled) { say("WI-FI OFF - TURN ON FIRST"); return; }
  if (!NetworkServices::available()) { say("WI-FI UNAVAILABLE - RESTART"); return; }
  if (attempting) { say("CONNECTING - PLEASE WAIT"); return; }
  if (savedIndex(credential.ssid) < 0 && database.count >= kSavedLimit) {
    say("SAVED LIST FULL - FORGET ONE FIRST"); return;
  }
  if (scanning) { esp_wifi_scan_stop(); scanning = false; }
  esp_wifi_get_config(WIFI_IF_STA, &previousConfig);
  attempt = credential;
  attempting = switching = true;
  linked = false;
  switchAt = uptime_ms();
  esp_wifi_disconnect();
  say("CONNECTING...");
}
void failAttempt(const char *text);
void stopSetup() {
  Provisioning::stop();
  if (attempting) failAttempt("SETUP CANCELLED - OLD RECORD KEPT");
  if (apInterface) esp_wifi_set_mode(WIFI_MODE_STA);
  memset(apPassword, 0, sizeof(apPassword)); memset(csrf, 0, sizeof(csrf));
}
void startSetup() {
  if (!radioEnabled) { say("WI-FI OFF - TURN ON FIRST"); return; }
  if (!NetworkServices::available()) { say("WI-FI UNAVAILABLE - RESTART"); return; }
  if (Provisioning::active()) { go(Page::Setup); return; }
  if (!apInterface) apInterface = esp_netif_create_default_wifi_ap();
  if (!apInterface) { say("HOTSPOT INIT FAILED"); return; }
  snprintf(apName, sizeof(apName), "ESP32-Setup-%04X", static_cast<unsigned>(esp_random() & 0xffff));
  if (WifiConfig::SETUP_AP_PASSWORD[0])
    snprintf(apPassword, sizeof(apPassword), "%s", WifiConfig::SETUP_AP_PASSWORD);
  else
    snprintf(apPassword, sizeof(apPassword), "%08lx%04lx", static_cast<unsigned long>(esp_random()), static_cast<unsigned long>(esp_random() & 0xffff));
  snprintf(csrf, sizeof(csrf), "%08lx%08lx%08lx", static_cast<unsigned long>(esp_random()), static_cast<unsigned long>(esp_random()), static_cast<unsigned long>(esp_random()));
  wifi_config_t config{}; memcpy(config.ap.ssid, apName, strlen(apName));
  config.ap.ssid_len = strlen(apName); memcpy(config.ap.password, apPassword, strlen(apPassword));
  config.ap.authmode = WIFI_AUTH_WPA2_PSK; config.ap.max_connection = 2; config.ap.channel = 1;
  if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK || esp_wifi_set_config(WIFI_IF_AP, &config) != ESP_OK) {
    stopSetup(); say("HOTSPOT START FAILED"); return;
  }
  if (!Provisioning::begin(apInterface, csrf)) {
    stopSetup(); say("SETUP SERVER FAILED"); return;
  }
  Provisioning::setTarget(target);
  setupAt = uptime_ms(); say("PHONE: OPEN 192.168.4.1"); go(Page::Setup); scan();
}
void failAttempt(const char *text) {
  attempting = switching = false;
  memset(&attempt, 0, sizeof(attempt));
  esp_wifi_disconnect(); esp_wifi_set_config(WIFI_IF_STA, &previousConfig);
  if (previousConfig.sta.ssid[0]) esp_wifi_connect();
  lastAutomaticAt = uptime_ms(); say(text);
}
}

bool WifiManager::begin() {
  nvs_handle_t handle; size_t size = sizeof(database); bool valid = false;
  uint8_t storedEnabled = 1;
  if (nvs_open("wifi-manager", NVS_READONLY, &handle) == ESP_OK) {
    valid = nvs_get_blob(handle, "networks", &database, &size) == ESP_OK && size == sizeof(database) && database.version == 1 && database.count <= kSavedLimit;
    if (nvs_get_u8(handle, "enabled", &storedEnabled) != ESP_OK) storedEnabled = 1;
    nvs_close(handle);
  }
  radioEnabled = storedEnabled != 0;
  if (valid) for (uint8_t i = 0; i < database.count; ++i)
    if (!memchr(database.items[i].ssid, 0, 33) || !database.items[i].ssid[0] || !memchr(database.items[i].password, 0, 65)) valid = false;
  if (!valid) {
    database = {}; database.version = 1;
    persist(database);
  }
  // The driver must not persist a candidate password before GOT_IP confirms it.
  if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK) {
    say("WI-FI RAM CONFIG FAILED"); rebuild(); return false;
  }
  wifi_config_t empty{};
  if (esp_wifi_set_config(WIFI_IF_STA, &empty) != ESP_OK) return false;
  if (!radioEnabled) say("WI-FI OFF");
  else say(database.count ? "WAITING FOR WI-FI" : "NO SAVED NETWORK - PHONE SETUP");
  rebuild();
  return true;
}
void WifiManager::onEvent(esp_event_base_t base, int32_t id, void *data) {
  portENTER_CRITICAL(&lock);
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) startedEvent = true;
  if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) scanEvent = true;
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    disconnectEvent = true;
    disconnectReason = data ? static_cast<wifi_event_sta_disconnected_t *>(data)->reason : 0;
  }
  if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) ipEvent = true;
  portEXIT_CRITICAL(&lock);
}
void WifiManager::update(uint32_t now) {
  if (!radioEnabled) {
    portENTER_CRITICAL(&lock);
    startedEvent = ipEvent = disconnectEvent = scanEvent = false;
    portEXIT_CRITICAL(&lock);
    rebuild();
    return;
  }
  bool start, gotIp, disconnected, scanned, connectRequest, scanRequest; uint8_t reason;
  Credential request{};
  portENTER_CRITICAL(&lock);
  start = startedEvent; gotIp = ipEvent; disconnected = disconnectEvent; scanned = scanEvent; reason = disconnectReason;
  startedEvent = ipEvent = disconnectEvent = scanEvent = false;
  portEXIT_CRITICAL(&lock);
  Provisioning::takeRequests(request, connectRequest, scanRequest);
  if (disconnected) {
    linked = false;
    if (!attempting && !Provisioning::active()) say("DISCONNECTED - CHECK PASSWORD");
  }
  if (connectRequest) tryNetwork(request);
  memset(&request, 0, sizeof(request));
  if (scanRequest) scan();
  if (scanned) {
    screenDirty = true;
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
        item.rssi = records[i].rssi; item.locked = records[i].authmode != WIFI_AUTH_OPEN;
      }
    } else esp_wifi_clear_ap_list();
    Provisioning::setNetworks(networks, networkCount);
    if (!attempting) say(networkCount ? "SELECT NETWORK" : "NO NETWORKS - BACK TO RESCAN");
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
      if (attempting && !strncmp(reinterpret_cast<char *>(ap.ssid), attempt.ssid, 32)) {
        staged = database;
        const int existing = savedIndex(attempt.ssid);
        const uint8_t position = existing >= 0 ? existing : staged.count++;
        for (uint8_t i = position; i > 0; --i) staged.items[i] = staged.items[i - 1];
        staged.items[0] = attempt;
        if (persist(staged)) {
          database = staged; attempting = false; memset(&attempt, 0, sizeof(attempt));
          automaticIndex = 0; say("CONNECTED / PASSWORD SAVED");
          if (Provisioning::active()) { stopSetup(); go(Page::Home); }
        } else failAttempt("SAVE FAILED - OLD PASSWORD KEPT");
      } else if (!Provisioning::active()) {
        char value[64]; snprintf(value, sizeof(value), "CONNECTED: %.32s", ap.ssid); say(value);
      }
    }
  }
  if (attempting && !switching && (disconnected || now - attemptAt >= 30000)) {
    char value[64]; snprintf(value, sizeof(value), "FAILED (%u) - CHECK PASSWORD", reason); failAttempt(value);
  }
  if (!attempting && !linked && database.count && !scanning && (start || now - lastAutomaticAt >= AppSettings::WIFI_RETRY_MS)) {
    const bool configured = configure(database.items[automaticIndex % database.count]);
    automaticIndex = (automaticIndex + 1) % database.count;
    lastAutomaticAt = now;
    if (configured) esp_wifi_connect();
  }
  if (Provisioning::active() && now - setupAt >= 600000 && !attempting) {
    stopSetup(); say("PHONE SETUP EXPIRED"); go(Page::Home);
  }
  rebuild();
}
void WifiManager::open() { go(Page::Home); }
bool WifiManager::isEnabled() { return radioEnabled; }
bool WifiManager::isLinked() { return linked.load(); }
bool WifiManager::setEnabled(bool on) {
  if (on == radioEnabled) return true;
  if (!NetworkServices::available()) {
    say("WI-FI UNAVAILABLE - RESTART");
    rebuild();
    return false;
  }
  if (on) {
    if (esp_wifi_start() != ESP_OK) {
      say("WI-FI START FAILED");
      rebuild();
      return false;
    }
    radioEnabled = true;
    linked = false;
    attempting = false;
    switching = false;
    scanning = false;
    portENTER_CRITICAL(&lock);
    startedEvent = ipEvent = disconnectEvent = scanEvent = false;
    portEXIT_CRITICAL(&lock);
    lastAutomaticAt = uptime_ms() - AppSettings::WIFI_RETRY_MS;
    const bool saved = persistEnabled(true);
    say(saved ? "WI-FI ON" : "WI-FI ON / NOT SAVED");
    rebuild();
    return true;
  }
  if (Provisioning::active()) {
    attempting = false;
    switching = false;
    stopSetup();
  }
  esp_wifi_disconnect();
  if (esp_wifi_stop() != ESP_OK) {
    say("WI-FI STOP FAILED");
    rebuild();
    return false;
  }
  linked = false;
  radioEnabled = false;
  attempting = false;
  switching = false;
  scanning = false;
  memset(&attempt, 0, sizeof(attempt));
  portENTER_CRITICAL(&lock);
  startedEvent = ipEvent = disconnectEvent = scanEvent = false;
  portEXIT_CRITICAL(&lock);
  const bool saved = persistEnabled(false);
  say(saved ? "WI-FI OFF" : "WI-FI OFF / NOT SAVED");
  rebuild();
  return true;
}
void WifiManager::move(int32_t steps) {
  if (page == Page::Setup) return;
  const int next = static_cast<int>(ui.selected) + steps;
  ui.selected = ui.count ? static_cast<uint8_t>(std::max(0, std::min(next, static_cast<int>(ui.count - 1)))) : 0;
}
bool WifiManager::click() {
  if (page == Page::Home) {
    if (ui.selected >= 4) return true;
    if (ui.selected == 0) setEnabled(!radioEnabled);
    else if (!radioEnabled) say("WI-FI OFF - TURN ON FIRST");
    else if (ui.selected == 1) { scan(); go(Page::Scan); }
    else if (ui.selected == 2) { go(Page::Saved); if (!database.count) say("NO SAVED NETWORKS"); }
    else { target[0] = 0; startSetup(); }
  } else if (page == Page::Scan && ui.selected < networkCount) {
    const auto &network = networks[ui.selected]; snprintf(target, sizeof(target), "%s", network.ssid);
    const int index = savedIndex(target);
    if (index >= 0) tryNetwork(database.items[index]);
    else if (!network.locked) { Credential item{}; memcpy(item.ssid, target, sizeof(target)); tryNetwork(item); }
    else startSetup();
  } else if (page == Page::Saved && ui.selected < database.count) {
    snprintf(target, sizeof(target), "%s", database.items[ui.selected].ssid); go(Page::Actions);
    say(target);
  } else if (page == Page::Actions) {
    const int index = savedIndex(target);
    if (ui.selected == 0 && index >= 0) tryNetwork(database.items[index]);
    else if (ui.selected == 1) startSetup();
    else if (ui.selected == 2 && index >= 0 && !attempting) {
      staged = database;
      for (uint8_t i = index; i + 1 < staged.count; ++i) staged.items[i] = staged.items[i + 1];
      memset(&staged.items[--staged.count], 0, sizeof(Credential));
      if (persist(staged)) {
        database = staged; automaticIndex = 0;
        wifi_config_t current{}; esp_wifi_get_config(WIFI_IF_STA, &current);
        if (!strncmp(reinterpret_cast<char *>(current.sta.ssid), target, 32)) {
          esp_wifi_disconnect(); wifi_config_t empty{}; esp_wifi_set_config(WIFI_IF_STA, &empty); linked = false;
          lastAutomaticAt = uptime_ms() - AppSettings::WIFI_RETRY_MS;
        }
        say("NETWORK FORGOTTEN"); go(Page::Saved);
      } else say("FORGET FAILED - RECORD KEPT");
    } else if (ui.selected == 3) go(Page::Saved);
  } else if (page == Page::Setup) { stopSetup(); go(Page::Home); }
  rebuild();
  return false;
}
bool WifiManager::back() {
  if (page == Page::Home) return true;
  if (page == Page::Setup) stopSetup();
  go(Page::Home); return false;
}
bool WifiManager::provisioning() { return radioEnabled && (Provisioning::active() || attempting); }
const WifiManager::Screen &WifiManager::screen() { return ui; }
