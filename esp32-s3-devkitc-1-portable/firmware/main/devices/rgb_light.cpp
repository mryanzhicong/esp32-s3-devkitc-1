#include "diagnostics/logging.h"
#include "devices/rgb_light.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"
#include "esp_rom_sys.h"
#include <stdio.h>

namespace {
constexpr gpio_num_t kLedPin = GPIO_NUM_38;
struct Color { uint8_t red, green, blue; };
constexpr Color kColors[RgbLight::COLOR_COUNT] = {
    {255, 0, 0}, {255, 90, 0},
    {255, 220, 0}, {0, 255, 0},
    {0, 255, 255}, {0, 0, 255},
    {128, 0, 255}, {255, 0, 100},
    {255, 255, 255}};
rmt_channel_handle_t channel = nullptr;
rmt_encoder_handle_t encoder = nullptr;
bool ready = false;
uint8_t pixels[3] = {};
uint8_t lastPixels[3] = {};
bool outputCached = false;
constexpr unsigned kResetUs = 300;
}

bool RgbLight::begin() {
  rmt_tx_channel_config_t tx{};
  tx.gpio_num = kLedPin;
  tx.clk_src = RMT_CLK_SRC_DEFAULT;
  tx.resolution_hz = 10000000;
  tx.mem_block_symbols = 64;
  tx.trans_queue_depth = 1;
  esp_err_t err = rmt_new_tx_channel(&tx, &channel);
  if (err == ESP_OK) {
    rmt_bytes_encoder_config_t bytes{};
    bytes.bit0.duration0 = 3;
    bytes.bit0.level0 = 1;
    bytes.bit0.duration1 = 9;
    bytes.bit0.level1 = 0;
    bytes.bit1.duration0 = 9;
    bytes.bit1.level0 = 1;
    bytes.bit1.duration1 = 3;
    bytes.bit1.level1 = 0;
    bytes.flags.msb_first = 1;
    err = rmt_new_bytes_encoder(&bytes, &encoder);
  }
  if (err == ESP_OK) err = rmt_enable(channel);
  ready = err == ESP_OK;
  if (!ready) ESP_LOGE(LogTags::Light, "RGB init failed: %s", esp_err_to_name(err));
  outputCached = false;
  return ready;
}

void RgbLight::invalidateOutputCache() { outputCached = false; }

bool RgbLight::set(bool enabled, uint8_t color, uint8_t brightnessPercent) {
  const Color &selected = kColors[color < COLOR_COUNT ? color : 0];
  return setRgb(enabled, (uint32_t(selected.red) << 16) | (uint32_t(selected.green) << 8) |
                         selected.blue, brightnessPercent);
}

bool RgbLight::setRgb(bool enabled, uint32_t color, uint8_t brightnessPercent) {
  if (!ready) return false;
  const Color selected{static_cast<uint8_t>(color >> 16), static_cast<uint8_t>(color >> 8),
                       static_cast<uint8_t>(color)};
  // Map 0-100% to the full 8-bit brightness range, then apply the selected color.
  const uint16_t level = enabled ?
      (static_cast<uint16_t>(brightnessPercent > 100 ? 100 : brightnessPercent) *
       255 + 50) / 100 : 0;
  // The board's WS2812 expects GRB byte order.
  pixels[0] = (selected.green * level + 127) / 255;
  pixels[1] = (selected.red * level + 127) / 255;
  pixels[2] = (selected.blue * level + 127) / 255;
  if (outputCached && pixels[0] == lastPixels[0] && pixels[1] == lastPixels[1] &&
      pixels[2] == lastPixels[2]) return true;
  rmt_transmit_config_t config{};
  esp_err_t err = rmt_transmit(channel, encoder, pixels, sizeof(pixels), &config);
  if (err == ESP_OK) err = rmt_tx_wait_all_done(channel, 20);
  // RMT leaves the line low after TX. Hold that level long enough to latch the frame.
  if (err == ESP_OK) esp_rom_delay_us(kResetUs);
  if (err != ESP_OK) {
    outputCached = false;
    ESP_LOGE(LogTags::Light, "RGB update failed: %s", esp_err_to_name(err));
    return false;
  }
  for (int i = 0; i < 3; ++i) lastPixels[i] = pixels[i];
  outputCached = true;
  return true;
}
