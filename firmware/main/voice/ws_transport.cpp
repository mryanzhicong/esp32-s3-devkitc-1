#include "diagnostics/logging.h"
#include "core/config.h"
#include "voice/ws_transport.h"
#include "voice/wake.h"
#include "voice/captions.h"
#include "voice/commands.h"
#include "voice/device_context.h"
#include "core/helpers.h"
#include "core/task_config.h"
#include "voice/session.h"
#include "app/settings.h"
#include "audio/speaker.h"
#include "audio/microphone.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_websocket_client.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr size_t kRecordFrames = VoiceFormat::MAX_RECORD_FRAMES;
constexpr size_t kReceiveBytes = VoiceFormat::RECEIVE_BYTES;
constexpr size_t kJsonBytes = VoiceFormat::CONTROL_BYTES;
constexpr EventBits_t kConnected = BIT0, kReady = BIT1, kRecordingReady = BIT2;
constexpr EventBits_t kCancelled = BIT3;
constexpr uint32_t kCancelTimeoutMs = 2000;
// The device waits this long for hello_ack before acting as a v1 device.
constexpr uint32_t kHelloTimeoutMs = 5000;
constexpr size_t CommandIdBytes = 32;
constexpr size_t CommandNameBytes = 32;
constexpr size_t CommandArgsBytes = 256;
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
VoiceSession conversation;
TaskHandle_t worker = nullptr;
TaskHandle_t acknowledger = nullptr;
uint8_t contextVolume = 0;
bool contextLightEnabled = false;
bool captureEnabled = false;
bool networkConnected = false;
bool cancelRequested = false;
bool cancelNeedsReconnect = false;
bool failureNeedsReconnect = false;
EventGroupHandle_t events = nullptr;
esp_websocket_client_handle_t client = nullptr;
uint8_t *receiveBuffer = nullptr;
char *jsonBuffer = nullptr;
char uri[256] = {}, headers[384] = {};
size_t receivedBytes = 0, consumedBytes = 0, jsonUsed = 0;
uint32_t sampleRate = 0;
uint32_t creditWindow = 32768;
bool inputFinished = false, fault = false, audioStarted = false, audioEnded = false, serverDone = false;
bool acknowledgementsEnabled = false, acknowledgementSending = false;
uint32_t acknowledgementBytes = 0;
uint8_t messageOpcode = 0;

// Protocol v2 negotiation. All fields are guarded by lock and reset on every
// new WebSocket connection, because hello must be sent again per connection.
bool helloRequested = false;   // ready advertised v2 and hello was sent
bool helloResolved = false;    // hello_ack handled, or the 5 s window passed
bool protocolV2 = false;       // hello_ack accepted protocol 2
bool capTurnId = false, capKeepAlive = false, capContext = false;
bool capCommands = false, capSpeechEnd = false, capAutoEnd = false;
VoiceAssistant::Trigger turnTrigger = VoiceAssistant::Trigger::Hold;
bool keepAliveError = false;   // the turn ended with error, the link stays up
uint32_t helloSentAt = 0;
uint32_t turnCounter = 0;
char currentTurnId[33] = {};
struct PendingCommand {
  bool used = false;
  bool invalidArgs = false;
  char id[CommandIdBytes + 1] = {};
  char name[CommandNameBytes + 1] = {};
  char args[CommandArgsBytes + 1] = {};
};
PendingCommand pendingCommand;

bool sendText(const char *text);
void sendHello();
void sendCommandResult(const char *turnId, const char *id, bool ok, const cJSON *data,
                       const char *error);
bool staleTurnMessage(const char *type, const cJSON *root);

#if APP_DIAGNOSTICS_ENABLED
// Callbacks only update this bounded snapshot. The main task prints it.
struct Diagnostics {
  uint32_t connections = 0, disconnections = 0, handshakes = 0;
  uint32_t thinking = 0, transcripts = 0, audioStarts = 0, audioEnds = 0, serverDone = 0;
  uint32_t failures = 0, turnStartedAt = 0;
  uint32_t lastRate = 0, lastBytes = 0, lastWindow = 0;
  uint32_t helloAcks = 0, commands = 0, commandResults = 0, turnFiltered = 0;
  uint8_t protocol = 1;
  uint8_t capabilities = 0;
  bool connected = false;
  char failure[32] = {};
};
Diagnostics diagnostics;

#endif

void state(VoiceStage stage, const char *message) {
#if APP_DIAGNOSTICS_ENABLED
  char failure[sizeof(diagnostics.failure)] = {};
  if (stage == VoiceStage::Error)
    snprintf(failure, sizeof(failure), "%.31s", message);
#endif
  portENTER_CRITICAL(&lock);
  if (cancelRequested && (stage == VoiceStage::Playing || stage == VoiceStage::Done)) {
    portEXIT_CRITICAL(&lock);
    return;
  }
  conversation.transition(stage, uptime_ms(), message);
#if APP_DIAGNOSTICS_ENABLED
  if (stage == VoiceStage::Error) {
    ++diagnostics.failures;
    memcpy(diagnostics.failure, failure, sizeof(failure));
  }
#endif
  portEXIT_CRITICAL(&lock);
#if !APP_DIAGNOSTICS_ENABLED
  if (stage == VoiceStage::Error) ESP_LOGE(LogTags::Ws, "%s", message);
#endif
}
bool cancelled() {
  portENTER_CRITICAL(&lock);
  const bool value = cancelRequested;
  portEXIT_CRITICAL(&lock);
  return value;
}
void fail(const char *message, const char *diagnosticMessage = nullptr, bool allowKeepAlive = false) {
#if APP_DIAGNOSTICS_ENABLED
  char failure[sizeof(diagnostics.failure)] = {};
  snprintf(failure, sizeof(failure), "%.31s",
           diagnosticMessage ? diagnosticMessage : message);
#endif
  portENTER_CRITICAL(&lock);
  if (conversation.status.workerActive && !fault && !keepAliveError && !cancelRequested) {
    keepAliveError = allowKeepAlive && protocolV2 && capKeepAlive;
    fault = !keepAliveError;
    conversation.transition(VoiceStage::Error, uptime_ms(), message);
#if APP_DIAGNOSTICS_ENABLED
    ++diagnostics.failures;
    memcpy(diagnostics.failure, failure, sizeof(failure));
#endif
  }
  portEXIT_CRITICAL(&lock);
}
void capture(const int16_t *samples, size_t frames, void *) {
  portENTER_CRITICAL(&lock);
  if (captureEnabled) conversation.capture(samples, frames);
  portEXIT_CRITICAL(&lock);
}

