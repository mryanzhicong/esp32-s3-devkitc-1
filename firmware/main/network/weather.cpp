#include "diagnostics/logging.h"
#include "network/weather.h"
#include "core/config.h"
#include "core/helpers.h"
#include "core/task_config.h"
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
#include <time.h>
namespace {
WeatherSnapshot weatherSnapshot;
portMUX_TYPE dataLock = portMUX_INITIALIZER_UNLOCKED;
TaskHandle_t worker = nullptr;
struct HttpBody { char *data; size_t size; size_t used; bool overflow; };
HttpBody body{};
esp_err_t onHttp(esp_http_client_event_t *event) {
  if (event->event_id == HTTP_EVENT_ON_DATA && event->user_data) {
    auto *body = static_cast<HttpBody *>(event->user_data);
    if (event->data_len < 0 || static_cast<size_t>(event->data_len) >= body->size - body->used) {
      body->overflow = true;
      return ESP_ERR_NO_MEM;
    }
    memcpy(body->data + body->used, event->data, event->data_len);
    body->used += event->data_len;
    body->data[body->used] = 0;
  }
  return ESP_OK;
}
bool fetch(const char *url, HttpBody &body) {
  body.used = 0;
  body.overflow = false;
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
    ESP_LOGW(LogTags::Weather, "HTTP %d (%s)", code, esp_err_to_name(err));
    return false;
  }
  return body.used != 0 && !body.overflow;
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
  ESP_LOGI(LogTags::Weather, "Restored cached reading");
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
  uint32_t lastAttempt=0,lastLocation=0;
  for(;;){
    const uint32_t now=uptime_ms();
    WeatherSnapshot next;
    portENTER_CRITICAL(&dataLock);next=weatherSnapshot;portEXIT_CRITICAL(&dataLock);
    bool due=!next.reading.valid || !next.reading.updatedUtc ||
      (time(nullptr)>1735689600 && time(nullptr)-next.reading.updatedUtc>=AppSettings::WEATHER_UPDATE_MS / 1000);
    if(NetworkServices::connected() && body.data && due && (lastAttempt==0 || now-lastAttempt>=AppSettings::WEATHER_UPDATE_MS)){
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

bool WeatherService::begin() {
  if (worker) return true;
  body.size = 8192;
  body.data = static_cast<char *>(heap_caps_malloc(body.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!body.data) body.data = static_cast<char *>(malloc(body.size));
  if (!body.data) return false;
  restore();
  if (xTaskCreate(weatherTask, "weather", TaskConfig::WEATHER_STACK, nullptr,
                  TaskConfig::WEATHER_PRIORITY, &worker) == pdPASS) return true;
  heap_caps_free(body.data); body.data = nullptr;
  return false;
}
WeatherSnapshot WeatherService::snapshot() {
  portENTER_CRITICAL(&dataLock);
  WeatherSnapshot copy=weatherSnapshot;
  portEXIT_CRITICAL(&dataLock);
  return copy;
}
