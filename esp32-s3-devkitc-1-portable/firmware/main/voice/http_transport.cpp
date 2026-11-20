#include "diagnostics/logging.h"
#include "core/config.h"
#include "voice/assistant.h"
#include "voice/http_transport.h"
#include "voice/captions.h"
#include "core/helpers.h"
#include "core/task_config.h"
#include "voice/session.h"
#include "voice/wav.h"
#include "audio/speaker.h"
#include "audio/microphone.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

namespace {
constexpr size_t kMaxFrames = VoiceFormat::MAX_RECORD_FRAMES;
constexpr size_t kMinFrames = VoiceFormat::MIN_RECORD_FRAMES;
constexpr size_t kWavHeaderBytes = Wav::HEADER_BYTES;
constexpr size_t kReadBlock = 1024;
constexpr int kConnectTimeoutMs = 10000;
constexpr uint32_t kDoneHoldMs = VoiceFormat::DONE_HOLD_MS;
TaskHandle_t worker = nullptr;
StaticSemaphore_t socketLockStorage;
SemaphoreHandle_t socketLock = nullptr;
int activeSocket = -1;
bool captureEnabled = false;
bool cancelRequested = false;
portMUX_TYPE stateLock = portMUX_INITIALIZER_UNLOCKED;
VoiceSession conversation;
const char *gatewayUrl = nullptr;
const char *deviceToken = nullptr;
char sessionId[64] = "esp32-voice";
#if APP_DIAGNOSTICS_ENABLED
uint32_t turnStartedAt = 0;
#endif

void setState(VoiceStage stage, const char *message, uint16_t httpStatus = 0) {
  portENTER_CRITICAL(&stateLock);
  if (cancelRequested && conversation.status.workerActive) {
    portEXIT_CRITICAL(&stateLock);
    return;
  }
  conversation.transition(stage, uptime_ms(), message, httpStatus);
  portEXIT_CRITICAL(&stateLock);
  if (stage == VoiceStage::Error) {
    if (!strcmp(message, "TOO SHORT") || !strcmp(message, "WIFI OFFLINE") ||
        !strcmp(message, "SPEAKER MUTED"))
      ESP_LOGW(LogTags::Http, "%s", message);
    else
      ESP_LOGE(LogTags::Http, "%s (HTTP status=%u)", message, static_cast<unsigned>(httpStatus));
  } else {
    ESP_LOGI(LogTags::Http, "%s", message);
  }
}
void capture(const int16_t *samples, size_t frames, void *) {
  portENTER_CRITICAL(&stateLock);
  if (captureEnabled) conversation.capture(samples, frames);
  portEXIT_CRITICAL(&stateLock);
}
bool cancelled() {
  portENTER_CRITICAL(&stateLock);
  const bool value = cancelRequested;
  portEXIT_CRITICAL(&stateLock);
  return value;
}

bool writeAll(esp_http_client_handle_t client, const uint8_t *data, size_t length) {
  size_t offset = 0;
  while (offset < length) {
    if (cancelled()) return false;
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
    if (cancelled()) return false;
    const int count = esp_http_client_read(
        client, reinterpret_cast<char *>(data + offset),
        static_cast<int>(length - offset));
    if (count <= 0) return false;
    offset += static_cast<size_t>(count);
  }
  return true;
}
bool playResponse(esp_http_client_handle_t client) {
  uint8_t header[kWavHeaderBytes];
  uint32_t rate = 0, remaining = 0;
  if (!readExact(client, header, sizeof(header)) || !Wav::parse(header, rate, remaining)) {
    setState(VoiceStage::Error, "INVALID WAV");
    return false;
  }
  const uint32_t total = remaining;
  portENTER_CRITICAL(&stateLock);
  conversation.status.playbackDurationKnown = true;
  portEXIT_CRITICAL(&stateLock);
  setState(VoiceStage::Playing, "PLAYING");
  ESP_LOGD(LogTags::Http, "Reply WAV: sample_rate=%lu, bytes=%lu",
           static_cast<unsigned long>(rate), static_cast<unsigned long>(remaining));
  alignas(int16_t) uint8_t block[kReadBlock];
  while (remaining) {
    if (cancelled()) return false;
    const size_t wanted = remaining < sizeof(block) ? remaining : sizeof(block);
    if (!readExact(client, block, wanted) ||
        !AudioOutput::writeAiPcm(reinterpret_cast<const int16_t *>(block),
                                 wanted / sizeof(int16_t), rate)) {
      setState(VoiceStage::Error, "PLAYBACK FAILED");
      return false;
    }
    remaining -= wanted;
    portENTER_CRITICAL(&stateLock);
    conversation.status.playbackPercent = static_cast<uint8_t>((total - remaining) * 100ULL / total);
    portEXIT_CRITICAL(&stateLock);
  }
  if (cancelled()) return false;
  setState(VoiceStage::Done, "DONE");
  return true;
}

esp_err_t receiveHeader(esp_http_client_event_t *event) {
  if (event->event_id != HTTP_EVENT_ON_HEADER || !event->header_key) return ESP_OK;
  using VoiceCaptions::Field;
  if (!strcasecmp(event->header_key, "X-Transcript-Base64"))
    VoiceCaptions::writeBase64(Field::Transcript, event->header_value);
  else if (!strcasecmp(event->header_key, "X-Reply-Base64"))
    VoiceCaptions::writeBase64(Field::Reply, event->header_value);
  return ESP_OK;
}
void sendTurn(size_t frames) {
  if (cancelled()) return;
  if (!AudioOutput::beginAi()) {
    setState(VoiceStage::Error, "SPEAKER MUTED");
    return;
  }
  esp_http_client_config_t cfg{};
  cfg.url = gatewayUrl;
  cfg.timeout_ms = kConnectTimeoutMs;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.buffer_size = 2048;
  cfg.event_handler = receiveHeader;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) {
    setState(VoiceStage::Error, "HTTP INIT FAILED");
    AudioOutput::endAi();
    return;
  }
  esp_http_client_set_method(client, HTTP_METHOD_POST);
  esp_http_client_set_header(client, "Content-Type", "audio/wav");
  esp_http_client_set_header(client, "X-Device-Token",
                             deviceToken);
  esp_http_client_set_header(client, "X-Session-Id", sessionId);
  const size_t pcmBytes = frames * sizeof(int16_t);
  uint8_t header[kWavHeaderBytes];
  Wav::header(header, static_cast<uint32_t>(pcmBytes));
  const esp_err_t opened = cancelled() ? ESP_FAIL : esp_http_client_open(
      client, static_cast<int>(sizeof(header) + pcmBytes));
  if (opened == ESP_OK) {
    xSemaphoreTake(socketLock, portMAX_DELAY);
    activeSocket = esp_http_client_get_socket(client);
    xSemaphoreGive(socketLock);
    // STT, LLM and TTS can each use up to 60 seconds on the gateway.
    esp_http_client_set_timeout_ms(client, VoiceFormat::TURN_TIMEOUT_MS);
  }
  if (opened != ESP_OK || !writeAll(client, header, sizeof(header)) ||
      !writeAll(client, reinterpret_cast<const uint8_t *>(conversation.recording.data()), pcmBytes)) {
    setState(VoiceStage::Error, "UPLOAD FAILED");
  } else if (!cancelled()) {
    esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    if (status != 200) {
      setState(VoiceStage::Error, "GATEWAY ERROR",
               status > 0 ? static_cast<uint16_t>(status) : 0);
    } else {
      playResponse(client);
    }
  }
  // The worker owns closing the socket. Cancellation may only shut it down.
  xSemaphoreTake(socketLock, portMAX_DELAY);
  activeSocket = -1;
  xSemaphoreGive(socketLock);
  esp_http_client_close(client);
  esp_http_client_cleanup(client);
  AudioOutput::endAi();
}
void task(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    portENTER_CRITICAL(&stateLock);
    const size_t frames = conversation.recording.frames();
    portEXIT_CRITICAL(&stateLock);
    sendTurn(frames);
#if APP_DIAGNOSTICS_ENABLED
    ESP_LOGD(LogTags::Http, "Turn duration=%lu ms, recorded_frames=%u",
             static_cast<unsigned long>(uptime_ms() - turnStartedAt), static_cast<unsigned>(frames));
#endif
    portENTER_CRITICAL(&stateLock);
    conversation.status.workerActive = false;
    if (cancelRequested) {
      cancelRequested = false;
      conversation.transition(VoiceStage::Ready, uptime_ms(), "HOLD TO TALK");
    }
    portEXIT_CRITICAL(&stateLock);
  }
}
}

