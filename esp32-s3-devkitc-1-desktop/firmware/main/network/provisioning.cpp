#include "network/provisioning.h"
#include "esp_http_server.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>
namespace {
using namespace Provisioning;
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
httpd_handle_t server = nullptr;
esp_netif_t *apInterface = nullptr;
char csrf[25] = {}, webMessage[64] = {}, webTarget[33] = {};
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
}
bool Provisioning::begin(esp_netif_t *hotspot, const char *token) {
  if (server) return true;
  if (!hotspot || !token || strlen(token) >= sizeof(csrf)) return false;
  apInterface = hotspot;
  snprintf(csrf, sizeof(csrf), "%s", token);
  httpd_config_t http = HTTPD_DEFAULT_CONFIG(); http.max_uri_handlers = 4; http.stack_size = 6144;
  http.recv_wait_timeout = 3; http.send_wait_timeout = 3; http.lru_purge_enable = true;
  if (httpd_start(&server, &http) != ESP_OK) { stop(); return false; }
  const httpd_uri_t routes[] = {
    {"/", HTTP_GET, rootHandler, nullptr}, {"/state", HTTP_GET, stateHandler, nullptr},
    {"/scan", HTTP_POST, commandHandler, nullptr}, {"/connect", HTTP_POST, commandHandler, nullptr}};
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
void Provisioning::setTarget(const char *value) {
  char target[sizeof(webTarget)] = {};
  snprintf(target, sizeof(target), "%s", value);
  portENTER_CRITICAL(&lock);
  memcpy(webTarget, target, sizeof(webTarget));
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
