#include "network/provisioning.h"
#include "network/control.h"
#include "esp_http_server.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "cJSON.h"
#include "nvs.h"
#include "network/wifi.h"
#include "core/config.h"
#include <stdio.h>
#include <string.h>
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
const char kPage[] = R"HTML(<!doctype html>
<html lang="zh-CN">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>便携语音设备</title>
<style>
 body{font:16px system-ui;max-width:460px;margin:24px auto;padding:0 20px 24px;color:#172033}
 input,select,button{box-sizing:border-box;width:100%;padding:12px;margin:8px 0;font:inherit}
 p{line-height:1.6}
 nav a{display:block;margin:10px 0;padding:16px;border:1px solid #cbd5e1;border-radius:8px;color:#173c70;text-decoration:none}
 h2{font-size:1.15rem;margin:24px 0 8px}
 section section+section{border-top:1px solid #e2e8f0;margin-top:20px}
 #device{overflow-wrap:anywhere}
 #device dl{display:grid;grid-template-columns:7em minmax(0,1fr);gap:8px;margin:8px 0}
 #device dd{margin:0}
</style>
<main>
 <nav id="menu" aria-label="设备管理">
  <h1>便携语音设备</h1>
  <a href="#wifi">Wi-Fi 配网</a>
  <a href="#hotspot">设备热点</a>
  <a href="#settings">设备设置</a>
  <a href="#status">设备状态</a>
 </nav>
 <section id="page-wifi" hidden><h1>Wi-Fi 配网</h1><section><h2>附近的 Wi-Fi</h2><p>选择附近的网络，或手动输入名称。连接成功后才会保存密码。</p><button id="scan">重新扫描</button><select id="net"><option value="">手动输入网络</option></select></section><section><h2>连接网络</h2><form id="form"><label>网络名称<input id="ssid" required maxlength="32" autocomplete="off"></label><label>密码（开放网络留空）<input id="password" type="password" maxlength="64" autocomplete="new-password"></label><button>连接并保存</button></form></section><section><h2>连接状态</h2><p id="status" role="status"></p></section></section>
 <section id="page-hotspot" hidden><h1>设备热点</h1><form id="hotspot"><section><h2>访问地址</h2><label>管理地址<input id="address" required maxlength="15"></label></section><section><h2>连接密码</h2><label>热点密码<select id="ap-mode"><option value="keep">保留当前设置</option><option value="random">每次开机随机生成</option><option value="fixed">设置固定密码</option></select></label><label id="ap-key-row" hidden>固定密码<input id="ap-key" type="password" maxlength="63" autocomplete="new-password"></label></section><button>保存热点设置</button></form><p id="hotspot-status" role="status"></p></section>
 <section id="page-settings" hidden>
  <h1>设备设置</h1>
  <section id="settings-audio"><h2>声音与语音</h2></section>
  <section id="settings-display"><h2>屏幕显示</h2></section>
  <section id="settings-light"><h2>RGB 灯</h2></section>
 </section>
 <section id="page-status" hidden><h1>设备状态</h1><div id="device"></div><p id="device-error" role="status"></p></section>
</main>
<script>
async function request(path,options,read,timeoutMs=4000){
 const controller=new AbortController();
 const timeout=setTimeout(()=>controller.abort(),timeoutMs);
 try{return await read(await fetch(path,{...options,signal:controller.signal}));}
 catch(e){if(e.name==='AbortError')throw new Error('设备响应超时');throw e;}
 finally{clearTimeout(timeout);}
}
let token='',initial=true,networksKey='';const el=id=>document.getElementById(id);async function refresh(){try{const s=await request('/state',{},async r=>{if(!r.ok)throw new Error();return r.json();});token=s.token;el('status').textContent=s.message;if(initial){el('address').value=s.address;initial=false;}const key=JSON.stringify(s.networks);if(key===networksKey)return;networksKey=key;const selected=el('net').value;el('net').replaceChildren(new Option('手动输入网络',''));for(const n of s.networks)el('net').add(new Option(n.ssid+' ('+n.rssi+' dBm)',n.ssid));el('net').value=selected;}catch(e){el('status').textContent='连接已断开，请重新连接设备热点。';}}el('net').onchange=()=>el('ssid').value=el('net').value;async function post(path,body){return request(path,{method:'POST',headers:{'Content-Type':'application/json','X-Setup-Token':token},body:JSON.stringify(body)},async r=>{if(!r.ok)throw new Error(await r.text());return r.json();});}el('scan').onclick=async()=>{try{await post('/scan',{});await refresh();}catch(e){el('status').textContent=e.message;}};el('form').onsubmit=async e=>{e.preventDefault();try{await post('/connect',{ssid:el('ssid').value,password:el('password').value});el('password').value='';el('status').textContent='正在连接，请稍候…';}catch(e){el('status').textContent=e.message;}};
el('ap-mode').onchange=()=>el('ap-key-row').hidden=el('ap-mode').value!=='fixed';
el('hotspot').onsubmit=async e=>{
 e.preventDefault();
 try{
  const mode=el('ap-mode').value;
  const config={address:el('address').value};
  if(mode==='fixed'&&!el('ap-key').value)throw new Error('请输入固定密码');
  if(mode!=='keep')config.password=mode==='fixed'?el('ap-key').value:'';
  await post('/hotspot',config);
  el('ap-key').value='';
  el('hotspot-status').textContent='已保存。重启设备后扫码重新连接，管理地址以屏幕显示为准。';
 }catch(e){el('hotspot-status').textContent=e.message;}
};
const settingValues={};
const queuedSettings=new Set();
let saveQueue=Promise.resolve();
let settingsRevision=0;
const settingGroups={audio:['volume','sound','voice','gatewayProtocol'],display:['backlight','rotate'],light:['light','lightColor','lightBrightness']};
const fields={volume:'音量',backlight:'背光关闭时间',sound:'扬声器',voice:'AI 语音',gatewayProtocol:'AI 网关协议',rotate:'屏幕旋转',light:'RGB 灯',lightColor:'RGB 颜色',lightBrightness:'RGB 亮度'};
const choices={backlight:['10 秒','30 秒','1 分钟','3 分钟','5 分钟','10 分钟','常亮'],sound:['关','开'],voice:['关','开'],gatewayProtocol:['HTTP（HTTPS）','WebSocket（WSS）'],rotate:['0°','180°'],light:['关','开'],lightColor:['红','橙','黄','绿','青','蓝','紫','粉','白']};
for(const [group,keys] of Object.entries(settingGroups)) for(const key of keys){
 const label=fields[key];
 const row=document.createElement('label');row.textContent=label;
 const input=document.createElement(choices[key]?'select':'input');input.id='setting-'+key;
 if(choices[key]) choices[key].forEach((name,i)=>input.add(new Option(name,i)));
 else {input.type='number';input.min=0;input.step=1;}
 const feedback=document.createElement('div');
 feedback.setAttribute('role','status');
 input.disabled=true;
 input.onchange=()=>{
  if(!input.value||!input.checkValidity()){
   input.value=settingValues[key];
   feedback.textContent='请输入有效的设置值';
   return;
  }
  const value=Number(input.value);
  queuedSettings.add(key);
  input.disabled=true;
  feedback.textContent='等待保存…';
  saveQueue=saveQueue.then(async()=>{
   feedback.textContent='保存中…';
   try{
    const {id}=await post('/control',{key,value});
    const deadline=Date.now()+15000;
    for(;;){
     const remaining=deadline-Date.now();
     if(remaining<=0)throw new Error('保存结果暂未确认');
     const result=await request('/control?id='+id,{},async r=>r.ok?r.json():null,Math.min(4000,remaining));
     if(result){
      const {completion}=result;
      if(completion?.id===id){
       if(!completion.ok)throw new Error(completion.error);
       break;
      }
     }
     if(Date.now()>=deadline)throw new Error('保存结果暂未确认');
     await new Promise(resolve=>setTimeout(resolve,150));
    }
    ++settingsRevision;
    settingValues[key]=value;
    feedback.textContent='已保存';
   }catch(e){
    input.value=settingValues[key];
    feedback.textContent=e.message||'保存失败';
   }finally{
    queuedSettings.delete(key);
    input.disabled=false;
   }
  });
 };
 row.append(input);el('settings-'+group).append(row,feedback);
}
const mib=bytes=>(bytes/1048576).toFixed(2)+' MiB';
function memory(total,free){
 return total?mib(total-free)+' / '+mib(total)+'（'+Math.round((total-free)*100/total)+'%）':'—';
}
const statusGroups=[
 ['网络连接',[['Wi-Fi 状态','wifi'],['路由器名称','ssid'],['设备 IP','ip']]],
 ['日期与时间',[['日期','date'],['时间','time'],['RTC','rtc',v=>v?'就绪':'未就绪'],['NTP','ntp',v=>v?'已同步':'未同步']]],
 ['室内温湿度',[['温度','temperatureC',v=>v+' °C'],['湿度','humidityPercent',v=>v+' %']]],
 ['AI 语音',[['语音状态','voiceStatus']]],
 ['系统资源',[['CPU 核心 0','cpu0',v=>v+'%'],['CPU 核心 1','cpu1',v=>v+'%'],['RAM 已用 / 总量','ramTotal',(v,info)=>memory(v,info.ramFree)],['PSRAM 已用 / 总量','psramTotal',(v,info)=>memory(v,info.psramFree)],['Flash 容量','flashBytes',mib],['运行时长','uptime',v=>v+' 秒']]],
 ['诊断信息',[['设置结果','result'],['Wi-Fi 日志','latestLogs.wifi'],['时钟日志','latestLogs.clock'],['SHT41 日志','latestLogs.sht41'],['麦克风日志','latestLogs.microphone']]]
];
const statusRows=[];
for(const [title,fields] of statusGroups){
 const section=document.createElement('section');
 const heading=document.createElement('h2');heading.textContent=title;
 const list=document.createElement('dl');
 for(const [label,key,format] of fields){
  const term=document.createElement('dt');term.textContent=label;
  const value=document.createElement('dd');
  list.append(term,value);statusRows.push({key,format,value});
 }
 section.append(heading,list);el('device').append(section);
}
async function device(){
 const revision=settingsRevision;
 try{
  const {settings,settingLimits,...info}=await request('/control',{},async r=>{if(!r.ok)throw new Error();return r.json();});
  for(const [key,value] of Object.entries(settings||{})){
   const input=el('setting-'+key);
   if(!input||revision!==settingsRevision||queuedSettings.has(key))continue;
   settingValues[key]=value;
   if(input.type==='number')input.max=settingLimits[key];
   input.disabled=!token;
   if(input!==document.activeElement)input.value=value;
  }
  if(page==='status'){
   for(const {key,format,value} of statusRows){
    const data=key.split('.').reduce((obj,part)=>obj?.[part],info);
    value.textContent=data==null||data===''?'—':format?format(data,info):data;
   }
  }
  el('device-error').textContent='';
 }catch(e){el('device-error').textContent='设备状态暂时不可用';}
}
const pages=['wifi','hotspot','settings','status'];
let page='';
function update(){
 if(page==='wifi'||page==='hotspot'||page==='settings')refresh();
 if(page==='settings'||page==='status')device();
}
function navigate(){
 const hash=location.hash.slice(1);
 page=pages.includes(hash)?hash:'';
 el('menu').hidden=Boolean(page);
 for(const name of pages)el('page-'+name).hidden=name!==page;
 window.scrollTo(0,0);
 update();
}
window.addEventListener('hashchange',navigate);
navigate();
setInterval(update,2000);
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
  AccessPoint copy[16]; char status[64]; uint8_t count;
  portENTER_CRITICAL(&lock);
  memcpy(copy, webNetworks, sizeof(copy)); count = webNetworkCount;
  memcpy(status, webMessage, sizeof(status));
  portEXIT_CRITICAL(&lock);
  cJSON *json = cJSON_CreateObject();
  cJSON_AddStringToObject(json, "message", status);
  cJSON_AddStringToObject(json, "token", csrf);
  cJSON_AddStringToObject(json, "address", WifiManager::hotspotAddress());
  cJSON *array = cJSON_AddArrayToObject(json, "networks");
  for (uint8_t i = 0; i < count; ++i) {
    cJSON *item = cJSON_CreateObject(); cJSON_AddStringToObject(item, "ssid", copy[i].ssid);
    cJSON_AddNumberToObject(item, "rssi", copy[i].rssi); cJSON_AddItemToArray(array, item);
  }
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
      if (!key) key = WifiConfig::SETUP_AP_PASSWORD;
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
  char body[384] = {}; size_t used = 0;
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
  httpd_config_t http = HTTPD_DEFAULT_CONFIG(); http.max_uri_handlers = 7; http.stack_size = 6144;
  http.recv_wait_timeout = 3; http.send_wait_timeout = 3; http.lru_purge_enable = true;
  if (httpd_start(&server, &http) != ESP_OK) { stop(); return false; }
  const httpd_uri_t routes[] = {
    {"/", HTTP_GET, rootHandler, nullptr}, {"/state", HTTP_GET, stateHandler, nullptr},
    {"/control", HTTP_GET, controlHandler, nullptr}, {"/control", HTTP_POST, commandHandler, nullptr},
    {"/hotspot", HTTP_POST, commandHandler, nullptr},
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
