#include "audio/microphone.h"
#include "voice/assistant.h"
#include "voice/captions.h"
#include "diagnostics/logging.h"
#include "voice/http_transport.h"
#include "voice/ws_transport.h"
#include "esp_wifi.h"
#include "esp_http_client.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "core/helpers.h"
#include "voice/gateway_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <atomic>
#include <stdio.h>
#include <string.h>
#include "core/config.h"


namespace {
enum class Mode { Http, WebSocket };
Mode mode = Mode::WebSocket;
bool voiceEnabled = false;
bool transportReady = false;
bool networkConnected = false;
char session[64] = "esp32-voice";

Mode modeFor(uint8_t protocol) { return protocol == 0 ? Mode::Http : Mode::WebSocket; }
const char *urlFor(Mode selected) {
  return selected == Mode::Http ? GatewayConfig::httpUrl() : GatewayConfig::wsUrl();
}
const char *configState(Mode selected) {
  const char *url = urlFor(selected);
  const char *token = GatewayConfig::token();
  if (!*url || !*token) return "incomplete";
  const char *prefix = selected == Mode::Http ? "https://" : "wss://";
  if (strncmp(url, prefix, strlen(prefix)) || !url[strlen(prefix)] ||
      strpbrk(url, "\r\n") || strpbrk(token, "\r\n") ||
      (selected == Mode::WebSocket && !VoiceWs::configFits(url, token))) return "invalid";
  return "complete";
}
bool beginTransport(Mode selected) {
  if (strcmp(configState(selected), "complete")) return false;
  const char *url = urlFor(selected);
  const char *token = GatewayConfig::token();
  return selected == Mode::WebSocket
      ? VoiceWs::begin(url, token, session, networkConnected)
      : VoiceHttp::begin(url, token, session);
}
void endTransport() {
  if (!transportReady) return;
  Microphone::stopCapture();
  Microphone::setPcmSink(nullptr, nullptr);
  if (mode == Mode::WebSocket) VoiceWs::end();
  else VoiceHttp::end();
  transportReady = false;
}
void attachMicrophone() {
  if (mode == Mode::WebSocket) VoiceWs::attachMicrophone();
  else VoiceHttp::attachMicrophone();
}

Mode candidate = Mode::WebSocket;
bool switching = false;
uint32_t switchStarted = 0;
using VoiceAssistant::SwitchState;
std::atomic<SwitchState> httpProbe{SwitchState::Pending};

void probeHttp(void *) {
  esp_http_client_config_t config{};
  config.url = urlFor(Mode::Http);
  config.method = HTTP_METHOD_POST;
  config.timeout_ms = 3000;
  config.disable_auto_redirect = true;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  auto client = esp_http_client_init(&config);
  bool ok = false;
  if (client) {
    // The gateway authenticates first, then rejects this empty WAV before invoking providers.
    esp_http_client_set_header(client, "X-Device-Token", GatewayConfig::token());
    esp_http_client_set_header(client, "X-Session-Id", session);
    esp_http_client_set_header(client, "Content-Type", "audio/wav");
    if (esp_http_client_open(client, 0) == ESP_OK) {
      esp_http_client_fetch_headers(client);
      if (esp_http_client_get_status_code(client) == 422) {
        char body[128]{};
        const int length = esp_http_client_read_response(client, body, sizeof(body) - 1);
        if (length > 0 && esp_http_client_is_complete_data_received(client)) {
          auto *json = cJSON_Parse(body);
          const auto *detail = cJSON_GetObjectItemCaseSensitive(json, "detail");
          ok = cJSON_IsString(detail) && !strcmp(detail->valuestring, "Invalid WAV file");
          cJSON_Delete(json);
        }
      }
      esp_http_client_close(client);
    }
    esp_http_client_cleanup(client);
  }
  httpProbe.store(ok ? SwitchState::Ready : SwitchState::Failed);
  vTaskDelete(nullptr);
}

}

