#include "network/control.h"
#include "audio/microphone.h"
#include "audio/speaker.h"
#include "core/config.h"
#include "core/helpers.h"
#include "devices/ds3231.h"
#include "devices/rgb_light.h"
#include "devices/sht41.h"
#include "diagnostics/device_logs.h"
#include "diagnostics/resources.h"
#include "display/screen.h"
#include "network/network.h"
#include "network/ota.h"
#include "network/wifi.h"
#include "voice/assistant.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

namespace {
using Settings::Key;
struct Request {
  const Settings::Descriptor *option = nullptr;
  uint8_t value = 0;
  uint32_t id = 0;
};
struct Completion { uint32_t id = 0; const char *error = nullptr; };
struct StatusSnapshot {
  WifiStatus wifi;
  ClockReading clock;
  IndoorReading indoor;
  VoiceStatus voice;
  ResourceSnapshot resources;
  Settings::Values settings;
  DeviceLogEntry logs[static_cast<unsigned>(DeviceKind::COUNT)];
};
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
Request pending;
Request gatewayCheck;
bool applying = false;
uint32_t nextId = 0;
constexpr unsigned completionCount = 16;
Completion completions[completionCount];
Completion latestCompletion;
StatusSnapshot snapshot;
bool snapshotReady = false;

const char *apply(Settings::Values &settings, const Request &request) {
  const auto &option = *request.option;
  const auto value = request.value;
  if (option.key == Key::WifiEnabled) {
    if (!WifiManager::setEnabled(value != 0)) return "Wi-Fi 切换失败";
    option.set(settings, value);
    return nullptr;
  }
  const bool voice = option.key == Key::VoiceEnabled;
  const bool rotate = option.key == Key::ScreenRotated;
  const bool brightness = option.key == Key::ScreenBrightness;
  if (voice && !VoiceAssistant::setEnabled(value)) return "语音忙碌或不可用";
  if (rotate && !DisplayDriver::setRotation(value)) return "屏幕旋转失败";
  if (brightness && !DisplayDriver::setBrightness(value)) return "屏幕亮度设置失败";
  const bool light = option.key == Key::LightEnabled || option.key == Key::LightColor ||
                     option.key == Key::LightBrightness;
  const bool lightEnabled = option.key == Key::LightEnabled ? value != 0 : settings.lightEnabled;
  const auto lightColor = option.key == Key::LightColor ? value : settings.lightColor;
  const auto lightBrightness = option.key == Key::LightBrightness ? value : settings.lightBrightness;
  if (light && !RgbLight::set(lightEnabled, lightColor, lightBrightness)) return "RGB 灯更新失败";
  if (!Settings::save(option.key, value)) {
    if (voice) VoiceAssistant::setEnabled(settings.voiceEnabled);
    if (rotate) DisplayDriver::setRotation(settings.screenRotated);
    if (brightness) DisplayDriver::setBrightness(settings.screenBrightness);
    if (light) RgbLight::set(settings.lightEnabled, settings.lightColor, settings.lightBrightness);
    return "写入设备设置失败";
  }
  option.set(settings, value);
  if (option.key == Key::Volume) AudioOutput::setVolume(settings.volume);
  if (option.key == Key::SoundEnabled) AudioOutput::setEnabled(settings.soundEnabled);
  return nullptr;
}
}

void Control::update(Settings::Values &settings) {
  Request request;
  const char *error = nullptr;
  if (gatewayCheck.option) {
    const auto state = VoiceAssistant::protocolState();
    if (state != VoiceAssistant::SwitchState::Pending) {
      request = gatewayCheck;
      gatewayCheck = {};
      const bool verified = state == VoiceAssistant::SwitchState::Ready;
      const bool saved = verified && Settings::save(Key::GatewayProtocol, request.value);
      VoiceAssistant::finishProtocol(saved);
      if (saved) request.option->set(settings, request.value);
      else error = verified ? "写入设备设置失败" : "网关连接或认证验证失败";
    }
  } else {
    portENTER_CRITICAL(&lock);
    request = pending;
    pending = {};
    applying = request.option != nullptr;
    portEXIT_CRITICAL(&lock);
    if (request.option && request.option->key == Key::GatewayProtocol) {
      if (request.value != settings.gatewayProtocol) {
        error = VoiceAssistant::prepareProtocol(request.value);
        if (!error) {
          gatewayCheck = request;
          request = {};
        }
      }
    } else if (request.option) {
      error = apply(settings, request);
    }
  }
  static uint32_t last = 0;
  const uint32_t now = uptime_ms();
  const bool sample = !snapshotReady || now - last >= 1000;
  if (!sample && !request.option) return;
  StatusSnapshot current;
  if (sample) {
    last = now;
    current.wifi = NetworkServices::wifi();
    current.clock = NetworkServices::clock();
    current.indoor = Sensors::reading();
    current.voice = VoiceAssistant::status();
    current.resources = ResourceMonitor::snapshot();
    DeviceLogs::update(current.indoor, current.wifi, current.clock, Microphone::status());
    for (unsigned i = 0; i < static_cast<unsigned>(DeviceKind::COUNT); ++i)
      DeviceLogs::newest(static_cast<DeviceKind>(i), current.logs[i]);
  }
  portENTER_CRITICAL(&lock);
  if (sample) snapshot = current;
  snapshot.settings = settings;
  snapshotReady = true;
  if (request.option) {
    latestCompletion = {request.id, error};
    completions[request.id % completionCount] = latestCompletion;
    applying = false;
  }
  portEXIT_CRITICAL(&lock);
}

