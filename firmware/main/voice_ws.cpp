#include "voice_ws.h"
#include "app_helpers.h"
#include "audio_output.h"
#include "microphone.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_websocket_client.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr size_t kRecordFrames = 16000 * 15;
constexpr size_t kReceiveBytes = 128 * 1024;
constexpr size_t kJsonBytes = 16 * 1024;
constexpr EventBits_t kConnected = BIT0, kReady = BIT1, kRecordingReady = BIT2;
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
VoiceStatus current;
TaskHandle_t worker = nullptr;
TaskHandle_t acknowledger = nullptr;
EventGroupHandle_t events = nullptr;
esp_websocket_client_handle_t client = nullptr;
int16_t *recording = nullptr;
uint8_t *receiveBuffer = nullptr;
char *jsonBuffer = nullptr;
char uri[256] = {}, headers[384] = {};
size_t recordedFrames = 0, receivedBytes = 0, consumedBytes = 0, jsonUsed = 0;
uint32_t sampleRate = 0;
uint32_t creditWindow = 32768;
bool inputFinished = false, fault = false, audioStarted = false, audioEnded = false, serverDone = false;
bool acknowledgementsEnabled = false, acknowledgementSending = false;
uint32_t acknowledgementBytes = 0;
uint8_t messageOpcode = 0;

