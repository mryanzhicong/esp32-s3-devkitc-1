#include "wifi_manager.h"
#include "project_config.h"
#include "app_helpers.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "nvs.h"
#include "cJSON.h"
#include <algorithm>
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
struct Credential { char ssid[33]; char password[65]; };
struct Database { uint32_t version; uint8_t count; Credential items[kSavedLimit]; };
struct AccessPoint { char ssid[33]; int8_t rssi; bool locked; };
Database database{}, staged{};
AccessPoint networks[16]{};
uint8_t networkCount = 0, automaticIndex = 0;
WifiManager::Screen ui;
enum class Page { Home, Scan, Saved, Actions, Setup };
Page page = Page::Home;
char target[33] = {}, message[64] = "", apName[33] = {}, apPassword[64] = {}, csrf[25] = {};
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
bool startedEvent = false, ipEvent = false, disconnectEvent = false, scanEvent = false;
uint8_t disconnectReason = 0;
bool webConnect = false, webScan = false, scanning = false, linked = false;
Credential webCredential{}, attempt{};
char webMessage[64] = "", webTarget[33] = {};
AccessPoint webNetworks[16]{};
uint8_t webNetworkCount = 0;
bool attempting = false, switching = false;
uint32_t attemptAt = 0, switchAt = 0, lastAutomaticAt = 0, setupAt = 0;
wifi_config_t previousConfig{};
esp_netif_t *apInterface = nullptr;
httpd_handle_t server = nullptr;

