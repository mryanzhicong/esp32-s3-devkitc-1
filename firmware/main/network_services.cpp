#include "network_services.h"
#include "wifi_manager.h"
#include "project_config.h"
#include "app_helpers.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

namespace {
WeatherSnapshot weatherSnapshot;
esp_netif_t *stationNetif = nullptr;
volatile bool connected = false;
uint32_t syncCount = 0;
char lastSync[9] = "--:--:--";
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
  if (!trafficReportingReady || !connected) {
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

constexpr time_t kEarliestValidTime = 1735689600;

void timeSynced(struct timeval *received) {
  if (!received || received->tv_sec <= kEarliestValidTime) {
    printf("[Time] Ignoring invalid NTP timestamp: %lld\n",
           received ? static_cast<long long>(received->tv_sec) : -1LL);
    return;
  }
  // The first sync must establish a valid system clock. Later SNTP updates
  // remain in smooth mode, so small corrections do not jump the display.
  if (time(nullptr) <= kEarliestValidTime && settimeofday(received, nullptr) != 0) {
    puts("[Time] Could not initialize system clock from NTP");
    return;
  }
  // After the initial step, adjust subsequent hourly corrections smoothly.
  esp_sntp_set_sync_mode(SNTP_SYNC_MODE_SMOOTH);
  const time_t now = time(nullptr);
  struct tm local{};
  if (!localtime_r(&now, &local)) return;
  char syncedAt[sizeof lastSync];
  if (!strftime(syncedAt, sizeof syncedAt, "%H:%M:%S", &local)) return;
  portENTER_CRITICAL(&dataLock);
  memcpy(lastSync, syncedAt, sizeof lastSync);
  syncCount += 1;
  portEXIT_CRITICAL(&dataLock);
  printf("[Time] UTC+8 sync %s\n", syncedAt);
}

void onWifi(void *, esp_event_base_t base, int32_t id, void *data) {
  WifiManager::onEvent(base, id, data);
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    connected = false;
    const auto *event = static_cast<wifi_event_sta_disconnected_t *>(data);
    printf("[WiFi] Disconnected, reason=%u\n", event ? event->reason : 0);
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    connected = true;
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
    printf("[WiFi] IP acquired\n");
  }
}

struct HttpBody { char *data; size_t size; size_t used; };
esp_err_t onHttp(esp_http_client_event_t *event) {
  if (event->event_id == HTTP_EVENT_ON_DATA && event->user_data) {
    auto *body = static_cast<HttpBody *>(event->user_data);
    if (body->used + event->data_len >= body->size) return ESP_ERR_NO_MEM;
    memcpy(body->data + body->used, event->data, event->data_len);
    body->used += event->data_len;
    body->data[body->used] = 0;
  }
  return ESP_OK;
}
bool fetch(const char *url, HttpBody &body) {
  body.used = 0;
  body.data[0] = 0;
  esp_http_client_config_t cfg{};
  cfg.url = url;
  cfg.timeout_ms = 10000;
  cfg.event_handler = onHttp;
  cfg.user_data = &body;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.buffer_size = 1024;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) return false;
  const esp_err_t err = esp_http_client_perform(client);
  const int code = esp_http_client_get_status_code(client);
  esp_http_client_cleanup(client);
  if (err != ESP_OK || code != 200) {
    printf("[Weather] HTTP %d (%s)\n", code, esp_err_to_name(err));
    return false;
  }
  return body.used != 0;
}
bool number(cJSON *obj, const char *key, double &result) {
  cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
  if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble)) return false;
  result = item->valuedouble;
  return true;
}
bool fetchLocation(IpLocation &out, HttpBody &body) {
  if (!fetch(AppSettings::IP_LOCATION_URL, body)) return false;
  cJSON *root = cJSON_Parse(body.data);
  if (!root) return false;
  double lat = 0, lon = 0;
  cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
  bool ok = cJSON_IsString(status) && strcmp(status->valuestring, "success") == 0 &&
            number(root,"lat",lat) && number(root,"lon",lon) &&
            lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180;
  if (ok) {
    out.valid = true; out.latitude = lat; out.longitude = lon;
    snprintf(out.city,sizeof out.city,"IP LOCATION");
    cJSON *city = cJSON_GetObjectItemCaseSensitive(root,"city");
    if (cJSON_IsString(city) && city->valuestring) {
      bool ascii = true;
      for (const unsigned char *p=(const unsigned char *)city->valuestring;*p;++p)
        if (*p < 32 || *p > 126) ascii = false;
      if (ascii) snprintf(out.city,sizeof out.city,"%.18s",city->valuestring);
    }
  }
  cJSON_Delete(root);
  return ok;
}
bool fetchWeather(const IpLocation &location, WeatherReading &out, HttpBody &body) {
  char url[300];
  snprintf(url,sizeof url,AppSettings::WEATHER_URL_FORMAT,location.latitude,location.longitude);
  if (!fetch(url,body)) return false;
  cJSON *root=cJSON_Parse(body.data);
  if(!root)return false;
  cJSON *current=cJSON_GetObjectItemCaseSensitive(root,"current");
  double t,h,w,c,d;
  bool ok=number(current,"temperature_2m",t) &&
          number(current,"relative_humidity_2m",h) &&
          number(current,"wind_speed_10m",w) &&
          number(current,"weather_code",c) && number(current,"is_day",d) &&
          t>=-100 && t<=70 && h>=0 && h<=100 && w>=0 && w<=500 && c>=0 && c<=99;
  if(ok){
    out.valid=true;out.temperature=t;out.humidity=h;out.wind=w;
    out.code=int(c);out.day=d!=0;out.updatedMillis=uptime_ms();
    out.updatedUtc=static_cast<uint32_t>(time(nullptr));out.restored=false;
  }
  cJSON_Delete(root);
  return ok;
}

