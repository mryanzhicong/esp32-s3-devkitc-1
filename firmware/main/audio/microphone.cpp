#include "diagnostics/logging.h"
#include "audio/microphone.h"
#include "core/task_config.h"
#include "voice/audio_format.h"
#include "board/board_config.h"
#include "core/config.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <atomic>
#include <math.h>
#include <stdio.h>

namespace {
constexpr size_t kFrames = 128;
i2s_chan_handle_t rx = nullptr;
SemaphoreHandle_t captureLock = nullptr;
TaskHandle_t captureTask = nullptr;
bool capturing = false;
Microphone::PcmSink monitor = nullptr;
std::atomic<bool> stopRequested{true};
std::atomic<bool> monitorChangePending{false};
portMUX_TYPE statusLock = portMUX_INITIALIZER_UNLOCKED;
MicrophoneStatus latest;
Microphone::PcmSink pcmSink = nullptr;
void *pcmSinkContext = nullptr;
uint8_t meter(float amplitude) {
  if(amplitude<=0)return 0;
  float db=20.0f*log10f(amplitude);
  int value=lroundf((db+90.0f)*100.0f/60.0f);
  return value<0?0:value>100?100:value;
}
void task(void *) {
  int32_t samples[kFrames*2];
  bool readErrorReported = false;
  for (;;) {
    // Let the controller acquire captureLock between reads when it changes modes.
    if (monitorChangePending.load()) vTaskDelay(1);
    xSemaphoreTake(captureLock, portMAX_DELAY);
    if (!capturing || (stopRequested.load() && !monitor)) {
      xSemaphoreGive(captureLock);
      readErrorReported = false;
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      continue;
    }
    size_t bytes=0;
    const auto error = i2s_channel_read(rx, samples, sizeof samples, &bytes, 20);
    if (error != ESP_OK || !bytes) {
      portENTER_CRITICAL(&statusLock);
      latest.receiving=false;latest.level=0;
      portEXIT_CRITICAL(&statusLock);
      xSemaphoreGive(captureLock);
      if (error != ESP_OK && error != ESP_ERR_TIMEOUT && !readErrorReported) {
        ESP_LOGW(LogTags::Microphone, "I2S read failed: %s", esp_err_to_name(error));
        readErrorReported = true;
      }
      vTaskDelay(pdMS_TO_TICKS(10) + 1);
      continue;
    }
    readErrorReported = false;
    size_t count=bytes/(2*sizeof(int32_t));
    double energy[2]={};uint32_t raw[2]={};
    for(size_t i=0;i<count;++i)for(int ch=0;ch<2;++ch){
      int32_t word=samples[i*2+ch],value=word>>8;
      uint32_t absRaw=word<0?uint32_t(-int64_t(word)):uint32_t(word);
      energy[ch]+=double(value)*value;
      if(absRaw>raw[ch])raw[ch]=absRaw;
    }
    int ch=raw[1]>raw[0]?1:0;
    float rms=count?sqrt(energy[ch]/count)/8388608.0f:0;
    // Math/library work must not extend the interrupt-disabled section.
    const uint8_t level = meter(rms);
    portENTER_CRITICAL(&statusLock);
    latest.receiving=raw[0] || raw[1];
    latest.level=level;
    const auto sink = pcmSink;
    void *const sinkContext = pcmSinkContext;
    portEXIT_CRITICAL(&statusLock);
    if (monitor && count) {
      int16_t left[kFrames];
      for (size_t i = 0; i < count; ++i)
        left[i] = static_cast<int16_t>(samples[i * 2] >> 16);
      monitor(left, count, nullptr);
    }
    if (!stopRequested.load() && sink && count) {
      int16_t mono[kFrames];
      for (size_t i = 0; i < count; ++i)
        mono[i] = static_cast<int16_t>(samples[i * 2 + ch] >> 16);
      sink(mono, count, sinkContext);
    }
    xSemaphoreGive(captureLock);
    taskYIELD();
  }
}
}
bool Microphone::begin() {
  if (rx) return latest.ready;
  i2s_chan_config_t channel=I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1,I2S_ROLE_MASTER);
  if(i2s_new_channel(&channel,nullptr,&rx)!=ESP_OK)return false;
  i2s_std_config_t cfg{};
  i2s_std_clk_config_t clock=I2S_STD_CLK_DEFAULT_CONFIG(VoiceFormat::INPUT_RATE);
  i2s_std_slot_config_t slot=I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,I2S_SLOT_MODE_STEREO);
  cfg.clk_cfg=clock;
  cfg.slot_cfg=slot;
  cfg.gpio_cfg.mclk=I2S_GPIO_UNUSED;
  cfg.gpio_cfg.bclk=static_cast<gpio_num_t>(BoardPins::MIC_BCLK);
  cfg.gpio_cfg.ws=static_cast<gpio_num_t>(BoardPins::MIC_WS);
  cfg.gpio_cfg.dout=I2S_GPIO_UNUSED;
  cfg.gpio_cfg.din=static_cast<gpio_num_t>(BoardPins::MIC_SD);
  if(i2s_channel_init_std_mode(rx,&cfg)!=ESP_OK) {
    i2s_del_channel(rx); rx = nullptr; return false;
  }
  captureLock = xSemaphoreCreateMutex();
  if (!captureLock ||
      xTaskCreate(task, "mic-capture", TaskConfig::MICROPHONE_STACK, nullptr,
                  TaskConfig::MICROPHONE_PRIORITY, &captureTask) != pdPASS) {
    if (captureLock) vSemaphoreDelete(captureLock);
    captureLock = nullptr;
    i2s_del_channel(rx);
    rx = nullptr;
    return false;
  }
  portENTER_CRITICAL(&statusLock);latest.ready=true;portEXIT_CRITICAL(&statusLock);
  ESP_LOGI(LogTags::Microphone, "I2S 16 kHz / 32-bit / both channels ready");
  return true;
}
bool Microphone::startCapture() {
  if (!captureLock) return false;
  xSemaphoreTake(captureLock, portMAX_DELAY);
  stopRequested.store(false);
  if (!capturing) capturing = i2s_channel_enable(rx) == ESP_OK;
  const bool started = capturing;
  xSemaphoreGive(captureLock);
  if (started) xTaskNotifyGive(captureTask);
  return started;
}

