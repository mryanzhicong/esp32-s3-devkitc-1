#include "diagnostics/logging.h"
#include "display/screen.h"
#include "board/board_config.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <algorithm>
#include <stdio.h>
// ---------- TFT 驱动与整屏画布 ----------
namespace {
constexpr int kStripRows = 16;
GFXcanvas16 frame(AppSettings::DISPLAY_WIDTH, AppSettings::DISPLAY_HEIGHT);
esp_lcd_panel_io_handle_t io = nullptr;
esp_lcd_panel_handle_t panel = nullptr;
bool busReady = false;
bool faulted = false;
SemaphoreHandle_t transferDone = nullptr;
uint16_t *strip = nullptr;
bool initialized = false;
bool rotated = false;
// TFT backlight: 5 kHz, 8-bit PWM on the LEDC low-speed timer.
constexpr ledc_mode_t kBacklightSpeed = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t kBacklightTimer = LEDC_TIMER_0;
constexpr ledc_channel_t kBacklightChannel = LEDC_CHANNEL_0;
uint8_t screenBrightness = 100;
bool backlightOn = false;

esp_err_t setPanelRotation(bool rotated180) {
  const bool mirrored = !rotated180;
  const esp_err_t error = esp_lcd_panel_mirror(panel, mirrored, mirrored);
  if (error != ESP_OK) return error;
  return esp_lcd_panel_set_gap(panel, 0, mirrored ? AppSettings::DISPLAY_MIRRORED_Y_GAP : 0);
}

bool IRAM_ATTR onColorDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t *, void *ctx) {
  BaseType_t wake = pdFALSE;
  xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(ctx), &wake);
  return wake == pdTRUE;
}
}

