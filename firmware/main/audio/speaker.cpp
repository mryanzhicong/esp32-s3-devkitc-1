#include "diagnostics/logging.h"
#include "audio/speaker.h"
#include "board/board_config.h"
#include "core/config.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <math.h>
#include <stdio.h>

namespace {
constexpr uint32_t kDefaultRate = 16000;
constexpr size_t kAiBlockFrames = 256;
i2s_chan_handle_t tx = nullptr;
SemaphoreHandle_t outputMutex = nullptr;
portMUX_TYPE requestLock = portMUX_INITIALIZER_UNLOCKED;
uint32_t currentRate = kDefaultRate;
bool initialized = false;
bool outputEnabled = true;
uint8_t outputVolume = 12;
bool aiRequested = false;
bool aiReserved = false;
uint8_t aiOutputLevel = 0;

void setAiLevel(uint8_t level) {
  portENTER_CRITICAL(&requestLock);
  aiOutputLevel = level;
  portEXIT_CRITICAL(&requestLock);
}

void setRequested(bool value) {
  portENTER_CRITICAL(&requestLock);
  aiRequested = value;
  portEXIT_CRITICAL(&requestLock);
}

bool setRate(uint32_t rate) {
  if (rate == currentRate) return true;
  if (i2s_channel_disable(tx) != ESP_OK) return false;
  i2s_std_clk_config_t clock = I2S_STD_CLK_DEFAULT_CONFIG(rate);
  if (i2s_channel_reconfig_std_clock(tx, &clock) != ESP_OK) {
    i2s_channel_enable(tx);
    return false;
  }
  if (i2s_channel_enable(tx) != ESP_OK) return false;
  currentRate = rate;
  return true;
}

bool writeStereo(const int16_t *pcm, size_t frames) {
  size_t bytes = 0;
  const size_t wanted = frames * 2 * sizeof(int16_t);
  return i2s_channel_write(tx, pcm, wanted, &bytes, 1000) == ESP_OK &&
         bytes == wanted;
}
}

bool AudioOutput::begin() {
  if (initialized) return true;
  gpio_config_t gpio{};
  gpio.pin_bit_mask = 1ULL << BoardPins::AMP_SD;
  gpio.mode = GPIO_MODE_OUTPUT;
  if (gpio_config(&gpio) != ESP_OK) return false;
  gpio_set_level(static_cast<gpio_num_t>(BoardPins::AMP_SD), 0);
  outputMutex = xSemaphoreCreateMutex();
  if (!outputMutex) return false;
  i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  channel.auto_clear_after_cb = true;  // Stream starvation sends silence, not a repeated DMA buffer.
  if (i2s_new_channel(&channel, &tx, nullptr) != ESP_OK) {
    vSemaphoreDelete(outputMutex);
    outputMutex = nullptr;
    return false;
  }
  i2s_std_config_t cfg{};
  cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kDefaultRate);
  cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
      I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  cfg.gpio_cfg.bclk = static_cast<gpio_num_t>(BoardPins::AMP_BCLK);
  cfg.gpio_cfg.ws = static_cast<gpio_num_t>(BoardPins::AMP_LRC);
  cfg.gpio_cfg.dout = static_cast<gpio_num_t>(BoardPins::AMP_DIN);
  cfg.gpio_cfg.din = I2S_GPIO_UNUSED;
  if (i2s_channel_init_std_mode(tx, &cfg) != ESP_OK ||
      i2s_channel_enable(tx) != ESP_OK) {
    i2s_del_channel(tx);
    tx = nullptr;
    vSemaphoreDelete(outputMutex);
    outputMutex = nullptr;
    return false;
  }
  initialized = true;
  ESP_LOGI(LogTags::Speaker, "I2S speaker ready");
  return true;
}

void AudioOutput::setEnabled(bool enabled) {
  if (!outputMutex) { outputEnabled = enabled; return; }
  xSemaphoreTake(outputMutex, portMAX_DELAY);
  outputEnabled = enabled;
  if (!enabled) gpio_set_level(static_cast<gpio_num_t>(BoardPins::AMP_SD), 0);
  xSemaphoreGive(outputMutex);
}

void AudioOutput::setVolume(uint8_t percent) {
  if (!outputMutex) { outputVolume = percent > 100 ? 100 : percent; return; }
  xSemaphoreTake(outputMutex, portMAX_DELAY);
  outputVolume = percent > 100 ? 100 : percent;
  if (!outputVolume) gpio_set_level(static_cast<gpio_num_t>(BoardPins::AMP_SD), 0);
  xSemaphoreGive(outputMutex);
}

bool AudioOutput::beginAi() {
  if (!initialized) return false;
  setAiLevel(0);
  portENTER_CRITICAL(&requestLock);
  if (aiRequested) {
    portEXIT_CRITICAL(&requestLock);
    return false;
  }
  aiRequested = true;
  portEXIT_CRITICAL(&requestLock);
  xSemaphoreTake(outputMutex, portMAX_DELAY);
  aiReserved = outputEnabled && outputVolume;
  if (aiReserved)
    gpio_set_level(static_cast<gpio_num_t>(BoardPins::AMP_SD), 0);
  else setRequested(false);
  xSemaphoreGive(outputMutex);
  return aiReserved;
}

bool AudioOutput::writeAiPcm(const int16_t *mono, size_t frames,
                             uint32_t sampleRate) {
  if (!initialized || !mono || !frames || sampleRate < 8000 || sampleRate > 48000)
    return false;
  int16_t stereo[kAiBlockFrames * 2];
  for (size_t pos = 0; pos < frames; pos += kAiBlockFrames) {
    const size_t count = frames - pos < kAiBlockFrames ? frames - pos : kAiBlockFrames;
    xSemaphoreTake(outputMutex, portMAX_DELAY);
    if (!aiReserved || !outputEnabled || !outputVolume || !setRate(sampleRate)) {
      xSemaphoreGive(outputMutex);
      return false;
    }
    uint32_t peak = 0;
    for (size_t i = 0; i < count; ++i) {
      const int16_t value = static_cast<int16_t>(
          static_cast<int32_t>(mono[pos + i]) * outputVolume / 100);
      stereo[i * 2] = value;
      stereo[i * 2 + 1] = value;
      const uint32_t magnitude = value < 0 ? -static_cast<int32_t>(value)
                                           : static_cast<int32_t>(value);
      if (magnitude > peak) peak = magnitude;
    }
    gpio_set_level(static_cast<gpio_num_t>(BoardPins::AMP_SD), 1);
    const bool ok = writeStereo(stereo, count);
    xSemaphoreGive(outputMutex);
    if (!ok) {
      setAiLevel(0);
      return false;
    }
    const float db = peak ? 20.0f * log10f(static_cast<float>(peak) / 32768.0f)
                          : -60.0f;
    const int level = static_cast<int>((db + 60.0f) * (100.0f / 60.0f));
    setAiLevel(static_cast<uint8_t>(level < 0 ? 0 : level > 100 ? 100 : level));
  }
  return true;
}

void AudioOutput::endAi() {
  setAiLevel(0);
  if (!initialized) return;
  xSemaphoreTake(outputMutex, portMAX_DELAY);
  if (aiReserved) {
    gpio_set_level(static_cast<gpio_num_t>(BoardPins::AMP_SD), 0);
    aiReserved = false;
  }
  setRequested(false);
  xSemaphoreGive(outputMutex);
}

uint8_t AudioOutput::aiLevel() {
  portENTER_CRITICAL(&requestLock);
  const uint8_t level = aiOutputLevel;
  portEXIT_CRITICAL(&requestLock);
  return level;
}