VoiceAssistant::ConfigurationInfo VoiceAssistant::configuration() {
  return {mode == Mode::WebSocket ? "ws" : "http", configState(mode)};
}
bool VoiceAssistant::begin(bool enabled, uint8_t protocol) {
  VoiceCaptions::begin();
  mode = modeFor(protocol);
  uint8_t mac[6] = {};
  if (esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK)
    snprintf(session, sizeof session, "esp32-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  voiceEnabled = enabled;
  if (enabled) transportReady = beginTransport(mode);
  if (transportReady) attachMicrophone();
  return !strcmp(configState(mode), "complete") && (!enabled || transportReady);
}
bool VoiceAssistant::setEnabled(bool enabled) {
  if (!enabled) {
    if (busy()) return false;
    endTransport();
    voiceEnabled = false;
    return true;
  }
  if (!transportReady) transportReady = beginTransport(mode);
  if (!transportReady) return false;
  attachMicrophone();
  voiceEnabled = true;
  return true;
}
const char *VoiceAssistant::prepareProtocol(uint8_t protocol) {
  if (busy()) return "请等本轮语音结束后再切换";
  candidate = modeFor(protocol);
  if (strcmp(configState(candidate), "complete")) return "网关配置无效或缺失";
  if (!networkConnected) return "请先连接 Wi-Fi";
  if (candidate == mode && transportReady) return "当前已使用该协议";
  if (!beginTransport(candidate)) return "网关初始化失败";
  if (candidate == Mode::Http) {
    // Keep the old transport available for rollback, but release its TLS
    // connection before allocating the HTTPS connection.
    const bool pauseWebSocket = mode == Mode::WebSocket && transportReady;
    if (pauseWebSocket) VoiceWs::setNetworkConnected(false);
    httpProbe.store(SwitchState::Pending);
    if (xTaskCreate(probeHttp, "gateway-check", 6144, nullptr, 2, nullptr) != pdPASS) {
      VoiceHttp::end();
      if (pauseWebSocket) VoiceWs::setNetworkConnected(networkConnected);
      return "无法启动网关验证";
    }
  }
  switchStarted = uptime_ms();
  switching = true;
  return nullptr;
}

const char *VoiceAssistant::applyGateway(const char *http, const char *ws, const char *token) {
  if (busy() || switching) return "请等本轮语音结束后再保存";
  // Persist before tearing the transport down so a failed NVS write leaves the
  // running voice untouched.
  if (!GatewayConfig::persist(http, ws, token)) return "写入网关配置失败";
  endTransport();
  GatewayConfig::apply(http, ws, token);
  if (voiceEnabled) {
    transportReady = beginTransport(mode);
    if (transportReady) attachMicrophone();
    else return strcmp(configState(mode), "complete") ? "地址与 Token 已保存，网关尚未配置"
                                                      : "地址与 Token 已保存，但网关连接启动失败";
  }
  return nullptr;
}

const char *VoiceAssistant::clearGateway() {
  if (busy() || switching) return "请等本轮语音结束后再清除";
  if (!GatewayConfig::clear()) return "清除网关配置失败";
  endTransport();
  if (voiceEnabled) {
    transportReady = beginTransport(mode);
    if (transportReady) attachMicrophone();
    else return "地址与 Token 已清除，网关尚未配置";
  }
  return nullptr;
}

VoiceAssistant::SwitchState VoiceAssistant::protocolState() {
  if (candidate == Mode::Http) {
    const auto state = httpProbe.load();
    return state == SwitchState::Ready && !networkConnected ? SwitchState::Failed : state;
  }
  if (VoiceWs::ready()) return SwitchState::Ready;
  return !networkConnected || uptime_ms() - switchStarted >= 8000
      ? SwitchState::Failed : SwitchState::Pending;
}

void VoiceAssistant::finishProtocol(bool commit) {
  if (commit) {
    endTransport();
    mode = candidate;
    transportReady = true;
    if (voiceEnabled) attachMicrophone();
    else endTransport();
  } else if (candidate == Mode::WebSocket) {
    VoiceWs::end();
  } else {
    VoiceHttp::end();
    if (mode == Mode::WebSocket && transportReady) VoiceWs::setNetworkConnected(networkConnected);
  }
  switching = false;
}
void VoiceAssistant::setNetworkConnected(bool connected) {
  if (networkConnected == connected) return;
  networkConnected = connected;
  const bool useWebSocket = switching ? candidate == Mode::WebSocket
                                       : mode == Mode::WebSocket && transportReady;
  if (useWebSocket) VoiceWs::setNetworkConnected(connected);
}
bool VoiceAssistant::autoEndReady() {
  return !switching && transportReady && mode == Mode::WebSocket && VoiceWs::autoEndReady();
}
void VoiceAssistant::start(bool connected, Trigger trigger) {
  if (switching || !transportReady || busy()) return;
  VoiceCaptions::clear();
  if (mode == Mode::WebSocket) VoiceWs::start(connected, trigger);
  else if (mode == Mode::Http) VoiceHttp::start(connected);
}
void VoiceAssistant::finish() {
  if (!transportReady) return;
  if (mode == Mode::WebSocket) VoiceWs::finish();
  else if (mode == Mode::Http) VoiceHttp::finish();
  Microphone::stopCapture();
}
bool VoiceAssistant::cancel() {
  if (!busy()) return false;
  if (mode == Mode::WebSocket) VoiceWs::cancel();
  else if (mode == Mode::Http) VoiceHttp::cancel();
  Microphone::stopCapture();
  return true;
}
void VoiceAssistant::update(uint32_t now) {
  if (!transportReady) return;
  if (mode == Mode::WebSocket) VoiceWs::update(now);
  else if (mode == Mode::Http) VoiceHttp::update(now);
  if (status().stage != VoiceStage::Recording) Microphone::stopCapture();
}
VoiceStatus VoiceAssistant::status() {
  if (!voiceEnabled) {
    VoiceStatus value;
    value.stage = VoiceStage::Disabled;
    snprintf(value.message, sizeof value.message, "AI VOICE OFF");
    return value;
  }
  if (transportReady)
    return mode == Mode::WebSocket ? VoiceWs::status() : VoiceHttp::status();
  VoiceStatus value;
  const char *state = configState(mode);
  if (strcmp(state, "incomplete")) {
    value.stage = VoiceStage::Error;
    snprintf(value.message, sizeof value.message, "%s",
             !strcmp(state, "invalid") ? "INVALID GATEWAY CONFIG" : "GATEWAY INITIALIZATION FAILED");
  }
  return value;
}
bool VoiceAssistant::busy() {
  if (!transportReady) return false;
  return mode == Mode::WebSocket ? VoiceWs::busy() : VoiceHttp::busy();
}
