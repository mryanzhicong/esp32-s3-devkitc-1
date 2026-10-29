#include "voice_assistant.h"
#include "voice_ws.h"
#include "app_helpers.h"
#include "audio_output.h"
#include "microphone.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

#if __has_include("voice_gateway_config.h")
#include "voice_gateway_config.h"
#else
namespace VoiceGatewayConfig {
constexpr char URL[] = "";
constexpr char DEVICE_TOKEN[] = "";
}
#endif

namespace {
constexpr uint32_t kSampleRate = 16000;
constexpr size_t kMaxFrames = kSampleRate * 15;
constexpr size_t kMinFrames = kSampleRate / 3;
constexpr size_t kWavHeaderBytes = 44;
constexpr size_t kReadBlock = 1024;
constexpr uint32_t kDoneHoldMs = 10000;
int16_t *recording = nullptr;
size_t recordedFrames = 0;
TaskHandle_t worker = nullptr;
portMUX_TYPE stateLock = portMUX_INITIALIZER_UNLOCKED;
VoiceStatus current;
bool websocketMode = false;
char sessionId[64] = "esp32-voice";

uint16_t u16(const uint8_t *p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
uint32_t u32(const uint8_t *p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
void put16(uint8_t *p, uint16_t value) {
  p[0] = value & 0xff;
  p[1] = value >> 8;
}
void put32(uint8_t *p, uint32_t value) {
  p[0] = value & 0xff;
  p[1] = (value >> 8) & 0xff;
  p[2] = (value >> 16) & 0xff;
  p[3] = value >> 24;
}
void setState(VoiceStage stage, const char *message, uint16_t httpStatus = 0) {
  portENTER_CRITICAL(&stateLock);
  current.stage = stage;
  current.stageStartedMs = uptime_ms();
  current.httpStatus = httpStatus;
  snprintf(current.message, sizeof(current.message), "%s", message);
  portEXIT_CRITICAL(&stateLock);
  if (httpStatus) printf("[AI] %s HTTP %u\n", message,
                         static_cast<unsigned>(httpStatus));
  else printf("[AI] %s\n", message);
}
void capture(const int16_t *pcm, size_t frames, void *) {
  portENTER_CRITICAL(&stateLock);
  if (current.stage == VoiceStage::Recording && recording) {
    const size_t left = kMaxFrames - recordedFrames;
    const size_t count = frames < left ? frames : left;
    if (count) {
      memcpy(recording + recordedFrames, pcm, count * sizeof(int16_t));
      recordedFrames += count;
      current.recordedMs = static_cast<uint16_t>(recordedFrames * 1000 / kSampleRate);
    }
  }
  portEXIT_CRITICAL(&stateLock);
}
bool writeAll(esp_http_client_handle_t client, const uint8_t *data, size_t length) {
  size_t offset = 0;
  while (offset < length) {
    const int count = esp_http_client_write(
        client, reinterpret_cast<const char *>(data + offset),
        static_cast<int>(length - offset));
    if (count <= 0) return false;
    offset += static_cast<size_t>(count);
  }
  return true;
}
bool readExact(esp_http_client_handle_t client, uint8_t *data, size_t length) {
  size_t offset = 0;
  while (offset < length) {
    const int count = esp_http_client_read(
        client, reinterpret_cast<char *>(data + offset),
        static_cast<int>(length - offset));
    if (count <= 0) return false;
    offset += static_cast<size_t>(count);
  }
  return true;
}
void makeWavHeader(uint8_t *h, size_t pcmBytes) {
  memcpy(h, "RIFF", 4);
  put32(h + 4, static_cast<uint32_t>(pcmBytes + 36));
  memcpy(h + 8, "WAVEfmt ", 8);
  put32(h + 16, 16);
  put16(h + 20, 1);
  put16(h + 22, 1);
  put32(h + 24, kSampleRate);
  put32(h + 28, kSampleRate * 2);
  put16(h + 32, 2);
  put16(h + 34, 16);
  memcpy(h + 36, "data", 4);
  put32(h + 40, static_cast<uint32_t>(pcmBytes));
}
bool playResponse(esp_http_client_handle_t client) {
  uint8_t header[kWavHeaderBytes];
  if (!readExact(client, header, sizeof(header)) ||
      memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVEfmt ", 8) ||
      u32(header + 16) != 16 || u16(header + 20) != 1 ||
      u16(header + 22) != 1 || u16(header + 34) != 16 ||
      memcmp(header + 36, "data", 4)) {
    setState(VoiceStage::Error, "INVALID WAV");
    return false;
  }
  const uint32_t rate = u32(header + 24);
  uint32_t remaining = u32(header + 40);
  if (rate < 8000 || rate > 48000 || remaining == 0 ||
      (remaining & 1U) != 0 ||
      remaining > rate * 2 * 120) {
    setState(VoiceStage::Error, "UNSUPPORTED WAV");
    return false;
  }
  setState(VoiceStage::Playing, "PLAYING");
  alignas(int16_t) uint8_t block[kReadBlock];
  while (remaining) {
    const size_t wanted = remaining < sizeof(block) ? remaining : sizeof(block);
    if (!readExact(client, block, wanted) ||
        !AudioOutput::writeAiPcm(reinterpret_cast<const int16_t *>(block),
                                 wanted / sizeof(int16_t), rate)) {
      setState(VoiceStage::Error, "PLAYBACK FAILED");
      return false;
    }
    remaining -= wanted;
  }
  setState(VoiceStage::Done, "DONE");
  return true;
}
void sendTurn(size_t frames) {
  if (!AudioOutput::beginAi()) {
    setState(VoiceStage::Error, "SPEAKER MUTED");
    return;
  }
  esp_http_client_config_t cfg{};
  cfg.url = VoiceGatewayConfig::URL;
  // STT, LLM and TTS can each use up to 60 seconds on the gateway.
  cfg.timeout_ms = 210000;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.buffer_size = 2048;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) {
    setState(VoiceStage::Error, "HTTP INIT FAILED");
    AudioOutput::endAi();
    return;
  }
  esp_http_client_set_method(client, HTTP_METHOD_POST);
  esp_http_client_set_header(client, "Content-Type", "audio/wav");
  esp_http_client_set_header(client, "X-Device-Token",
                             VoiceGatewayConfig::DEVICE_TOKEN);
  esp_http_client_set_header(client, "X-Session-Id", sessionId);
  const size_t pcmBytes = frames * sizeof(int16_t);
  uint8_t header[kWavHeaderBytes];
  makeWavHeader(header, pcmBytes);
  const esp_err_t opened = esp_http_client_open(
      client, static_cast<int>(sizeof(header) + pcmBytes));
  if (opened != ESP_OK || !writeAll(client, header, sizeof(header)) ||
      !writeAll(client, reinterpret_cast<const uint8_t *>(recording), pcmBytes)) {
    setState(VoiceStage::Error, "UPLOAD FAILED");
  } else {
    esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    if (status != 200) {
      char detail[192] = {};
      const int length = esp_http_client_read(client, detail, sizeof(detail) - 1);
      if (length > 0) printf("[AI] Gateway response: %.*s\n", length, detail);
      setState(VoiceStage::Error, "GATEWAY ERROR",
               status > 0 ? static_cast<uint16_t>(status) : 0);
    } else {
      playResponse(client);
    }
  }
  esp_http_client_close(client);
  esp_http_client_cleanup(client);
  AudioOutput::endAi();
}
void task(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    portENTER_CRITICAL(&stateLock);
    const size_t frames = recordedFrames;
    portEXIT_CRITICAL(&stateLock);
    sendTurn(frames);
    portENTER_CRITICAL(&stateLock);
    current.workerActive = false;
    portEXIT_CRITICAL(&stateLock);
  }
}
}