esp_err_t Control::state(httpd_req_t *req) {
  StatusSnapshot current;
  Completion recent, requested;
  char query[32], idText[11];
  uint32_t id = 0;
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
      httpd_query_key_value(query, "id", idText, sizeof(idText)) == ESP_OK)
    id = strtoul(idText, nullptr, 10);
  portENTER_CRITICAL(&lock);
  current = snapshot;
  recent = latestCompletion;
  if (id) requested = completions[id % completionCount];
  portEXIT_CRITICAL(&lock);
  const auto &[wifi, clock, indoor, voice, resources, settings, logEntries] = current;
  cJSON *root = cJSON_CreateObject();
  if (root) {
    cJSON_AddStringToObject(root, "result", recent.id ? (recent.error ? recent.error : "已保存") : "");
    if (id && requested.id == id) {
      auto *completion = cJSON_AddObjectToObject(root, "completion");
      cJSON_AddNumberToObject(completion, "id", requested.id);
      cJSON_AddBoolToObject(completion, "ok", !requested.error);
      if (requested.error) cJSON_AddStringToObject(completion, "error", requested.error);
    }
    cJSON_AddStringToObject(root, "time", clock.time);
    cJSON_AddStringToObject(root, "date", clock.date);
    cJSON_AddStringToObject(root, "wifi", wifi.message);
    cJSON_AddStringToObject(root, "ssid", wifi.ssid);
    cJSON_AddStringToObject(root, "ip", wifi.ip);
    cJSON_AddNumberToObject(root, "rssi", wifi.rssi);
    cJSON_AddNumberToObject(root, "signalBars", wifi.signalBars);
    cJSON_AddBoolToObject(root, "rtc", clock.rtcReady);
    cJSON_AddNumberToObject(root, "rtcAddress", Ds3231::ADDRESS);
    cJSON_AddStringToObject(root, "rtcLastSync", clock.lastRtc);
    cJSON_AddBoolToObject(root, "ntp", clock.ntpSynced);
    cJSON_AddStringToObject(root, "ntpSource", AppSettings::NTP_SERVER);
    cJSON_AddStringToObject(root, "ntpLastSync", clock.lastNtp);
    cJSON_AddStringToObject(root, "voiceStatus", voice.message);
    const auto firmware = OtaUpdater::status();
    cJSON_AddStringToObject(root, "version", firmware.version);
    cJSON_AddStringToObject(root, "project", firmware.project);
    cJSON_AddStringToObject(root, "partition", firmware.partition);
    cJSON_AddBoolToObject(root, "otaPending", firmware.pendingVerify);
    if (auto *ota = cJSON_AddObjectToObject(root, "ota")) {
      cJSON_AddBoolToObject(ota, "configured", firmware.configured);
      cJSON_AddStringToObject(ota, "stage", firmware.stage);
      cJSON_AddNumberToObject(ota, "progress", firmware.progress);
      cJSON_AddStringToObject(ota, "candidate", firmware.candidate);
      cJSON_AddStringToObject(ota, "badVersion", firmware.badVersion);
      cJSON_AddStringToObject(ota, "lastCheck", firmware.lastCheck);
      cJSON_AddStringToObject(ota, "result", firmware.result);
      cJSON_AddBoolToObject(ota, "busy", firmware.busy);
      OtaReleaseNotes release;
      if (OtaUpdater::candidateNotes(firmware.candidate, release) && release.text[0]) {
        cJSON_AddStringToObject(ota, "candidateNotes", release.text);
        cJSON_AddStringToObject(ota, "candidateDate", release.date);
      }
      switch (OtaUpdater::installedNotes(release)) {
        case OtaNotesState::Loading:
          cJSON_AddStringToObject(ota, "notesState", "loading");
          break;
        case OtaNotesState::Ready:
          cJSON_AddStringToObject(ota, "notesState", "ready");
          cJSON_AddStringToObject(ota, "installedNotes", release.text);
          cJSON_AddStringToObject(ota, "installedDate", release.date);
          break;
        case OtaNotesState::Missing:
          cJSON_AddStringToObject(ota, "notesState", "missing");
          break;
        case OtaNotesState::Failed:
          cJSON_AddStringToObject(ota, "notesState", "failed");
          break;
        case OtaNotesState::Idle:
          break;
      }
    }
    if (indoor.valid) {
      cJSON_AddNumberToObject(root, "temperatureC", indoor.temperature);
      cJSON_AddNumberToObject(root, "humidityPercent", indoor.humidity);
      char humidity[12];
      snprintf(humidity, sizeof humidity, "%.1f", indoor.humidity);
      cJSON_AddStringToObject(root, "humidityText", humidity);
    }
    if (resources.cpuValid) {
      cJSON_AddNumberToObject(root, "cpu0", resources.cpuPercent[0]);
      cJSON_AddNumberToObject(root, "cpu1", resources.cpuPercent[1]);
    }
    cJSON_AddNumberToObject(root, "ramTotal", resources.ramTotal);
    cJSON_AddNumberToObject(root, "psramTotal", resources.psramTotal);
    cJSON_AddNumberToObject(root, "ramFree", resources.ramFree);
    cJSON_AddNumberToObject(root, "psramFree", resources.psramFree);
    cJSON_AddNumberToObject(root, "flashBytes", resources.flashBytes);
    auto *partitions = cJSON_AddArrayToObject(root, "partitions");
    for (uint8_t i = 0; i < resources.partitionCount; ++i) {
      auto *item = cJSON_CreateObject();
      cJSON_AddStringToObject(item, "label", resources.partitions[i].label);
      cJSON_AddStringToObject(item, "type", resources.partitions[i].type);
      cJSON_AddNumberToObject(item, "offset", resources.partitions[i].offset);
      if (resources.partitions[i].usageKnown)
        cJSON_AddNumberToObject(item, "used", resources.partitions[i].used);
      else
        cJSON_AddNullToObject(item, "used");
      cJSON_AddNumberToObject(item, "total", resources.partitions[i].total);
      cJSON_AddItemToArray(partitions, item);
    }
    cJSON_AddNumberToObject(root, "uptime", resources.uptimeSeconds);
    auto *prefs = cJSON_AddObjectToObject(root, "settings");
    auto *limits = cJSON_AddObjectToObject(root, "settingLimits");
    for (const auto &o : Settings::descriptors()) {
      cJSON_AddNumberToObject(prefs, o.name, o.get(settings));
      cJSON_AddNumberToObject(limits, o.name, o.maximum);
    }
    auto *logs = cJSON_AddObjectToObject(root, "latestLogs");
    const char *names[] = {"wifi", "clock", "sht41", "microphone"};
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i) {
      if (logEntries[i].message[0])
        cJSON_AddStringToObject(logs, names[i], logEntries[i].message);
    }
  }
  char *body = root ? cJSON_PrintUnformatted(root) : nullptr;
  cJSON_Delete(root);
  if (!body) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  const auto status = httpd_resp_sendstr(req, body);
  cJSON_free(body);
  return status;
}

