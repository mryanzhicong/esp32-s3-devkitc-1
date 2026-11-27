#include "voice/wake.h"

#include "audio/microphone.h"
#include "esp_afe_sr_models.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "model_path.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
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
StaticStreamBuffer_t inputControl;
uint8_t *inputStorage = nullptr;
SemaphoreHandle_t exited = nullptr;
TaskHandle_t workerTask = nullptr;
int16_t *frame = nullptr;
int16_t lead[LeadFrames];
size_t leadFrames = 0;
size_t frameBytes = 0;
std::atomic<bool> armed{false};
std::atomic<bool> detected{false};
std::atomic<bool> resetPending{false};
std::atomic<bool> stop{false};
std::atomic<bool> maintenancePause{false};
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
    if (used != frameBytes) continue;
    for (size_t i = 0; i < frameBytes / sizeof(*frame); ++i)
      frame[i] = static_cast<int16_t>(std::clamp(4 * int(frame[i]), -32768, 32767));
    afe->feed(engine, frame);
    used = 0;
    const auto *result = afe->fetch_with_delay(engine, Poll);
    if (result && result->ret_value == ESP_OK && result->wakeup_state == WAKENET_DETECTED &&
        armed.load() && !resetPending.load()) {
      detected.store(true);
    }
  }
  xSemaphoreGive(exited);
  vTaskSuspend(nullptr);
}

void release() {
  if (engine) afe->destroy(engine);
  if (models) esp_srmodel_deinit(models);
  if (input) vStreamBufferDelete(input);
  heap_caps_free(inputStorage);
  if (exited) vSemaphoreDelete(exited);
  free(frame);
  engine = nullptr;
  models = nullptr;
  input = nullptr;
  inputStorage = nullptr;
  exited = nullptr;
  frame = nullptr;
}

bool initialize(bool sensitive) {
  const auto *partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                   ESP_PARTITION_SUBTYPE_ANY, "model");
  // A newly partitioned device or an app-only upgrade may lack the model.
  uint32_t modelCount = 0;
  if (!partition) {
    ESP_LOGW(Tag, "Missing model partition");
    return false;
  }
  const esp_err_t read = esp_partition_read(partition, 0, &modelCount, sizeof(modelCount));
  if (read != ESP_OK || !modelCount || modelCount > 64) {
    ESP_LOGW(Tag, "Invalid model partition header: read=%s, model_count=%lu",
             esp_err_to_name(read), static_cast<unsigned long>(modelCount));
    return false;
  }
  models = esp_srmodel_init("model");
  auto *wakeModel = models ? esp_srmodel_filter(models, ESP_WN_PREFIX, "nihaoxiaoxin") : nullptr;
  if (!wakeModel) {
    ESP_LOGW(Tag, "WakeNet model nihaoxiaoxin missing");
    return false;
  }
  auto *config = afe_config_init("M", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
  if (!config) {
    ESP_LOGW(Tag, "Could not allocate AFE configuration");
    return false;
  }
  config->wakenet_model_name = wakeModel;
  config->wakenet_mode = DET_MODE_95;
  // WakeNet detects the keyword locally. The gateway ends the recording.
  config->vad_init = false;
  config->afe_perferred_core = 1;
  config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
  afe = esp_afe_handle_from_config(config);
  if (afe) engine = afe->create_from_config(config);
  afe_config_free(config);
  if (!engine) {
    ESP_LOGW(Tag, "Could not create AFE engine");
    return false;
  }
  if (sensitive) afe->set_wakenet_threshold(engine, 1, 0.5f);
  const int frames = afe->get_feed_chunksize(engine);
  if (frames <= 0 || frames > 2048) {
    ESP_LOGW(Tag, "Unsupported AFE feed chunk: %d samples", frames);
    return false;
  }
  frameBytes = frames * sizeof(int16_t);
  constexpr uint32_t psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  frame = static_cast<int16_t *>(heap_caps_malloc(frameBytes, psram));
  // The mic task copies PCM into this buffer after the I2S DMA read. Keep the
  // buffer in PSRAM so wake can start after Wi-Fi and TLS use internal RAM.
  // Manage the storage explicitly: the IDF 6.1 WithCaps stream deletion path
  // calls the semaphore destructor and frees the stream control block twice.
  inputStorage = static_cast<uint8_t *>(heap_caps_malloc(InputBytes + 1, psram));
  if (inputStorage)
    input = xStreamBufferCreateStatic(InputBytes + 1, 1, inputStorage, &inputControl);
  exited = xSemaphoreCreateBinary();
  if (!frame || !input || !exited) {
    ESP_LOGW(Tag, "Wake allocation failed: frame=%d stream=%d semaphore=%d",
             frame != nullptr, input != nullptr, exited != nullptr);
    return false;
  }
  stop.store(false);
  const auto result =
      xTaskCreatePinnedToCoreWithCaps(worker, "wake-afe", 6144, nullptr, 3, &workerTask, 1, psram);
  if (result != pdPASS) {
    constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGW(Tag, "Wake task creation failed: result=%ld, internal_free=%u, largest=%u",
             static_cast<long>(result), static_cast<unsigned>(heap_caps_get_free_size(caps)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
    return false;
  }
  constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  ESP_LOGI(Tag, "Wake task started: feed_samples=%d, internal_free=%u, largest=%u", frames,
           static_cast<unsigned>(heap_caps_get_free_size(caps)),
           static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
  return true;
}

void shutdown() {
  if (attached) {
    armed.store(false);
    Microphone::setMonitor(nullptr);
    attached = false;
  }
  if (workerTask) {
    stop.store(true);
    xSemaphoreTake(exited, portMAX_DELAY);
    vTaskDeleteWithCaps(workerTask);
    workerTask = nullptr;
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
  if (!allowed || maintenancePause.load()) {
    pause();
    return false;
  }
  if (!attempted) {
    attempted = true;
    if (!initialize(sensitive)) {
      release();
    }
  }
  if (!engine) return false;
  if (!attached) {
    leadFrames = 0;
    detected.store(false);
    resetPending.store(true);
    armed.store(true);
    attached = Microphone::setMonitor(monitor);
    if (attached) {
      ESP_LOGI(Tag, "Wake microphone monitoring started");
    } else {
      armed.store(false);
    }
    return false;
  }
  if (!detected.load()) return false;
  ESP_LOGI(Tag, "Wake word detected");
  return true;
}

void VoiceWake::setMaintenancePause(bool paused) {
  maintenancePause.store(paused);
}

void VoiceWake::pause() {
  // While listening, ESP-SR still occupies internal RAM even with a PSRAM
  // worker stack. Return it before the voice transport starts sending audio.
  if (workerTask) shutdown();
}

bool VoiceWake::listening() { return attached; }
const int16_t *VoiceWake::leadAudio(size_t &frames) {
  frames = leadFrames;
  return lead;
}