void state(VoiceStage stage, const char *message) {
  portENTER_CRITICAL(&lock);
  current.stage = stage; current.stageStartedMs = uptime_ms();
  snprintf(current.message, sizeof(current.message), "%.31s", message);
  portEXIT_CRITICAL(&lock);
}
void fail(const char *message) {
  portENTER_CRITICAL(&lock);
  if (current.workerActive && !fault) {
    fault = true; current.stage = VoiceStage::Error; current.stageStartedMs = uptime_ms();
    snprintf(current.message, sizeof(current.message), "%.31s", message);
  }
  portEXIT_CRITICAL(&lock);
}
bool failed() {
  portENTER_CRITICAL(&lock); const bool result = fault; portEXIT_CRITICAL(&lock);
  return result;
}
void capture(const int16_t *samples, size_t frames, void *) {
  portENTER_CRITICAL(&lock);
  if (current.stage == VoiceStage::Recording && recording && !inputFinished) {
    const size_t count = frames < kRecordFrames - recordedFrames ? frames : kRecordFrames - recordedFrames;
    memcpy(recording + recordedFrames, samples, count * sizeof(int16_t));
    recordedFrames += count;
    current.recordedMs = recordedFrames * 1000 / 16000;
  }
  portEXIT_CRITICAL(&lock);
}
void control() {
  cJSON *root = cJSON_Parse(jsonBuffer);
  cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
  if (!cJSON_IsString(type)) { cJSON_Delete(root); fail("WS INVALID CONTROL"); return; }
  if (!strcmp(type->valuestring, "ready")) {
    cJSON *protocol = cJSON_GetObjectItemCaseSensitive(root, "protocol");
    cJSON *window = cJSON_GetObjectItemCaseSensitive(root, "audio_window_bytes");
    if (cJSON_IsNumber(protocol) && protocol->valuedouble == 1 && cJSON_IsNumber(window) &&
        window->valuedouble >= 4096 && window->valuedouble <= 65536 && window->valuedouble == window->valueint && !(window->valueint & 1)) {
      portENTER_CRITICAL(&lock); creditWindow = window->valueint; portEXIT_CRITICAL(&lock);
      xEventGroupSetBits(events, kReady);
    }
    else fail("WS PROTOCOL VERSION");
  } else {
    portENTER_CRITICAL(&lock); const bool active = current.workerActive; portEXIT_CRITICAL(&lock);
    if (active) {
      if (!strcmp(type->valuestring, "recording")) xEventGroupSetBits(events, kRecordingReady);
      else if (!strcmp(type->valuestring, "audio_start")) {
        cJSON *rate = cJSON_GetObjectItemCaseSensitive(root, "sample_rate");
        cJSON *channels = cJSON_GetObjectItemCaseSensitive(root, "channels");
        cJSON *format = cJSON_GetObjectItemCaseSensitive(root, "format");
        const bool valid = cJSON_IsNumber(rate) && rate->valuedouble >= 8000 && rate->valuedouble <= 48000 &&
            rate->valuedouble == rate->valueint && cJSON_IsNumber(channels) && channels->valuedouble == 1 &&
            cJSON_IsString(format) && !strcmp(format->valuestring, "pcm_s16le");
        portENTER_CRITICAL(&lock);
        const bool repeated = audioStarted;
        if (valid && !repeated) { sampleRate = rate->valueint; audioStarted = true; }
        portEXIT_CRITICAL(&lock);
        if (!valid || repeated) fail("WS AUDIO FORMAT");
      } else if (!strcmp(type->valuestring, "audio_end")) {
        cJSON *bytes = cJSON_GetObjectItemCaseSensitive(root, "bytes");
        portENTER_CRITICAL(&lock);
        const bool valid = cJSON_IsNumber(bytes) && audioStarted && bytes->valuedouble == receivedBytes && receivedBytes && !(receivedBytes & 1);
        if (valid) audioEnded = true;
        portEXIT_CRITICAL(&lock);
        if (!valid) fail("WS INCOMPLETE AUDIO");
      } else if (!strcmp(type->valuestring, "done")) {
        portENTER_CRITICAL(&lock); const bool ended = audioEnded; serverDone = ended; portEXIT_CRITICAL(&lock);
        if (!ended) fail("WS EARLY DONE");
      } else if (!strcmp(type->valuestring, "error")) {
        cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
        fail(cJSON_IsString(code) ? code->valuestring : "WS GATEWAY ERROR");
      }
    }
  }
  cJSON_Delete(root);
}
void event(void *, esp_event_base_t, int32_t id, void *raw) {
  if (id == WEBSOCKET_EVENT_CONNECTED) {
    jsonUsed = 0; messageOpcode = 0; xEventGroupSetBits(events, kConnected);
    return;
  }
  if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_CLOSED || id == WEBSOCKET_EVENT_ERROR) {
    xEventGroupClearBits(events, kConnected | kReady | kRecordingReady);
    fail("WS CONNECTION LOST"); return;
  }
  if (id != WEBSOCKET_EVENT_DATA) return;
  const auto *data = static_cast<const esp_websocket_event_data_t *>(raw);
  if (!data || data->data_len < 0 || data->payload_offset < 0 || data->payload_len < 0) { fail("WS INVALID FRAME"); return; }
  if (data->op_code == 8) { fail("WS CONNECTION CLOSED"); return; }
  if (data->op_code == 9 || data->op_code == 10) return;  // Library handles ping/pong.
  if (data->payload_offset == 0 && data->op_code != 0) {
    messageOpcode = data->op_code;
    if (messageOpcode == 1) jsonUsed = 0;
  }
  if (messageOpcode == 1) {
    if (jsonUsed + data->data_len > kJsonBytes) { fail("WS CONTROL TOO LARGE"); return; }
    memcpy(jsonBuffer + jsonUsed, data->data_ptr, data->data_len); jsonUsed += data->data_len;
    if (data->fin && data->payload_offset + data->data_len == data->payload_len) {
      jsonBuffer[jsonUsed] = 0; control(); jsonUsed = 0;
    }
  } else if (messageOpcode == 2) {
    portENTER_CRITICAL(&lock);
    const size_t length = data->data_len;
    const bool valid = current.workerActive && audioStarted && !audioEnded &&
        length <= kReceiveBytes - (receivedBytes - consumedBytes) &&
        receivedBytes + length <= static_cast<size_t>(sampleRate) * 2 * 120;
    if (valid) {
      const size_t position = receivedBytes % kReceiveBytes;
      const size_t first = length < kReceiveBytes - position ? length : kReceiveBytes - position;
      memcpy(receiveBuffer + position, data->data_ptr, first);
      memcpy(receiveBuffer, data->data_ptr + first, length - first);
      receivedBytes += length;
    }
    portEXIT_CRITICAL(&lock);
    if (!valid) fail("WS AUDIO BUFFER ERROR");
  } else fail("WS INVALID OPCODE");
}
bool sendText(const char *text) {
  const int size = strlen(text);
  if (esp_websocket_client_send_text(client, text, size, pdMS_TO_TICKS(5000)) != size) {
    fail("WS SEND FAILED"); return false;
  }
  return true;
}
void acknowledgeTask(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // Coalesce cumulative confirmations. Socket/TLS waits must never run on
    // the I2S feeder, which has only a few DMA buffers of scheduling margin.
    vTaskDelay(pdMS_TO_TICKS(20));
    portENTER_CRITICAL(&lock);
    const bool enabled = acknowledgementsEnabled && !fault;
    const uint32_t count = acknowledgementBytes;
    acknowledgementSending = enabled;
    portEXIT_CRITICAL(&lock);
    if (enabled) {
      char ack[64];
      snprintf(ack, sizeof(ack), "{\"type\":\"ack\",\"bytes\":%lu}", static_cast<unsigned long>(count));
      sendText(ack);
      portENTER_CRITICAL(&lock); acknowledgementSending = false; portEXIT_CRITICAL(&lock);
    }
  }
}
void stopAcknowledgements() {
  portENTER_CRITICAL(&lock); acknowledgementsEnabled = false; portEXIT_CRITICAL(&lock);
  // Join any in-flight send before resetting counters or restarting the client.
  for (;;) {
    portENTER_CRITICAL(&lock); const bool sending = acknowledgementSending; portEXIT_CRITICAL(&lock);
    if (!sending) return;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}
bool waitFor(EventBits_t bits, uint32_t timeout) {
  const uint32_t started = uptime_ms();
  while (!failed()) {
    if ((xEventGroupGetBits(events) & bits) == bits) return true;
    if (uptime_ms() - started >= timeout) { fail("WS CONNECT TIMEOUT"); return false; }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  return false;
}
void turn() {
  if (!AudioOutput::beginAi()) { fail("SPEAKER MUTED"); return; }
  if (!waitFor(kConnected | kReady, 15000)) return;
  xEventGroupClearBits(events, kRecordingReady);
  if (!sendText("{\"type\":\"start\",\"sample_rate\":16000,\"channels\":1}")) return;
  if (!waitFor(kRecordingReady, 20000)) return;
  size_t sent = 0;
  while (!failed()) {
    portENTER_CRITICAL(&lock);
    const size_t recorded = recordedFrames; const bool finished = inputFinished;
    portEXIT_CRITICAL(&lock);
    const size_t available = (recorded - sent) * 2;
    if (available >= 3200 || (finished && available)) {
      const size_t count = available < 3200 ? available : 3200;
      if (esp_websocket_client_send_bin(client, reinterpret_cast<const char *>(recording + sent), count, pdMS_TO_TICKS(5000)) != static_cast<int>(count)) {
        fail("WS UPLOAD FAILED"); return;
      }
      sent += count / 2;
    } else if (finished) break;
    else vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (failed() || !sendText("{\"type\":\"finish\"}")) return;
  const uint32_t started = uptime_ms();
  bool playing = false, drained = false;
  uint32_t acknowledged = 0;
  alignas(int16_t) uint8_t block[2048];
  while (!failed()) {
    portENTER_CRITICAL(&lock);
    const size_t available = receivedBytes - consumedBytes;
    const bool ended = audioEnded, done = serverDone;
    const uint32_t rate = sampleRate;
    const uint32_t maximumPrebuffer = creditWindow / 2;
    portEXIT_CRITICAL(&lock);
    const uint32_t wantedPrebuffer = rate * 2 * 240 / 1000;
    const uint32_t prebuffer = wantedPrebuffer < maximumPrebuffer ? wantedPrebuffer : maximumPrebuffer;
    if (!playing && rate && (available >= prebuffer || (ended && available))) {
      playing = true; state(VoiceStage::Playing, "PLAYING");
    }
    if (playing && available >= 2) {
      size_t count = available < sizeof(block) ? available : sizeof(block); count &= ~size_t(1);
      portENTER_CRITICAL(&lock);
      const size_t position = consumedBytes % kReceiveBytes;
      const size_t first = count < kReceiveBytes - position ? count : kReceiveBytes - position;
      memcpy(block, receiveBuffer + position, first); memcpy(block + first, receiveBuffer, count - first);
      consumedBytes += count;
      portEXIT_CRITICAL(&lock);
      if (!AudioOutput::writeAiPcm(reinterpret_cast<const int16_t *>(block), count / 2, rate)) { fail("PLAYBACK FAILED"); return; }
      acknowledged += count;
      portENTER_CRITICAL(&lock); acknowledgementBytes = acknowledged; portEXIT_CRITICAL(&lock);
      xTaskNotifyGive(acknowledger);
    } else if (ended && !available) {
      if (!drained) {
        // Six 240-frame DMA descriptors: clock the final samples out before
        // muting the amplifier. These silence frames are not gateway audio.
        const int16_t silence[256] = {};
        for (int i = 0; i < 6; ++i)
          if (!AudioOutput::writeAiPcm(silence, 256, rate)) { fail("PLAYBACK FAILED"); return; }
        drained = true;
      }
      if (done) { state(VoiceStage::Done, "DONE"); return; }
      vTaskDelay(pdMS_TO_TICKS(10));
    } else {
      // An empty software ring is not a DMA underrun: I2S can still have
      // queued audio. Keep feeding arrivals immediately instead of inserting
      // another prebuffer pause every time a network batch is consumed.
      vTaskDelay(1);
    }
    if (uptime_ms() - started >= 210000) { fail("WS REPLY TIMEOUT"); return; }
  }
}
void task(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    turn();
    stopAcknowledgements();
    AudioOutput::endAi();
    const bool broken = failed();
    if (broken) esp_websocket_client_stop(client);  // Never stop from the callback.
    portENTER_CRITICAL(&lock); current.workerActive = false; portEXIT_CRITICAL(&lock);
    if (broken) esp_websocket_client_start(client);
  }
}
}

bool VoiceWs::begin(const char *url, const char *token, const char *session) {
  if (strlen(url) >= sizeof(uri) || strlen(token) > 256 || strpbrk(token, "\r\n")) {
    state(VoiceStage::Error, "WS CONFIG INVALID"); return false;
  }
  snprintf(uri, sizeof(uri), "%s", url);
  snprintf(headers, sizeof(headers), "X-Device-Token: %s\r\nX-Session-Id: %s\r\n", token, session);
  recording = static_cast<int16_t *>(heap_caps_malloc(kRecordFrames * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  receiveBuffer = static_cast<uint8_t *>(heap_caps_malloc(kReceiveBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  jsonBuffer = static_cast<char *>(heap_caps_malloc(kJsonBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  events = xEventGroupCreate();
  if (!recording || !receiveBuffer || !jsonBuffer || !events) goto failed;
  {
    esp_websocket_client_config_t config{};
    config.uri = uri; config.headers = headers; config.crt_bundle_attach = esp_crt_bundle_attach;
    config.buffer_size = 2048; config.task_stack = 6144; config.task_prio = 4;
    config.reconnect_timeout_ms = 3000; config.network_timeout_ms = 10000;
    config.ping_interval_sec = 20; config.pingpong_timeout_sec = 20;
    config.enable_close_reconnect = true;
    client = esp_websocket_client_init(&config);
  }
  if (!client || esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY, event, nullptr) != ESP_OK ||
      esp_websocket_client_start(client) != ESP_OK) goto failed;
  if (xTaskCreate(acknowledgeTask, "ai-ws-ack", 6144, nullptr, 3, &acknowledger) != pdPASS) goto failed;
  if (xTaskCreate(task, "ai-ws", 12288, nullptr, 3, &worker) != pdPASS) goto failed;
  Microphone::setPcmSink(capture, nullptr);
  state(VoiceStage::Ready, "HOLD TO TALK");
  return true;
failed:
  if (acknowledger) { vTaskDelete(acknowledger); acknowledger = nullptr; }
  if (client) { esp_websocket_client_stop(client); esp_websocket_client_destroy(client); client = nullptr; }
  if (events) { vEventGroupDelete(events); events = nullptr; }
  heap_caps_free(recording); recording = nullptr;
  heap_caps_free(receiveBuffer); receiveBuffer = nullptr;
  heap_caps_free(jsonBuffer); jsonBuffer = nullptr;
  state(VoiceStage::Error, "WS INITIALIZATION FAILED"); return false;
}
void VoiceWs::start(bool wifiConnected) {
  if (!worker || busy()) return;
  if (!wifiConnected) { state(VoiceStage::Error, "WIFI OFFLINE"); return; }
  if (!Microphone::status().ready) { state(VoiceStage::Error, "MIC NOT READY"); return; }
  portENTER_CRITICAL(&lock);
  recordedFrames = receivedBytes = consumedBytes = 0;
  inputFinished = fault = audioStarted = audioEnded = serverDone = false; sampleRate = 0;
  acknowledgementBytes = 0; acknowledgementsEnabled = true;
  current = {}; current.workerActive = true; current.stage = VoiceStage::Recording; current.stageStartedMs = uptime_ms();
  snprintf(current.message, sizeof(current.message), "RECORDING");
  portEXIT_CRITICAL(&lock);
  xTaskNotifyGive(worker);
}
void VoiceWs::finish() {
  portENTER_CRITICAL(&lock);
  const bool active = current.stage == VoiceStage::Recording;
  if (active) { inputFinished = true; current.stage = VoiceStage::Uploading; current.stageStartedMs = uptime_ms(); snprintf(current.message, sizeof(current.message), "THINKING"); }
  const bool shortRecording = active && recordedFrames < 16000 / 3;
  portEXIT_CRITICAL(&lock);
  if (shortRecording) fail("TOO SHORT");
}
void VoiceWs::update(uint32_t now) {
  const VoiceStatus voice = status();
  if (voice.stage == VoiceStage::Recording && now - voice.stageStartedMs >= 15000) finish();
  if (voice.stage == VoiceStage::Done && !voice.workerActive && now - voice.stageStartedMs >= 10000) state(VoiceStage::Ready, "HOLD TO TALK");
}
VoiceStatus VoiceWs::status() {
  portENTER_CRITICAL(&lock); VoiceStatus value = current; portEXIT_CRITICAL(&lock);
  value.speakerLevel = value.stage == VoiceStage::Playing ? AudioOutput::aiLevel() : 0;
  return value;
}
bool VoiceWs::busy() {
  portENTER_CRITICAL(&lock); const bool active = current.workerActive; portEXIT_CRITICAL(&lock); return active;
}