bool turnScoped(const char *type) {
  static const char *const types[] = {"recording", "thinking", "transcript", "reply_text",
                                      "audio_start", "audio_end", "done", "error",
                                      "speech_end", "command"};
  for (const char *item : types)
    if (!strcmp(type, item)) return true;
  return false;
}

// In v2 the gateway echoes the turn id on every turn-scoped message. Messages
// that belong to an earlier turn are dropped; a missing id is not a mismatch.
bool staleTurnMessage(const char *type, const cJSON *root) {
  portENTER_CRITICAL(&lock);
  const bool check = protocolV2 && capTurnId && currentTurnId[0];
  char current[sizeof currentTurnId] = {};
  if (check) memcpy(current, currentTurnId, sizeof current);
  portEXIT_CRITICAL(&lock);
  if (!check || !turnScoped(type)) return false;
  const cJSON *turn = cJSON_GetObjectItemCaseSensitive(root, "turn_id");
  if (!cJSON_IsString(turn) || !strcmp(turn->valuestring, current)) return false;
#if APP_DIAGNOSTICS_ENABLED
  portENTER_CRITICAL(&lock); ++diagnostics.turnFiltered; portEXIT_CRITICAL(&lock);
#endif
  return true;
}

bool turnIdForMessage(char *out, size_t size) {
  portENTER_CRITICAL(&lock);
  const bool enabled = protocolV2 && capTurnId && currentTurnId[0];
  if (enabled) snprintf(out, size, "%s", currentTurnId);
  portEXIT_CRITICAL(&lock);
  return enabled;
}

// A turn ends early on a connection fault or on a kept-alive gateway error.
bool turnAborted() {
  portENTER_CRITICAL(&lock);
  const bool aborted = fault || keepAliveError;
  portEXIT_CRITICAL(&lock);
  return aborted;
}

bool helloPending() {
  portENTER_CRITICAL(&lock);
  const bool pending = helloRequested && !helloResolved;
  const bool expired = pending && uptime_ms() - helloSentAt >= kHelloTimeoutMs;
  if (expired) helloResolved = true;
  portEXIT_CRITICAL(&lock);
  if (expired) ESP_LOGW(LogTags::Ws, "No hello_ack; using v1");
  return pending && !expired;
}

