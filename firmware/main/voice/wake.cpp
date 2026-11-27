#include "voice/wake.h"

#include "audio/microphone.h"
#include "esp_afe_sr_models.h"
#include "esp_partition.h"
#include "model_path.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include <algorithm>
#include <atomic>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr const char *Tag = "VoiceWake";
constexpr size_t LeadFrames = 1600;
constexpr size_t InputBytes = 8192;
constexpr TickType_t Poll = pdMS_TO_TICKS(20) + 1;

srmodel_list_t *models = nullptr;
const esp_afe_sr_iface_t *afe = nullptr;
esp_afe_sr_data_t *engine = nullptr;
StreamBufferHandle_t input = nullptr;
SemaphoreHandle_t exited = nullptr;
int16_t *frame = nullptr;
int16_t lead[LeadFrames];
size_t leadFrames = 0;
size_t frameBytes = 0;
std::atomic<bool> armed{false};
std::atomic<bool> detected{false};
std::atomic<bool> resetPending{false};
std::atomic<bool> stop{false};
bool attached = false;
bool attempted = false;
bool sensitivity = false;

void monitor(const int16_t *samples, size_t frames, void *) {
  if (detected.load()) {
    const size_t count = std::min(frames, LeadFrames - leadFrames);
    memcpy(lead + leadFrames, samples, count * sizeof(*samples));
    leadFrames += count;
  } else if (armed.load() && xStreamBufferSpacesAvailable(input) >= frames * sizeof(*samples)) {
    xStreamBufferSend(input, samples, frames * sizeof(*samples), 0);
  }
}

void worker(void *) {
  size_t used = 0;
  while (!stop.load()) {
    if (resetPending.exchange(false)) {
      // A pause may have left partial input or pending inference results.
      while (xStreamBufferReceive(input, frame, frameBytes, 0)) {}
      used = 0;
      afe->reset_buffer(engine);
      if (armed.load()) detected.store(false);
    }
    if (!armed.load() || detected.load()) {
      vTaskDelay(Poll);
      continue;
    }
    used += xStreamBufferReceive(input, reinterpret_cast<uint8_t *>(frame) + used,
                                 frameBytes - used, Poll);
    if (used == frameBytes) {
      for (size_t i = 0; i < frameBytes / sizeof(*frame); ++i)
        frame[i] = static_cast<int16_t>(std::clamp(4 * int(frame[i]), -32768, 32767));
      afe->feed(engine, frame);
      used = 0;
    }
    const auto *result = afe->fetch_with_delay(engine, 0);
    if (result && result->ret_value == ESP_OK && result->wakeup_state == WAKENET_DETECTED &&
        armed.load() && !resetPending.load()) {
      detected.store(true);
    }
  }
  xSemaphoreGive(exited);
  vTaskDelete(nullptr);
}

void release() {
  if (engine) afe->destroy(engine);
  if (models) esp_srmodel_deinit(models);
  if (input) vStreamBufferDelete(input);
  if (exited) vSemaphoreDelete(exited);
  free(frame);
  engine = nullptr;
  models = nullptr;
  input = nullptr;
  exited = nullptr;
  frame = nullptr;
}

bool initialize(bool sensitive) {
  const auto *partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                   ESP_PARTITION_SUBTYPE_ANY, "model");
  // A newly partitioned device or an app-only upgrade may lack the model.
  uint32_t modelCount = 0;
  if (!partition || esp_partition_read(partition, 0, &modelCount, sizeof(modelCount)) != ESP_OK ||
      !modelCount || modelCount > 64) return false;
  models = esp_srmodel_init("model");
  auto *wakeModel = models ? esp_srmodel_filter(models, ESP_WN_PREFIX, "nihaoxiaoxin") : nullptr;
  if (!wakeModel) return false;
  auto *config = afe_config_init("M", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
  if (!config) return false;
  config->wakenet_model_name = wakeModel;
  config->wakenet_mode = DET_MODE_95;
  config->afe_perferred_core = 1;
  config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
  afe = esp_afe_handle_from_config(config);
  if (afe) engine = afe->create_from_config(config);
  afe_config_free(config);
  if (!engine) return false;
  if (sensitive) afe->set_wakenet_threshold(engine, 1, 0.5f);
  const int frames = afe->get_feed_chunksize(engine);
  if (frames <= 0 || frames > 2048) return false;
  frameBytes = frames * sizeof(int16_t);
  frame = static_cast<int16_t *>(malloc(frameBytes));
  input = xStreamBufferCreate(InputBytes, 1);
  exited = xSemaphoreCreateBinary();
  stop.store(false);
  return frame && input && exited &&
         xTaskCreatePinnedToCore(worker, "wake-afe", 6144, nullptr, 3, nullptr, 1) == pdPASS;
}

void shutdown() {
  VoiceWake::pause();
  if (engine) {
    stop.store(true);
    xSemaphoreTake(exited, portMAX_DELAY);
  }
  release();
  attempted = false;
}
}

bool VoiceWake::update(bool enabled, bool allowed, bool sensitive) {
  if (!enabled || sensitivity != sensitive) {
    if (attempted) shutdown();
    sensitivity = sensitive;
  }
  if (!allowed) {
    pause();
    return false;
  }
  if (!attempted) {
    attempted = true;
    if (!initialize(sensitive)) {
      release();
      ESP_LOGW(Tag, "Wake word unavailable; flash the ESP-SR model partition");
    }
  }
  if (!engine) return false;
  if (!attached) {
    leadFrames = 0;
    detected.store(false);
    resetPending.store(true);
    armed.store(true);
    attached = Microphone::setMonitor(monitor);
    if (!attached) armed.store(false);
    return false;
  }
  return detected.load();
}

void VoiceWake::pause() {
  if (!attached) return;
  armed.store(false);
  Microphone::setMonitor(nullptr);
  attached = false;
}

bool VoiceWake::listening() { return attached; }
const int16_t *VoiceWake::leadAudio(size_t &frames) {
  frames = leadFrames;
  return lead;
}