int savedIndex(const char *ssid) {
  for (uint8_t i = 0; i < database.count; ++i)
    if (!strcmp(database.items[i].ssid, ssid)) return i;
  return -1;
}
void say(const char *text) {
  snprintf(message, sizeof(message), "%s", text);
  portENTER_CRITICAL(&lock);
  memcpy(webMessage, message, sizeof(message));
  portEXIT_CRITICAL(&lock);
}
bool persist(const Database &value) {
  nvs_handle_t handle;
  if (nvs_open("wifi-manager", NVS_READWRITE, &handle) != ESP_OK) return false;
  esp_err_t err = nvs_set_blob(handle, "networks", &value, sizeof(value));
  if (err == ESP_OK) err = nvs_commit(handle);
  nvs_close(handle);
  return err == ESP_OK;
}
void rebuild() {
  auto row = [](const char *value) {
    if (ui.count < WifiManager::MAX_ROWS)
      snprintf(ui.rows[ui.count++], sizeof(ui.rows[0]), "%s", value);
  };
  const uint8_t selection = ui.selected;
  ui.count = 0;
  snprintf(ui.message, sizeof(ui.message), "%s", message);
  snprintf(ui.title, sizeof(ui.title), "%s", page == Page::Home ? "WI-FI" : page == Page::Scan ? "NEARBY NETWORKS" : page == Page::Saved ? "SAVED NETWORKS" : page == Page::Actions ? "NETWORK ACTIONS" : "PHONE SETUP");
  if (page == Page::Home) {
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
void go(Page next) { page = next; ui.selected = next == Page::Setup ? 4 : 0; rebuild(); }
void scan() {
  if (attempting || scanning) { say("BUSY - PLEASE WAIT"); return; }
  wifi_scan_config_t config{};
  config.show_hidden = false;
  const esp_err_t err = esp_wifi_scan_start(&config, false);
  scanning = err == ESP_OK;
  say(scanning ? "SCANNING..." : "SCAN FAILED - TRY AGAIN");
}
bool configure(const Credential &credential) {
  wifi_config_t config{};
  memcpy(config.sta.ssid, credential.ssid, strnlen(credential.ssid, 32));
  memcpy(config.sta.password, credential.password, strnlen(credential.password, 64));
  config.sta.threshold.authmode = WIFI_AUTH_OPEN;
  return esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK;
}
void tryNetwork(const Credential &credential) {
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
bool localClient(httpd_req_t *req) {
  sockaddr_storage address{}; socklen_t length = sizeof(address);
  if (getsockname(httpd_req_to_sockfd(req), reinterpret_cast<sockaddr *>(&address), &length) != 0)
    return false;
  uint32_t local = 0;
  if (address.ss_family == AF_INET && length >= sizeof(sockaddr_in)) {
    local = reinterpret_cast<const sockaddr_in *>(&address)->sin_addr.s_addr;
  }
#if CONFIG_LWIP_IPV6
  else if (address.ss_family == AF_INET6 && length >= sizeof(sockaddr_in6)) {
    const auto &ipv6 = reinterpret_cast<const sockaddr_in6 *>(&address)->sin6_addr;
    if (!IN6_IS_ADDR_V4MAPPED(&ipv6)) return false;
    // The dual-stack HTTP listener returns ::ffff:a.b.c.d for IPv4 clients.
    memcpy(&local, reinterpret_cast<const uint8_t *>(&ipv6) + 12, sizeof(local));
  }
#endif
  else return false;
  esp_netif_ip_info_t hotspot{};
  return apInterface && esp_netif_get_ip_info(apInterface, &hotspot) == ESP_OK &&
         local == hotspot.ip.addr;
}
esp_err_t sendJson(httpd_req_t *req, cJSON *json) {
  if (!json) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
  char *body = cJSON_PrintUnformatted(json); cJSON_Delete(json);
  if (!body) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
  httpd_resp_set_type(req, "application/json; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  const esp_err_t result = httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
  cJSON_free(body); return result;
}
const char kPage[] = R"HTML(<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Wi-Fi 配网</title><style>body{font:16px system-ui;max-width:460px;margin:36px auto;padding:20px}input,select,button{box-sizing:border-box;width:100%;padding:12px;margin:8px 0}p{line-height:1.6}</style><h1>Wi-Fi 配网</h1><p>选择附近的网络，或手动输入名称。连接成功后才会保存密码。</p><button id="scan">重新扫描</button><select id="net"><option value="">手动输入网络</option></select><form id="form"><label>网络名称<input id="ssid" required maxlength="32" autocomplete="off"></label><label>密码（开放网络留空）<input id="password" type="password" maxlength="64" autocomplete="new-password"></label><button>连接并保存</button></form><p id="status" role="status"></p><script>
let token='',initial=true;const el=id=>document.getElementById(id);async function refresh(){try{const r=await fetch('/state');const s=await r.json();token=s.token;el('status').textContent=s.message;if(initial){el('ssid').value=s.target;initial=false;}const selected=el('net').value;el('net').replaceChildren(new Option('手动输入网络',''));for(const n of s.networks)el('net').add(new Option(n.ssid+' ('+n.rssi+' dBm)',n.ssid));el('net').value=selected;}catch(e){el('status').textContent='连接已断开；若设备连接成功，热点会自动关闭。';}}el('net').onchange=()=>el('ssid').value=el('net').value;async function post(path,body){const r=await fetch(path,{method:'POST',headers:{'Content-Type':'application/json','X-Setup-Token':token},body:JSON.stringify(body)});if(!r.ok)throw new Error(await r.text());}el('scan').onclick=async()=>{try{await post('/scan',{});await refresh();}catch(e){el('status').textContent=e.message;}};el('form').onsubmit=async e=>{e.preventDefault();try{await post('/connect',{ssid:el('ssid').value,password:el('password').value});el('password').value='';el('status').textContent='正在连接，请稍候…';}catch(e){el('status').textContent=e.message;}};refresh();setInterval(refresh,2000);
</script></html>)HTML";
esp_err_t rootHandler(httpd_req_t *req) {
  if (!localClient(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Setup hotspot only");
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, kPage, HTTPD_RESP_USE_STRLEN);
}
esp_err_t stateHandler(httpd_req_t *req) {
  if (!localClient(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Setup hotspot only");
  // Main task publishes these fields under the lock; never expose saved passwords.
  AccessPoint copy[16]; char status[64], selected[33]; uint8_t count;
  portENTER_CRITICAL(&lock);
  memcpy(copy, webNetworks, sizeof(copy)); count = webNetworkCount;
  memcpy(status, webMessage, sizeof(status)); memcpy(selected, webTarget, sizeof(selected));
  portEXIT_CRITICAL(&lock);
  cJSON *json = cJSON_CreateObject();
  cJSON_AddStringToObject(json, "message", status); cJSON_AddStringToObject(json, "target", selected);
  cJSON_AddStringToObject(json, "token", csrf);
  cJSON *array = cJSON_AddArrayToObject(json, "networks");
  for (uint8_t i = 0; i < count; ++i) {
    cJSON *item = cJSON_CreateObject(); cJSON_AddStringToObject(item, "ssid", copy[i].ssid);
    cJSON_AddNumberToObject(item, "rssi", copy[i].rssi); cJSON_AddItemToArray(array, item);
  }
  return sendJson(req, json);
}
esp_err_t commandHandler(httpd_req_t *req) {
  char supplied[25] = {};
  if (!localClient(req) || httpd_req_get_hdr_value_str(req, "X-Setup-Token", supplied, sizeof(supplied)) != ESP_OK || strcmp(supplied, csrf))
    return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Invalid setup session");
  char body[384] = {}; size_t used = 0;
  if (req->content_len <= 0 || req->content_len >= sizeof(body))
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request size");
  while (used < req->content_len) {
    const int bytes = httpd_req_recv(req, body + used, req->content_len - used);
    if (bytes <= 0) return ESP_FAIL;
    used += bytes;
  }
  if (!strcmp(req->uri, "/scan")) {
    portENTER_CRITICAL(&lock); webScan = true; portEXIT_CRITICAL(&lock);
    return httpd_resp_sendstr(req, "{}");
  }
  cJSON *json = cJSON_Parse(body);
  cJSON *ssid = cJSON_GetObjectItemCaseSensitive(json, "ssid"), *password = cJSON_GetObjectItemCaseSensitive(json, "password");
  bool valid = cJSON_IsString(ssid) && cJSON_IsString(password) && strlen(ssid->valuestring) >= 1 && strlen(ssid->valuestring) <= 32;
  const size_t len = cJSON_IsString(password) ? strlen(password->valuestring) : 0;
  valid = valid && (len == 0 || (len >= 8 && len <= 63) || (len == 64 && strspn(password->valuestring, "0123456789abcdefABCDEF") == 64));
  if (!valid) { cJSON_Delete(json); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "SSID: 1-32 bytes; password: empty or 8-63 bytes / 64 hex digits"); }
  bool accepted;
  portENTER_CRITICAL(&lock);
  accepted = !webConnect;
  if (accepted) {
    memcpy(webCredential.ssid, ssid->valuestring, strlen(ssid->valuestring) + 1);
    memcpy(webCredential.password, password->valuestring, len + 1); webConnect = true;
  }
  portEXIT_CRITICAL(&lock);
  cJSON_Delete(json); memset(body, 0, sizeof(body));
  if (!accepted) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Request pending");
  return httpd_resp_sendstr(req, "{}");
}
void failAttempt(const char *text);
void stopSetup() {
  if (server) { httpd_stop(server); server = nullptr; }
  if (attempting) failAttempt("SETUP CANCELLED - OLD RECORD KEPT");
  portENTER_CRITICAL(&lock);
  webConnect = webScan = false; memset(&webCredential, 0, sizeof(webCredential));
  portEXIT_CRITICAL(&lock);
  if (apInterface) esp_wifi_set_mode(WIFI_MODE_STA);
  memset(apPassword, 0, sizeof(apPassword)); memset(csrf, 0, sizeof(csrf));
}
void startSetup() {
  if (server) { go(Page::Setup); return; }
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
  httpd_config_t http = HTTPD_DEFAULT_CONFIG(); http.max_uri_handlers = 4; http.stack_size = 6144;
  http.recv_wait_timeout = 3; http.send_wait_timeout = 3; http.lru_purge_enable = true;
  if (httpd_start(&server, &http) != ESP_OK) { stopSetup(); say("SETUP SERVER FAILED"); return; }
  const httpd_uri_t routes[] = {
    {"/", HTTP_GET, rootHandler, nullptr}, {"/state", HTTP_GET, stateHandler, nullptr},
    {"/scan", HTTP_POST, commandHandler, nullptr}, {"/connect", HTTP_POST, commandHandler, nullptr}};
  for (const auto &route : routes) if (httpd_register_uri_handler(server, &route) != ESP_OK) {
    stopSetup(); say("SETUP ROUTE FAILED"); return;
  }
  portENTER_CRITICAL(&lock); memcpy(webTarget, target, sizeof(target)); portEXIT_CRITICAL(&lock);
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
    say("WI-FI RAM CONFIG FAILED"); rebuild(); return false;
  }
  wifi_config_t empty{};
  if (esp_wifi_set_config(WIFI_IF_STA, &empty) != ESP_OK) return false;
  say(database.count ? "WAITING FOR WI-FI" : "NO SAVED NETWORK - PHONE SETUP"); rebuild();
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
  bool start, gotIp, disconnected, scanned, connectRequest, scanRequest; uint8_t reason;
  Credential request{};
  portENTER_CRITICAL(&lock);
  start = startedEvent; gotIp = ipEvent; disconnected = disconnectEvent; scanned = scanEvent; reason = disconnectReason;
  connectRequest = webConnect; scanRequest = webScan;
  if (connectRequest) { request = webCredential; memset(&webCredential, 0, sizeof(webCredential)); }
  startedEvent = ipEvent = disconnectEvent = scanEvent = webConnect = webScan = false;
  portEXIT_CRITICAL(&lock);
  if (disconnected) {
    linked = false;
    if (!attempting && !server) say("DISCONNECTED - CHECK PASSWORD");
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
        item.rssi = records[i].rssi; item.locked = records[i].authmode != WIFI_AUTH_OPEN;
      }
    } else esp_wifi_clear_ap_list();
    portENTER_CRITICAL(&lock);
    memcpy(webNetworks, networks, sizeof(networks)); webNetworkCount = networkCount;
    portEXIT_CRITICAL(&lock);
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
          if (server) { stopSetup(); go(Page::Home); }
        } else failAttempt("SAVE FAILED - OLD PASSWORD KEPT");
      } else if (!server) {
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
  if (server && now - setupAt >= 600000 && !attempting) {
    stopSetup(); say("PHONE SETUP EXPIRED"); go(Page::Home);
  }
  rebuild();
}
void WifiManager::open() { go(Page::Home); }
void WifiManager::move(int32_t steps) {
  if (page == Page::Setup) return;
  const int next = static_cast<int>(ui.selected) + steps;
  ui.selected = ui.count ? static_cast<uint8_t>(std::max(0, std::min(next, static_cast<int>(ui.count - 1)))) : 0;
}
bool WifiManager::click() {
  if (page == Page::Home) {
    if (ui.selected == 0) { scan(); go(Page::Scan); }
    else if (ui.selected == 1) { go(Page::Saved); if (!database.count) say("NO SAVED NETWORKS"); }
    else if (ui.selected == 2) { target[0] = 0; startSetup(); }
    else return true;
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
bool WifiManager::provisioning() { return server != nullptr || attempting; }
const WifiManager::Screen &WifiManager::screen() { return ui; }