void resetProtocolState() {
  portENTER_CRITICAL(&lock);
  helloRequested = helloResolved = protocolV2 = false;
  capTurnId = capKeepAlive = capContext = capCommands = capSpeechEnd = capAutoEnd = false;
  keepAliveError = false;
  pendingCommand.used = false;
  currentTurnId[0] = 0;
#if APP_DIAGNOSTICS_ENABLED
  diagnostics.protocol = 1;
  diagnostics.capabilities = 0;
#endif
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
      portENTER_CRITICAL(&lock);
      creditWindow = window->valueint;
#if APP_DIAGNOSTICS_ENABLED
      ++diagnostics.handshakes; diagnostics.lastWindow = creditWindow;
#endif
      portEXIT_CRITICAL(&lock);
      // v2 is announced on the same ready. hello must be sent, and its state must
      // be visible to the worker, before kReady lets a turn send start.
      bool advertisesV2 = false;
      cJSON *protocols = cJSON_GetObjectItemCaseSensitive(root, "protocols");
      if (cJSON_IsArray(protocols)) {
        cJSON *entry = nullptr;
        cJSON_ArrayForEach(entry, protocols) {
          if (cJSON_IsNumber(entry) && entry->valuedouble == 2) advertisesV2 = true;
        }
      }
      if (advertisesV2) {
        portENTER_CRITICAL(&lock);
        helloRequested = true;
        helloResolved = false;
        helloSentAt = uptime_ms();
        portEXIT_CRITICAL(&lock);
        sendHello();
      }
      xEventGroupSetBits(events, kReady);
    }
    else fail("WS PROTOCOL VERSION");
  } else if (!strcmp(type->valuestring, "hello_ack")) {
    cJSON *protocol = cJSON_GetObjectItemCaseSensitive(root, "protocol");
    const bool accepted = cJSON_IsNumber(protocol) && protocol->valuedouble == 2;
    bool turnId = false, keepAlive = false, context = false, commands = false, speechEnd = false, autoEnd = false;
    if (accepted) {
      cJSON *enabled = cJSON_GetObjectItemCaseSensitive(root, "enabled");
      if (cJSON_IsArray(enabled)) {
        cJSON *entry = nullptr;
        cJSON_ArrayForEach(entry, enabled) {
          if (!cJSON_IsString(entry)) continue;
          const char *name = entry->valuestring;
          if (!strcmp(name, "turn_id")) turnId = true;
          else if (!strcmp(name, "keep_alive_on_error")) keepAlive = true;
          else if (!strcmp(name, "context")) context = true;
          else if (!strcmp(name, "commands")) commands = true;
          else if (!strcmp(name, "speech_end")) speechEnd = true;
          else if (!strcmp(name, "auto_end")) autoEnd = true;
        }
      }
    }
    portENTER_CRITICAL(&lock);
    // Resolve under the same lock as the timeout. A late ACK must not enable v2.
    const bool expected = helloRequested && !helloResolved &&
                          uptime_ms() - helloSentAt < kHelloTimeoutMs;
    if (expected) {
      helloResolved = true;
      protocolV2 = accepted;
      capTurnId = protocolV2 && turnId;
      capKeepAlive = protocolV2 && keepAlive;
      capContext = protocolV2 && context;
      capCommands = protocolV2 && commands;
      capSpeechEnd = protocolV2 && speechEnd;
      capAutoEnd = capSpeechEnd && autoEnd;
#if APP_DIAGNOSTICS_ENABLED
      if (protocolV2) {
        ++diagnostics.helloAcks;
        diagnostics.protocol = 2;
        diagnostics.capabilities = static_cast<uint8_t>((turnId ? 1 : 0) | (keepAlive ? 2 : 0) |
                                                       (context ? 4 : 0) | (commands ? 8 : 0) |
                                                       (speechEnd ? 16 : 0));
      }
#endif
    }
    portEXIT_CRITICAL(&lock);
    if (expected) {
      if (accepted)
        ESP_LOGI(LogTags::Ws, "Protocol v2 negotiated");
      else
        ESP_LOGW(LogTags::Ws, "Protocol v2 rejected; using v1");
    }
  } else if (!strcmp(type->valuestring, "cancelled")) {
    if (cancelled()) xEventGroupSetBits(events, kCancelled);
  } else {
    portENTER_CRITICAL(&lock);
    const bool active = conversation.status.workerActive && !cancelRequested;
    portEXIT_CRITICAL(&lock);
    if (active) {
      if (staleTurnMessage(type->valuestring, root)) {
        // Message belongs to an earlier turn; drop it without touching state.
      } else if (!strcmp(type->valuestring, "recording")) xEventGroupSetBits(events, kRecordingReady);
      else if (!strcmp(type->valuestring, "thinking")) {
#if APP_DIAGNOSTICS_ENABLED
        portENTER_CRITICAL(&lock); ++diagnostics.thinking; portEXIT_CRITICAL(&lock);
#endif
      } else if (!strcmp(type->valuestring, "transcript")) {
        const cJSON *text = cJSON_GetObjectItemCaseSensitive(root, "text");
        if (cJSON_IsString(text)) VoiceCaptions::write(VoiceCaptions::Field::Transcript, text->valuestring);
#if APP_DIAGNOSTICS_ENABLED
        portENTER_CRITICAL(&lock); ++diagnostics.transcripts; portEXIT_CRITICAL(&lock);
#endif
      } else if (!strcmp(type->valuestring, "reply_text")) {
        const cJSON *text = cJSON_GetObjectItemCaseSensitive(root, "text");
        if (cJSON_IsString(text)) VoiceCaptions::write(VoiceCaptions::Field::Reply, text->valuestring, true);
      } else if (!strcmp(type->valuestring, "audio_start")) {
        cJSON *rate = cJSON_GetObjectItemCaseSensitive(root, "sample_rate");
        cJSON *channels = cJSON_GetObjectItemCaseSensitive(root, "channels");
        cJSON *format = cJSON_GetObjectItemCaseSensitive(root, "format");
        const bool valid = cJSON_IsNumber(rate) && rate->valuedouble >= 8000 && rate->valuedouble <= 48000 &&
            rate->valuedouble == rate->valueint && cJSON_IsNumber(channels) && channels->valuedouble == 1 &&
            cJSON_IsString(format) && !strcmp(format->valuestring, "pcm_s16le");
        portENTER_CRITICAL(&lock);
        const bool repeated = audioStarted;
        if (valid && !repeated) {
          sampleRate = rate->valueint; audioStarted = true;
#if APP_DIAGNOSTICS_ENABLED
          ++diagnostics.audioStarts; diagnostics.lastRate = sampleRate;
#endif
        }
        portEXIT_CRITICAL(&lock);
        if (!valid || repeated) fail("WS AUDIO FORMAT");
      } else if (!strcmp(type->valuestring, "audio_end")) {
        cJSON *bytes = cJSON_GetObjectItemCaseSensitive(root, "bytes");
        portENTER_CRITICAL(&lock);
        const bool valid = cJSON_IsNumber(bytes) && audioStarted && bytes->valuedouble == receivedBytes && receivedBytes && !(receivedBytes & 1);
        if (valid) {
          audioEnded = true;
#if APP_DIAGNOSTICS_ENABLED
          ++diagnostics.audioEnds; diagnostics.lastBytes = receivedBytes;
#endif
        }
        portEXIT_CRITICAL(&lock);
        if (!valid) fail("WS INCOMPLETE AUDIO");
      } else if (!strcmp(type->valuestring, "done")) {
        portENTER_CRITICAL(&lock);
        const bool ended = audioEnded;
        portEXIT_CRITICAL(&lock);
        if (ended) {
          const cJSON *reply = cJSON_GetObjectItemCaseSensitive(root, "reply");
          if (cJSON_IsString(reply)) VoiceCaptions::write(VoiceCaptions::Field::Reply, reply->valuestring);
        }
        portENTER_CRITICAL(&lock);
        serverDone = ended;
#if APP_DIAGNOSTICS_ENABLED
        if (ended) ++diagnostics.serverDone;
#endif
        portEXIT_CRITICAL(&lock);
        if (!ended) fail("WS EARLY DONE");
      } else if (!strcmp(type->valuestring, "speech_end")) {
        // Auto end: the gateway decided the user stopped talking. Stop capture and
        // let the worker send finish, exactly like an early button release.
        portENTER_CRITICAL(&lock);
        const bool enabled = protocolV2 && capSpeechEnd && turnTrigger == VoiceAssistant::Trigger::Wake;
        const bool listening = conversation.status.stage == VoiceStage::Recording;
        if (enabled && listening) {
          inputFinished = true;
          conversation.beginUpload(uptime_ms());
        }
        portEXIT_CRITICAL(&lock);
      } else if (!strcmp(type->valuestring, "command")) {
        cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
        cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "name");
        cJSON *args = cJSON_GetObjectItemCaseSensitive(root, "args");
        char idText[CommandIdBytes + 1] = {}, nameText[CommandNameBytes + 1] = {};
        char argsText[CommandArgsBytes + 1] = {};
        const bool idValid = cJSON_IsString(id) && strlen(id->valuestring) <= CommandIdBytes;
        const bool nameValid = cJSON_IsString(name) && strlen(name->valuestring) <= CommandNameBytes;
        bool invalid = !idValid || !nameValid;
        if (idValid) snprintf(idText, sizeof idText, "%s", id->valuestring);
        if (nameValid) snprintf(nameText, sizeof nameText, "%s", name->valuestring);
        if (cJSON_IsObject(args)) {
          char *printed = cJSON_PrintUnformatted(args);
          if (printed) {
            if (strlen(printed) <= CommandArgsBytes)
              snprintf(argsText, sizeof argsText, "%s", printed);
            else
              invalid = true;
            cJSON_free(printed);
          } else {
            invalid = true;
          }
        } else if (args) {
          invalid = true;
        }
        portENTER_CRITICAL(&lock);
        const bool enabled = protocolV2 && capCommands;
        const bool busy = pendingCommand.used;
        const bool accepted = enabled && !invalid && !busy;
        if (accepted) {
          pendingCommand.used = true;
          pendingCommand.invalidArgs = false;
          memcpy(pendingCommand.id, idText, sizeof idText);
          memcpy(pendingCommand.name, nameText, sizeof nameText);
          memcpy(pendingCommand.args, argsText, sizeof argsText);
#if APP_DIAGNOSTICS_ENABLED
          ++diagnostics.commands;
#endif
        }
        portEXIT_CRITICAL(&lock);
        if (enabled && !accepted) {
          char turn[33] = {};
          turnIdForMessage(turn, sizeof turn);
          sendCommandResult(turn, idValid ? idText : "", false, nullptr,
                            invalid ? "INVALID_ARGS" : "BUSY");
        }
      } else if (!strcmp(type->valuestring, "error")) {
        cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
        const char *message = cJSON_IsString(code) ? code->valuestring : "WS GATEWAY ERROR";
        const bool allowKeepAlive = strcmp(message, "PROTOCOL") && strcmp(message, "UNAUTHORIZED");
        fail(message, "WS GATEWAY ERROR", allowKeepAlive);
      }
    }
  }
  cJSON_Delete(root);
}
void event(void *, esp_event_base_t, int32_t id, void *raw) {
  if (id == WEBSOCKET_EVENT_CONNECTED) {
    jsonUsed = 0; messageOpcode = 0;
    // Every connection negotiates again: hello must be sent on the new one.
    resetProtocolState();
#if APP_DIAGNOSTICS_ENABLED
    portENTER_CRITICAL(&lock); ++diagnostics.connections; diagnostics.connected = true; portEXIT_CRITICAL(&lock);
#endif
    xEventGroupSetBits(events, kConnected);
    return;
  }
  if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_CLOSED || id == WEBSOCKET_EVENT_ERROR) {
    resetProtocolState();
#if APP_DIAGNOSTICS_ENABLED
    portENTER_CRITICAL(&lock);
    if (diagnostics.connected || id == WEBSOCKET_EVENT_ERROR) ++diagnostics.disconnections;
    diagnostics.connected = false;
    portEXIT_CRITICAL(&lock);
#endif
    xEventGroupClearBits(events, kConnected | kReady | kRecordingReady | kCancelled);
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
    const bool valid = conversation.status.workerActive && !cancelRequested && audioStarted && !audioEnded &&
        length <= kReceiveBytes - (receivedBytes - consumedBytes) &&
        receivedBytes + length <= static_cast<size_t>(sampleRate) * 2 * VoiceFormat::MAX_REPLY_SECONDS;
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

void sendHello() {
  cJSON *root = cJSON_CreateObject();
  if (!root) { fail("WS SEND FAILED"); return; }
  cJSON_AddStringToObject(root, "type", "hello");
  cJSON_AddNumberToObject(root, "protocol", 2);
  char firmware[48] = {};
  snprintf(firmware, sizeof firmware, "portable-%s", esp_app_get_description()->version);
  cJSON_AddStringToObject(root, "firmware", firmware);
  if (cJSON *capabilities = cJSON_AddArrayToObject(root, "capabilities")) {
    static const char *const supported[] = {"turn_id", "keep_alive_on_error", "context",
                                            "commands", "speech_end", "auto_end"};
    for (const char *capability : supported)
      cJSON_AddItemToArray(capabilities, cJSON_CreateString(capability));
  }
  if (cJSON *commands = cJSON_AddArrayToObject(root, "commands"))
    cJSON_AddItemToArray(commands, cJSON_CreateString("echo"));
  if (cJSON *audio = cJSON_AddObjectToObject(root, "audio")) {
    if (cJSON *downlink = cJSON_AddArrayToObject(audio, "downlink"))
      cJSON_AddItemToArray(downlink, cJSON_CreateString("pcm_s16le"));
    if (cJSON *uplink = cJSON_AddArrayToObject(audio, "uplink"))
      cJSON_AddItemToArray(uplink, cJSON_CreateString("pcm_s16le"));
  }
  char *json = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!json) { fail("WS SEND FAILED"); return; }
  sendText(json);
  cJSON_free(json);
}