// Keep the same NVS blob layout and checksum as the earlier firmware.
struct StoredWeather {
  uint32_t magic, updatedUtc;
  double latitude, longitude;
  float temperature, humidity, wind;
  int32_t code;
  uint8_t day;
  char city[28];
  uint32_t checksum;
};
uint32_t checksum(const StoredWeather &s) {
  uint32_t h=2166136261u;
  const auto *bytes=reinterpret_cast<const uint8_t *>(&s);
  for(size_t i=0;i<offsetof(StoredWeather,checksum);++i)h=(h^bytes[i])*16777619u;
  return h;
}
void restore() {
  nvs_handle_t nvs;
  if(nvs_open("weather",NVS_READONLY,&nvs)!=ESP_OK)return;
  StoredWeather s{};size_t len=sizeof s;
  bool ok=nvs_get_blob(nvs,"latest",&s,&len)==ESP_OK && len==sizeof s;
  nvs_close(nvs);
  if(!ok || s.magic!=0x57435431 || s.checksum!=checksum(s) ||
     s.updatedUtc<=1735689600 || !isfinite(s.latitude) || !isfinite(s.longitude) ||
     s.latitude<-90 || s.latitude>90 || s.longitude<-180 || s.longitude>180 ||
     !isfinite(s.temperature) || !isfinite(s.humidity) || !isfinite(s.wind) ||
     s.humidity<0 || s.humidity>100 || s.code<0 || s.code>99 || s.day>1 ||
     !memchr(s.city,0,sizeof s.city)) return;
  weatherSnapshot.location.valid=true;
  weatherSnapshot.location.latitude=s.latitude;
  weatherSnapshot.location.longitude=s.longitude;
  snprintf(weatherSnapshot.location.city,sizeof weatherSnapshot.location.city,"%s",s.city);
  auto &r=weatherSnapshot.reading;
  r.valid=true;r.temperature=s.temperature;r.humidity=s.humidity;r.wind=s.wind;
  r.code=s.code;r.day=s.day!=0;r.updatedUtc=s.updatedUtc;
  r.updatedMillis=uptime_ms();r.restored=true;
  snprintf(weatherSnapshot.status,sizeof weatherSnapshot.status,"CACHED WEATHER");
  printf("[Weather] Restored cached reading\n");
}
void save(const WeatherSnapshot &value) {
  if(!value.location.valid || !value.reading.valid || value.reading.updatedUtc<=1735689600)return;
  StoredWeather s{};s.magic=0x57435431;s.updatedUtc=value.reading.updatedUtc;
  s.latitude=value.location.latitude;s.longitude=value.location.longitude;
  s.temperature=value.reading.temperature;s.humidity=value.reading.humidity;
  s.wind=value.reading.wind;s.code=value.reading.code;
  s.day=value.reading.day;snprintf(s.city,sizeof s.city,"%s",value.location.city);
  s.checksum=checksum(s);
  nvs_handle_t nvs;
  if(nvs_open("weather",NVS_READWRITE,&nvs)==ESP_OK){
    nvs_set_blob(nvs,"latest",&s,sizeof s);nvs_commit(nvs);nvs_close(nvs);
  }
}
void weatherTask(void *) {
  HttpBody body{};body.size=8192;
  body.data=static_cast<char *>(heap_caps_malloc(body.size,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!body.data)body.data=static_cast<char *>(malloc(body.size));
  uint32_t lastAttempt=0,lastLocation=0;
  for(;;){
    const uint32_t now=uptime_ms();
    WeatherSnapshot next;
    portENTER_CRITICAL(&dataLock);next=weatherSnapshot;portEXIT_CRITICAL(&dataLock);
    bool due=!next.reading.valid || !next.reading.updatedUtc ||
      (time(nullptr)>1735689600 && time(nullptr)-next.reading.updatedUtc>=900);
    if(connected && body.data && due && (lastAttempt==0 || now-lastAttempt>=AppSettings::WEATHER_UPDATE_MS)){
      lastAttempt=now;
      if(!next.location.valid || now-lastLocation>=AppSettings::LOCATION_UPDATE_MS){
        if(fetchLocation(next.location,body))lastLocation=now;
      }
      if(next.location.valid && fetchWeather(next.location,next.reading,body)){
        snprintf(next.status,sizeof next.status,"WEATHER READY");
        save(next);
      }else{
        snprintf(next.status,sizeof next.status,"WEATHER ERROR");
      }
      portENTER_CRITICAL(&dataLock);weatherSnapshot=next;portEXIT_CRITICAL(&dataLock);
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
}

bool NetworkServices::begin() {
  if(esp_netif_init()!=ESP_OK)return false;
  if(esp_event_loop_create_default()!=ESP_OK)return false;
  stationNetif=esp_netif_create_default_wifi_sta();
  if(!stationNetif)return false;
  wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
  if(esp_wifi_init(&init)!=ESP_OK)return false;
  esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,onWifi,nullptr);
  esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,onWifi,nullptr);
  if (esp_event_handler_register(IP_EVENT, IP_EVENT_TX_RX, onTraffic, nullptr) == ESP_OK) {
    trafficReportingReady = esp_netif_tx_rx_event_enable(stationNetif) == ESP_OK;
    if (!trafficReportingReady)
      esp_event_handler_unregister(IP_EVENT, IP_EVENT_TX_RX, onTraffic);
  }
  if (!trafficReportingReady) puts("[WiFi] Traffic statistics unavailable");
  if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || !WifiManager::begin() ||
      esp_wifi_start() != ESP_OK) return false;
  esp_sntp_config_t ntp=ESP_NETIF_SNTP_DEFAULT_CONFIG(AppSettings::NTP_SERVER);
  ntp.smooth_sync=time(nullptr)>kEarliestValidTime;
  ntp.sync_cb=timeSynced;
  esp_netif_sntp_init(&ntp);
  restore();
  xTaskCreate(weatherTask,"weather",8192,nullptr,1,nullptr);
  return true;
}
void NetworkServices::update(uint32_t now) {
  updateTraffic(now);
  WifiManager::update(now);
}
WifiStatus NetworkServices::wifi() {
  WifiStatus result;
  result.connected=connected;
  result.speedAvailable = trafficReportingReady;
  result.bytesPerSecond = result.connected ? trafficBytesPerSecond : 0;
  if(connected){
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
ClockReading NetworkServices::clock() {
  ClockReading result;
  const time_t now=time(nullptr);
  result.valid=now>kEarliestValidTime;
  portENTER_CRITICAL(&dataLock);
  result.ntpSynced=syncCount!=0;
  result.ntpSyncCount=syncCount;
  memcpy(result.lastNtp,lastSync,sizeof result.lastNtp);
  portEXIT_CRITICAL(&dataLock);
  if(result.valid){
    struct tm local{};localtime_r(&now,&local);
    snprintf(result.time,sizeof result.time,"%02d:%02d:%02d",local.tm_hour,local.tm_min,local.tm_sec);
    strftime(result.date,sizeof result.date,"%Y-%m-%d",&local);
    strftime(result.weekday,sizeof result.weekday,"%A",&local);
  }
  return result;
}
WeatherSnapshot NetworkServices::weather() {
  portENTER_CRITICAL(&dataLock);
  WeatherSnapshot copy=weatherSnapshot;
  portEXIT_CRITICAL(&dataLock);
  return copy;
}