bool VoiceHttp::begin(const char *url, const char *token, const char *session) {
  if (worker) return true;
  if (!socketLock) socketLock = xSemaphoreCreateMutexStatic(&socketLockStorage);
  if (!socketLock) return false;
  gatewayUrl = url; deviceToken = token;
  snprintf(sessionId, sizeof(sessionId), "%s", session);
  conversation.recording.attach(static_cast<int16_t *>(heap_caps_malloc(
      kMaxFrames * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
  if (!conversation.recording.data() || xTaskCreate(task, "ai-voice", TaskConfig::HTTP_STACK, nullptr, TaskConfig::VOICE_PRIORITY,
                                &worker) != pdPASS) {
    if (conversation.recording.data()) {
      heap_caps_free(conversation.recording.data());
      conversation.recording.attach(nullptr);
    }
    setState(VoiceStage::Error, "NO RECORD MEMORY");
    return false;
  }
  portENTER_CRITICAL(&stateLock);
  captureEnabled = true;
  portEXIT_CRITICAL(&stateLock);
  setState(VoiceStage::Ready, "HOLD TO TALK");
  return true;
}
void VoiceHttp::start(bool wifiConnected) {
  if (!worker) return;
  if (busy()) return;
  if (!wifiConnected) {
    setState(VoiceStage::Error, "WIFI OFFLINE");
    return;
  }
  if (!Microphone::startCapture()) {
    setState(VoiceStage::Error, "MIC NOT READY");
    return;
  }
  portENTER_CRITICAL(&stateLock);
  cancelRequested = false;
  const bool idle = !conversation.status.workerActive &&
                   (conversation.status.stage == VoiceStage::Ready ||
                    conversation.status.stage == VoiceStage::Done ||
                    conversation.status.stage == VoiceStage::Error);
  if (idle) {
    conversation.start(uptime_ms(), false);
#if APP_DIAGNOSTICS_ENABLED
    turnStartedAt = conversation.status.stageStartedMs;
#endif
  }
  portEXIT_CRITICAL(&stateLock);
  if (idle) ESP_LOGI(LogTags::Http, "Recording");
  else Microphone::stopCapture();
}
void VoiceHttp::finish() {
  if (!worker) return;
  portENTER_CRITICAL(&stateLock);
  const bool active = conversation.status.stage == VoiceStage::Recording;
  const size_t frames = conversation.recording.frames();
  if (active && frames >= kMinFrames) {
    conversation.beginUpload(uptime_ms());
  }
  portEXIT_CRITICAL(&stateLock);
  if (!active) return;
  if (frames < kMinFrames) {
    setState(VoiceStage::Error, "TOO SHORT");
  } else {
    ESP_LOGI(LogTags::Http, "Uploading WAV");
    xTaskNotifyGive(worker);
  }
}
void VoiceHttp::cancel() {
  if (!worker) return;
  portENTER_CRITICAL(&stateLock);
  const auto stage = conversation.status.stage;
  if (stage != VoiceStage::Recording && stage != VoiceStage::Uploading && stage != VoiceStage::Playing) {
    portEXIT_CRITICAL(&stateLock);
    return;
  }
  const bool inFlight = conversation.status.workerActive;
  cancelRequested = inFlight;
  conversation.transition(inFlight ? VoiceStage::Cancelling : VoiceStage::Ready,
                          uptime_ms(), inFlight ? "STOPPING" : "HOLD TO TALK");
  portEXIT_CRITICAL(&stateLock);
  if (!inFlight) return;
  xSemaphoreTake(socketLock, portMAX_DELAY);
  if (activeSocket >= 0) shutdown(activeSocket, SHUT_RDWR);
  xSemaphoreGive(socketLock);
  AudioOutput::endAi();
}
void VoiceHttp::end() {
  portENTER_CRITICAL(&stateLock);
  captureEnabled = false;
  conversation.status.workerActive = false;
  portEXIT_CRITICAL(&stateLock);
  if (worker) {
    vTaskDelete(worker);
    worker = nullptr;
  }
  if (conversation.recording.data()) {
    heap_caps_free(conversation.recording.data());
    conversation.recording.attach(nullptr);
  }
  setState(VoiceStage::Disabled, "AI VOICE OFF");
}
void VoiceHttp::update(uint32_t now) {
  if (!worker) return;
  const VoiceStatus voice = status();
  if (voice.stage == VoiceStage::Recording && now - voice.stageStartedMs >= VoiceFormat::MAX_RECORD_MS)
    finish();
  if (voice.stage == VoiceStage::Done && !voice.workerActive &&
      now - voice.stageStartedMs >= kDoneHoldMs)
    setState(VoiceStage::Ready, "HOLD TO TALK");
}
VoiceStatus VoiceHttp::status() {
  portENTER_CRITICAL(&stateLock);
  VoiceStatus copy = conversation.status;
  portEXIT_CRITICAL(&stateLock);
  copy.speakerLevel = copy.stage == VoiceStage::Playing ? AudioOutput::aiLevel() : 0;
  return copy;
}
bool VoiceHttp::busy() {
  portENTER_CRITICAL(&stateLock);
  const bool active = conversation.busy();
  portEXIT_CRITICAL(&stateLock);
  return active;
}

void VoiceHttp::attachMicrophone() { Microphone::setPcmSink(capture, nullptr); }