bool VoiceAssistant::begin() {
  if (!VoiceGatewayConfig::URL[0] || !VoiceGatewayConfig::DEVICE_TOKEN[0]) {
    setState(VoiceStage::Unconfigured, "CONFIGURE GATEWAY");
    return false;
  }
  websocketMode = strncmp(VoiceGatewayConfig::URL, "wss://", 6) == 0;
  if (!websocketMode && strncmp(VoiceGatewayConfig::URL, "https://", 8) != 0) {
    setState(VoiceStage::Error, "HTTPS REQUIRED");
    return false;
  }
  uint8_t mac[6] = {};
  if (esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK)
    snprintf(sessionId, sizeof(sessionId), "esp32-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  if (websocketMode) return VoiceWs::begin(VoiceGatewayConfig::URL, VoiceGatewayConfig::DEVICE_TOKEN, sessionId);
  recording = static_cast<int16_t *>(heap_caps_malloc(
      kMaxFrames * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!recording || xTaskCreate(task, "ai-voice", 8192, nullptr, 3,
                                &worker) != pdPASS) {
    if (recording) {
      heap_caps_free(recording);
      recording = nullptr;
    }
    setState(VoiceStage::Error, "NO RECORD MEMORY");
    return false;
  }
  Microphone::setPcmSink(capture, nullptr);
  setState(VoiceStage::Ready, "HOLD TO TALK");
  return true;
}
void VoiceAssistant::start(bool wifiConnected) {
  if (websocketMode) { VoiceWs::start(wifiConnected); return; }
  if (!worker) return;
  if (busy()) return;
  if (!Microphone::status().ready) {
    setState(VoiceStage::Error, "MIC NOT READY");
    return;
  }
  if (!wifiConnected) {
    setState(VoiceStage::Error, "WIFI OFFLINE");
    return;
  }
  portENTER_CRITICAL(&stateLock);
  const bool idle = !current.workerActive &&
                   (current.stage == VoiceStage::Ready ||
                    current.stage == VoiceStage::Done ||
                    current.stage == VoiceStage::Error);
  if (idle) {
    recordedFrames = 0;
    current.recordedMs = 0;
    current.httpStatus = 0;
    current.stage = VoiceStage::Recording;
    current.stageStartedMs = uptime_ms();
    snprintf(current.message, sizeof(current.message), "RECORDING");
  }
  portEXIT_CRITICAL(&stateLock);
  if (idle) puts("[AI] Recording");
}
void VoiceAssistant::finish() {
  if (websocketMode) { VoiceWs::finish(); return; }
  portENTER_CRITICAL(&stateLock);
  const bool active = current.stage == VoiceStage::Recording;
  const size_t frames = recordedFrames;
  if (active && frames >= kMinFrames) {
    current.workerActive = true;
    current.stage = VoiceStage::Uploading;
    current.stageStartedMs = uptime_ms();
    snprintf(current.message, sizeof(current.message), "THINKING");
  }
  portEXIT_CRITICAL(&stateLock);
  if (!active) return;
  if (frames < kMinFrames) {
    setState(VoiceStage::Error, "TOO SHORT");
  } else {
    puts("[AI] Uploading WAV");
    xTaskNotifyGive(worker);
  }
}
void VoiceAssistant::update(uint32_t now) {
  if (websocketMode) { VoiceWs::update(now); return; }
  const VoiceStatus voice = status();
  if (voice.stage == VoiceStage::Recording && now - voice.stageStartedMs >= 15000)
    finish();
  if (voice.stage == VoiceStage::Done && !voice.workerActive &&
      now - voice.stageStartedMs >= kDoneHoldMs)
    setState(VoiceStage::Ready, "HOLD TO TALK");
}
VoiceStatus VoiceAssistant::status() {
  if (websocketMode) return VoiceWs::status();
  portENTER_CRITICAL(&stateLock);
  VoiceStatus copy = current;
  portEXIT_CRITICAL(&stateLock);
  copy.speakerLevel = copy.stage == VoiceStage::Playing ? AudioOutput::aiLevel() : 0;
  return copy;
}
bool VoiceAssistant::busy() {
  if (websocketMode) return VoiceWs::busy();
  const VoiceStatus voice = status();
  return voice.workerActive || voice.stage == VoiceStage::Recording ||
         voice.stage == VoiceStage::Uploading || voice.stage == VoiceStage::Playing;
}
