#include "voice/assistant.h"
#include "diagnostics/logging.h"
#include "voice/http_transport.h"
#include "voice/ws_transport.h"
#include "esp_wifi.h"
#include <stdio.h>
#include <string.h>
#include "core/config.h"


namespace {
enum class Mode { Unconfigured, Http, WebSocket, Invalid };
Mode mode = Mode::Unconfigured;
}
VoiceAssistant::ConfigurationInfo VoiceAssistant::configuration() {
  if (!VoiceGatewayConfig::URL[0]) return {"unset", "incomplete"};
  const char *selected = !strncmp(VoiceGatewayConfig::URL, "wss://", 6) ? "ws"
      : !strncmp(VoiceGatewayConfig::URL, "https://", 8) ? "http" : "invalid";
  if (!strcmp(selected, "invalid")) return {selected, "invalid"};
  return {selected, VoiceGatewayConfig::DEVICE_TOKEN[0] ? "complete" : "incomplete"};
}
bool VoiceAssistant::begin() {
  if (!VoiceGatewayConfig::URL[0] || !VoiceGatewayConfig::DEVICE_TOKEN[0]) {
    ESP_LOGW(LogTags::Voice, "Gateway configuration incomplete; voice disabled");
    return false;
  }
  const char *url = VoiceGatewayConfig::URL;
  if (!strncmp(url, "wss://", 6)) mode = Mode::WebSocket;
  else if (!strncmp(url, "https://", 8)) mode = Mode::Http;
  else {
    mode = Mode::Invalid;
    ESP_LOGE(LogTags::Voice, "Invalid gateway protocol; HTTPS or WSS required");
    return false;
  }
  char session[64] = "esp32-voice";
  uint8_t mac[6] = {};
  if (esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK)
    snprintf(session, sizeof(session), "esp32-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return mode == Mode::WebSocket
      ? VoiceWs::begin(url, VoiceGatewayConfig::DEVICE_TOKEN, session)
      : VoiceHttp::begin(url, VoiceGatewayConfig::DEVICE_TOKEN, session);
}
void VoiceAssistant::start(bool connected) {
  if (mode == Mode::WebSocket) VoiceWs::start(connected);
  else if (mode == Mode::Http) VoiceHttp::start(connected);
}
void VoiceAssistant::finish() {
  if (mode == Mode::WebSocket) VoiceWs::finish();
  else if (mode == Mode::Http) VoiceHttp::finish();
}
void VoiceAssistant::update(uint32_t now) {
  if (mode == Mode::WebSocket) VoiceWs::update(now);
  else if (mode == Mode::Http) VoiceHttp::update(now);
}
VoiceStatus VoiceAssistant::status() {
  if (mode == Mode::WebSocket) return VoiceWs::status();
  if (mode == Mode::Http) return VoiceHttp::status();
  VoiceStatus value;
  if (mode == Mode::Invalid) {
    value.stage = VoiceStage::Error;
    snprintf(value.message, sizeof(value.message), "HTTPS/WSS REQUIRED");
  }
  return value;
}
bool VoiceAssistant::busy() {
  return mode == Mode::WebSocket ? VoiceWs::busy()
       : mode == Mode::Http ? VoiceHttp::busy() : false;
}
