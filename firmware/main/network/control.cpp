#include "network/control.h"
#include "audio/microphone.h"
#include "audio/speaker.h"
#include "core/config.h"
#include "core/helpers.h"
#include "devices/ds3231.h"
#include "devices/rgb_light.h"
#include "devices/sensor_calibration.h"
#include "devices/sht41.h"
#include "diagnostics/device_logs.h"
#include "diagnostics/resources.h"
#include "display/screen.h"
#include "network/network.h"
#include "network/dns_config.h"
#include "network/ota.h"
#include "network/wifi.h"
#include "voice/assistant.h"
#include "voice/gateway_config.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

namespace {
extern const char installedReleaseNotes[] asm("_binary_installed_release_notes_json_start");

using Settings::Key;
struct Request {
  const Settings::Descriptor *option = nullptr;
  uint8_t value = 0;
  uint32_t id = 0;
};
struct Completion {
  uint32_t id = 0;
  const char *error = nullptr;
  const char *notice = nullptr;
};
struct StatusSnapshot {
  WifiStatus wifi;
  ClockReading clock;
  IndoorReading indoor;
  VoiceStatus voice;
  ResourceSnapshot resources;
  Settings::Values settings;
  DeviceLogEntry logs[static_cast<unsigned>(DeviceKind::COUNT)];
  int16_t calTemperature = 0;
  int16_t calHumidity = 0;
};
struct GatewayRequest {
  bool pending = false;
  uint32_t id = 0;
  char http[256] = {};
  char ws[256] = {};
  char token[257] = {};
};
struct OtaRequest {
  bool pending = false;
  uint32_t id = 0;
  char url[192] = {};
  char user[64] = {};
  char password[64] = {};
};
struct ClearRequest {
  bool pending = false;
  uint32_t id = 0;
};
struct CalibrationRequest {
  bool pending = false;
  uint32_t id = 0;
  int16_t temperature = 0;
  int16_t humidity = 0;
};
struct DnsRequest {
  bool pending = false;
  uint32_t id = 0;
  bool enabled = false;
  char primary[16] = {};
  char secondary[16] = {};
};

portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
Request pending;
Request gatewayCheck;
GatewayRequest gatewayPending;
OtaRequest otaPending;
ClearRequest gatewayClearPending;
ClearRequest otaClearPending;
DnsRequest dnsPending;
CalibrationRequest calibrationPending;
bool applying = false;
uint32_t nextId = 0;

// Callers hold the lock.
bool requestBusy() {
  return pending.option || applying || gatewayCheck.option || gatewayPending.pending ||
         otaPending.pending || gatewayClearPending.pending || otaClearPending.pending ||
         dnsPending.pending || calibrationPending.pending;
}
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

bool validGatewayUrl(const char *value, const char *prefix) {
  if (!value) return false;
  if (!*value) return true;  // empty clears to the compile-time fallback
  const size_t length = strlen(value);
  if (length >= 256) return false;
  if (strncmp(value, prefix, strlen(prefix)) != 0) return false;
  if (!value[strlen(prefix)]) return false;
  // Quotes and backslashes would be escaped by JSON and can push the request
  // past the 1 KiB body limit even within the field length limits.
  for (size_t i = 0; i < length; ++i)
    if (static_cast<unsigned char>(value[i]) < 32 || value[i] == '"' || value[i] == '\\')
      return false;
  return true;
}

bool validGatewayToken(const char *value) {
  if (!value) return false;
  const size_t length = strlen(value);
  if (!length) return true;  // empty keeps the current token
  if (length > 256) return false;
  for (size_t i = 0; i < length; ++i)
    if (value[i] < 32 || value[i] > 126 || value[i] == '"' || value[i] == '\\') return false;
  return true;
}

bool validDnsAddress(const char *value, bool allowEmpty) {
  if (!value || !value[0]) return allowEmpty;
  if (strlen(value) >= 16) return false;
  in_addr parsed{};
  return inet_pton(AF_INET, value, &parsed) == 1 && parsed.s_addr != 0;
}

bool validOtaUrl(const char *value) {
  if (!value || !*value) return false;
  const size_t length = strlen(value);
  if (length > 191) return false;
  if (strncmp(value, "https://", 8) != 0 || !value[8]) return false;
  if (strpbrk(value, "\r\n")) return false;
  return true;
}

bool validOtaCredential(const char *value) {
  if (!value) return false;
  const size_t length = strlen(value);
  if (length < 1 || length > 63) return false;
  for (size_t i = 0; i < length; ++i)
    if (value[i] < 32 || value[i] > 126) return false;
  return true;
}

esp_err_t saveGatewayAction(httpd_req_t *req, cJSON *json) {
  const auto *http = cJSON_GetObjectItemCaseSensitive(json, "http");
  const auto *ws = cJSON_GetObjectItemCaseSensitive(json, "ws");
  const auto *token = cJSON_GetObjectItemCaseSensitive(json, "token");
  const char *httpText = cJSON_IsString(http) ? http->valuestring : "";
  const char *wsText = cJSON_IsString(ws) ? ws->valuestring : "";
  const char *tokenText = cJSON_IsString(token) ? token->valuestring : "";
  const char *error = nullptr;
  if (!validGatewayUrl(httpText, "https://")) error = "HTTPS 地址必须以 https:// 开头且不超过 255 字节";
  else if (!validGatewayUrl(wsText, "wss://")) error = "WSS 地址必须以 wss:// 开头且不超过 255 字节";
  else if (!validGatewayToken(tokenText)) error = "Token 需为不超过 256 字节的可打印 ASCII 字符";
  if (error) {
    cJSON_Delete(json);
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, error);
  }
  uint32_t id = 0;
  portENTER_CRITICAL(&lock);
  if (!requestBusy()) {
    if (++nextId == 0) ++nextId;
    id = nextId;
    gatewayPending.pending = true;
    gatewayPending.id = id;
    snprintf(gatewayPending.http, sizeof gatewayPending.http, "%s", httpText);
    snprintf(gatewayPending.ws, sizeof gatewayPending.ws, "%s", wsText);
    snprintf(gatewayPending.token, sizeof gatewayPending.token, "%s", tokenText);
  }
  portEXIT_CRITICAL(&lock);
  cJSON_Delete(json);
  if (!id) {
    httpd_resp_set_status(req, "409 Conflict");
    return httpd_resp_sendstr(req, "设备正在处理上一项设置");
  }
  char response[24];
  snprintf(response, sizeof response, "{\"id\":%lu}", static_cast<unsigned long>(id));
  httpd_resp_set_status(req, "202 Accepted");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_sendstr(req, response);
}