void Microphone::stopCapture() {
  if (!captureLock || stopRequested.exchange(true)) return;
  xSemaphoreTake(captureLock, portMAX_DELAY);
  if (capturing && !monitor) {
    capturing = false;
    const auto result = i2s_channel_disable(rx);
    if (result != ESP_OK)
      ESP_LOGE(LogTags::Microphone, "I2S stop failed: %s", esp_err_to_name(result));
    portENTER_CRITICAL(&statusLock);
    latest.receiving = false;
    latest.level = 0;
    portEXIT_CRITICAL(&statusLock);
  }
  xSemaphoreGive(captureLock);
}

MicrophoneStatus Microphone::status() {
  portENTER_CRITICAL(&statusLock);MicrophoneStatus copy=latest;portEXIT_CRITICAL(&statusLock);
  return copy;
}
void Microphone::setPcmSink(PcmSink sink, void *context) {
  portENTER_CRITICAL(&statusLock);
  pcmSink = sink;
  pcmSinkContext = context;
  portEXIT_CRITICAL(&statusLock);
}

bool Microphone::setMonitor(PcmSink sink) {
  if (!captureLock) return false;
  monitorChangePending.store(true);
  xSemaphoreTake(captureLock, portMAX_DELAY);
  monitorChangePending.store(false);
  if (sink && !capturing) capturing = i2s_channel_enable(rx) == ESP_OK;
  monitor = capturing ? sink : nullptr;
  if (!sink && capturing && stopRequested.load()) {
    capturing = false;
    i2s_channel_disable(rx);
    portENTER_CRITICAL(&statusLock);
    latest.receiving = false;
    latest.level = 0;
    portEXIT_CRITICAL(&statusLock);
  }
  const bool started = monitor != nullptr;
  xSemaphoreGive(captureLock);
  if (started) xTaskNotifyGive(captureTask);
  return started;
}