esp_err_t Control::command(httpd_req_t *req, const char *body) {
  cJSON *json = cJSON_Parse(body);
  const auto *action = cJSON_GetObjectItemCaseSensitive(json, "action");
  if (cJSON_IsString(action)) {
    char name[16] = {};
    snprintf(name, sizeof name, "%s", action->valuestring);
    cJSON_Delete(json);
    bool accepted = false;
    if (!strcmp(name, "otaCheck"))
      accepted = OtaUpdater::checkNow();
    else if (!strcmp(name, "otaInstall"))
      accepted = OtaUpdater::installNow();
    else if (!strcmp(name, "otaNotes"))
      accepted = OtaUpdater::loadReleaseNotes();
    else
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "未知操作");
    if (!accepted) {
      httpd_resp_set_status(req, "409 Conflict");
      return httpd_resp_sendstr(req, "设备忙碌、未联网或未配置下载账号");
    }
    char response[48];
    snprintf(response, sizeof response, "{\"action\":\"%s\",\"ok\":true}", name);
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, response);
  }
  const auto *key = cJSON_GetObjectItemCaseSensitive(json, "key");
  const auto *value = cJSON_GetObjectItemCaseSensitive(json, "value");
  const Settings::Descriptor *option = nullptr;
  if (cJSON_IsString(key))
    for (const auto &item : Settings::descriptors())
      if (!strcmp(item.name, key->valuestring)) { option = &item; break; }
  const bool valid = option && cJSON_IsNumber(value) && value->valuedouble == value->valueint &&
                     value->valueint >= 0 && value->valueint <= option->maximum;
  const uint8_t setting = valid ? value->valueint : 0;
  cJSON_Delete(json);
  if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "设置值无效");
  uint32_t id = 0;
  portENTER_CRITICAL(&lock);
  if (!pending.option && !applying) {
    if (++nextId == 0) ++nextId;
    id = nextId;
    pending = {option, setting, id};
  }
  portEXIT_CRITICAL(&lock);
  if (!id) {
    httpd_resp_set_status(req, "409 Conflict");
    return httpd_resp_sendstr(req, "设备正在处理上一项设置");
  }
  char response[24];
  snprintf(response, sizeof(response), "{\"id\":%lu}", static_cast<unsigned long>(id));
  httpd_resp_set_status(req, "202 Accepted");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_sendstr(req, response);
}