bool DisplayDriver::begin() {
  if (initialized) return !faulted;
  const auto failed = []() {
    ledc_stop(kBacklightSpeed, kBacklightChannel, 0);
    if (panel) { esp_lcd_panel_del(panel); panel = nullptr; }
    if (io) { esp_lcd_panel_io_del(io); io = nullptr; }
    if (busReady) { spi_bus_free(SPI2_HOST); busReady = false; }
    heap_caps_free(strip); strip = nullptr;
    if (transferDone) { vSemaphoreDelete(transferDone); transferDone = nullptr; }
    frame.release();
    return false;
  };
  ledc_timer_config_t backlightTimer{};
  backlightTimer.speed_mode = kBacklightSpeed;
  backlightTimer.duty_resolution = LEDC_TIMER_8_BIT;
  backlightTimer.timer_num = kBacklightTimer;
  backlightTimer.freq_hz = 5000;
  backlightTimer.clk_cfg = LEDC_AUTO_CLK;
  if (ledc_timer_config(&backlightTimer) != ESP_OK) return false;
  ledc_channel_config_t backlightChannel{};
  backlightChannel.gpio_num = BoardPins::TFT_BACKLIGHT;
  backlightChannel.speed_mode = kBacklightSpeed;
  backlightChannel.channel = kBacklightChannel;
  backlightChannel.intr_type = LEDC_INTR_DISABLE;
  backlightChannel.timer_sel = kBacklightTimer;
  backlightChannel.duty = 0;
  backlightChannel.hpoint = 0;
  if (ledc_channel_config(&backlightChannel) != ESP_OK) return false;
  if (!frame.allocate()) return false;
  transferDone = xSemaphoreCreateBinary();
  strip = static_cast<uint16_t *>(heap_caps_malloc(
      AppSettings::DISPLAY_WIDTH * kStripRows * sizeof(uint16_t),
      MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
  if (!transferDone || !strip) return failed();
  spi_bus_config_t bus{};
  bus.mosi_io_num = BoardPins::TFT_DATA;
  bus.miso_io_num = -1;
  bus.sclk_io_num = BoardPins::TFT_CLOCK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = AppSettings::DISPLAY_WIDTH * kStripRows * sizeof(uint16_t) + 8;
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return failed();
  busReady = true;
  esp_lcd_panel_io_spi_config_t ioConfig{};
  ioConfig.cs_gpio_num = static_cast<gpio_num_t>(BoardPins::TFT_CS);
  ioConfig.dc_gpio_num = static_cast<gpio_num_t>(BoardPins::TFT_DC);
  ioConfig.spi_mode = 0;
  ioConfig.pclk_hz = AppSettings::DISPLAY_SPI_HZ;
  ioConfig.trans_queue_depth = 1;
  ioConfig.on_color_trans_done = onColorDone;
  ioConfig.user_ctx = transferDone;
  ioConfig.lcd_cmd_bits = 8;
  ioConfig.lcd_param_bits = 8;
  ioConfig.cs_ena_pretrans = 1;
  ioConfig.cs_ena_posttrans = 1;
  if (esp_lcd_new_panel_io_spi(SPI2_HOST, &ioConfig, &io) != ESP_OK) return failed();
  esp_lcd_panel_dev_config_t panelConfig{};
  panelConfig.reset_gpio_num = static_cast<gpio_num_t>(BoardPins::TFT_RESET);
  panelConfig.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  panelConfig.bits_per_pixel = 16;
  if (esp_lcd_new_panel_st7789(io, &panelConfig, &panel) != ESP_OK ||
      esp_lcd_panel_reset(panel) != ESP_OK || esp_lcd_panel_init(panel) != ESP_OK ||
      setPanelRotation(rotated) != ESP_OK ||
      esp_lcd_panel_invert_color(panel, true) != ESP_OK ||
      esp_lcd_panel_disp_on_off(panel, true) != ESP_OK) return failed();
  initialized = true;
  frame.fillScreen(0);
  present();
  frame.setTextWrap(false);
  setAwake(true);
  ESP_LOGD(LogTags::Display, "Canvas %u bytes; internal largest=%u",
         AppSettings::DISPLAY_WIDTH * AppSettings::DISPLAY_HEIGHT * 2,
         static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
  return !faulted;
}

bool DisplayDriver::ready() { return initialized && !faulted; }
void DisplayDriver::setAwake(bool awake) {
  backlightOn = awake && ready();
  const uint32_t duty = backlightOn
      ? (static_cast<uint32_t>(screenBrightness) * 255 + 50) / 100
      : 0;
  ledc_set_duty(kBacklightSpeed, kBacklightChannel, duty);
  ledc_update_duty(kBacklightSpeed, kBacklightChannel);
}
bool DisplayDriver::setBrightness(uint8_t percent) {
  screenBrightness = percent > 100 ? 100 : percent;
  if (!ready()) return false;
  setAwake(backlightOn);
  return true;
}
bool DisplayDriver::setRotation(bool rotated180) {
  if (!ready()) return false;
  if (rotated == rotated180) return true;
  if (setPanelRotation(rotated180) != ESP_OK) return false;
  rotated = rotated180;
  return true;
}
GFXcanvas16 &DisplayDriver::canvas() { return frame; }
void DisplayDriver::present() {
  if (!ready()) return;
  constexpr uint16_t height = AppSettings::DISPLAY_HEIGHT;
  for (uint16_t first = 0; first < height; first += kStripRows) {
    const uint16_t rows = std::min<uint16_t>(kStripRows, height - first);
    const uint16_t *source = frame.getBuffer() + size_t(first) * AppSettings::DISPLAY_WIDTH;
    for (size_t i = 0; i < size_t(rows) * AppSettings::DISPLAY_WIDTH; ++i)
      strip[i] = __builtin_bswap16(source[i]);  // RGB565 high byte first on SPI.
    if (esp_lcd_panel_draw_bitmap(panel, 0, first, AppSettings::DISPLAY_WIDTH,
                                   first + rows, strip) != ESP_OK ||
        xSemaphoreTake(transferDone, pdMS_TO_TICKS(1000)) != pdTRUE) {
      // Keep DMA storage alive if a transfer is still in flight. Disabling
      // rendering lets networking and controls continue until a restart.
      faulted = true;
      ESP_LOGE(LogTags::Display, "Transfer failed; rendering disabled");
      return;
    }
  }
}