esp_err_t saveOtaAction(httpd_req_t *req, cJSON *json) {
  const auto *url = cJSON_GetObjectItemCaseSensitive(json, "url");
  const auto *user = cJSON_GetObjectItemCaseSensitive(json, "user");
  const auto *password = cJSON_GetObjectItemCaseSensitive(json, "password");
  const char *urlText = cJSON_IsString(url) ? url->valuestring : "";
  const char *userText = cJSON_IsString(user) ? user->valuestring : "";
  const char *passwordText = cJSON_IsString(password) ? password->valuestring : "";
  const char *error = nullptr;
  if (!validOtaUrl(urlText)) error = "OTA 地址必须以 https:// 开头且不超过 191 字节";
  else if ((userText[0] != 0) != (passwordText[0] != 0)) error = "账号与密码需同时填写或同时留空";
  else if (userText[0] && (!validOtaCredential(userText) || !validOtaCredential(passwordText)))
    error = "账号和密码需为 1–63 个可打印 ASCII 字符";
  if (error) {
    cJSON_Delete(json);
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, error);
  }
  uint32_t id = 0;
  portENTER_CRITICAL(&lock);
  if (!requestBusy()) {
    if (++nextId == 0) ++nextId;
    id = nextId;
    otaPending.pending = true;
    otaPending.id = id;
    snprintf(otaPending.url, sizeof otaPending.url, "%s", urlText);
    snprintf(otaPending.user, sizeof otaPending.user, "%s", userText);
    snprintf(otaPending.password, sizeof otaPending.password, "%s", passwordText);
  }
  portEXIT_CRITICAL(&lock);
  cJSON_Delete(json);
  if (!id) {
    httpd_resp_set_status(req, "409 Conflict");
    return httpd_resp_sendstr(req, "设备正在处理上一项设置");
  }
  char response[24];
  snprintf(response, sizeof response, "{\"id\":%lu}", static_cast<unsigned long>(id));
  httpd_resp_set_status(req, "202 Accepted");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_sendstr(req, response);
}

