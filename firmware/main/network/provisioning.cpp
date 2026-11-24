#include "network/provisioning.h"
#include "network/control.h"
#include "network/dns_config.h"
#include "esp_http_server.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "cJSON.h"
#include "nvs.h"
#include "network/wifi.h"
#include <stdio.h>
#include <stdint.h>
#include <string.h>
// The management page is gzip-compressed at build time; see main/CMakeLists.txt.
// EMBED_FILES names the symbols after the archive's base name (index.html.gz).
extern const uint8_t kPageGzip[] asm("_binary_index_html_gz_start");
extern const uint8_t kPageGzipEnd[] asm("_binary_index_html_gz_end");
namespace {
using namespace Provisioning;
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
httpd_handle_t server = nullptr;
esp_netif_t *apInterface = nullptr;
char csrf[25] = {}, webMessage[64] = {};
bool webConnect = false, webScan = false;
Credential webCredential{};
AccessPoint webNetworks[16]{};
uint8_t webNetworkCount = 0;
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
esp_err_t rootHandler(httpd_req_t *req) {
  if (!localClient(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Setup hotspot only");
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char *>(kPageGzip),
                          static_cast<int>(kPageGzipEnd - kPageGzip));
}
esp_err_t stateHandler(httpd_req_t *req) {
  if (!localClient(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Setup hotspot only");
  // Main task publishes these fields under the lock; never expose saved passwords.
  AccessPoint copy[16]; char status[64]; uint8_t count;
  char saved[6][33] = {};
  portENTER_CRITICAL(&lock);
  memcpy(copy, webNetworks, sizeof(copy)); count = webNetworkCount;
  memcpy(status, webMessage, sizeof(status));
  portEXIT_CRITICAL(&lock);
  const uint8_t savedCount = WifiManager::savedNetworks(saved, 6);
  char connected[33] = {};
  WifiManager::currentSsid(connected, sizeof(connected));
  cJSON *json = cJSON_CreateObject();
  cJSON_AddStringToObject(json, "message", status);
  cJSON_AddStringToObject(json, "token", csrf);
  cJSON_AddStringToObject(json, "address", WifiManager::hotspotAddress());
  cJSON_AddStringToObject(json, "connected", connected);
  cJSON_AddBoolToObject(json, "dnsEnabled", DnsConfig::enabled());
  cJSON_AddStringToObject(json, "dnsPrimary", DnsConfig::primary());
  cJSON_AddStringToObject(json, "dnsSecondary", DnsConfig::secondary());
  cJSON *array = cJSON_AddArrayToObject(json, "networks");
  for (uint8_t i = 0; i < count; ++i) {
    cJSON *item = cJSON_CreateObject(); cJSON_AddStringToObject(item, "ssid", copy[i].ssid);
    cJSON_AddNumberToObject(item, "rssi", copy[i].rssi); cJSON_AddItemToArray(array, item);
  }
  cJSON *savedArray = cJSON_AddArrayToObject(json, "saved");
  for (uint8_t i = 0; i < savedCount; ++i) cJSON_AddItemToArray(savedArray, cJSON_CreateString(saved[i]));
  return sendJson(req, json);
}
esp_err_t controlHandler(httpd_req_t *req) {
  if (!localClient(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Setup hotspot only");
  return Control::state(req);
}
esp_err_t saveHotspot(httpd_req_t *req, const char *body) {
  cJSON *json = cJSON_Parse(body);
  const auto *address = cJSON_GetObjectItemCaseSensitive(json, "address");
  const auto *password = cJSON_GetObjectItemCaseSensitive(json, "password");
  const bool ipValid = cJSON_IsString(address) &&
                       WifiManager::validHotspotAddress(address->valuestring);
  const size_t length = cJSON_IsString(password) ? strlen(password->valuestring) : 0;
  bool validPassword = !password || (cJSON_IsString(password) && (!length || (length >= 8 && length <= 63)));
  if (validPassword) {
    for (size_t i = 0; i < length; ++i)
      if (password->valuestring[i] < 32 || password->valuestring[i] > 126) validPassword = false;
  }
  if (!ipValid || !validPassword) {
    cJSON_Delete(json);
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
        "Use a private IPv4 host address and an empty or 8-63 character ASCII password");
  }
  char config[80]{};
  const char *key = password ? password->valuestring : nullptr;
  nvs_handle_t storage;
  esp_err_t err = nvs_open("portable-ap", NVS_READWRITE, &storage);
  if (err == ESP_OK) {
    char previous[80]{};
    if (!key) {
      size_t size = sizeof(previous);
      const auto loaded = nvs_get_str(storage, "config", previous, &size);
      if (loaded == ESP_OK) {
        const char *separator = strchr(previous, '\n');
        if (separator) key = separator + 1;
      } else if (loaded != ESP_ERR_NVS_NOT_FOUND) err = loaded;
      if (!key) key = "";
    }
    snprintf(config, sizeof(config), "%s\n%s", address->valuestring, key);
    if (err == ESP_OK) err = nvs_set_str(storage, "config", config);
    if (err == ESP_OK) err = nvs_commit(storage);
    nvs_close(storage);
  }
  cJSON_Delete(json);
  if (err != ESP_OK)
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Save failed");
  return httpd_resp_sendstr(req, "{}");
}

esp_err_t commandHandler(httpd_req_t *req) {
  char supplied[25] = {};
  if (!localClient(req) || httpd_req_get_hdr_value_str(req, "X-Setup-Token", supplied, sizeof(supplied)) != ESP_OK || strcmp(supplied, csrf))
    return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Invalid setup session");
  char body[1024] = {}; size_t used = 0;
  if (req->content_len <= 0 || req->content_len >= sizeof(body))
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request size");
  while (used < req->content_len) {
    const int bytes = httpd_req_recv(req, body + used, req->content_len - used);
    if (bytes <= 0) return ESP_FAIL;
    used += bytes;
  }
  if (!strcmp(req->uri, "/hotspot")) return saveHotspot(req, body);
  if (!strcmp(req->uri, "/control")) return Control::command(req, body);
  if (!strcmp(req->uri, "/scan")) {
    portENTER_CRITICAL(&lock); webScan = true; portEXIT_CRITICAL(&lock);
    return httpd_resp_sendstr(req, "{}");
  }
  if (!strcmp(req->uri, "/forget")) {
    cJSON *json = cJSON_Parse(body);
    cJSON *ssid = cJSON_GetObjectItemCaseSensitive(json, "ssid");
    char target[33] = {};
    const bool valid = cJSON_IsString(ssid) && strlen(ssid->valuestring) >= 1 && strlen(ssid->valuestring) <= 32;
    if (valid) memcpy(target, ssid->valuestring, strlen(ssid->valuestring) + 1);
    cJSON_Delete(json);
    if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "SSID required");
    if (!WifiManager::forgetSaved(target))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "No saved network");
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
}
bool Provisioning::begin(esp_netif_t *hotspot, const char *token) {
  if (server) return true;
  if (!hotspot || !token || strlen(token) >= sizeof(csrf)) return false;
  apInterface = hotspot;
  snprintf(csrf, sizeof(csrf), "%s", token);
  httpd_config_t http = HTTPD_DEFAULT_CONFIG(); http.max_uri_handlers = 8; http.stack_size = 6144;
  http.recv_wait_timeout = 3; http.send_wait_timeout = 3; http.lru_purge_enable = true;
  if (httpd_start(&server, &http) != ESP_OK) { stop(); return false; }
  const httpd_uri_t routes[] = {
    {"/", HTTP_GET, rootHandler, nullptr}, {"/state", HTTP_GET, stateHandler, nullptr},
    {"/control", HTTP_GET, controlHandler, nullptr}, {"/control", HTTP_POST, commandHandler, nullptr},
    {"/hotspot", HTTP_POST, commandHandler, nullptr},
    {"/scan", HTTP_POST, commandHandler, nullptr}, {"/connect", HTTP_POST, commandHandler, nullptr},
    {"/forget", HTTP_POST, commandHandler, nullptr}};
  for (const auto &route : routes) if (httpd_register_uri_handler(server, &route) != ESP_OK) {
    stop(); return false;
  }
  return true;
}
void Provisioning::stop() {
  if (server) { httpd_stop(server); server = nullptr; }
  portENTER_CRITICAL(&lock);
  webConnect = webScan = false;
  memset(&webCredential, 0, sizeof(webCredential));
  memset(csrf, 0, sizeof(csrf));
  portEXIT_CRITICAL(&lock);
}
bool Provisioning::active() { return server != nullptr; }
void Provisioning::setMessage(const char *value) {
  char message[sizeof(webMessage)] = {};
  snprintf(message, sizeof(message), "%s", value);
  portENTER_CRITICAL(&lock);
  memcpy(webMessage, message, sizeof(webMessage));
  portEXIT_CRITICAL(&lock);
}
void Provisioning::setNetworks(const AccessPoint *items, uint8_t count) {
  if (count > 16) count = 16;
  portENTER_CRITICAL(&lock);
  memcpy(webNetworks, items, count * sizeof(AccessPoint));
  webNetworkCount = count;
  portEXIT_CRITICAL(&lock);
}
void Provisioning::takeRequests(Credential &credential, bool &connect, bool &scan) {
  portENTER_CRITICAL(&lock);
  connect = webConnect; scan = webScan;
  if (connect) credential = webCredential;
  memset(&webCredential, 0, sizeof(webCredential));
  webConnect = webScan = false;
  portEXIT_CRITICAL(&lock);
}