void sendCommandResult(const char *turnId, const char *id, bool ok, const cJSON *data,
                       const char *error) {
  cJSON *root = cJSON_CreateObject();
  if (!root) return;
  cJSON_AddStringToObject(root, "type", "command_result");
  if (turnId && *turnId) cJSON_AddStringToObject(root, "turn_id", turnId);
  if (id && *id) cJSON_AddStringToObject(root, "id", id);
  cJSON_AddBoolToObject(root, "ok", ok);
  if (ok && data) {
    if (cJSON *copy = cJSON_Duplicate(data, 1)) cJSON_AddItemToObject(root, "data", copy);
  }
  if (!ok) cJSON_AddStringToObject(root, "error", error ? error : "FAILED");
  char *json = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!json) return;
  sendText(json);
  cJSON_free(json);
#if APP_DIAGNOSTICS_ENABLED
  portENTER_CRITICAL(&lock); ++diagnostics.commandResults; portEXIT_CRITICAL(&lock);
#endif
}

// Waits for hello_ack without failing the turn. After 5 s the device keeps
// working as a v1 device, which covers gateways that advertised v2 but never
// answered.
bool waitForHello() {
  while (!turnAborted() && !cancelled()) {
    if (!helloPending()) return true;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  return false;
}
void acknowledgeTask(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // Coalesce cumulative confirmations. Socket/TLS waits must never run on
    // the I2S feeder, which has only a few DMA buffers of scheduling margin.
    vTaskDelay(pdMS_TO_TICKS(20));
    portENTER_CRITICAL(&lock);
    const bool enabled = acknowledgementsEnabled && !fault && !cancelRequested;
    const uint32_t count = acknowledgementBytes;
    acknowledgementSending = enabled;
    portEXIT_CRITICAL(&lock);
    if (enabled) {
      char turn[33] = {};
      const bool withTurn = turnIdForMessage(turn, sizeof turn);
      char ack[96];
      if (withTurn)
        snprintf(ack, sizeof(ack), "{\"type\":\"ack\",\"turn_id\":\"%s\",\"bytes\":%lu}", turn,
                 static_cast<unsigned long>(count));
      else
        snprintf(ack, sizeof(ack), "{\"type\":\"ack\",\"bytes\":%lu}",
                 static_cast<unsigned long>(count));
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
  while (!turnAborted() && !cancelled()) {
    if ((xEventGroupGetBits(events) & bits) == bits) return true;
    if (uptime_ms() - started >= timeout) { fail("WS CONNECT TIMEOUT"); return false; }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  return false;
}
bool cancelTurn() {
  xEventGroupClearBits(events, kCancelled);
  char turn[33] = {};
  const bool withTurn = turnIdForMessage(turn, sizeof turn);
  char request[96] = {};
  if (withTurn)
    snprintf(request, sizeof request, "{\"type\":\"cancel\",\"turn_id\":\"%s\"}", turn);
  else
    snprintf(request, sizeof request, "%s", "{\"type\":\"cancel\"}");
  const size_t length = strlen(request);
  if (esp_websocket_client_send_text(client, request, length, pdMS_TO_TICKS(kCancelTimeoutMs)) !=
      static_cast<int>(length))
    return false;
  const auto bits = xEventGroupWaitBits(events, kCancelled, pdTRUE, pdFALSE,
                                        pdMS_TO_TICKS(kCancelTimeoutMs));
  return (bits & (kConnected | kReady | kCancelled)) == (kConnected | kReady | kCancelled);
}

// Builds the start message. Without v2 this is byte-for-byte the v1 message.
bool sendStart() {
  portENTER_CRITICAL(&lock);
  const bool v2 = protocolV2;
  const bool withTurn = protocolV2 && capTurnId;
  const bool withContext = protocolV2 && capContext;
  const auto trigger = turnTrigger;
  const bool autoEnd = v2 && capAutoEnd && trigger == VoiceAssistant::Trigger::Wake;
  char turn[33] = {};
  if (withTurn) snprintf(turn, sizeof turn, "%s", currentTurnId);
  portEXIT_CRITICAL(&lock);
  if (!v2)
    return sendText("{\"type\":\"start\",\"sample_rate\":16000,\"channels\":1,\"captions\":true}");
  cJSON *root = cJSON_CreateObject();
  if (!root) { fail("WS SEND FAILED"); return false; }
  cJSON_AddStringToObject(root, "type", "start");
  if (withTurn) cJSON_AddStringToObject(root, "turn_id", turn);
  cJSON_AddNumberToObject(root, "sample_rate", 16000);
  cJSON_AddNumberToObject(root, "channels", 1);
  cJSON_AddBoolToObject(root, "captions", true);
  cJSON_AddStringToObject(root, "trigger", trigger == VoiceAssistant::Trigger::Wake ? "wake" : "button");
  cJSON_AddStringToObject(root, "end_mode", autoEnd ? "auto" : "manual");
  if (autoEnd) cJSON_AddNumberToObject(root, "max_seconds", VoiceFormat::MAX_RECORD_MS / 1000);
  if (withContext) {
    char context[1024] = {};
    if (DeviceContext::build(context, sizeof context, contextVolume, contextLightEnabled)) {
      if (cJSON *parsed = cJSON_Parse(context)) cJSON_AddItemToObject(root, "context", parsed);
    }
  }
  char *printed = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!printed) { fail("WS SEND FAILED"); return false; }
  const bool sent = sendText(printed);
  cJSON_free(printed);
  return sent;
}

bool sendFinish() {
  char turn[33] = {};
  if (!turnIdForMessage(turn, sizeof turn)) return sendText("{\"type\":\"finish\"}");
  char message[96] = {};
  snprintf(message, sizeof message, "{\"type\":\"finish\",\"turn_id\":\"%s\"}", turn);
  return sendText(message);
}
void turn() {
  if (cancelled()) return;
  if (!AudioOutput::beginAi()) { fail("SPEAKER MUTED"); return; }
  if (!waitFor(kConnected | kReady, 15000)) return;
  if (!waitForHello()) return;
  // The id is created here, after the connection is ready, because the connect
  // callback clears any id left over from before the link existed.
  portENTER_CRITICAL(&lock);
  ++turnCounter;
  snprintf(currentTurnId, sizeof currentTurnId, "t%lu", static_cast<unsigned long>(turnCounter));
  portEXIT_CRITICAL(&lock);
  xEventGroupClearBits(events, kRecordingReady);
  if (!sendStart()) return;
  if (!waitFor(kRecordingReady, 20000)) return;
  size_t sent = 0;
  while (!turnAborted() && !cancelled()) {
    portENTER_CRITICAL(&lock);
    const size_t recorded = conversation.recording.frames(); const bool finished = inputFinished;
    portEXIT_CRITICAL(&lock);
    const size_t available = (recorded - sent) * 2;
    if (available >= VoiceFormat::UPLOAD_BLOCK_BYTES || (finished && available)) {
      const size_t count = available < VoiceFormat::UPLOAD_BLOCK_BYTES ? available : VoiceFormat::UPLOAD_BLOCK_BYTES;
      if (esp_websocket_client_send_bin(client, reinterpret_cast<const char *>(conversation.recording.data() + sent), count, pdMS_TO_TICKS(5000)) != static_cast<int>(count)) {
        fail("WS UPLOAD FAILED"); return;
      }
      sent += count / 2;
    } else if (finished) break;
    else vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (turnAborted() || cancelled() || !sendFinish()) return;
  const uint32_t started = uptime_ms();
  bool playing = false, drained = false;
  uint32_t acknowledged = 0;
  alignas(int16_t) uint8_t block[2048];
  while (!turnAborted()) {
    if (cancelled()) return;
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
      if (!AudioOutput::writeAiPcm(reinterpret_cast<const int16_t *>(block), count / 2, rate)) {
        fail("PLAYBACK FAILED"); return;
      }
      acknowledged += count;
      portENTER_CRITICAL(&lock); acknowledgementBytes = acknowledged; portEXIT_CRITICAL(&lock);
      xTaskNotifyGive(acknowledger);
    } else if (ended && !available) {
      if (!drained) {
        // Six 240-frame DMA descriptors: clock the final samples out before
        // muting the amplifier. These silence frames are not gateway audio.
        const int16_t silence[256] = {};
        for (int i = 0; i < 6; ++i)
          if (!AudioOutput::writeAiPcm(silence, 256, rate)) {
            fail("PLAYBACK FAILED"); return;
          }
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
    if (uptime_ms() - started >= VoiceFormat::TURN_TIMEOUT_MS) { fail("WS REPLY TIMEOUT"); return; }
  }
}
// Runs on the main task: v2 commands must not block audio or the WebSocket callback.
void processCommand() {
  PendingCommand command;
  bool pending = false;
  portENTER_CRITICAL(&lock);
  if (pendingCommand.used) {
    command = pendingCommand;
    pendingCommand.used = false;
    pending = true;
  }
  portEXIT_CRITICAL(&lock);
  if (!pending) return;
  char turn[33] = {};
  turnIdForMessage(turn, sizeof turn);
  if (command.invalidArgs) {
    sendCommandResult(turn, command.id, false, nullptr, "INVALID_ARGS");
    return;
  }
  cJSON *args = command.args[0] ? cJSON_Parse(command.args) : nullptr;
  cJSON *data = cJSON_CreateObject();
  const char *error = nullptr;
  const bool ok = DeviceCommands::dispatch(command.name, args, data, &error);
  sendCommandResult(turn, command.id, ok, ok ? data : nullptr, error);
  cJSON_Delete(args);
  cJSON_Delete(data);
}

#if APP_DIAGNOSTICS_ENABLED
void reportDiagnostics() {
  static Diagnostics previous;
  static VoiceStage previousStage = VoiceStage::Unconfigured;
  static uint32_t previousStageAt = 0;
  portENTER_CRITICAL(&lock);
  const Diagnostics snapshot = diagnostics;
  const VoiceStatus voice = conversation.status;
  portEXIT_CRITICAL(&lock);

  if (snapshot.connections != previous.connections)
    ESP_LOGI(LogTags::Ws, "Connection established");
  if (snapshot.disconnections != previous.disconnections)
    ESP_LOGW(LogTags::Ws, "Connection lost");
  if (snapshot.handshakes != previous.handshakes)
    ESP_LOGI(LogTags::Ws, "Handshake ready: protocol=1, window_bytes=%lu",
             static_cast<unsigned long>(snapshot.lastWindow));
  if (snapshot.helloAcks != previous.helloAcks)
    ESP_LOGI(LogTags::Ws, "Protocol v2 negotiated: capabilities=0x%02x",
             static_cast<unsigned>(snapshot.capabilities));
  if (snapshot.commands != previous.commands)
    ESP_LOGD(LogTags::Ws, "Command received");
  if (snapshot.commandResults != previous.commandResults)
    ESP_LOGD(LogTags::Ws, "Command result sent");
  if (snapshot.turnFiltered != previous.turnFiltered)
    ESP_LOGW(LogTags::Ws, "Stale turn message dropped: count=%lu",
             static_cast<unsigned long>(snapshot.turnFiltered));
  if (snapshot.thinking != previous.thinking)
    ESP_LOGD(LogTags::Ws, "Gateway processing input");
  if (snapshot.transcripts != previous.transcripts)
    ESP_LOGD(LogTags::Ws, "Transcript received (content omitted)");
  if (snapshot.audioStarts != previous.audioStarts)
    ESP_LOGI(LogTags::Ws, "Reply audio started: sample_rate=%lu, channels=1, format=pcm_s16le",
             static_cast<unsigned long>(snapshot.lastRate));
  if (snapshot.audioEnds != previous.audioEnds)
    ESP_LOGI(LogTags::Ws, "Reply audio received: bytes=%lu",
             static_cast<unsigned long>(snapshot.lastBytes));
  if (snapshot.serverDone != previous.serverDone)
    ESP_LOGD(LogTags::Ws, "Gateway done received");
  if (snapshot.failures != previous.failures) {
    if (!strcmp(snapshot.failure, "TOO SHORT") || !strcmp(snapshot.failure, "WIFI OFFLINE") ||
        !strcmp(snapshot.failure, "SPEAKER MUTED"))
      ESP_LOGW(LogTags::Ws, "%s", snapshot.failure);
    else
      ESP_LOGE(LogTags::Ws, "%s", snapshot.failure);
  }
  if (voice.stage != previousStage || voice.stageStartedMs != previousStageAt) {
    switch (voice.stage) {
      case VoiceStage::Ready:
        ESP_LOGI(LogTags::Ws, "Transport initialized; hold to talk"); break;
      case VoiceStage::Recording:
        ESP_LOGI(LogTags::Ws, "Turn started: recording"); break;
      case VoiceStage::Uploading:
        ESP_LOGI(LogTags::Ws, "Input finished: recorded_ms=%u; awaiting reply", voice.recordedMs); break;
      case VoiceStage::Playing:
        ESP_LOGD(LogTags::Ws, "Playback started"); break;
      case VoiceStage::Done:
        ESP_LOGI(LogTags::Ws, "Turn complete: duration_ms=%lu",
                 static_cast<unsigned long>(voice.stageStartedMs - snapshot.turnStartedAt)); break;
      default: break;
    }
  }
  previous = snapshot;
  previousStage = voice.stage;
  previousStageAt = voice.stageStartedMs;
}
#endif
void task(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    turn();
    stopAcknowledgements();
    AudioOutput::endAi();
    portENTER_CRITICAL(&lock);
    const bool stopping = cancelRequested;
    const bool broken = fault;
    const bool keptAlive = keepAliveError;
    keepAliveError = false;
    if (!stopping) {
      // A kept-alive turn error leaves the socket usable for the next turn.
      failureNeedsReconnect = broken && !keptAlive;
      conversation.status.workerActive = false;
    }
    portEXIT_CRITICAL(&lock);
    if (stopping) {
      const bool confirmed = cancelTurn();
      portENTER_CRITICAL(&lock);
      cancelRequested = false;
      cancelNeedsReconnect = !confirmed;
      if (confirmed && conversation.status.stage == VoiceStage::Cancelling)
        conversation.transition(VoiceStage::Ready, uptime_ms(), "HOLD TO TALK");
      conversation.status.workerActive = false;
      portEXIT_CRITICAL(&lock);
      continue;
    }
#if !APP_DIAGNOSTICS_ENABLED
    if (broken) ESP_LOGE(LogTags::Ws, "Turn failed; see device status for the error code");
#endif
  }
}
}

bool VoiceWs::configFits(const char *url, const char *token) {
  return strlen(url) < sizeof(uri) && strlen(token) <= 256;
}

bool VoiceWs::begin(const char *url, const char *token, const char *session, bool connected) {
  networkConnected = connected;
  if (worker) return true;
  if (!configFits(url, token) || strpbrk(token, "\r\n")) {
    state(VoiceStage::Error, "WS CONFIG INVALID"); return false;
  }
  DeviceCommands::begin();
  snprintf(uri, sizeof(uri), "%s", url);
  snprintf(headers, sizeof(headers), "X-Device-Token: %s\r\nX-Session-Id: %s\r\n", token, session);
  conversation.recording.attach(static_cast<int16_t *>(heap_caps_malloc(kRecordFrames * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
  receiveBuffer = static_cast<uint8_t *>(heap_caps_malloc(kReceiveBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  jsonBuffer = static_cast<char *>(heap_caps_malloc(kJsonBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  events = xEventGroupCreate();
  if (!conversation.recording.data() || !receiveBuffer || !jsonBuffer || !events) goto failed;
  {
    esp_websocket_client_config_t config{};
    config.uri = uri; config.headers = headers; config.crt_bundle_attach = esp_crt_bundle_attach;
    config.buffer_size = 2048; config.task_stack = TaskConfig::WS_CLIENT_STACK; config.task_prio = TaskConfig::WS_CLIENT_PRIORITY;
    config.reconnect_timeout_ms = 3000; config.network_timeout_ms = 10000;
    config.ping_interval_sec = 20; config.pingpong_timeout_sec = 20;
    config.enable_close_reconnect = true;
    client = esp_websocket_client_init(&config);
  }
  if (!client || esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY, event, nullptr) != ESP_OK)
    goto failed;
  if (networkConnected && esp_websocket_client_start(client) != ESP_OK) goto failed;
  if (xTaskCreateWithCaps(acknowledgeTask, "ai-ws-ack", TaskConfig::ACK_STACK, nullptr,
                         TaskConfig::VOICE_PRIORITY, &acknowledger,
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) goto failed;
  if (xTaskCreateWithCaps(task, "ai-ws", TaskConfig::WS_STACK, nullptr,
                         TaskConfig::VOICE_PRIORITY, &worker,
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) goto failed;
  portENTER_CRITICAL(&lock);
  captureEnabled = true;
  portEXIT_CRITICAL(&lock);
  state(networkConnected ? VoiceStage::Ready : VoiceStage::Error,
        networkConnected ? "HOLD TO TALK" : "WIFI OFFLINE");
  return true;
failed:
  if (acknowledger) { vTaskDeleteWithCaps(acknowledger); acknowledger = nullptr; }
  if (client) { esp_websocket_client_stop(client); esp_websocket_client_destroy(client); client = nullptr; }
  if (events) { vEventGroupDelete(events); events = nullptr; }
  heap_caps_free(conversation.recording.data()); conversation.recording.attach(nullptr);
  heap_caps_free(receiveBuffer); receiveBuffer = nullptr;
  heap_caps_free(jsonBuffer); jsonBuffer = nullptr;
  state(VoiceStage::Error, "WS INITIALIZATION FAILED"); return false;
}
void VoiceWs::setNetworkConnected(bool connected) {
  if (connected == networkConnected) return;
  networkConnected = connected;
  if (!client || !worker) return;
  if (connected) {
    if (esp_websocket_client_start(client) == ESP_OK)
      state(VoiceStage::Ready, "HOLD TO TALK");
    else
      state(VoiceStage::Error, "WS START FAILED");
  } else {
    fail("WIFI OFFLINE");
    esp_websocket_client_stop(client);
    state(VoiceStage::Error, "WIFI OFFLINE");
  }
}
bool VoiceWs::autoEndReady() {
  portENTER_CRITICAL(&lock);
  const bool ready = protocolV2 && capAutoEnd;
  portEXIT_CRITICAL(&lock);
  return ready;
}
void VoiceWs::start(bool wifiConnected, VoiceAssistant::Trigger trigger) {
  if (!worker || busy()) return;
  if (!networkConnected || !wifiConnected) { state(VoiceStage::Error, "WIFI OFFLINE"); return; }
  // Read NVS on the controller's internal stack before waking the PSRAM task.
  const auto settings = Settings::load();
  if (!Microphone::startCapture()) { state(VoiceStage::Error, "MIC NOT READY"); return; }
  portENTER_CRITICAL(&lock);
  receivedBytes = consumedBytes = 0;
  inputFinished = fault = audioStarted = audioEnded = serverDone = false; sampleRate = 0;
  acknowledgementBytes = 0; acknowledgementsEnabled = true;
  cancelRequested = false;
  currentTurnId[0] = 0;
  pendingCommand.used = false;
  contextVolume = settings.volume;
  contextLightEnabled = settings.lightEnabled;
  turnTrigger = trigger;
  conversation.start(uptime_ms(), true);
  if (trigger == VoiceAssistant::Trigger::Wake) {
    size_t frames = 0;
    const auto *lead = VoiceWake::leadAudio(frames);
    if (frames) conversation.capture(lead, frames);
  }
#if APP_DIAGNOSTICS_ENABLED
  diagnostics.turnStartedAt = conversation.status.stageStartedMs;
#endif
  portEXIT_CRITICAL(&lock);
  xTaskNotifyGive(worker);
}
void VoiceWs::finish() {
  if (!worker) return;
  portENTER_CRITICAL(&lock);
  const bool active = conversation.status.stage == VoiceStage::Recording;
  if (active) { inputFinished = true; conversation.beginUpload(uptime_ms()); }
  const bool shortRecording = active && conversation.recording.frames() < VoiceFormat::MIN_RECORD_FRAMES;
  portEXIT_CRITICAL(&lock);
  if (shortRecording) fail("TOO SHORT");
}
void VoiceWs::cancel() {
  if (!worker) return;
  portENTER_CRITICAL(&lock);
  const auto stage = conversation.status.stage;
  if (!conversation.status.workerActive || fault ||
      (stage != VoiceStage::Recording && stage != VoiceStage::Uploading && stage != VoiceStage::Playing)) {
    portEXIT_CRITICAL(&lock);
    return;
  }
  cancelRequested = true;
  conversation.transition(VoiceStage::Cancelling, uptime_ms(), "STOPPING");
  portEXIT_CRITICAL(&lock);
  AudioOutput::endAi();
}
void VoiceWs::end() {
  portENTER_CRITICAL(&lock);
  captureEnabled = false;
  conversation.status.workerActive = false;
  cancelNeedsReconnect = false;
  failureNeedsReconnect = false;
  portEXIT_CRITICAL(&lock);
  if (client) {
    esp_websocket_client_stop(client);
    esp_websocket_client_destroy(client);
    client = nullptr;
  }
  if (acknowledger) { vTaskDeleteWithCaps(acknowledger); acknowledger = nullptr; }
  if (worker) { vTaskDeleteWithCaps(worker); worker = nullptr; }
  if (events) { vEventGroupDelete(events); events = nullptr; }
  if (conversation.recording.data()) {
    heap_caps_free(conversation.recording.data());
    conversation.recording.attach(nullptr);
  }
  heap_caps_free(receiveBuffer);
  receiveBuffer = nullptr;
  heap_caps_free(jsonBuffer);
  jsonBuffer = nullptr;
  state(VoiceStage::Disabled, "AI VOICE OFF");
}
void VoiceWs::update(uint32_t now) {
  if (!worker) return;
  processCommand();
  helloPending();
#if APP_DIAGNOSTICS_ENABLED
  reportDiagnostics();
#endif
  portENTER_CRITICAL(&lock);
  const bool restartFailedTurn = failureNeedsReconnect;
  failureNeedsReconnect = false;
  portEXIT_CRITICAL(&lock);
  if (restartFailedTurn && networkConnected) {
    esp_websocket_client_stop(client);
    if (esp_websocket_client_start(client) != ESP_OK)
      state(VoiceStage::Error, "WS START FAILED");
  }
  const VoiceStatus voice = status();
  if (voice.stage == VoiceStage::Cancelling && !voice.workerActive) {
    portENTER_CRITICAL(&lock);
    const bool restart = cancelNeedsReconnect;
    cancelNeedsReconnect = false;
    portEXIT_CRITICAL(&lock);
    if (restart && networkConnected) {
      esp_websocket_client_stop(client);
      xEventGroupClearBits(events, kConnected | kReady | kRecordingReady | kCancelled);
      state(VoiceStage::Cancelling, "RECONNECTING");
      if (esp_websocket_client_start(client) != ESP_OK)
        state(VoiceStage::Error, "WS START FAILED");
    } else if ((xEventGroupGetBits(events) & (kConnected | kReady)) == (kConnected | kReady)) {
      state(VoiceStage::Ready, "HOLD TO TALK");
    }
  }
  if (voice.stage == VoiceStage::Recording && now - voice.stageStartedMs >= VoiceFormat::MAX_RECORD_MS) finish();
  if (voice.stage == VoiceStage::Done && !voice.workerActive && now - voice.stageStartedMs >= VoiceFormat::DONE_HOLD_MS) state(VoiceStage::Ready, "HOLD TO TALK");
}
VoiceStatus VoiceWs::status() {
  portENTER_CRITICAL(&lock);
  VoiceStatus value = conversation.status;
  if (sampleRate && value.stage == VoiceStage::Playing) {
    value.playedMs = acknowledgementBytes * 500ULL / sampleRate;
    value.playbackDurationKnown = audioEnded && receivedBytes != 0;
    if (value.playbackDurationKnown)
      value.playbackPercent = acknowledgementBytes * 100ULL / receivedBytes;
  }
  portEXIT_CRITICAL(&lock);
  value.speakerLevel = value.stage == VoiceStage::Playing ? AudioOutput::aiLevel() : 0;
  return value;
}
bool VoiceWs::busy() {
  portENTER_CRITICAL(&lock);
  const bool active = conversation.busy();
  portEXIT_CRITICAL(&lock);
  return active;
}

void VoiceWs::attachMicrophone() { Microphone::setPcmSink(capture, nullptr); }
bool VoiceWs::ready() {
  return events && (xEventGroupGetBits(events) & (kConnected | kReady)) == (kConnected | kReady);
}