esp_err_t clearAction(httpd_req_t *req, const char *name) {
  uint32_t id = 0;
  portENTER_CRITICAL(&lock);
  if (!requestBusy()) {
    if (++nextId == 0) ++nextId;
    id = nextId;
    ClearRequest &target = !strcmp(name, "clearGateway") ? gatewayClearPending : otaClearPending;
    target.pending = true;
    target.id = id;
  }
  portEXIT_CRITICAL(&lock);
  if (!id) {
    httpd_resp_set_status(req, "409 Conflict");
    return httpd_resp_sendstr(req, "设备正在处理上一项设置");
  }
  char response[24];
  snprintf(response, sizeof response, "{\"id\":%lu}", static_cast<unsigned long>(id));
  httpd_resp_set_status(req, "202 Accepted");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_sendstr(req, response);
}

esp_err_t saveDnsAction(httpd_req_t *req, cJSON *json) {
  const auto *enabled = cJSON_GetObjectItemCaseSensitive(json, "enabled");
  const auto *primary = cJSON_GetObjectItemCaseSensitive(json, "primary");
  const auto *secondary = cJSON_GetObjectItemCaseSensitive(json, "secondary");
  const bool enabledValid = cJSON_IsBool(enabled) || cJSON_IsNumber(enabled);
  const bool enabledValue = cJSON_IsBool(enabled)
                                ? cJSON_IsTrue(enabled)
                                : (cJSON_IsNumber(enabled) && enabled->valueint != 0);
  const char *primaryText = cJSON_IsString(primary) ? primary->valuestring : "";
  const char *secondaryText = cJSON_IsString(secondary) ? secondary->valuestring : "";
  const char *error = nullptr;
  if (!enabledValid) error = "DNS 开关值无效";
  else if (!validDnsAddress(primaryText, !enabledValue))
    error = enabledValue ? "启用自定义 DNS 时需填写有效的首选 DNS"
                         : "首选 DNS 需为空或有效的 IPv4 地址";
  else if (!validDnsAddress(secondaryText, true)) error = "备用 DNS 需为空或有效的 IPv4 地址";
  if (error) {
    cJSON_Delete(json);
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, error);
  }
  uint32_t id = 0;
  portENTER_CRITICAL(&lock);
  if (!requestBusy()) {
    if (++nextId == 0) ++nextId;
    id = nextId;
    dnsPending.pending = true;
    dnsPending.id = id;
    dnsPending.enabled = enabledValue;
    snprintf(dnsPending.primary, sizeof dnsPending.primary, "%s", primaryText);
    snprintf(dnsPending.secondary, sizeof dnsPending.secondary, "%s", secondaryText);
  }
  portEXIT_CRITICAL(&lock);
  cJSON_Delete(json);
  if (!id) {
    httpd_resp_set_status(req, "409 Conflict");
    return httpd_resp_sendstr(req, "设备正在处理上一项设置");
  }
  char response[24];
  snprintf(response, sizeof response, "{\"id\":%lu}", static_cast<unsigned long>(id));
  httpd_resp_set_status(req, "202 Accepted");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_sendstr(req, response);
}

esp_err_t saveCalibrationAction(httpd_req_t *req, cJSON *json) {
  const auto *temperature = cJSON_GetObjectItemCaseSensitive(json, "temperature");
  const auto *humidity = cJSON_GetObjectItemCaseSensitive(json, "humidity");
  const bool valid =
      cJSON_IsNumber(temperature) && cJSON_IsNumber(humidity) &&
      temperature->valuedouble == temperature->valueint &&
      humidity->valuedouble == humidity->valueint &&
      temperature->valueint >= SensorCalibration::TEMPERATURE_MIN &&
      temperature->valueint <= SensorCalibration::TEMPERATURE_MAX &&
      humidity->valueint >= SensorCalibration::HUMIDITY_MIN &&
      humidity->valueint <= SensorCalibration::HUMIDITY_MAX;
  if (!valid) {
    cJSON_Delete(json);
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "温湿度补偿值无效");
  }
  uint32_t id = 0;
  portENTER_CRITICAL(&lock);
  if (!requestBusy()) {
    if (++nextId == 0) ++nextId;
    id = nextId;
    calibrationPending.pending = true;
    calibrationPending.id = id;
    calibrationPending.temperature = static_cast<int16_t>(temperature->valueint);
    calibrationPending.humidity = static_cast<int16_t>(humidity->valueint);
  }
  portEXIT_CRITICAL(&lock);
  cJSON_Delete(json);
  if (!id) {
    httpd_resp_set_status(req, "409 Conflict");
    return httpd_resp_sendstr(req, "设备正在处理上一项设置");
  }
  char response[24];
  snprintf(response, sizeof response, "{\"id\":%lu}", static_cast<unsigned long>(id));
  httpd_resp_set_status(req, "202 Accepted");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_sendstr(req, response);
}
}

void Control::update(Settings::Values &settings) {
  uint32_t completedId = 0;
  const char *error = nullptr;
  const char *notice = nullptr;
  if (gatewayCheck.option) {
    const auto state = VoiceAssistant::protocolState();
    if (state != VoiceAssistant::SwitchState::Pending) {
      Request request = gatewayCheck;
      gatewayCheck = {};
      const bool verified = state == VoiceAssistant::SwitchState::Ready;
      const bool saved = verified && Settings::save(Key::GatewayProtocol, request.value);
      VoiceAssistant::finishProtocol(saved);
      if (saved) request.option->set(settings, request.value);
      else error = verified ? "写入设备设置失败" : "网关连接或认证验证失败";
      completedId = request.id;
    }
  } else {
    Request request;
    GatewayRequest gateway;
    OtaRequest ota;
    ClearRequest gatewayClear, otaClear;
    DnsRequest dns;
    CalibrationRequest calibration;
    bool haveSetting = false, haveGateway = false, haveOta = false;
    bool haveGatewayClear = false, haveOtaClear = false, haveDns = false, haveCalibration = false;
    portENTER_CRITICAL(&lock);
    if (pending.option) {
      request = pending;
      pending = {};
      haveSetting = true;
    } else if (gatewayPending.pending) {
      gateway = gatewayPending;
      gatewayPending = {};
      haveGateway = true;
    } else if (otaPending.pending) {
      ota = otaPending;
      otaPending = {};
      haveOta = true;
    } else if (gatewayClearPending.pending) {
      gatewayClear = gatewayClearPending;
      gatewayClearPending = {};
      haveGatewayClear = true;
    } else if (otaClearPending.pending) {
      otaClear = otaClearPending;
      otaClearPending = {};
      haveOtaClear = true;
    } else if (dnsPending.pending) {
      dns = dnsPending;
      dnsPending = {};
      haveDns = true;
    } else if (calibrationPending.pending) {
      calibration = calibrationPending;
      calibrationPending = {};
      haveCalibration = true;
    }
    applying = haveSetting || haveGateway || haveOta || haveGatewayClear || haveOtaClear || haveDns ||
               haveCalibration;
    portEXIT_CRITICAL(&lock);

    if (haveSetting) {
      const bool switchProtocol = request.option->key == Key::GatewayProtocol &&
                                  request.value != settings.gatewayProtocol;
      if (switchProtocol) {
        error = VoiceAssistant::prepareProtocol(request.value);
        if (!error) gatewayCheck = request;
        else completedId = request.id;
      } else {
        if (request.option->key != Key::GatewayProtocol) error = apply(settings, request);
        completedId = request.id;
      }
    } else if (haveGateway) {
      error = VoiceAssistant::applyGateway(gateway.http, gateway.ws, gateway.token);
      completedId = gateway.id;
    } else if (haveOta) {
      if (OtaUpdater::busy()) error = "固件更新进行中，请稍后再保存";
      else error = OtaUpdater::saveConfig(ota.url, ota.user, ota.password) ? nullptr
                                                                          : "写入 OTA 配置失败";
      completedId = ota.id;
    } else if (haveGatewayClear) {
      error = VoiceAssistant::clearGateway();
      completedId = gatewayClear.id;
    } else if (haveOtaClear) {
      if (OtaUpdater::busy()) error = "固件更新进行中，请稍后再清除";
      else error = OtaUpdater::clearCredentials() ? nullptr : "清除下载账号失败";
      completedId = otaClear.id;
    } else if (haveDns) {
      if (!DnsConfig::save(dns.enabled, dns.primary, dns.secondary)) {
        error = "写入 DNS 配置失败";
      } else {
        const auto applied = NetworkServices::applyDnsSettings();
        if (applied == NetworkServices::DnsApplyResult::Failed)
          error = "DNS 已保存，但应用失败，请重连 Wi-Fi";
        else if (applied == NetworkServices::DnsApplyResult::Pending)
          notice = "DNS 已保存，下次连接 Wi-Fi 后生效";
        else
          notice = "DNS 已应用";
      }
      completedId = dns.id;
    } else if (haveCalibration) {
      if (!SensorCalibration::save(calibration.temperature, calibration.humidity))
        error = "写入温湿度补偿失败";
      completedId = calibration.id;
    }
  }
  static uint32_t last = 0;
  const uint32_t now = uptime_ms();
  const bool sample = !snapshotReady || now - last >= 1000;
  if (!sample && !completedId) return;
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
  const int16_t calTemperature = SensorCalibration::temperatureTenths();
  const int16_t calHumidity = SensorCalibration::humidityTenths();
  portENTER_CRITICAL(&lock);
  if (sample) snapshot = current;
  snapshot.settings = settings;
  snapshot.calTemperature = calTemperature;
  snapshot.calHumidity = calHumidity;
  snapshotReady = true;
  if (completedId) {
    latestCompletion = {completedId, error, notice};
    completions[completedId % completionCount] = latestCompletion;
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
  const auto &[wifi, clock, indoor, voice, resources, settings, logEntries, calTemperature,
               calHumidity] = current;
  cJSON *root = cJSON_CreateObject();
  if (root) {
    cJSON_AddStringToObject(root, "result", recent.id ? (recent.error ? recent.error : "已保存") : "");
    if (id && requested.id == id) {
      auto *completion = cJSON_AddObjectToObject(root, "completion");
      cJSON_AddNumberToObject(completion, "id", requested.id);
      cJSON_AddBoolToObject(completion, "ok", !requested.error);
      if (requested.error) cJSON_AddStringToObject(completion, "error", requested.error);
      if (requested.notice) cJSON_AddStringToObject(completion, "notice", requested.notice);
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
    cJSON_AddStringToObject(root, "gatewayHttp", GatewayConfig::httpUrl());
    cJSON_AddStringToObject(root, "gatewayWs", GatewayConfig::wsUrl());
    cJSON_AddBoolToObject(root, "gatewayTokenSet", GatewayConfig::tokenSet());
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
      cJSON_AddStringToObject(ota, "url", firmware.url);
      cJSON_AddBoolToObject(ota, "userSet", firmware.userSet);
      cJSON_AddBoolToObject(ota, "passwordSet", firmware.passwordSet);
      OtaReleaseNotes release;
      if (OtaUpdater::candidateNotes(firmware.candidate, release) && release.text[0]) {
        cJSON_AddStringToObject(ota, "candidateNotes", release.text);
        cJSON_AddStringToObject(ota, "candidateDate", release.date);
      }
    }
    if (indoor.valid) {
      cJSON_AddNumberToObject(root, "temperatureC", indoor.temperature);
      cJSON_AddNumberToObject(root, "humidityPercent", indoor.humidity);
      char humidity[12];
      snprintf(humidity, sizeof humidity, "%.1f", indoor.humidity);
      cJSON_AddStringToObject(root, "humidityText", humidity);
    }
    cJSON_AddNumberToObject(root, "calTempTenths", calTemperature);
    cJSON_AddNumberToObject(root, "calHumidityTenths", calHumidity);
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
    // Copy the name out before cJSON_Delete: the JSON tree and its strings are
    // freed below, and the response is written after the delete.
    char name[16] = {};
    snprintf(name, sizeof name, "%s", action->valuestring);
    if (!strcmp(name, "otaNotes")) {
      cJSON_Delete(json);
      httpd_resp_set_type(req, "application/json");
      httpd_resp_set_hdr(req, "Cache-Control", "no-store");
      return httpd_resp_sendstr(req, installedReleaseNotes);
    }
    if (!strcmp(name, "otaCheck") || !strcmp(name, "otaInstall")) {
      const bool accepted = !strcmp(name, "otaCheck")
                                ? OtaUpdater::checkNow()
                                : OtaUpdater::installNow();
      cJSON_Delete(json);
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
    if (!strcmp(name, "clearGateway") || !strcmp(name, "clearOta")) {
      cJSON_Delete(json);
      return clearAction(req, name);
    }
    if (!strcmp(name, "saveDns")) return saveDnsAction(req, json);
    if (!strcmp(name, "saveCalibration")) return saveCalibrationAction(req, json);
    if (!strcmp(name, "saveGateway")) return saveGatewayAction(req, json);
    if (!strcmp(name, "saveOta")) return saveOtaAction(req, json);
    cJSON_Delete(json);
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "未知操作");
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
  if (!requestBusy()) {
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
